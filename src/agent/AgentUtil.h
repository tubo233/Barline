// Internal helpers shared by the agent module (IPC, Backend, Mcp, Cli).
#pragma once

#include "core/Paths.h"
#include "core/ProjectEditor.h"
#include "core/ProjectFile.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

#ifdef _WIN32
 #include <windows.h>
#endif

namespace bl::agent
{

inline constexpr int kMaxJsonDepth = 64;

inline std::wstring utf8ToWide (std::string_view s)
{
#ifdef _WIN32
    if (s.empty())
        return {};
    const int needed = MultiByteToWideChar (CP_UTF8, 0, s.data(), static_cast<int> (s.size()), nullptr, 0);
    if (needed <= 0)
        return {};
    std::wstring out (static_cast<std::size_t> (needed), L'\0');
    MultiByteToWideChar (CP_UTF8, 0, s.data(), static_cast<int> (s.size()), out.data(), needed);
    return out;
#else
    return std::wstring (s.begin(), s.end());
#endif
}

inline std::string wideToUtf8 (std::wstring_view s)
{
#ifdef _WIN32
    if (s.empty())
        return {};
    const int needed = WideCharToMultiByte (CP_UTF8, 0, s.data(), static_cast<int> (s.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0)
        return {};
    std::string out (static_cast<std::size_t> (needed), '\0');
    WideCharToMultiByte (CP_UTF8, 0, s.data(), static_cast<int> (s.size()), out.data(), needed, nullptr, nullptr);
    return out;
#else
    return std::string (s.begin(), s.end());
#endif
}

inline std::string getEnvUtf8 (const char* name)
{
#ifdef _WIN32
    const std::wstring wname = utf8ToWide (name);
    // Use Win32 directly rather than _wgetenv so SetEnvironmentVariableW updates in the same process are visible.
    const DWORD needed = GetEnvironmentVariableW (wname.c_str(), nullptr, 0);
    if (needed == 0)
        return {};
    std::wstring buf (needed, L'\0');
    const DWORD got = GetEnvironmentVariableW (wname.c_str(), buf.data(), needed);
    if (got == 0 || got >= needed)
        return {};
    buf.resize (got);
    return wideToUtf8 (buf);
#else
    const char* val = std::getenv (name);
    return val ? std::string (val) : std::string {};
#endif
}

inline std::string toLowerAscii (std::string s)
{
    for (char& ch : s)
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char> (ch - 'A' + 'a');
    return s;
}

inline std::string pathToGenericUtf8 (const std::filesystem::path& p)
{
    const auto u8 = p.generic_u8string();
    return { reinterpret_cast<const char*> (u8.data()), u8.size() };
}

inline bool isMidiPath (const std::filesystem::path& p)
{
    const std::string ext = toLowerAscii (toUtf8 (p.extension()));
    return ext == ".mid" || ext == ".midi";
}

inline std::string normalizeLocalPipeName (const std::string& raw)
{
    if (raw.empty())
        return {};
    if (raw.rfind ("\\\\.\\pipe\\", 0) == 0)
        return raw;
    if (raw.find ('\\') != std::string::npos || raw.find ('/') != std::string::npos)
        return {}; // reject remote or malformed pipe paths
    return "\\\\.\\pipe\\" + raw;
}

// Fast string-aware nesting check run before nlohmann::json::parse to cap recursion depth.
inline bool checkJsonDepth (std::string_view text, int maxDepth = kMaxJsonDepth)
{
    int depth = 0;
    bool inString = false;
    bool escaped = false;
    for (unsigned char ch : text)
    {
        if (inString)
        {
            if (escaped)
                escaped = false;
            else if (ch == '\\')
                escaped = true;
            else if (ch == '"')
                inString = false;
            continue;
        }
        if (ch == '"')
        {
            inString = true;
        }
        else if (ch == '{' || ch == '[')
        {
            if (++depth > maxDepth)
                return false;
        }
        else if (ch == '}' || ch == ']')
        {
            if (depth > 0)
                --depth;
        }
    }
    return true;
}

inline std::string readTextFileUtf8 (const std::filesystem::path& path)
{
    std::ifstream in (path, std::ios::binary);
    if (! in)
        throw EditError ("无法打开文件：" + toUtf8 (path));
    std::ostringstream ss;
    ss << in.rdbuf();
    if (! in && ! in.eof())
        throw EditError ("读取文件失败：" + toUtf8 (path));
    std::string content = ss.str();
    // Strip UTF-8 BOM if present so JSON and NoteText parsers accept files saved by Notepad.
    if (content.size() >= 3 && static_cast<unsigned char> (content[0]) == 0xEF
        && static_cast<unsigned char> (content[1]) == 0xBB && static_cast<unsigned char> (content[2]) == 0xBF)
        content.erase (0, 3);
    return content;
}

inline bool pathsReferToSameFile (const std::filesystem::path& a, const std::filesystem::path& b)
{
    if (a.empty() || b.empty())
        return false;
    std::error_code ec1, ec2;
    const bool ea = std::filesystem::exists (a, ec1);
    const bool eb = std::filesystem::exists (b, ec2);
    if (ea && eb)
    {
        std::error_code eqEc;
        if (std::filesystem::equivalent (a, b, eqEc) && ! eqEc)
            return true;
    }
    const auto ca = std::filesystem::weakly_canonical (a, ec1);
    const auto cb = std::filesystem::weakly_canonical (b, ec2);
    std::string sa = ec1 ? pathToGenericUtf8 (a) : pathToGenericUtf8 (ca);
    std::string sb = ec2 ? pathToGenericUtf8 (b) : pathToGenericUtf8 (cb);
#ifdef _WIN32
    sa = toLowerAscii (sa);
    sb = toLowerAscii (sb);
#endif
    return sa == sb;
}

// Compact dependency-free SHA-256 for pipe-name hashing and file change detection.
class Sha256
{
public:
    void update (const void* data, std::size_t len)
    {
        const auto* bytes = static_cast<const std::uint8_t*> (data);
        for (std::size_t i = 0; i < len; ++i)
        {
            block_[blockLen_++] = bytes[i];
            if (blockLen_ == 64)
            {
                compress (block_.data());
                bitLen_ += 512;
                blockLen_ = 0;
            }
        }
    }

    std::array<std::uint8_t, 32> finish()
    {
        const std::uint64_t totalBits = bitLen_ + static_cast<std::uint64_t> (blockLen_) * 8;
        block_[blockLen_++] = 0x80;
        if (blockLen_ > 56)
        {
            while (blockLen_ < 64) block_[blockLen_++] = 0;
            compress (block_.data());
            blockLen_ = 0;
        }
        while (blockLen_ < 56) block_[blockLen_++] = 0;
        for (int i = 7; i >= 0; --i)
            block_[blockLen_++] = static_cast<std::uint8_t> ((totalBits >> (i * 8)) & 0xFF);
        compress (block_.data());

        std::array<std::uint8_t, 32> out {};
        for (std::size_t i = 0; i < 8; ++i)
        {
            out[i * 4 + 0] = static_cast<std::uint8_t> ((h_[i] >> 24) & 0xFF);
            out[i * 4 + 1] = static_cast<std::uint8_t> ((h_[i] >> 16) & 0xFF);
            out[i * 4 + 2] = static_cast<std::uint8_t> ((h_[i] >> 8) & 0xFF);
            out[i * 4 + 3] = static_cast<std::uint8_t> (h_[i] & 0xFF);
        }
        return out;
    }

    static std::string toHex (const std::array<std::uint8_t, 32>& digest, std::size_t bytes = 32)
    {
        static constexpr char kHex[] = "0123456789abcdef";
        std::string out;
        out.reserve (bytes * 2);
        for (std::size_t i = 0; i < bytes && i < digest.size(); ++i)
        {
            out.push_back (kHex[digest[i] >> 4]);
            out.push_back (kHex[digest[i] & 0x0F]);
        }
        return out;
    }

private:
    static std::uint32_t rotr (std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void compress (const std::uint8_t* p)
    {
        static constexpr std::uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
        };

        std::uint32_t w[64] {};
        for (int i = 0; i < 16; ++i)
        {
            w[i] = (static_cast<std::uint32_t> (p[i * 4 + 0]) << 24)
                 | (static_cast<std::uint32_t> (p[i * 4 + 1]) << 16)
                 | (static_cast<std::uint32_t> (p[i * 4 + 2]) << 8)
                 | static_cast<std::uint32_t> (p[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i)
        {
            const std::uint32_t s0 = rotr (w[i - 15], 7) ^ rotr (w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr (w[i - 2], 17) ^ rotr (w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        std::uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3];
        std::uint32_t e = h_[4], f = h_[5], g = h_[6], hh = h_[7];
        for (int i = 0; i < 64; ++i)
        {
            const std::uint32_t s1 = rotr (e, 6) ^ rotr (e, 11) ^ rotr (e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = hh + s1 + ch + k[i] + w[i];
            const std::uint32_t s0 = rotr (a, 2) ^ rotr (a, 13) ^ rotr (a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = s0 + maj;
            hh = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d;
        h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += hh;
    }

    std::uint32_t h_[8] {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    std::array<std::uint8_t, 64> block_ {};
    std::size_t blockLen_ = 0;
    std::uint64_t bitLen_ = 0;
};

} // namespace bl::agent
