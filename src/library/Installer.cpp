#include "Installer.h"

#include "core/Paths.h"

#include <juce_core/juce_core.h>
#include <nlohmann/json.hpp>

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace bl
{
namespace
{

constexpr const char* kManifestFile = "barline-pack.json";
constexpr const char* kPartialDirName = ".partial";
constexpr std::size_t kMaxParallelFiles = 6;
constexpr std::uint64_t kDiskHeadroomBytes = 200ULL * 1024 * 1024;
constexpr std::int64_t kMaxDownloadFileBytes = 4LL * 1024 * 1024 * 1024;
constexpr std::uint64_t kMaxZipEntries = 20000;
constexpr std::uint64_t kMaxZipUnpackedBytes = 4ULL * 1024 * 1024 * 1024;
constexpr std::uint64_t kMaxZipRatio = 200;
constexpr std::uint64_t kZipRatioMinBytes = 4096;
constexpr std::uint64_t kMaxZipCentralDirBytes = 32ULL * 1024 * 1024;
constexpr std::size_t kMaxRelPathLength = 240;
constexpr std::size_t kMaxPackIdLength = 100;
constexpr std::size_t kMaxComponentUtf16Units = 255;
constexpr std::size_t kMaxSfzInspectBytes = 16ULL * 1024 * 1024;
constexpr std::uint32_t kHashChunkBytes = 64 * 1024;

std::string toLowerAscii (std::string_view s)
{
    std::string out (s);
    for (char& c : out)
        c = static_cast<char> (std::tolower (static_cast<unsigned char> (c)));
    return out;
}

std::string extensionLower (std::string_view path)
{
    const auto slash = path.find_last_of ("/\\");
    const auto base = slash == std::string_view::npos ? path : path.substr (slash + 1);
    const auto dot = base.rfind ('.');
    if (dot == std::string_view::npos)
        return {};
    return toLowerAscii (base.substr (dot));
}

bool isValidUtf8AndCountUtf16 (std::string_view s, std::size_t& outUtf16Units)
{
    outUtf16Units = 0;
    std::size_t i = 0;
    while (i < s.size())
    {
        const unsigned char b0 = static_cast<unsigned char> (s[i]);
        if (b0 < 0x80)
        {
            ++outUtf16Units;
            ++i;
        }
        else if ((b0 & 0xE0) == 0xC0)
        {
            if (i + 1 >= s.size()) return false;
            const unsigned char b1 = static_cast<unsigned char> (s[i + 1]);
            if ((b1 & 0xC0) != 0x80) return false;
            const std::uint32_t cp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
            if (cp < 0x80) return false;
            ++outUtf16Units;
            i += 2;
        }
        else if ((b0 & 0xF0) == 0xE0)
        {
            if (i + 2 >= s.size()) return false;
            const unsigned char b1 = static_cast<unsigned char> (s[i + 1]);
            const unsigned char b2 = static_cast<unsigned char> (s[i + 2]);
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) return false;
            const std::uint32_t cp = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
            ++outUtf16Units;
            i += 3;
        }
        else if ((b0 & 0xF8) == 0xF0)
        {
            if (i + 3 >= s.size()) return false;
            const unsigned char b1 = static_cast<unsigned char> (s[i + 1]);
            const unsigned char b2 = static_cast<unsigned char> (s[i + 2]);
            const unsigned char b3 = static_cast<unsigned char> (s[i + 3]);
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) return false;
            const std::uint32_t cp = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
            if (cp < 0x10000 || cp > 0x10FFFF) return false;
            outUtf16Units += 2;
            i += 4;
        }
        else
        {
            return false;
        }
    }
    return true;
}

bool isReservedWindowsName (std::string_view component)
{
    const auto dot = component.find ('.');
    std::string_view stem = dot == std::string_view::npos ? component : component.substr (0, dot);
    while (! stem.empty() && stem.back() == ' ')
        stem.remove_suffix (1);

    const std::string low = toLowerAscii (stem);
    if (low == "con" || low == "prn" || low == "aux" || low == "nul")
        return true;
    if (low.size() == 4 && (low.starts_with ("com") || low.starts_with ("lpt"))
        && low[3] >= '1' && low[3] <= '9')
        return true;
    return false;
}

bool hasIllegalWindowsChar (std::string_view s)
{
    for (unsigned char c : s)
    {
        if (c < 0x20 || c == 0x7F)
            return true;
        switch (c)
        {
            case '<':
            case '>':
            case ':':
            case '"':
            case '|':
            case '?':
            case '*':
                return true;
            default:
                break;
        }
    }
    return false;
}

bool validateRelativePath (std::string_view raw, bool allowBackslashSeparator, std::string& error)
{
    if (raw.empty())
    {
        error = "文件路径为空。";
        return false;
    }
    if (raw.size() > kMaxRelPathLength)
    {
        error = "文件路径过长，已拒绝。";
        return false;
    }
    if (hasIllegalWindowsChar (raw))
    {
        error = "文件路径包含不安全字符：" + std::string (raw);
        return false;
    }
    std::size_t totalUtf16 = 0;
    if (! isValidUtf8AndCountUtf16 (raw, totalUtf16))
    {
        error = "文件路径不是有效的 UTF-8 编码。";
        return false;
    }
    if (raw.front() == '/' || raw.front() == '\\')
    {
        error = "拒绝绝对路径或网络路径：" + std::string (raw);
        return false;
    }
    if (! allowBackslashSeparator && raw.find ('\\') != std::string_view::npos)
    {
        error = "文件路径包含反斜杠，已拒绝：" + std::string (raw);
        return false;
    }

    std::string norm (raw);
    if (allowBackslashSeparator)
    {
        for (char& c : norm)
            if (c == '\\')
                c = '/';
    }

    std::size_t pos = 0;
    while (pos <= norm.size())
    {
        const auto slash = norm.find ('/', pos);
        const std::string_view comp = slash == std::string::npos
                                          ? std::string_view (norm).substr (pos)
                                          : std::string_view (norm).substr (pos, slash - pos);
        if (comp.empty())
        {
            error = "文件路径包含空目录段或多余斜杠：" + std::string (raw);
            return false;
        }
        if (comp == "." || comp == "..")
        {
            error = "文件路径包含不安全的相对跳转（. 或 ..）：" + std::string (raw);
            return false;
        }
        if (comp.back() == ' ' || comp.back() == '.')
        {
            error = "文件名不能以空格或点结尾：" + std::string (raw);
            return false;
        }
        if (isReservedWindowsName (comp))
        {
            error = "文件名使用了系统保留设备名：" + std::string (raw);
            return false;
        }
        std::size_t compUtf16 = 0;
        if (! isValidUtf8AndCountUtf16 (comp, compUtf16) || compUtf16 > kMaxComponentUtf16Units)
        {
            error = "路径中的某一段过长：" + std::string (raw);
            return false;
        }

        if (slash == std::string::npos)
            break;
        pos = slash + 1;
    }
    return true;
}

bool validatePackId (const std::string& id, std::string& error)
{
    if (id.empty() || id.size() > kMaxPackIdLength)
    {
        error = "音源 ID 长度无效。";
        return false;
    }
    if (id.front() == '.')
    {
        error = "音源 ID 不能以点开头：" + id;
        return false;
    }
    if (id.find ('/') != std::string::npos || id.find ('\\') != std::string::npos)
    {
        error = "音源 ID 不能包含路径分隔符：" + id;
        return false;
    }
    return validateRelativePath (id, false, error);
}

bool isReparsePoint (const std::filesystem::path& p)
{
    const DWORD attrs = GetFileAttributesW (p.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES)
        return false;
    return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

bool hasReparsePointInChain (const std::filesystem::path& root, const std::filesystem::path& target)
{
    std::error_code ec;
    const auto normRoot = std::filesystem::weakly_canonical (root, ec);
    if (ec)
        return true;
    const auto rel = target.lexically_relative (root);
    if (rel.empty())
        return true;

    std::filesystem::path cur = root;
    for (const auto& part : rel)
    {
        if (part == "." || part == "..")
            return true;
        cur /= part;
        if (isReparsePoint (cur))
            return true;
    }
    return false;
}

bool isStrictlyInside (const std::filesystem::path& root, const std::filesystem::path& candidate)
{
    std::error_code ec;
    const auto normRoot = std::filesystem::weakly_canonical (root, ec);
    if (ec)
        return false;
    const auto normCand = std::filesystem::weakly_canonical (candidate, ec);
    if (ec)
        return false;
    const auto rel = normCand.lexically_relative (normRoot);
    if (rel.empty())
        return false;
    for (const auto& part : rel)
        if (part == "..")
            return false;
    return true;
}

bool isDirectChild (const std::filesystem::path& root, const std::filesystem::path& candidate)
{
    std::error_code ec;
    const auto normRoot = std::filesystem::weakly_canonical (root, ec);
    if (ec)
        return false;
    const auto normCand = std::filesystem::weakly_canonical (candidate, ec);
    if (ec)
        return false;
    return normCand.parent_path() == normRoot && normCand != normRoot;
}

void removeDirQuietly (const std::filesystem::path& p)
{
    std::error_code ec;
    if (std::filesystem::exists (p, ec))
        std::filesystem::remove_all (p, ec);
}

void removeFileQuietly (const std::filesystem::path& p)
{
    std::error_code ec;
    std::filesystem::remove (p, ec);
}

struct ScopedFile
{
    HANDLE handle = INVALID_HANDLE_VALUE;
    ~ScopedFile() { reset(); }
    void reset (HANDLE h = INVALID_HANDLE_VALUE)
    {
        if (handle != INVALID_HANDLE_VALUE)
            CloseHandle (handle);
        handle = h;
    }
    explicit operator bool() const { return handle != INVALID_HANDLE_VALUE; }
};

std::uint64_t getFileSize (const std::filesystem::path& p, bool& exists)
{
    exists = false;
    WIN32_FILE_ATTRIBUTE_DATA data {};
    if (! GetFileAttributesExW (p.c_str(), GetFileExInfoStandard, &data))
        return 0;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        return 0;
    exists = true;
    ULARGE_INTEGER sz {};
    sz.LowPart = data.nFileSizeLow;
    sz.HighPart = data.nFileSizeHigh;
    return sz.QuadPart;
}

std::uint64_t directorySize (const std::filesystem::path& dir)
{
    std::uint64_t total = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::recursive_directory_iterator (
             dir, std::filesystem::directory_options::skip_permission_denied, ec))
    {
        if (entry.is_symlink (ec))
            continue;
        if (entry.is_regular_file (ec))
            total += entry.file_size (ec);
    }
    return total;
}

bool computeHashHex (const std::filesystem::path& file, const wchar_t* algorithm, bool gitBlobPrefix,
                     std::string& outHex, std::string& error)
{
    bool exists = false;
    const std::uint64_t fileSize = getFileSize (file, exists);
    if (! exists)
    {
        error = "待校验文件不存在。";
        return false;
    }

    ScopedFile fh;
    fh.reset (CreateFileW (file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (! fh)
    {
        error = "无法打开文件进行校验。";
        return false;
    }

    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider (&alg, algorithm, nullptr, 0) < 0)
    {
        error = "无法初始化哈希校验组件。";
        return false;
    }

    auto closeAlg = [&]
    {
        if (alg != nullptr)
            BCryptCloseAlgorithmProvider (alg, 0);
    };

    DWORD objLen = 0;
    DWORD hashLen = 0;
    DWORD cb = 0;
    if (BCryptGetProperty (alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR> (&objLen), sizeof (objLen), &cb, 0) < 0
        || BCryptGetProperty (alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR> (&hashLen), sizeof (hashLen), &cb, 0) < 0)
    {
        closeAlg();
        error = "无法查询哈希参数。";
        return false;
    }

    std::vector<UCHAR> hashObj (objLen);
    std::vector<UCHAR> digest (hashLen);
    BCRYPT_HASH_HANDLE hh = nullptr;
    if (BCryptCreateHash (alg, &hh, hashObj.data(), objLen, nullptr, 0, 0) < 0)
    {
        closeAlg();
        error = "无法创建哈希上下文。";
        return false;
    }

    bool ok = true;
    if (gitBlobPrefix)
    {
        std::string header = "blob " + std::to_string (fileSize);
        header.push_back ('\0');
        ok = BCryptHashData (hh, reinterpret_cast<PUCHAR> (header.data()), static_cast<ULONG> (header.size()), 0) >= 0;
    }

    std::vector<UCHAR> buf (kHashChunkBytes);
    while (ok)
    {
        DWORD got = 0;
        if (! ReadFile (fh.handle, buf.data(), static_cast<DWORD> (buf.size()), &got, nullptr))
        {
            ok = false;
            break;
        }
        if (got == 0)
            break;
        ok = BCryptHashData (hh, buf.data(), got, 0) >= 0;
    }

    if (ok)
        ok = BCryptFinishHash (hh, digest.data(), hashLen, 0) >= 0;

    BCryptDestroyHash (hh);
    closeAlg();

    if (! ok)
    {
        error = "读取或计算文件哈希失败。";
        return false;
    }

    static constexpr char kHex[] = "0123456789abcdef";
    outHex.clear();
    outHex.reserve (digest.size() * 2);
    for (UCHAR b : digest)
    {
        outHex.push_back (kHex[(b >> 4) & 0x0F]);
        outHex.push_back (kHex[b & 0x0F]);
    }
    return true;
}

bool isHexOfLen (std::string_view s, std::size_t expectedLen)
{
    if (s.size() != expectedLen)
        return false;
    return std::all_of (s.begin(), s.end(), [] (unsigned char c)
    {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
}

std::string stripSfzComments (const std::string& raw)
{
    std::string out;
    out.reserve (raw.size());
    std::size_t i = 0;
    while (i < raw.size())
    {
        if (raw[i] == '/' && i + 1 < raw.size() && raw[i + 1] == '/')
        {
            while (i < raw.size() && raw[i] != '\n')
                ++i;
            continue;
        }
        if (raw[i] == '/' && i + 1 < raw.size() && raw[i + 1] == '*')
        {
            i += 2;
            while (i + 1 < raw.size() && ! (raw[i] == '*' && raw[i + 1] == '/'))
                ++i;
            if (i + 1 < raw.size())
                i += 2;
            else
                i = raw.size();
            continue;
        }
        out.push_back (raw[i]);
        ++i;
    }
    return out;
}

std::string trimSpaces (std::string_view s)
{
    std::size_t a = 0;
    std::size_t b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n'))
        ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n'))
        --b;
    return std::string (s.substr (a, b - a));
}

bool readFileBytes (const std::filesystem::path& file, std::size_t maxBytes, std::string& out, bool& truncated)
{
    out.clear();
    truncated = false;
    ScopedFile fh;
    fh.reset (CreateFileW (file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (! fh)
        return false;

    std::vector<char> buf (std::min<std::size_t> (maxBytes, 65536));
    while (out.size() < maxBytes)
    {
        const DWORD want = static_cast<DWORD> (std::min (buf.size(), maxBytes - out.size()));
        DWORD got = 0;
        if (! ReadFile (fh.handle, buf.data(), want, &got, nullptr))
            return false;
        if (got == 0)
            return true;
        out.append (buf.data(), got);
    }
    char extra = 0;
    DWORD got = 0;
    if (ReadFile (fh.handle, &extra, 1, &got, nullptr) && got > 0)
        truncated = true;
    return true;
}

std::string applySfzDefines (std::string value, const std::vector<std::pair<std::string, std::string>>& defines)
{
    for (const auto& [k, v] : defines)
    {
        std::size_t pos = 0;
        while ((pos = value.find (k, pos)) != std::string::npos)
        {
            value.replace (pos, k.size(), v);
            pos += v.size();
        }
    }
    return value;
}

bool verifySfzReferences (const std::filesystem::path& file, std::string& error)
{
    std::string raw;
    bool truncated = false;
    if (! readFileBytes (file, kMaxSfzInspectBytes, raw, truncated) || truncated)
    {
        error = "SFZ 文件无法读取或过大。";
        return false;
    }

    const std::string body = stripSfzComments (raw);
    std::vector<std::pair<std::string, std::string>> defines;
    std::string defaultPath;

    auto validateRef = [&] (const std::string& refRaw, bool trimTrailingSep) -> bool
    {
        std::string ref = trimSpaces (applySfzDefines (refRaw, defines));
        if (ref.empty() || ref.front() == '*')
            return true;
        if (trimTrailingSep)
        {
            while (! ref.empty() && (ref.back() == '/' || ref.back() == '\\'))
                ref.pop_back();
            if (ref.empty())
                return true;
        }
        std::string pathErr;
        if (! validateRelativePath (ref, true, pathErr))
        {
            error = "SFZ 文件包含不安全的引用路径：" + pathErr;
            return false;
        }
        return true;
    };

    auto readOpcodeValue = [&] (std::size_t start) -> std::pair<std::string, std::size_t>
    {
        std::size_t i = start;
        if (i < body.size() && body[i] == '"')
        {
            ++i;
            const std::size_t begin = i;
            while (i < body.size() && body[i] != '"' && body[i] != '\n' && body[i] != '\r')
                ++i;
            const std::string val = body.substr (begin, i - begin);
            if (i < body.size() && body[i] == '"')
                ++i;
            return { val, i };
        }
        const std::size_t begin = i;
        while (i < body.size() && body[i] != '\n' && body[i] != '\r' && body[i] != '<')
        {
            // Stop before the next opcode (whitespace followed by identifier=).
            if (body[i] == ' ' || body[i] == '\t')
            {
                std::size_t j = i;
                while (j < body.size() && (body[j] == ' ' || body[j] == '\t'))
                    ++j;
                std::size_t k = j;
                while (k < body.size() && (std::isalnum (static_cast<unsigned char> (body[k])) || body[k] == '_' || body[k] == '$'))
                    ++k;
                if (k > j && k < body.size() && body[k] == '=')
                    break;
            }
            ++i;
        }
        return { trimSpaces (body.substr (begin, i - begin)), i };
    };

    std::size_t pos = 0;
    while (pos < body.size())
    {
        if (body[pos] == '#')
        {
            const std::string_view rem = std::string_view (body).substr (pos);
            if (rem.starts_with ("#define"))
            {
                std::size_t i = pos + 7;
                if (i < body.size() && (body[i] == ' ' || body[i] == '\t'))
                {
                    while (i < body.size() && (body[i] == ' ' || body[i] == '\t')) ++i;
                    const std::size_t nStart = i;
                    while (i < body.size() && (std::isalnum (static_cast<unsigned char> (body[i])) || body[i] == '_' || body[i] == '$')) ++i;
                    const std::string name = body.substr (nStart, i - nStart);
                    while (i < body.size() && (body[i] == ' ' || body[i] == '\t')) ++i;
                    const std::size_t vStart = i;
                    while (i < body.size() && ! std::isspace (static_cast<unsigned char> (body[i]))) ++i;
                    const std::string val = body.substr (vStart, i - vStart);
                    if (! name.empty())
                    {
                        defines.emplace_back (name, val);
                        std::sort (defines.begin(), defines.end(),
                                   [] (const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
                    }
                    pos = i;
                    continue;
                }
            }
            else if (rem.starts_with ("#include"))
            {
                std::size_t i = pos + 8;
                while (i < body.size() && (body[i] == ' ' || body[i] == '\t')) ++i;
                auto [inc, next] = readOpcodeValue (i);
                if (! validateRef (inc, false))
                    return false;
                pos = next;
                continue;
            }
        }
        else if (std::isalpha (static_cast<unsigned char> (body[pos])))
        {
            const bool wordStart = (pos == 0) || (! std::isalnum (static_cast<unsigned char> (body[pos - 1])) && body[pos - 1] != '_');
            if (wordStart)
            {
                const std::string_view rem = std::string_view (body).substr (pos);
                if (rem.starts_with ("default_path="))
                {
                    auto [val, next] = readOpcodeValue (pos + 13);
                    defaultPath = val;
                    if (! validateRef (defaultPath, true))
                        return false;
                    pos = next;
                    continue;
                }
                if (rem.starts_with ("sample="))
                {
                    auto [val, next] = readOpcodeValue (pos + 7);
                    const std::string trimmedSample = trimSpaces (applySfzDefines (val, defines));
                    if (! trimmedSample.empty() && trimmedSample.front() != '*')
                    {
                        if (! validateRef (trimmedSample, false))
                            return false;
                        if (! defaultPath.empty())
                        {
                            std::string combined = trimSpaces (applySfzDefines (defaultPath, defines));
                            if (! combined.empty() && combined.back() != '/' && combined.back() != '\\')
                                combined.push_back ('/');
                            combined += trimmedSample;
                            if (! validateRef (combined, false))
                                return false;
                        }
                    }
                    pos = next;
                    continue;
                }
            }
        }
        ++pos;
    }

    return true;
}

bool verifyMagicSignature (const std::filesystem::path& file, std::string_view lowerExt, std::string& error)
{
    bool exists = false;
    const std::uint64_t size = getFileSize (file, exists);
    if (! exists)
    {
        error = "文件不存在。";
        return false;
    }

    if (lowerExt == ".sf2" || lowerExt == ".sf3" || lowerExt == ".wav" || lowerExt == ".flac" || lowerExt == ".ogg")
    {
        std::string head;
        bool truncated = false;
        if (! readFileBytes (file, 16, head, truncated))
        {
            error = "无法读取文件头。";
            return false;
        }
        if (lowerExt == ".sf2" || lowerExt == ".sf3")
        {
            if (size < 12 || head.size() < 12 || head.compare (0, 4, "RIFF") != 0 || head.compare (8, 4, "sfbk") != 0)
            {
                error = "SoundFont 文件格式签名不正确，可能已损坏或被篡改。";
                return false;
            }
        }
        else if (lowerExt == ".wav")
        {
            if (size < 12 || head.size() < 12 || head.compare (0, 4, "RIFF") != 0 || head.compare (8, 4, "WAVE") != 0)
            {
                error = "WAV 文件格式签名不正确，可能已损坏或被篡改。";
                return false;
            }
        }
        else if (lowerExt == ".flac")
        {
            if (size < 4 || head.size() < 4 || head.compare (0, 4, "fLaC") != 0)
            {
                error = "FLAC 文件格式签名不正确，可能已损坏或被篡改。";
                return false;
            }
        }
        else if (lowerExt == ".ogg")
        {
            if (size < 4 || head.size() < 4 || head.compare (0, 4, "OggS") != 0)
            {
                error = "OGG 文件格式签名不正确，可能已损坏或被篡改。";
                return false;
            }
        }
        return true;
    }

    if (lowerExt == ".sfz")
    {
        if (size == 0)
        {
            error = "SFZ 文件为空。";
            return false;
        }
        std::string head;
        bool truncated = false;
        if (! readFileBytes (file, 65536, head, truncated))
        {
            error = "无法读取 SFZ 文件。";
            return false;
        }
        if (head.find ('\0') != std::string::npos)
        {
            error = "SFZ 文件包含二进制内容，签名不正确。";
            return false;
        }
        if (head.starts_with ("MZ") || head.starts_with ("\x7F" "ELF") || head.starts_with ("PK\x03\x04")
            || head.starts_with ("RIFF") || head.starts_with ("fLaC") || head.starts_with ("%PDF"))
        {
            error = "SFZ 文件实际是二进制文件，签名不正确。";
            return false;
        }
        std::string_view text = head;
        if (text.starts_with ("\xEF\xBB\xBF"))
            text.remove_prefix (3);
        const std::string lowHead = toLowerAscii (text.substr (0, std::min<std::size_t> (text.size(), 512)));
        if (lowHead.find ("<!doctype") != std::string::npos || lowHead.find ("<html") != std::string::npos)
        {
            error = "SFZ 文件实际是网页错误页，签名不正确。";
            return false;
        }
        if (text.find ('<') == std::string_view::npos && text.find ('=') == std::string_view::npos
            && text.find ("#include") == std::string_view::npos && text.find ("#define") == std::string_view::npos
            && text.find ("//") == std::string_view::npos)
        {
            error = "SFZ 文件内容不符合 SFZ 格式。";
            return false;
        }
        return verifySfzReferences (file, error);
    }

    return true;
}

bool verifyDownloadedFile (const std::filesystem::path& file, const PackFile& spec, std::string& error)
{
    bool exists = false;
    const std::uint64_t actualSize = getFileSize (file, exists);
    if (! exists)
    {
        error = "文件不存在：" + spec.path;
        return false;
    }

    if (spec.size > 0 && actualSize != static_cast<std::uint64_t> (spec.size))
    {
        error = "文件大小不符：" + spec.path;
        return false;
    }

    if (! spec.sha256.empty())
    {
        if (! isHexOfLen (spec.sha256, 64))
        {
            error = "目录中的 SHA-256 校验值格式无效：" + spec.path;
            return false;
        }
        std::string got;
        if (! computeHashHex (file, BCRYPT_SHA256_ALGORITHM, false, got, error))
            return false;
        if (got != toLowerAscii (spec.sha256))
        {
            error = "文件 SHA-256 校验失败：" + spec.path;
            return false;
        }
    }

    if (! spec.sha1.empty())
    {
        if (! isHexOfLen (spec.sha1, 40))
        {
            error = "目录中的 SHA-1 校验值格式无效：" + spec.path;
            return false;
        }
        std::string got;
        if (! computeHashHex (file, BCRYPT_SHA1_ALGORITHM, true, got, error))
            return false;
        if (got != toLowerAscii (spec.sha1))
        {
            error = "文件 SHA-1 校验失败：" + spec.path;
            return false;
        }
    }

    const std::string ext = extensionLower (spec.path);
    if (ext != ".zip")
    {
        if (! verifyMagicSignature (file, ext, error))
            return false;
    }
    return true;
}

// ---------------------------------------------------------------- CRC32 & Safe ZIP Extraction

const std::array<std::uint32_t, 256>& crc32Table()
{
    static const auto table = []
    {
        std::array<std::uint32_t, 256> t {};
        for (std::uint32_t i = 0; i < 256; ++i)
        {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
        return t;
    }();
    return table;
}

std::uint32_t crc32Update (std::uint32_t crc, const void* data, std::size_t len)
{
    const auto& table = crc32Table();
    const auto* p = static_cast<const unsigned char*> (data);
    std::uint32_t c = crc ^ 0xFFFFFFFFu;
    for (std::size_t i = 0; i < len; ++i)
        c = table[(c ^ p[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

std::uint16_t readU16 (const unsigned char* p)
{
    return static_cast<std::uint16_t> (p[0] | (static_cast<std::uint16_t> (p[1]) << 8));
}

std::uint32_t readU32 (const unsigned char* p)
{
    return static_cast<std::uint32_t> (p[0])
           | (static_cast<std::uint32_t> (p[1]) << 8)
           | (static_cast<std::uint32_t> (p[2]) << 16)
           | (static_cast<std::uint32_t> (p[3]) << 24);
}

std::uint64_t readU64 (const unsigned char* p)
{
    return static_cast<std::uint64_t> (readU32 (p)) | (static_cast<std::uint64_t> (readU32 (p + 4)) << 32);
}

bool readAt (HANDLE h, std::uint64_t offset, void* dst, std::size_t len)
{
    LARGE_INTEGER li {};
    li.QuadPart = static_cast<LONGLONG> (offset);
    if (! SetFilePointerEx (h, li, nullptr, FILE_BEGIN))
        return false;
    auto* out = static_cast<unsigned char*> (dst);
    std::size_t done = 0;
    while (done < len)
    {
        const DWORD chunk = static_cast<DWORD> (std::min<std::size_t> (len - done, 1024 * 1024));
        DWORD got = 0;
        if (! ReadFile (h, out + done, chunk, &got, nullptr) || got == 0)
            return false;
        done += got;
    }
    return true;
}

class BoundedFileSliceStream final : public juce::InputStream
{
public:
    BoundedFileSliceStream (HANDLE h, std::uint64_t startOffset, std::uint64_t length)
        : handle_ (h), start_ (startOffset), len_ (length) {}

    juce::int64 getTotalLength() override { return static_cast<juce::int64> (len_); }
    juce::int64 getPosition() override { return static_cast<juce::int64> (pos_); }
    bool isExhausted() override { return pos_ >= len_; }

    bool setPosition (juce::int64 newPos) override
    {
        if (newPos < 0)
            return false;
        pos_ = std::min<std::uint64_t> (static_cast<std::uint64_t> (newPos), len_);
        return true;
    }

    int read (void* dest, int maxBytes) override
    {
        if (maxBytes <= 0 || pos_ >= len_)
            return 0;
        const std::uint64_t rem = len_ - pos_;
        const std::size_t want = static_cast<std::size_t> (std::min<std::uint64_t> (static_cast<std::uint64_t> (maxBytes), rem));
        LARGE_INTEGER li {};
        li.QuadPart = static_cast<LONGLONG> (start_ + pos_);
        if (! SetFilePointerEx (handle_, li, nullptr, FILE_BEGIN))
            return 0;
        DWORD got = 0;
        if (! ReadFile (handle_, dest, static_cast<DWORD> (want), &got, nullptr))
            return 0;
        pos_ += got;
        return static_cast<int> (got);
    }

private:
    HANDLE handle_;
    std::uint64_t start_;
    std::uint64_t len_;
    std::uint64_t pos_ = 0;
};

bool isAllowedZipExtension (std::string_view lowerExt)
{
    static constexpr std::array<std::string_view, 12> kAllowed {
        ".sf2", ".sf3", ".sfz", ".wav", ".flac", ".ogg", ".aif", ".aiff",
        ".txt", ".md", ".pdf", ".html"
    };
    return std::find (kAllowed.begin(), kAllowed.end(), lowerExt) != kAllowed.end();
}

bool isSoundExtension (std::string_view lowerExt)
{
    return lowerExt == ".sf2" || lowerExt == ".sf3" || lowerExt == ".sfz"
           || lowerExt == ".wav" || lowerExt == ".flac" || lowerExt == ".ogg"
           || lowerExt == ".aif" || lowerExt == ".aiff";
}

bool isPlayableExtension (std::string_view lowerExt)
{
    return lowerExt == ".sf2" || lowerExt == ".sf3" || lowerExt == ".sfz";
}

bool checkBombRatio (std::uint64_t uncompressed, std::uint64_t compressed)
{
    if (uncompressed <= kZipRatioMinBytes)
        return true;
    if (compressed == 0)
        return false;
    return uncompressed <= std::numeric_limits<std::uint64_t>::max() / 1
           && (uncompressed / kMaxZipRatio < compressed
               || (uncompressed / kMaxZipRatio == compressed && uncompressed % kMaxZipRatio == 0));
}

bool checkFreeDiskSpace (const std::filesystem::path& libraryDir, std::uint64_t neededBytes, std::string& error)
{
    std::error_code ec;
    std::filesystem::path probe = libraryDir;
    while (! probe.empty() && ! std::filesystem::exists (probe, ec))
    {
        const auto parent = probe.parent_path();
        if (parent == probe)
            break;
        probe = parent;
    }
    if (probe.empty())
        probe = L".";

    ULARGE_INTEGER freeAvail {};
    if (! GetDiskFreeSpaceExW (probe.c_str(), &freeAvail, nullptr, nullptr))
        return true; // Do not block installs if a virtual FS fails to report free space.

    if (neededBytes > std::numeric_limits<std::uint64_t>::max() - kDiskHeadroomBytes)
    {
        error = "所需磁盘空间过大，已拒绝。";
        return false;
    }
    const std::uint64_t required = neededBytes + kDiskHeadroomBytes;
    if (freeAvail.QuadPart < required)
    {
        const auto needMb = (required + 1048575ULL) / 1048576ULL;
        const auto availMb = freeAvail.QuadPart / 1048576ULL;
        error = "磁盘空间不足（需要约 " + std::to_string (needMb) + " MB，当前可用 "
                + std::to_string (availMb) + " MB），请清理空间后重试。";
        return false;
    }
    return true;
}

struct ZipEntryMeta
{
    std::string name;
    std::uint16_t method = 0;
    std::uint32_t crc32 = 0;
    std::uint64_t compressedSize = 0;
    std::uint64_t uncompressedSize = 0;
    std::uint64_t localHeaderOffset = 0;
    bool isDir = false;
    bool allowExtract = false;
};

bool extractSafeZip (const std::filesystem::path& zipPath, const std::filesystem::path& outDir,
                     const std::filesystem::path& libraryDirForSpace,
                     const std::atomic<bool>& abortFlag, std::vector<std::string>& outPlayable, std::string& error)
{
    outPlayable.clear();
    bool exists = false;
    const std::uint64_t zipSize = getFileSize (zipPath, exists);
    if (! exists || zipSize < 22)
    {
        error = "压缩包文件无效或已损坏。";
        return false;
    }

    ScopedFile fh;
    fh.reset (CreateFileW (zipPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (! fh)
    {
        error = "无法打开压缩包。";
        return false;
    }

    const std::uint64_t tailSize = std::min<std::uint64_t> (zipSize, 65557);
    const std::uint64_t tailStart = zipSize - tailSize;
    std::vector<unsigned char> tail (static_cast<std::size_t> (tailSize));
    if (! readAt (fh.handle, tailStart, tail.data(), tail.size()))
    {
        error = "读取压缩包目录尾失败。";
        return false;
    }

    std::int64_t eocdOffsetInTail = -1;
    for (std::int64_t i = static_cast<std::int64_t> (tail.size()) - 22; i >= 0; --i)
    {
        if (readU32 (tail.data() + i) == 0x06054B50u)
        {
            const std::uint16_t commentLen = readU16 (tail.data() + i + 20);
            if (static_cast<std::size_t> (i) + 22u + commentLen == tail.size())
            {
                eocdOffsetInTail = i;
                break;
            }
        }
    }
    if (eocdOffsetInTail < 0)
    {
        error = "压缩包格式无效（找不到中央目录结束标记）。";
        return false;
    }

    const unsigned char* eocd = tail.data() + eocdOffsetInTail;
    const std::uint64_t eocdPos = tailStart + static_cast<std::uint64_t> (eocdOffsetInTail);
    const std::uint16_t diskNum = readU16 (eocd + 4);
    const std::uint16_t cdDisk = readU16 (eocd + 6);
    const std::uint16_t entriesOnDisk = readU16 (eocd + 8);
    std::uint64_t totalEntries = readU16 (eocd + 10);
    std::uint64_t cdSize = readU32 (eocd + 12);
    std::uint64_t cdOffset = readU32 (eocd + 16);

    if (diskNum != 0 || cdDisk != 0 || entriesOnDisk != totalEntries)
    {
        error = "不支持分卷压缩包。";
        return false;
    }

    // Handle ZIP64 end-of-central-directory locator if present.
    if (eocdPos >= 20)
    {
        unsigned char loc[20] {};
        if (readAt (fh.handle, eocdPos - 20, loc, sizeof (loc)) && readU32 (loc) == 0x07064B50u)
        {
            const std::uint64_t z64Offset = readU64 (loc + 8);
            unsigned char z64[56] {};
            if (z64Offset + 56 > eocdPos || ! readAt (fh.handle, z64Offset, z64, sizeof (z64))
                || readU32 (z64) != 0x06064B50u)
            {
                error = "压缩包 ZIP64 目录损坏。";
                return false;
            }
            const std::uint32_t z64Disk = readU32 (z64 + 16);
            const std::uint32_t z64CdDisk = readU32 (z64 + 20);
            const std::uint64_t z64DiskEntries = readU64 (z64 + 24);
            totalEntries = readU64 (z64 + 32);
            cdSize = readU64 (z64 + 40);
            cdOffset = readU64 (z64 + 48);
            if (z64Disk != 0 || z64CdDisk != 0 || z64DiskEntries != totalEntries)
            {
                error = "不支持分卷 ZIP64 压缩包。";
                return false;
            }
        }
    }

    if (totalEntries > kMaxZipEntries)
    {
        error = "压缩包内文件数量超过安全上限（" + std::to_string (kMaxZipEntries) + " 个）。";
        return false;
    }
    if (cdSize > kMaxZipCentralDirBytes || cdOffset > zipSize || cdSize > zipSize - cdOffset)
    {
        error = "压缩包中央目录越界或过大。";
        return false;
    }

    std::vector<unsigned char> cd (static_cast<std::size_t> (cdSize));
    if (cdSize > 0 && ! readAt (fh.handle, cdOffset, cd.data(), cd.size()))
    {
        error = "读取压缩包中央目录失败。";
        return false;
    }

    std::vector<ZipEntryMeta> entries;
    entries.reserve (static_cast<std::size_t> (totalEntries));
    std::set<std::string> seenLowerNames;
    std::uint64_t totalDeclaredUnpacked = 0;

    std::size_t p = 0;
    for (std::uint64_t idx = 0; idx < totalEntries; ++idx)
    {
        if (abortFlag.load (std::memory_order_relaxed))
        {
            error = "已取消下载。";
            return false;
        }
        if (p + 46 > cd.size() || readU32 (cd.data() + p) != 0x02014B50u)
        {
            error = "压缩包中央目录条目损坏。";
            return false;
        }

        const unsigned char* hdr = cd.data() + p;
        const std::uint16_t verMadeBy = readU16 (hdr + 4);
        const std::uint16_t flags = readU16 (hdr + 8);
        const std::uint16_t method = readU16 (hdr + 10);
        const std::uint32_t crc32 = readU32 (hdr + 16);
        std::uint64_t compSize = readU32 (hdr + 20);
        std::uint64_t uncompSize = readU32 (hdr + 24);
        const std::uint16_t nameLen = readU16 (hdr + 28);
        const std::uint16_t extraLen = readU16 (hdr + 30);
        const std::uint16_t commentLen = readU16 (hdr + 32);
        const std::uint32_t extAttr = readU32 (hdr + 38);
        std::uint64_t localOff = readU32 (hdr + 42);

        const std::size_t nextP = p + 46u + nameLen + extraLen + commentLen;
        if (nextP > cd.size())
        {
            error = "压缩包中央目录条目长度越界。";
            return false;
        }

        if ((flags & 0x0001u) != 0 || (flags & 0x0040u) != 0)
        {
            error = "压缩包已加密，不支持解压加密压缩包。";
            return false;
        }
        if (method != 0 && method != 8)
        {
            error = "压缩包使用了不支持的压缩方式。";
            return false;
        }

        const std::uint8_t creatorOs = static_cast<std::uint8_t> (verMadeBy >> 8);
        const bool isUnixSymlink = (creatorOs == 3 || creatorOs == 19) && (((extAttr >> 16) & 0xF000u) == 0xA000u);
        if (isUnixSymlink || ((extAttr >> 28) == 0xAu))
        {
            error = "压缩包包含符号链接，已拒绝解压。";
            return false;
        }

        // Parse ZIP64 extra field (0x0001) when 32-bit fields hold sentinel 0xFFFFFFFF.
        if (uncompSize == 0xFFFFFFFFu || compSize == 0xFFFFFFFFu || localOff == 0xFFFFFFFFu)
        {
            std::size_t ep = p + 46u + nameLen;
            const std::size_t eEnd = ep + extraLen;
            while (ep + 4 <= eEnd)
            {
                const std::uint16_t tag = readU16 (cd.data() + ep);
                const std::uint16_t sz = readU16 (cd.data() + ep + 2);
                if (ep + 4 + sz > eEnd)
                    break;
                if (tag == 0x0001u)
                {
                    std::size_t fp = ep + 4;
                    if (uncompSize == 0xFFFFFFFFu && fp + 8 <= ep + 4 + sz)
                    {
                        uncompSize = readU64 (cd.data() + fp);
                        fp += 8;
                    }
                    if (compSize == 0xFFFFFFFFu && fp + 8 <= ep + 4 + sz)
                    {
                        compSize = readU64 (cd.data() + fp);
                        fp += 8;
                    }
                    if (localOff == 0xFFFFFFFFu && fp + 8 <= ep + 4 + sz)
                    {
                        localOff = readU64 (cd.data() + fp);
                        fp += 8;
                    }
                }
                ep += 4 + sz;
            }
        }

        if (uncompSize > kMaxZipUnpackedBytes - totalDeclaredUnpacked)
        {
            error = "压缩包解压总大小超过 4 GB 上限，已拒绝。";
            return false;
        }
        totalDeclaredUnpacked += uncompSize;

        if (! checkBombRatio (uncompSize, compSize))
        {
            error = "检测到异常压缩比（疑似压缩炸弹），已拒绝解压。";
            return false;
        }

        std::string rawName (reinterpret_cast<const char*> (cd.data() + p + 46), nameLen);
        bool isDir = false;
        if (! rawName.empty() && rawName.back() == '/')
        {
            isDir = true;
            rawName.pop_back();
        }
        if (rawName.empty() && isDir)
        {
            p = nextP;
            continue;
        }

        std::string pathErr;
        if (! validateRelativePath (rawName, false, pathErr))
        {
            error = "压缩包包含不安全路径：" + pathErr;
            return false;
        }

        const std::string lowerName = toLowerAscii (rawName);
        if (! seenLowerNames.insert (lowerName).second)
        {
            error = "压缩包包含重复的文件路径：" + rawName;
            return false;
        }

        if (! isDir && (extAttr & 0x10u) != 0 && uncompSize == 0 && compSize == 0)
            isDir = true;

        ZipEntryMeta meta;
        meta.name = std::move (rawName);
        meta.method = method;
        meta.crc32 = crc32;
        meta.compressedSize = compSize;
        meta.uncompressedSize = uncompSize;
        meta.localHeaderOffset = localOff;
        meta.isDir = isDir;

        if (! isDir)
        {
            const std::string ext = extensionLower (meta.name);
            const bool isManifest = (lowerName == kManifestFile);
            meta.allowExtract = (! isManifest) && isAllowedZipExtension (ext);
        }

        entries.push_back (std::move (meta));
        p = nextP;
    }

    if (! checkFreeDiskSpace (libraryDirForSpace, totalDeclaredUnpacked, error))
        return false;

    std::error_code ec;
    std::filesystem::create_directories (outDir, ec);
    if (ec)
    {
        error = "无法创建解压临时目录。";
        return false;
    }

    std::uint64_t totalActualUnpacked = 0;
    std::vector<char> copyBuf (65536);

    for (const auto& e : entries)
    {
        if (abortFlag.load (std::memory_order_relaxed))
        {
            error = "已取消下载。";
            return false;
        }
        if (e.isDir || ! e.allowExtract)
            continue;

        if (e.localHeaderOffset > cdOffset || cdOffset - e.localHeaderOffset < 30)
        {
            error = "压缩包本地文件头越界。";
            return false;
        }
        unsigned char lfh[30] {};
        if (! readAt (fh.handle, e.localHeaderOffset, lfh, sizeof (lfh)) || readU32 (lfh) != 0x04034B50u)
        {
            error = "压缩包本地文件头损坏。";
            return false;
        }
        const std::uint16_t localFlags = readU16 (lfh + 6);
        const std::uint16_t localMethod = readU16 (lfh + 8);
        const std::uint16_t localNameLen = readU16 (lfh + 26);
        const std::uint16_t localExtraLen = readU16 (lfh + 28);
        if ((localFlags & 0x0001u) != 0 || (localFlags & 0x0040u) != 0)
        {
            error = "压缩包已加密，不支持解压加密压缩包。";
            return false;
        }
        if (localMethod != e.method)
        {
            error = "压缩包文件头信息不一致。";
            return false;
        }
        const std::uint64_t dataOffset = e.localHeaderOffset + 30u + localNameLen + localExtraLen;
        if (dataOffset > cdOffset || e.compressedSize > cdOffset - dataOffset)
        {
            error = "压缩包数据段越界。";
            return false;
        }

        const std::filesystem::path target = outDir / fromUtf8 (e.name);
        std::filesystem::create_directories (target.parent_path(), ec);
        if (ec || ! isStrictlyInside (outDir, target) || hasReparsePointInChain (outDir, target))
        {
            error = "压缩包目标路径越界或不安全：" + e.name;
            return false;
        }

        ScopedFile outFile;
        outFile.reset (CreateFileW (target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (! outFile)
        {
            error = "无法创建解压文件：" + e.name;
            return false;
        }

        BoundedFileSliceStream slice (fh.handle, dataOffset, e.compressedSize);
        std::unique_ptr<juce::GZIPDecompressorInputStream> inflate;
        juce::InputStream* src = &slice;
        if (e.method == 8)
        {
            inflate = std::make_unique<juce::GZIPDecompressorInputStream> (
                &slice, false, juce::GZIPDecompressorInputStream::deflateFormat,
                static_cast<juce::int64> (e.uncompressedSize));
            src = inflate.get();
        }
        else if (e.compressedSize != e.uncompressedSize)
        {
            error = "压缩包未压缩条目长度不符：" + e.name;
            return false;
        }

        std::uint64_t writtenTotal = 0;
        std::uint32_t crc = 0;
        while (true)
        {
            if (abortFlag.load (std::memory_order_relaxed))
            {
                outFile.reset();
                removeFileQuietly (target);
                error = "已取消下载。";
                return false;
            }
            const int got = src->read (copyBuf.data(), static_cast<int> (copyBuf.size()));
            if (got < 0)
            {
                outFile.reset();
                removeFileQuietly (target);
                error = "解压文件失败：" + e.name;
                return false;
            }
            if (got == 0)
                break;

            const auto n = static_cast<std::uint64_t> (got);
            if (n > e.uncompressedSize - writtenTotal)
            {
                outFile.reset();
                removeFileQuietly (target);
                error = "压缩包条目实际解压大小超过声明（疑似压缩炸弹）：" + e.name;
                return false;
            }
            writtenTotal += n;
            totalActualUnpacked += n;

            if (totalActualUnpacked > kMaxZipUnpackedBytes || ! checkBombRatio (writtenTotal, e.compressedSize))
            {
                outFile.reset();
                removeFileQuietly (target);
                error = "压缩包超出安全解压限制（疑似压缩炸弹）：" + e.name;
                return false;
            }

            crc = crc32Update (crc, copyBuf.data(), static_cast<std::size_t> (got));
            DWORD written = 0;
            if (! WriteFile (outFile.handle, copyBuf.data(), static_cast<DWORD> (got), &written, nullptr)
                || written != static_cast<DWORD> (got))
            {
                outFile.reset();
                removeFileQuietly (target);
                error = "写入解压文件失败（可能磁盘空间不足）：" + e.name;
                return false;
            }
        }

        FlushFileBuffers (outFile.handle);
        outFile.reset();

        if (writtenTotal != e.uncompressedSize)
        {
            removeFileQuietly (target);
            error = "解压数据不完整：" + e.name;
            return false;
        }
        if (crc != e.crc32)
        {
            removeFileQuietly (target);
            error = "压缩包文件 CRC 校验失败：" + e.name;
            return false;
        }

        const std::string ext = extensionLower (e.name);
        if (isSoundExtension (ext))
        {
            if (! verifyMagicSignature (target, ext, error))
            {
                removeFileQuietly (target);
                return false;
            }
        }
        if (isPlayableExtension (ext))
            outPlayable.push_back (e.name);
    }

    if (outPlayable.empty())
    {
        error = "压缩包中没有找到可用的音源文件（.sf2/.sf3/.sfz）。";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- Manifest JSON

nlohmann::json packToJson (const SoundPack& p)
{
    nlohmann::json files = nlohmann::json::array();
    for (const auto& f : p.files)
    {
        files.push_back ({
            { "path", f.path },
            { "url", f.url },
            { "size", f.size },
            { "sha1", f.sha1 },
            { "sha256", f.sha256 },
        });
    }
    nlohmann::json open = nlohmann::json::array();
    for (const auto& o : p.open)
    {
        open.push_back ({
            { "articulation", o.articulation },
            { "path", o.path },
        });
    }
    return {
        { "manifestVersion", 1 },
        { "id", p.id },
        { "name", p.name },
        { "englishName", p.englishName },
        { "collection", p.collection },
        { "author", p.author },
        { "license", p.license },
        { "licenseUrl", p.licenseUrl },
        { "terms", p.terms },
        { "page", p.page },
        { "family", familyName (p.family) },
        { "kind", p.kind == SoundPack::Kind::Sfz ? "sfz" : "soundfont" },
        { "repo", p.repo },
        { "commit", p.commit },
        { "files", std::move (files) },
        { "open", std::move (open) },
        { "totalSize", p.totalSize },
        { "curated", p.curated },
        { "statedLicense", p.statedLicense },
        { "externalPage", p.externalPage },
    };
}

std::optional<SoundPack> packFromJson (const nlohmann::json& j)
{
    if (! j.is_object())
        return {};
    auto str = [&] (const char* k) -> std::string
    {
        const auto it = j.find (k);
        return (it != j.end() && it->is_string()) ? it->get<std::string>() : std::string {};
    };
    auto i64 = [&] (const char* k) -> std::int64_t
    {
        const auto it = j.find (k);
        return (it != j.end() && it->is_number_integer()) ? it->get<std::int64_t>() : 0;
    };

    SoundPack p;
    p.id = str ("id");
    p.name = str ("name");
    if (p.id.empty() || p.name.empty())
        return {};
    std::string idErr;
    if (! validatePackId (p.id, idErr))
        return {};

    p.englishName = str ("englishName");
    p.collection = str ("collection");
    p.author = str ("author");
    p.license = str ("license");
    p.licenseUrl = str ("licenseUrl");
    p.terms = str ("terms");
    p.page = str ("page");
    p.family = familyFromName (str ("family"));
    p.kind = (str ("kind") == "sfz") ? SoundPack::Kind::Sfz : SoundPack::Kind::SoundFont;
    p.repo = str ("repo");
    p.commit = str ("commit");
    p.totalSize = i64 ("totalSize");
    p.curated = j.value ("curated", true);
    p.statedLicense = str ("statedLicense");
    p.externalPage = str ("externalPage");

    if (const auto fit = j.find ("files"); fit != j.end() && fit->is_array())
    {
        for (const auto& fj : *fit)
        {
            if (! fj.is_object())
                continue;
            PackFile f;
            f.path = fj.value ("path", std::string {});
            f.url = fj.value ("url", std::string {});
            f.size = fj.value ("size", std::int64_t { 0 });
            f.sha1 = fj.value ("sha1", std::string {});
            f.sha256 = fj.value ("sha256", std::string {});
            if (! f.path.empty())
                p.files.push_back (std::move (f));
        }
    }
    if (const auto oit = j.find ("open"); oit != j.end() && oit->is_array())
    {
        for (const auto& oj : *oit)
        {
            if (! oj.is_object())
                continue;
            const std::string op = oj.value ("path", std::string {});
            if (! op.empty())
                p.open.push_back ({ oj.value ("articulation", std::string {}), op });
        }
    }
    return p;
}

bool writeManifestAtomic (const std::filesystem::path& folder, const SoundPack& pack, std::string& error)
{
    const std::filesystem::path manifestPath = folder / kManifestFile;
    std::filesystem::path tmpPath = folder / "barline-pack.json.tmp";
    const std::string data = packToJson (pack).dump (2);

    ScopedFile fh;
    fh.reset (CreateFileW (tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (! fh)
    {
        error = "无法写入音源清单文件。";
        return false;
    }
    DWORD written = 0;
    const BOOL writeOk = WriteFile (fh.handle, data.data(), static_cast<DWORD> (data.size()), &written, nullptr)
                         && written == static_cast<DWORD> (data.size());
    const BOOL flushOk = writeOk && FlushFileBuffers (fh.handle);
    fh.reset();

    if (! flushOk || ! MoveFileExW (tmpPath.c_str(), manifestPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        removeFileQuietly (tmpPath);
        error = "保存音源清单文件失败。";
        return false;
    }
    return true;
}

std::optional<SoundPack> readManifest (const std::filesystem::path& folder)
{
    const std::filesystem::path manifestPath = folder / kManifestFile;
    if (isReparsePoint (folder) || isReparsePoint (manifestPath))
        return {};
    std::error_code ec;
    if (! std::filesystem::is_regular_file (manifestPath, ec))
        return {};
    std::string text;
    bool truncated = false;
    if (! readFileBytes (manifestPath, 4 * 1024 * 1024, text, truncated) || truncated)
        return {};
    const auto j = nlohmann::json::parse (text, nullptr, false);
    if (j.is_discarded() || ! j.is_object())
        return {};
    return packFromJson (j);
}

bool atomicMoveDirectory (const std::filesystem::path& src, const std::filesystem::path& dst, std::string& error)
{
    for (int attempt = 0; attempt < 5; ++attempt)
    {
        if (MoveFileExW (src.c_str(), dst.c_str(), MOVEFILE_WRITE_THROUGH))
            return true;
        const DWORD err = GetLastError();
        if (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION)
        {
            error = "移动已完成的音源目录失败（错误码 " + std::to_string (err) + "）。";
            return false;
        }
        std::this_thread::sleep_for (std::chrono::milliseconds (50));
    }
    error = "无法完成安装，目标目录可能正被其他程序或杀毒软件占用。";
    return false;
}

bool hasMetaFileRecursive (const std::filesystem::path& dir)
{
    std::error_code ec;
    for (const auto& entry : std::filesystem::recursive_directory_iterator (
             dir, std::filesystem::directory_options::skip_permission_denied, ec))
    {
        if (entry.is_regular_file (ec) && extensionLower (toUtf8 (entry.path().filename())) == ".meta")
            return true;
    }
    return false;
}

} // namespace

// ---------------------------------------------------------------- Installer::Impl

struct Installer::Impl
{
    struct Job
    {
        SoundPack pack;
        Transfer status;
        std::atomic<bool> abort { false };
        std::atomic<bool> removePartial { false };
    };

    Installer& owner;
    std::filesystem::path libraryDir;
    mutable std::mutex mu;
    HttpSettings settings;
    std::condition_variable cv;
    std::vector<std::shared_ptr<Job>> jobs;
    bool shuttingDown = false;
    std::thread worker;

    Impl (Installer& o, std::filesystem::path dir, HttpSettings s)
        : owner (o), libraryDir (std::move (dir)), settings (std::move (s))
    {
        worker = std::thread ([this] { runLoop(); });
    }

    ~Impl()
    {
        {
            std::lock_guard<std::mutex> lk (mu);
            shuttingDown = true;
            for (const auto& j : jobs)
            {
                if (j->status.state == Transfer::State::Queued
                    || j->status.state == Transfer::State::Running
                    || j->status.state == Transfer::State::Verifying)
                {
                    j->abort.store (true, std::memory_order_relaxed);
                    // Keep partial files on shutdown so the next session can resume.
                }
            }
            cv.notify_all();
        }
        if (worker.joinable())
            worker.join();
    }

    void notifyProgress() const
    {
        if (owner.onProgress)
            owner.onProgress();
    }

    void notifyInstalledChanged() const
    {
        if (owner.onInstalledChanged)
            owner.onInstalledChanged();
    }

    void runLoop()
    {
        while (true)
        {
            std::shared_ptr<Job> job;
            HttpSettings currentSettings;
            {
                std::unique_lock<std::mutex> lk (mu);
                cv.wait (lk, [&]
                {
                    if (shuttingDown)
                        return true;
                    return std::any_of (jobs.begin(), jobs.end(), [] (const auto& j)
                    {
                        return j->status.state == Transfer::State::Queued;
                    });
                });
                if (shuttingDown)
                    return;

                for (const auto& j : jobs)
                {
                    if (j->status.state == Transfer::State::Queued)
                    {
                        job = j;
                        j->status.state = Transfer::State::Running;
                        currentSettings = settings;
                        break;
                    }
                }
            }

            if (job)
            {
                notifyProgress();
                processJob (job, currentSettings);
            }
        }
    }

    void processJob (const std::shared_ptr<Job>& job, const HttpSettings& httpSettings)
    {
        const SoundPack& pack = job->pack;
        std::string err;

        if (! validatePackId (pack.id, err))
            return finishJob (job, Transfer::State::Failed, err);

        if (pack.files.empty())
            return finishJob (job, Transfer::State::Failed, "此音源没有可下载的文件，请前往来源网页手动获取。");

        std::set<std::string> seenFilePaths;
        bool hasZip = false;
        std::uint64_t declaredTotal = 0;
        for (const auto& f : pack.files)
        {
            if (! validateRelativePath (f.path, false, err))
                return finishJob (job, Transfer::State::Failed, "目录中的文件路径不安全：" + err);
            const std::string low = toLowerAscii (f.path);
            if (! seenFilePaths.insert (low).second)
                return finishJob (job, Transfer::State::Failed, "目录中存在重复的文件路径：" + f.path);
            if (low == kManifestFile)
                return finishJob (job, Transfer::State::Failed, "目录中的文件路径不能覆盖清单文件。");
            if (extensionLower (low) == ".zip")
                hasZip = true;
            if (f.size < 0)
                return finishJob (job, Transfer::State::Failed, "目录中的文件大小无效：" + f.path);
            const std::string url = pack.fileUrl (f);
            if (! isAllowedUrl (url))
                return finishJob (job, Transfer::State::Failed, "下载地址不安全（仅支持 HTTPS）：" + f.path);
            if (static_cast<std::uint64_t> (f.size) > static_cast<std::uint64_t> (kMaxDownloadFileBytes)
                || declaredTotal > static_cast<std::uint64_t> (kMaxDownloadFileBytes) - static_cast<std::uint64_t> (f.size))
                return finishJob (job, Transfer::State::Failed, "音源包声明的大小超过安全上限。");
            declaredTotal += static_cast<std::uint64_t> (f.size);
        }

        for (const auto& o : pack.open)
        {
            if (! validateRelativePath (o.path, false, err))
                return finishJob (job, Transfer::State::Failed, "音源打开路径不安全：" + err);
        }

        const std::filesystem::path partialRoot = libraryDir / kPartialDirName;
        const std::filesystem::path partialDir = partialRoot / fromUtf8 (pack.id);
        const std::filesystem::path finalDir = libraryDir / fromUtf8 (pack.id);

        std::error_code ec;
        if (std::filesystem::exists (finalDir, ec))
        {
            if (readManifest (finalDir).has_value())
                return finishJob (job, Transfer::State::Done, {});
            return finishJob (job, Transfer::State::Failed,
                              "目标文件夹已存在且不是有效的 Barline 音源包，已拒绝覆盖：" + pack.id);
        }

        if (isReparsePoint (libraryDir) || isReparsePoint (partialRoot) || isReparsePoint (partialDir))
            return finishJob (job, Transfer::State::Failed, "音源目录包含符号链接，已拒绝安装。");

        const std::filesystem::path dlDir = hasZip ? (partialDir / "_dl") : partialDir;
        std::filesystem::create_directories (dlDir, ec);
        if (ec)
            return finishJob (job, Transfer::State::Failed, "无法创建下载临时目录，请检查文件夹权限。");

        // Compute remaining bytes needed for the disk space check.
        std::uint64_t remainingBytes = 0;
        for (const auto& f : pack.files)
        {
            if (f.size <= 0)
                continue;
            bool exists = false;
            const std::uint64_t cur = getFileSize (dlDir / fromUtf8 (f.path), exists);
            if (cur < static_cast<std::uint64_t> (f.size))
                remainingBytes += static_cast<std::uint64_t> (f.size) - cur;
        }
        const std::uint64_t neededForSpace = std::max<std::uint64_t> (
            remainingBytes, pack.totalSize > static_cast<std::int64_t> (declaredTotal)
                                ? static_cast<std::uint64_t> (pack.totalSize)
                                : 0);
        if (! checkFreeDiskSpace (libraryDir, neededForSpace, err))
            return finishJob (job, Transfer::State::Failed, err);

        const std::size_t fileCount = pack.files.size();
        std::vector<std::int64_t> fileReceived (fileCount, 0);
        std::vector<std::int64_t> fileTotal (fileCount, 0);
        std::int64_t totalKnown = 0;
        for (std::size_t i = 0; i < fileCount; ++i)
        {
            fileTotal[i] = pack.files[i].size;
            totalKnown += pack.files[i].size;
        }

        const auto startTime = std::chrono::steady_clock::now();
        std::atomic<int> filesDone { 0 };
        std::atomic<std::size_t> nextIndex { 0 };
        std::atomic<bool> failed { false };
        std::mutex errMu;
        std::string firstError;
        std::mutex progMu;
        auto lastNotify = startTime - std::chrono::milliseconds (100);
        std::int64_t startReceived = 0;

        for (std::size_t i = 0; i < fileCount; ++i)
        {
            bool exists = false;
            const std::uint64_t sz = getFileSize (dlDir / fromUtf8 (pack.files[i].path), exists);
            if (exists)
            {
                fileReceived[i] = static_cast<std::int64_t> (sz);
                startReceived += static_cast<std::int64_t> (sz);
            }
        }

        auto updateProgress = [&] (bool force)
        {
            std::int64_t sumRecv = 0;
            std::int64_t sumTotal = 0;
            bool allTotalKnown = true;
            const auto now = std::chrono::steady_clock::now();
            {
                std::lock_guard<std::mutex> lk (progMu);
                if (! force && now - lastNotify < std::chrono::milliseconds (100))
                    return;
                lastNotify = now;
                for (std::size_t i = 0; i < fileCount; ++i)
                {
                    sumRecv += fileReceived[i];
                    if (fileTotal[i] > 0)
                        sumTotal += fileTotal[i];
                    else
                        allTotalKnown = false;
                }
            }
            const double elapsed = std::max (0.001, std::chrono::duration<double> (now - startTime).count());
            const double speed = std::max (0.0, static_cast<double> (sumRecv - startReceived) / elapsed);
            {
                std::lock_guard<std::mutex> lk (mu);
                job->status.received = sumRecv;
                job->status.total = allTotalKnown ? sumTotal : std::max<std::int64_t> (totalKnown, 0);
                job->status.bytesPerSecond = speed;
                job->status.filesDone = filesDone.load (std::memory_order_relaxed);
            }
            notifyProgress();
        };

        auto recordFailure = [&] (const std::string& msg)
        {
            if (! failed.exchange (true))
            {
                std::lock_guard<std::mutex> lk (errMu);
                firstError = msg;
                job->abort.store (true, std::memory_order_relaxed);
            }
        };

        const std::size_t workers = std::min (kMaxParallelFiles, fileCount);
        std::vector<std::thread> threads;
        threads.reserve (workers);
        Http http (httpSettings);

        for (std::size_t w = 0; w < workers; ++w)
        {
            threads.emplace_back ([&]
            {
                while (true)
                {
                    if (job->abort.load (std::memory_order_relaxed) || failed.load (std::memory_order_relaxed))
                        return;

                    const std::size_t idx = nextIndex.fetch_add (1, std::memory_order_relaxed);
                    if (idx >= fileCount)
                        return;

                    const PackFile& spec = pack.files[idx];
                    const std::filesystem::path dest = dlDir / fromUtf8 (spec.path);
                    std::filesystem::path metaPath = dest;
                    metaPath += ".meta";
                    const std::string url = pack.fileUrl (spec);

                    if (! isStrictlyInside (dlDir, dest) || hasReparsePointInChain (dlDir, dest))
                    {
                        recordFailure ("目标文件路径越界或不安全：" + spec.path);
                        return;
                    }

                    // If a previous run already finished and verified this file, skip downloading it again.
                    {
                        bool exists = false;
                        getFileSize (dest, exists);
                        bool metaExists = false;
                        getFileSize (metaPath, metaExists);
                        std::string vErr;
                        if (exists && ! metaExists && verifyDownloadedFile (dest, spec, vErr))
                        {
                            bool szOk = false;
                            const std::uint64_t finalSz = getFileSize (dest, szOk);
                            {
                                std::lock_guard<std::mutex> lk (progMu);
                                fileReceived[idx] = static_cast<std::int64_t> (finalSz);
                                fileTotal[idx] = static_cast<std::int64_t> (finalSz);
                            }
                            filesDone.fetch_add (1, std::memory_order_relaxed);
                            updateProgress (false);
                            continue;
                        }
                    }

                    bool verified = false;
                    std::string lastErr;
                    for (int verifyTry = 0; verifyTry < 2; ++verifyTry)
                    {
                        try
                        {
                            http.download (
                                url, dest, kMaxDownloadFileBytes,
                                [&] (std::int64_t recv, std::int64_t tot)
                                {
                                    {
                                        std::lock_guard<std::mutex> lk (progMu);
                                        fileReceived[idx] = recv;
                                        if (tot > 0)
                                            fileTotal[idx] = tot;
                                    }
                                    updateProgress (false);
                                },
                                &job->abort);
                        }
                        catch (const HttpError& e)
                        {
                            if (e.kind == HttpError::Kind::Cancelled || job->abort.load (std::memory_order_relaxed))
                                return;
                            recordFailure (e.what());
                            return;
                        }
                        catch (const std::exception& e)
                        {
                            recordFailure (std::string ("下载失败：") + e.what());
                            return;
                        }

                        if (job->abort.load (std::memory_order_relaxed))
                            return;

                        if (verifyDownloadedFile (dest, spec, lastErr))
                        {
                            verified = true;
                            break;
                        }

                        // Verification failed: delete bad file and retry once.
                        removeFileQuietly (dest);
                        removeFileQuietly (metaPath);
                        {
                            std::lock_guard<std::mutex> lk (progMu);
                            fileReceived[idx] = 0;
                        }
                    }

                    if (! verified)
                    {
                        recordFailure (lastErr.empty() ? ("文件校验失败：" + spec.path) : lastErr);
                        return;
                    }

                    bool szOk = false;
                    const std::uint64_t finalSz = getFileSize (dest, szOk);
                    {
                        std::lock_guard<std::mutex> lk (progMu);
                        fileReceived[idx] = static_cast<std::int64_t> (finalSz);
                        fileTotal[idx] = static_cast<std::int64_t> (finalSz);
                    }
                    filesDone.fetch_add (1, std::memory_order_relaxed);
                    updateProgress (false);
                }
            });
        }

        for (auto& t : threads)
            t.join();

        updateProgress (true);

        if (job->removePartial.load (std::memory_order_relaxed))
        {
            removeDirQuietly (partialDir);
            return finishJob (job, Transfer::State::Cancelled, {});
        }
        if (failed.load (std::memory_order_relaxed))
        {
            std::lock_guard<std::mutex> lk (errMu);
            return finishJob (job, Transfer::State::Failed, firstError);
        }
        if (job->abort.load (std::memory_order_relaxed))
        {
            // Program shutting down: keep .partial/<id> intact for resuming later.
            return;
        }

        {
            std::lock_guard<std::mutex> lk (mu);
            job->status.state = Transfer::State::Verifying;
        }
        notifyProgress();

        SoundPack installedPack = pack;
        std::filesystem::path stagingToMove = partialDir;

        if (hasZip)
        {
            const std::filesystem::path outDir = partialDir / "_out";
            removeDirQuietly (outDir);
            std::vector<std::string> allPlayable;

            for (const auto& f : pack.files)
            {
                if (extensionLower (f.path) != ".zip")
                {
                    const std::filesystem::path src = dlDir / fromUtf8 (f.path);
                    const std::filesystem::path dst = outDir / fromUtf8 (f.path);
                    std::filesystem::create_directories (dst.parent_path(), ec);
                    std::filesystem::copy_file (src, dst, std::filesystem::copy_options::overwrite_existing, ec);
                    if (ec)
                        return finishJob (job, Transfer::State::Failed, "复制文件到暂存目录失败：" + f.path);
                    if (isPlayableExtension (extensionLower (f.path)))
                        allPlayable.push_back (f.path);
                    continue;
                }

                std::vector<std::string> zipPlayable;
                if (! extractSafeZip (dlDir / fromUtf8 (f.path), outDir, libraryDir, job->abort, zipPlayable, err))
                {
                    removeDirQuietly (outDir);
                    if (job->removePartial.load (std::memory_order_relaxed))
                    {
                        removeDirQuietly (partialDir);
                        return finishJob (job, Transfer::State::Cancelled, {});
                    }
                    if (job->abort.load (std::memory_order_relaxed))
                        return;
                    return finishJob (job, Transfer::State::Failed, err);
                }
                allPlayable.insert (allPlayable.end(), zipPlayable.begin(), zipPlayable.end());
            }

            // Update playable entries when the original pack pointed at a .zip or had none.
            const bool needDiscoveredOpen = installedPack.open.empty()
                                            || std::any_of (installedPack.open.begin(), installedPack.open.end(),
                                                            [] (const auto& o) { return extensionLower (o.path) == ".zip"; });
            if (needDiscoveredOpen)
            {
                installedPack.open.clear();
                for (const auto& path : allPlayable)
                    installedPack.open.push_back ({ "", path });
            }
            stagingToMove = outDir;
        }
        else
        {
            // Refuse moving if any leftover .meta files remain inside partialDir.
            if (hasMetaFileRecursive (partialDir))
                return finishJob (job, Transfer::State::Failed, "存在未完成的临时元数据文件，请重试。");
        }

        if (job->removePartial.load (std::memory_order_relaxed))
        {
            removeDirQuietly (partialDir);
            return finishJob (job, Transfer::State::Cancelled, {});
        }
        if (job->abort.load (std::memory_order_relaxed))
            return;

        if (! writeManifestAtomic (stagingToMove, installedPack, err))
            return finishJob (job, Transfer::State::Failed, err);

        if (! atomicMoveDirectory (stagingToMove, finalDir, err))
            return finishJob (job, Transfer::State::Failed, err);

        if (hasZip)
            removeDirQuietly (partialDir);

        // Clean up empty .partial directory when nothing else is staged.
        std::error_code emptyEc;
        if (std::filesystem::exists (partialRoot, emptyEc) && std::filesystem::is_empty (partialRoot, emptyEc))
            std::filesystem::remove (partialRoot, emptyEc);

        finishJob (job, Transfer::State::Done, {});
        notifyInstalledChanged();
    }

    void finishJob (const std::shared_ptr<Job>& job, Transfer::State state, const std::string& error)
    {
        {
            std::lock_guard<std::mutex> lk (mu);
            job->status.state = state;
            job->status.error = error;
            if (state == Transfer::State::Done)
                job->status.filesDone = job->status.filesTotal;
        }
        notifyProgress();
    }
};

// ---------------------------------------------------------------- Installer public API

Installer::Installer (std::filesystem::path libraryDir, HttpSettings settings)
    : impl_ (std::make_unique<Impl> (*this, std::move (libraryDir), std::move (settings)))
{
}

Installer::~Installer() = default;

void Installer::setHttpSettings (HttpSettings settings)
{
    std::lock_guard<std::mutex> lk (impl_->mu);
    impl_->settings = std::move (settings);
}

std::filesystem::path Installer::libraryDir() const
{
    return impl_->libraryDir;
}

void Installer::start (const SoundPack& pack)
{
    // Quick check outside the lock whether a valid pack is already installed.
    std::string idErr;
    const bool idValid = validatePackId (pack.id, idErr);
    if (idValid)
    {
        std::error_code ec;
        const auto finalDir = impl_->libraryDir / fromUtf8 (pack.id);
        if (std::filesystem::exists (finalDir, ec) && readManifest (finalDir).has_value())
            return;
    }

    bool notify = false;
    {
        std::lock_guard<std::mutex> lk (impl_->mu);
        for (const auto& j : impl_->jobs)
        {
            if (j->pack.id == pack.id
                && (j->status.state == Transfer::State::Queued
                    || j->status.state == Transfer::State::Running
                    || j->status.state == Transfer::State::Verifying))
            {
                return;
            }
        }

        // Replace any previous finished entry for the same pack id so retries stay clean.
        std::erase_if (impl_->jobs, [&] (const auto& j) { return j->pack.id == pack.id; });

        auto job = std::make_shared<Impl::Job>();
        job->pack = pack;
        job->status.packId = pack.id;
        job->status.name = pack.name;
        job->status.total = pack.totalSize;
        job->status.filesTotal = static_cast<int> (pack.files.size());

        if (! idValid)
        {
            job->status.state = Transfer::State::Failed;
            job->status.error = idErr;
        }
        else
        {
            job->status.state = Transfer::State::Queued;
        }

        impl_->jobs.push_back (std::move (job));
        impl_->cv.notify_all();
        notify = true;
    }
    if (notify)
        impl_->notifyProgress();
}

void Installer::cancel (const std::string& packId)
{
    bool removeOrphanPartial = false;
    bool notify = false;
    {
        std::lock_guard<std::mutex> lk (impl_->mu);
        bool found = false;
        for (const auto& j : impl_->jobs)
        {
            if (j->pack.id != packId)
                continue;
            found = true;
            if (j->status.state == Transfer::State::Queued)
            {
                j->abort.store (true, std::memory_order_relaxed);
                j->removePartial.store (true, std::memory_order_relaxed);
                j->status.state = Transfer::State::Cancelled;
                removeOrphanPartial = true;
                notify = true;
            }
            else if (j->status.state == Transfer::State::Running || j->status.state == Transfer::State::Verifying)
            {
                j->removePartial.store (true, std::memory_order_relaxed);
                j->abort.store (true, std::memory_order_relaxed);
            }
        }
        if (! found)
            removeOrphanPartial = true;
    }

    if (removeOrphanPartial)
    {
        std::string err;
        if (validatePackId (packId, err))
            removeDirQuietly (impl_->libraryDir / kPartialDirName / fromUtf8 (packId));
    }
    if (notify)
        impl_->notifyProgress();
}

std::vector<Transfer> Installer::transfers() const
{
    std::lock_guard<std::mutex> lk (impl_->mu);
    std::vector<Transfer> out;
    out.reserve (impl_->jobs.size());
    for (const auto& j : impl_->jobs)
        out.push_back (j->status);
    return out;
}

void Installer::clearFinished()
{
    std::lock_guard<std::mutex> lk (impl_->mu);
    std::erase_if (impl_->jobs, [] (const auto& j)
    {
        return j->status.state == Transfer::State::Done
               || j->status.state == Transfer::State::Failed
               || j->status.state == Transfer::State::Cancelled;
    });
}

std::vector<InstalledPack> Installer::installed() const
{
    std::vector<InstalledPack> out;
    std::error_code ec;
    if (! std::filesystem::exists (impl_->libraryDir, ec) || ! std::filesystem::is_directory (impl_->libraryDir, ec))
        return out;

    for (const auto& entry : std::filesystem::directory_iterator (impl_->libraryDir, ec))
    {
        if (! entry.is_directory (ec) || isReparsePoint (entry.path()))
            continue;
        const std::string dirName = toUtf8 (entry.path().filename());
        if (dirName == kPartialDirName || (! dirName.empty() && dirName.front() == '.'))
            continue;
        const auto pack = readManifest (entry.path());
        if (! pack)
            continue;
        InstalledPack ip;
        ip.pack = *pack;
        ip.folder = entry.path();
        ip.bytes = static_cast<std::int64_t> (directorySize (entry.path()));
        out.push_back (std::move (ip));
    }

    std::sort (out.begin(), out.end(), [] (const auto& a, const auto& b) { return a.pack.id < b.pack.id; });
    return out;
}

void Installer::uninstall (const std::string& packId)
{
    std::string err;
    if (! validatePackId (packId, err))
        throw std::runtime_error ("拒绝卸载：" + err);

    const std::filesystem::path folder = impl_->libraryDir / fromUtf8 (packId);
    std::error_code ec;
    if (! std::filesystem::exists (folder, ec) || ! std::filesystem::is_directory (folder, ec))
        throw std::runtime_error ("找不到已安装的音源目录：" + packId);
    if (isReparsePoint (folder) || ! isDirectChild (impl_->libraryDir, folder))
        throw std::runtime_error ("拒绝卸载非直接子目录或符号链接：" + packId);
    if (! readManifest (folder).has_value())
        throw std::runtime_error ("拒绝卸载：该文件夹缺少有效的 barline-pack.json 清单文件。");

    std::filesystem::remove_all (folder, ec);
    if (ec)
        throw std::runtime_error ("卸载失败，请检查是否有程序正在使用该音源。");

    impl_->notifyInstalledChanged();
}

} // namespace bl
