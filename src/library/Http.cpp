#include "Http.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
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
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace bl
{
namespace
{

constexpr const char* kUserAgent = "Barline/0.1.0";
constexpr int kMaxRedirects = 5;
constexpr int kMaxRetryAfterSeconds = 60;
constexpr std::uint32_t kReadChunkBytes = 64 * 1024;
constexpr std::uint32_t kProgressIntervalMs = 100;

std::wstring utf8ToWide (std::string_view s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int> (s.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring out (static_cast<std::size_t> (n), L'\0');
    MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int> (s.size()), out.data(), n);
    return out;
}

std::string wideToUtf8 (std::wstring_view ws)
{
    if (ws.empty())
        return {};
    const int n = WideCharToMultiByte (CP_UTF8, 0, ws.data(), static_cast<int> (ws.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0)
        return {};
    std::string out (static_cast<std::size_t> (n), '\0');
    WideCharToMultiByte (CP_UTF8, 0, ws.data(), static_cast<int> (ws.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string toLowerAscii (std::string_view s)
{
    std::string out (s);
    for (char& c : out)
        c = static_cast<char> (std::tolower (static_cast<unsigned char> (c)));
    return out;
}

std::string trimOws (std::string_view s)
{
    std::size_t a = 0;
    std::size_t b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n'))
        ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n'))
        --b;
    return std::string (s.substr (a, b - a));
}

bool hasControlChars (std::string_view s)
{
    for (unsigned char c : s)
        if (c < 0x20 || c == 0x7F)
            return true;
    return false;
}

struct ParsedUrl
{
    std::string scheme; // lower-case
    std::string host; // unbracketed host (or IPv6 address without [])
    std::string hostHeader; // bracketed if IPv6
    int port = 0;
    std::string target; // path + ?query (always starts with '/')
    std::string normalized; // scheme://hostHeader[:port]/... without fragment
    bool secure = false;
    bool hasUserInfo = false;
};

bool parseUrl (std::string_view raw, ParsedUrl& out)
{
    out = {};
    if (raw.empty() || hasControlChars (raw))
        return false;
    for (char c : raw)
        if (c == ' ')
            return false;

    const auto schemePos = raw.find ("://");
    if (schemePos == std::string_view::npos || schemePos == 0)
        return false;

    out.scheme = toLowerAscii (raw.substr (0, schemePos));
    if (out.scheme != "http" && out.scheme != "https")
        return false;
    out.secure = (out.scheme == "https");

    // Reject backslashes in the authority so parsers cannot disagree on the host.
    const auto afterScheme = raw.substr (schemePos + 3);
    const auto authorityEnd = afterScheme.find_first_of ("/?#");
    const auto authority = authorityEnd == std::string_view::npos ? afterScheme : afterScheme.substr (0, authorityEnd);
    if (authority.empty() || authority.find ('\\') != std::string_view::npos)
        return false;

    const auto wurl = utf8ToWide (raw);
    if (wurl.empty())
        return false;

    URL_COMPONENTS uc {};
    uc.dwStructSize = sizeof (uc);
    uc.dwSchemeLength = static_cast<DWORD> (-1);
    uc.dwHostNameLength = static_cast<DWORD> (-1);
    uc.dwUserNameLength = static_cast<DWORD> (-1);
    uc.dwPasswordLength = static_cast<DWORD> (-1);
    uc.dwUrlPathLength = static_cast<DWORD> (-1);
    uc.dwExtraInfoLength = static_cast<DWORD> (-1);

    if (! WinHttpCrackUrl (wurl.c_str(), static_cast<DWORD> (wurl.size()), 0, &uc))
        return false;

    if (uc.dwUserNameLength > 0 || uc.dwPasswordLength > 0)
    {
        out.hasUserInfo = true;
        return false;
    }

    if (uc.dwHostNameLength == 0 || uc.nPort == 0)
        return false;

    std::string rawHost = wideToUtf8 ({ uc.lpszHostName, uc.dwHostNameLength });
    if (rawHost.empty())
        return false;

    // WinHttpCrackUrl keeps brackets around IPv6 literals.
    if (rawHost.front() == '[' && rawHost.back() == ']' && rawHost.size() > 2)
    {
        out.host = toLowerAscii (rawHost.substr (1, rawHost.size() - 2));
        out.hostHeader = "[" + out.host + "]";
    }
    else
    {
        out.host = toLowerAscii (rawHost);
        out.hostHeader = out.host;
    }

    out.port = static_cast<int> (uc.nPort);

    std::string path = uc.dwUrlPathLength > 0 ? wideToUtf8 ({ uc.lpszUrlPath, uc.dwUrlPathLength }) : "/";
    if (path.empty() || path.front() != '/')
        path.insert (path.begin(), '/');

    std::string extra = uc.dwExtraInfoLength > 0 ? wideToUtf8 ({ uc.lpszExtraInfo, uc.dwExtraInfoLength }) : "";
    const auto hashPos = extra.find ('#');
    if (hashPos != std::string::npos)
        extra.erase (hashPos);

    out.target = path + extra;

    const bool defaultPort = (out.secure && out.port == 443) || (! out.secure && out.port == 80);
    out.normalized = out.scheme + "://" + out.hostHeader + (defaultPort ? "" : ":" + std::to_string (out.port)) + out.target;
    return true;
}

bool isLoopbackHost (const std::string& host)
{
    return host == "localhost" || host == "127.0.0.1" || host == "::1";
}

bool sameOrigin (const ParsedUrl& a, const ParsedUrl& b)
{
    return a.scheme == b.scheme && a.host == b.host && a.port == b.port;
}

std::string normalizePathSegments (std::string_view path)
{
    std::vector<std::string_view> segs;
    const bool trailingSlash = ! path.empty() && path.back() == '/';
    std::size_t i = 0;
    while (i < path.size())
    {
        if (path[i] == '/')
        {
            ++i;
            continue;
        }
        const auto next = path.find ('/', i);
        const auto seg = next == std::string_view::npos ? path.substr (i) : path.substr (i, next - i);
        if (seg == ".")
        {
            // drop
        }
        else if (seg == "..")
        {
            if (! segs.empty())
                segs.pop_back();
        }
        else
        {
            segs.push_back (seg);
        }
        if (next == std::string_view::npos)
            break;
        i = next + 1;
    }

    std::string out = "/";
    for (std::size_t k = 0; k < segs.size(); ++k)
    {
        if (k > 0)
            out.push_back ('/');
        out.append (segs[k]);
    }
    if (trailingSlash && out.back() != '/')
        out.push_back ('/');
    return out;
}

std::string resolveRedirectUrl (const ParsedUrl& base, std::string_view locationRaw)
{
    const std::string loc = trimOws (locationRaw);
    if (loc.empty() || hasControlChars (loc))
        return {};

    // Drop fragment before resolving.
    const auto hashPos = loc.find ('#');
    const std::string_view rel = hashPos == std::string::npos ? std::string_view (loc) : std::string_view (loc).substr (0, hashPos);
    if (rel.empty())
        return base.normalized;

    // Absolute URL with scheme.
    const auto colon = rel.find (':');
    if (colon != std::string_view::npos)
    {
        const auto slash = rel.find ('/');
        if (slash == std::string_view::npos || colon < slash)
            return std::string (rel);
    }

    const bool defaultPort = (base.secure && base.port == 443) || (! base.secure && base.port == 80);
    const std::string origin = base.scheme + "://" + base.hostHeader + (defaultPort ? "" : ":" + std::to_string (base.port));

    if (rel.size() >= 2 && rel[0] == '/' && rel[1] == '/')
        return base.scheme + ":" + std::string (rel);

    if (rel.front() == '/')
    {
        const auto q = rel.find ('?');
        const auto p = q == std::string_view::npos ? rel : rel.substr (0, q);
        const auto query = q == std::string_view::npos ? std::string_view {} : rel.substr (q);
        return origin + normalizePathSegments (p) + std::string (query);
    }

    const auto baseQ = base.target.find ('?');
    const std::string_view basePath = baseQ == std::string_view::npos ? std::string_view (base.target) : std::string_view (base.target).substr (0, baseQ);
    if (rel.front() == '?')
        return origin + std::string (basePath) + std::string (rel);

    const auto q = rel.find ('?');
    const auto relPath = q == std::string_view::npos ? rel : rel.substr (0, q);
    const auto query = q == std::string_view::npos ? std::string_view {} : rel.substr (q);
    const auto lastSlash = basePath.rfind ('/');
    const std::string_view dir = lastSlash == std::string_view::npos ? std::string_view ("/") : basePath.substr (0, lastSlash + 1);
    return origin + normalizePathSegments (std::string (dir) + std::string (relPath)) + std::string (query);
}

struct ScopedWinHttp
{
    HINTERNET handle = nullptr;
    ScopedWinHttp() = default;
    explicit ScopedWinHttp (HINTERNET h) : handle (h) {}
    ~ScopedWinHttp() { reset(); }
    ScopedWinHttp (const ScopedWinHttp&) = delete;
    ScopedWinHttp& operator= (const ScopedWinHttp&) = delete;
    ScopedWinHttp (ScopedWinHttp&& other) noexcept : handle (std::exchange (other.handle, nullptr)) {}
    void reset (HINTERNET h = nullptr)
    {
        if (handle != nullptr)
            WinHttpCloseHandle (handle);
        handle = h;
    }
    explicit operator bool() const { return handle != nullptr; }
};

struct ProxyConfig
{
    DWORD accessType = WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
    std::wstring proxyName;
    std::string display;
    bool explicitProxy = false;
};

ProxyConfig parseProxyConfig (const std::string& raw)
{
    ProxyConfig cfg;
    const std::string trimmed = trimOws (raw);
    if (trimmed.empty())
    {
        cfg.accessType = WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
        return cfg;
    }
    if (toLowerAscii (trimmed) == "direct")
    {
        cfg.accessType = WINHTTP_ACCESS_TYPE_NO_PROXY;
        return cfg;
    }

    std::string spec = trimmed;
    const auto schemePos = spec.find ("://");
    if (schemePos != std::string::npos)
    {
        const std::string scheme = toLowerAscii (spec.substr (0, schemePos));
        if (scheme != "http")
            throw HttpError (HttpError::Kind::Proxy, 0,
                             "不支持的代理类型（" + trimmed + "），请使用 http://主机:端口，或在设置里改成系统代理/直接连接。");
        spec = spec.substr (schemePos + 3);
    }
    while (! spec.empty() && spec.back() == '/')
        spec.pop_back();
    if (spec.empty() || spec.find ('/') != std::string::npos || hasControlChars (spec) || spec.find (' ') != std::string::npos)
        throw HttpError (HttpError::Kind::Proxy, 0,
                         "代理地址格式不正确（" + trimmed + "），请填写 http://主机:端口，或在设置里改成系统代理/直接连接。");

    cfg.accessType = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
    cfg.proxyName = utf8ToWide (spec);
    cfg.display = spec;
    cfg.explicitProxy = true;
    return cfg;
}

std::string formatCertFailure (DWORD flags, DWORD error)
{
    std::vector<std::string> reasons;
    auto add = [&] (const char* s)
    {
        if (std::find (reasons.begin(), reasons.end(), s) == reasons.end())
            reasons.emplace_back (s);
    };

    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_CERT_DATE_INVALID || error == ERROR_WINHTTP_SECURE_CERT_DATE_INVALID)
        add ("证书已过期或尚未生效");
    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_CERT_CN_INVALID || error == ERROR_WINHTTP_SECURE_CERT_CN_INVALID)
        add ("证书主机名与网站地址不符");
    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_INVALID_CA || error == ERROR_WINHTTP_SECURE_INVALID_CA)
        add ("证书不受信任");
    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_CERT_REVOKED || error == ERROR_WINHTTP_SECURE_CERT_REVOKED)
        add ("证书已被吊销");
    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_CERT_WRONG_USAGE || error == ERROR_WINHTTP_SECURE_CERT_WRONG_USAGE)
        add ("证书用途不符");
    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_CERT_REV_FAILED)
        add ("无法检查证书吊销状态");
    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_INVALID_CERT || error == ERROR_WINHTTP_SECURE_INVALID_CERT)
        add ("证书无效");
    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_SECURITY_CHANNEL_ERROR || error == ERROR_WINHTTP_SECURE_CHANNEL_ERROR)
        add ("安全连接（TLS）握手失败");

    if (reasons.empty())
        add ("未知的证书错误");

    std::string joined;
    for (std::size_t i = 0; i < reasons.size(); ++i)
    {
        if (i > 0)
            joined += "、";
        joined += reasons[i];
    }
    return "安全证书校验失败（" + joined + "），已停止连接。请检查系统时间是否正确，或检查网络/代理是否拦截了 HTTPS 连接。";
}

bool isCertError (DWORD error)
{
    switch (error)
    {
        case ERROR_WINHTTP_SECURE_FAILURE:
        case ERROR_WINHTTP_SECURE_CERT_DATE_INVALID:
        case ERROR_WINHTTP_SECURE_CERT_CN_INVALID:
        case ERROR_WINHTTP_SECURE_INVALID_CA:
        case ERROR_WINHTTP_SECURE_CERT_REVOKED:
        case ERROR_WINHTTP_SECURE_CERT_WRONG_USAGE:
        case ERROR_WINHTTP_SECURE_INVALID_CERT:
        case ERROR_WINHTTP_SECURE_CHANNEL_ERROR:
        case ERROR_WINHTTP_CLIENT_AUTH_CERT_NEEDED:
            return true;
        default:
            return false;
    }
}

// WinHTTP reports the same error for a proxy that is not running and for one that cannot reach the server.
bool answers (const std::string& hostAndPort)
{
    const auto colon = hostAndPort.rfind (':');
    if (colon == std::string::npos)
        return false;
    WSADATA data {};
    if (WSAStartup (MAKEWORD (2, 2), &data) != 0)
        return false;

    bool ok = false;
    addrinfo hints {};
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    if (getaddrinfo (hostAndPort.substr (0, colon).c_str(), hostAndPort.substr (colon + 1).c_str(), &hints, &found) == 0)
    {
        for (auto* a = found; a != nullptr && ! ok; a = a->ai_next)
        {
            const SOCKET s = socket (a->ai_family, a->ai_socktype, a->ai_protocol);
            if (s == INVALID_SOCKET)
                continue;
            u_long nonBlocking = 1;
            ioctlsocket (s, FIONBIO, &nonBlocking);
            if (connect (s, a->ai_addr, static_cast<int> (a->ai_addrlen)) == 0)
                ok = true;
            else if (WSAGetLastError() == WSAEWOULDBLOCK)
            {
                WSAPOLLFD waiting { s, POLLOUT, 0 };
                ok = WSAPoll (&waiting, 1, 1500) == 1 && (waiting.revents & POLLOUT) != 0 && (waiting.revents & (POLLERR | POLLHUP)) == 0;
            }
            closesocket (s);
        }
        freeaddrinfo (found);
    }
    WSACleanup();
    return ok;
}

HttpError makeWinHttpError (DWORD error, DWORD secureFlags, const std::string& host, const ProxyConfig& proxy)
{
    if (isCertError (error))
        return HttpError (HttpError::Kind::Certificate, 0, formatCertFailure (secureFlags, error));

    if (error == ERROR_WINHTTP_OPERATION_CANCELLED)
        return HttpError (HttpError::Kind::Cancelled, 0, "已取消下载。");

    if (error == ERROR_WINHTTP_AUTODETECTION_FAILED || error == ERROR_WINHTTP_UNABLE_TO_DOWNLOAD_SCRIPT
        || error == ERROR_WINHTTP_BAD_AUTO_PROXY_SCRIPT)
        return HttpError (HttpError::Kind::Proxy, 0, "自动获取系统代理设置失败，请在设置里改成直接连接，或手动填写代理地址。");

    const bool cannotConnect = error == ERROR_WINHTTP_CANNOT_CONNECT || error == ERROR_WINHTTP_NAME_NOT_RESOLVED;
    if (proxy.explicitProxy && cannotConnect && ! answers (proxy.display))
    {
        return HttpError (HttpError::Kind::Proxy, 0,
                          "连不上代理 " + proxy.display + "，请检查代理程序是否已启动，或在设置里改成直接连接。");
    }
    // The proxy is there but its own route to the server fails, often only for a moment: worth another try.
    if (proxy.explicitProxy && (cannotConnect || error == ERROR_WINHTTP_INVALID_SERVER_RESPONSE || error == ERROR_WINHTTP_TIMEOUT
                                || error == ERROR_WINHTTP_CONNECTION_ERROR))
    {
        return HttpError (HttpError::Kind::NoConnection, 0,
                          "代理 " + proxy.display + " 访问不了 " + host + "，请换一条代理线路，或在设置里改成直接连接。");
    }

    switch (error)
    {
        case ERROR_WINHTTP_NAME_NOT_RESOLVED:
            return HttpError (HttpError::Kind::NoConnection, 0,
                              "找不到服务器 " + host + "，请检查网络连接、DNS 或代理设置。");
        case ERROR_WINHTTP_TIMEOUT:
            return HttpError (HttpError::Kind::NoConnection, 0,
                              "连接 " + host + " 或接收数据超时，请检查网络或代理设置后重试。");
        case ERROR_WINHTTP_CANNOT_CONNECT:
            return HttpError (HttpError::Kind::NoConnection, 0,
                              "无法连接到服务器 " + host + "，请检查网络或代理设置后重试。");
        case ERROR_WINHTTP_CONNECTION_ERROR:
            return HttpError (HttpError::Kind::NoConnection, 0,
                              "与 " + host + " 的连接中断，已保留可续传的部分，请重试。");
        case ERROR_WINHTTP_INVALID_SERVER_RESPONSE:
            return HttpError (HttpError::Kind::Protocol, 0,
                              "服务器 " + host + " 返回了无法识别的响应，请稍后重试。");
        case ERROR_WINHTTP_REDIRECT_FAILED:
            return HttpError (HttpError::Kind::Redirect, 0,
                              "跳转地址无效，已停止连接。");
        default:
            return HttpError (HttpError::Kind::NoConnection, 0,
                              "网络请求失败（错误码 " + std::to_string (error) + "），请检查网络或代理设置后重试。");
    }
}

HttpError makeStatusError (int status, const std::string& extra = {})
{
    if (status == 404)
        return HttpError (HttpError::Kind::Status, status, "服务器上找不到该文件（404），可能已被移动或删除。");
    if (status == 401 || status == 403)
        return HttpError (HttpError::Kind::Status, status, "服务器拒绝访问（" + std::to_string (status) + "），可能需要权限或资源暂不可用。");
    if (status == 429)
        return HttpError (HttpError::Kind::Status, status,
                          extra.empty() ? "请求过于频繁（429），请稍后再试。" : extra);
    if (status >= 500 && status <= 599)
        return HttpError (HttpError::Kind::Status, status, "服务器暂时出错（" + std::to_string (status) + "），请稍后重试。");
    return HttpError (HttpError::Kind::Status, status, "服务器返回异常状态码（" + std::to_string (status) + "），请稍后重试。");
}

bool isCancelled (const std::atomic<bool>* cancel)
{
    return cancel != nullptr && cancel->load (std::memory_order_relaxed);
}

void sleepCancellable (std::chrono::milliseconds total, const std::atomic<bool>* cancel)
{
    const auto deadline = std::chrono::steady_clock::now() + total;
    while (true)
    {
        if (isCancelled (cancel))
            throw HttpError (HttpError::Kind::Cancelled, 0, "已取消下载。");
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            return;
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds> (deadline - now);
        std::this_thread::sleep_for (std::min (rem, std::chrono::milliseconds (50)));
    }
}

std::optional<std::int64_t> parseStrictInt64 (const std::string& s)
{
    const std::string t = trimOws (s);
    if (t.empty())
        return {};
    std::int64_t v = 0;
    const auto* begin = t.data();
    const auto* end = begin + t.size();
    const auto [ptr, ec] = std::from_chars (begin, end, v);
    if (ec != std::errc {} || ptr != end || v < 0)
        return {};
    return v;
}

std::optional<int> parseRetryAfterSeconds (const std::string& raw, bool& tooLong)
{
    tooLong = false;
    const std::string t = trimOws (raw);
    if (t.empty())
        return {};

    if (auto secs = parseStrictInt64 (t))
    {
        if (*secs > kMaxRetryAfterSeconds)
        {
            tooLong = true;
            return static_cast<int> (std::min<std::int64_t> (*secs, std::numeric_limits<int>::max()));
        }
        return static_cast<int> (*secs);
    }

    SYSTEMTIME st {};
    const auto wt = utf8ToWide (t);
    if (! wt.empty() && WinHttpTimeToSystemTime (wt.c_str(), &st))
    {
        FILETIME targetFt {};
        FILETIME nowFt {};
        if (SystemTimeToFileTime (&st, &targetFt))
        {
            GetSystemTimeAsFileTime (&nowFt);
            ULARGE_INTEGER a {};
            ULARGE_INTEGER b {};
            a.LowPart = targetFt.dwLowDateTime;
            a.HighPart = targetFt.dwHighDateTime;
            b.LowPart = nowFt.dwLowDateTime;
            b.HighPart = nowFt.dwHighDateTime;
            if (a.QuadPart <= b.QuadPart)
                return 0;
            const auto diffSec = (a.QuadPart - b.QuadPart + 9999999ULL) / 10000000ULL;
            if (diffSec > static_cast<ULONGLONG> (kMaxRetryAfterSeconds))
            {
                tooLong = true;
                return static_cast<int> (std::min<ULONGLONG> (diffSec, static_cast<ULONGLONG> (std::numeric_limits<int>::max())));
            }
            return static_cast<int> (diffSec);
        }
    }
    return {};
}

struct ContentRangeInfo
{
    bool unsatisfied = false; // bytes */N
    std::int64_t start = 0;
    std::int64_t end = 0;
    std::int64_t total = -1; // -1 if unknown ('*')
};

std::optional<ContentRangeInfo> parseContentRange (const std::string& raw)
{
    const std::string s = trimOws (raw);
    if (s.size() < 7 || toLowerAscii (s.substr (0, 6)) != "bytes ")
        return {};
    const std::string rest = trimOws (s.substr (6));
    const auto slash = rest.find ('/');
    if (slash == std::string::npos)
        return {};

    ContentRangeInfo info;
    const std::string rangePart = trimOws (rest.substr (0, slash));
    const std::string totalPart = trimOws (rest.substr (slash + 1));

    if (totalPart == "*")
    {
        info.total = -1;
    }
    else
    {
        auto total = parseStrictInt64 (totalPart);
        if (! total)
            return {};
        info.total = *total;
    }

    if (rangePart == "*")
    {
        info.unsatisfied = true;
        return info;
    }

    const auto dash = rangePart.find ('-');
    if (dash == std::string::npos)
        return {};
    auto start = parseStrictInt64 (rangePart.substr (0, dash));
    auto end = parseStrictInt64 (rangePart.substr (dash + 1));
    if (! start || ! end || *end < *start)
        return {};
    if (info.total >= 0 && *end >= info.total)
        return {};

    info.start = *start;
    info.end = *end;
    return info;
}

bool isStrongValidator (const std::string& etag)
{
    const std::string t = trimOws (etag);
    return ! t.empty() && ! (t.size() >= 2 && t[0] == 'W' && t[1] == '/');
}

struct PartialMeta
{
    std::string url;
    std::string etag;
    std::string lastModified;
    std::int64_t total = -1;

    std::string ifRangeValue() const
    {
        if (isStrongValidator (etag))
            return etag;
        return lastModified;
    }
};

std::filesystem::path metaPathFor (const std::filesystem::path& target)
{
    std::filesystem::path p = target;
    p += ".meta";
    return p;
}

void removeQuietly (const std::filesystem::path& p)
{
    std::error_code ec;
    std::filesystem::remove (p, ec);
}

std::optional<PartialMeta> readMeta (const std::filesystem::path& metaPath)
{
    std::error_code ec;
    if (! std::filesystem::is_regular_file (metaPath, ec))
        return {};

    HANDLE h = CreateFileW (metaPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return {};

    std::string content;
    char buf[4096];
    DWORD got = 0;
    while (content.size() < 65536 && ReadFile (h, buf, sizeof (buf), &got, nullptr) && got > 0)
        content.append (buf, got);
    CloseHandle (h);

    const auto j = nlohmann::json::parse (content, nullptr, false);
    if (! j.is_object())
        return {};

    PartialMeta m;
    if (auto it = j.find ("url"); it != j.end() && it->is_string())
        m.url = it->get<std::string>();
    if (auto it = j.find ("etag"); it != j.end() && it->is_string())
        m.etag = it->get<std::string>();
    if (auto it = j.find ("lastModified"); it != j.end() && it->is_string())
        m.lastModified = it->get<std::string>();
    if (auto it = j.find ("total"); it != j.end() && it->is_number_integer())
        m.total = it->get<std::int64_t>();
    return m;
}

void writeMeta (const std::filesystem::path& metaPath, const PartialMeta& m)
{
    nlohmann::json j = {
        { "url", m.url },
        { "etag", m.etag },
        { "lastModified", m.lastModified },
        { "total", m.total },
    };
    const std::string data = j.dump();

    std::filesystem::path tmp = metaPath;
    tmp += ".tmp";
    HANDLE h = CreateFileW (tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    const BOOL ok = WriteFile (h, data.data(), static_cast<DWORD> (data.size()), &written, nullptr) && written == data.size();
    CloseHandle (h);
    if (ok)
        MoveFileExW (tmp.c_str(), metaPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    else
        removeQuietly (tmp);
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

HttpError makeDiskError (DWORD err, const std::string& action)
{
    if (err == ERROR_DISK_FULL || err == ERROR_HANDLE_DISK_FULL)
        return HttpError (HttpError::Kind::Disk, 0, "磁盘空间不足，无法" + action + "，请清理空间后重试。");
    if (err == ERROR_ACCESS_DENIED)
        return HttpError (HttpError::Kind::Disk, 0, "没有权限" + action + "，请检查目标文件夹权限或关闭占用该文件的程序。");
    return HttpError (HttpError::Kind::Disk, 0, "读写文件失败（" + action + "，错误码 " + std::to_string (err) + "），请检查磁盘状态。");
}

std::uint64_t getFileSizeQuietly (const std::filesystem::path& p)
{
    WIN32_FILE_ATTRIBUTE_DATA data {};
    if (! GetFileAttributesExW (p.c_str(), GetFileExInfoStandard, &data))
        return 0;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        return 0;
    ULARGE_INTEGER sz {};
    sz.LowPart = data.nFileSizeLow;
    sz.HighPart = data.nFileSizeHigh;
    return sz.QuadPart;
}

// Per-request async state so a stalled send/receive/read can be cancelled promptly by closing hRequest.
struct AsyncState
{
    enum class Event { None, SendComplete, HeadersAvailable, DataAvailable, ReadComplete, RequestError };

    std::mutex mu;
    std::condition_variable cv;
    Event lastEvent = Event::None;
    DWORD lastError = 0;
    DWORD bytesAvailable = 0;
    DWORD bytesRead = 0;
    DWORD secureFlags = 0;
    bool closed = false;
    std::array<char, kReadChunkBytes> buffer {};

    void resetWait()
    {
        std::lock_guard<std::mutex> lk (mu);
        lastEvent = Event::None;
        lastError = 0;
        bytesRead = 0;
    }

    static void CALLBACK callback (HINTERNET /*hInternet*/, DWORD_PTR context, DWORD status, void* info, DWORD infoLen)
    {
        auto* self = reinterpret_cast<AsyncState*> (context);
        if (self == nullptr)
            return;

        std::lock_guard<std::mutex> lk (self->mu);
        switch (status)
        {
            case WINHTTP_CALLBACK_STATUS_SECURE_FAILURE:
                if (info != nullptr && infoLen >= sizeof (DWORD))
                    self->secureFlags |= *static_cast<const DWORD*> (info);
                break;
            case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
                self->lastEvent = Event::SendComplete;
                self->cv.notify_all();
                break;
            case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
                self->lastEvent = Event::HeadersAvailable;
                self->cv.notify_all();
                break;
            case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
                self->bytesAvailable = info != nullptr && infoLen >= sizeof (DWORD) ? *static_cast<const DWORD*> (info) : 0;
                self->lastEvent = Event::DataAvailable;
                self->cv.notify_all();
                break;
            case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
                self->bytesRead = infoLen;
                self->lastEvent = Event::ReadComplete;
                self->cv.notify_all();
                break;
            case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
                self->lastEvent = Event::RequestError;
                if (info != nullptr && infoLen >= sizeof (WINHTTP_ASYNC_RESULT))
                    self->lastError = static_cast<const WINHTTP_ASYNC_RESULT*> (info)->dwError;
                else
                    self->lastError = ERROR_WINHTTP_CONNECTION_ERROR;
                self->cv.notify_all();
                break;
            case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
                self->closed = true;
                self->cv.notify_all();
                break;
            default:
                break;
        }
    }
};

struct AsyncRequest
{
    HINTERNET handle = nullptr;
    AsyncState state;
    bool callbackInstalled = false;

    ~AsyncRequest() { closeAndWait(); }

    void closeAndWait()
    {
        if (handle == nullptr)
            return;
        WinHttpCloseHandle (handle);
        handle = nullptr;
        if (callbackInstalled)
        {
            std::unique_lock<std::mutex> lk (state.mu);
            state.cv.wait (lk, [&] { return state.closed; });
            callbackInstalled = false;
        }
    }

    // Waits for the expected async completion. Throws Cancelled if abort flag triggers (closing the handle).
    AsyncState::Event wait (const std::atomic<bool>* cancel)
    {
        std::unique_lock<std::mutex> lk (state.mu);
        while (state.lastEvent == AsyncState::Event::None && ! state.closed)
        {
            if (isCancelled (cancel))
            {
                lk.unlock();
                closeAndWait();
                throw HttpError (HttpError::Kind::Cancelled, 0, "已取消下载。");
            }
            state.cv.wait_for (lk, std::chrono::milliseconds (50));
        }
        return state.lastEvent;
    }

    DWORD secureFlags()
    {
        std::lock_guard<std::mutex> lk (state.mu);
        return state.secureFlags;
    }
};

struct ParsedHeaders
{
    int status = 0;
    std::map<std::string, std::string> headers;

    std::string get (const std::string& lowerName) const
    {
        const auto it = headers.find (lowerName);
        return it == headers.end() ? std::string {} : it->second;
    }
};

ParsedHeaders readResponseHeaders (HINTERNET hReq)
{
    ParsedHeaders out;
    DWORD status = 0;
    DWORD statusSize = sizeof (status);
    if (WinHttpQueryHeaders (hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX))
    {
        out.status = static_cast<int> (status);
    }

    DWORD rawBytes = 0;
    WinHttpQueryHeaders (hReq, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                         nullptr, &rawBytes, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && rawBytes > 0)
    {
        std::wstring raw (rawBytes / sizeof (wchar_t) + 1, L'\0');
        if (WinHttpQueryHeaders (hReq, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                                 raw.data(), &rawBytes, WINHTTP_NO_HEADER_INDEX))
        {
            raw.resize (rawBytes / sizeof (wchar_t));
            const std::string utf8 = wideToUtf8 (raw);
            std::size_t pos = 0;
            bool firstLine = true;
            while (pos < utf8.size())
            {
                const auto eol = utf8.find ("\r\n", pos);
                const auto line = eol == std::string::npos ? std::string_view (utf8).substr (pos)
                                                           : std::string_view (utf8).substr (pos, eol - pos);
                pos = eol == std::string::npos ? utf8.size() : eol + 2;
                if (line.empty())
                    continue;
                if (firstLine)
                {
                    firstLine = false;
                    continue;
                }
                const auto colon = line.find (':');
                if (colon == std::string_view::npos)
                    continue;
                const std::string name = toLowerAscii (trimOws (line.substr (0, colon)));
                const std::string val = trimOws (line.substr (colon + 1));
                if (name.empty())
                    continue;
                if (auto it = out.headers.find (name); it != out.headers.end() && ! it->second.empty())
                    it->second += ", " + val;
                else
                    out.headers[name] = val;
            }
        }
    }
    return out;
}

ScopedWinHttp openSession (const HttpSettings& settings, const ProxyConfig& proxy)
{
    const std::wstring wua = utf8ToWide (kUserAgent);
    const wchar_t* proxyPtr = proxy.explicitProxy ? proxy.proxyName.c_str() : WINHTTP_NO_PROXY_NAME;
    const wchar_t* bypassPtr = WINHTTP_NO_PROXY_BYPASS;
    ScopedWinHttp session (WinHttpOpen (wua.c_str(), proxy.accessType, proxyPtr, bypassPtr, WINHTTP_FLAG_ASYNC));
    if (! session)
        throw makeWinHttpError (GetLastError(), 0, "", proxy);

    const int connectMs = std::max (500, settings.connectTimeoutMs);
    const int idleMs = std::max (500, settings.idleTimeoutMs);
    WinHttpSetTimeouts (session.handle, connectMs, connectMs, idleMs, idleMs);
    return session;
}

void sendAndReceiveHeaders (HINTERNET hSession, const ParsedUrl& url, const ProxyConfig& proxy,
                            const std::vector<std::wstring>& extraHeaders, const std::atomic<bool>* cancel,
                            ScopedWinHttp& outConn, AsyncRequest& req, ParsedHeaders& outHeaders)
{
    if (isCancelled (cancel))
        throw HttpError (HttpError::Kind::Cancelled, 0, "已取消下载。");

    const std::wstring whost = utf8ToWide (url.host);
    outConn.reset (WinHttpConnect (hSession, whost.c_str(), static_cast<INTERNET_PORT> (url.port), 0));
    if (! outConn)
        throw makeWinHttpError (GetLastError(), 0, url.host, proxy);

    const std::wstring wtarget = utf8ToWide (url.target);
    const DWORD flags = url.secure ? WINHTTP_FLAG_SECURE : 0;
    req.handle = WinHttpOpenRequest (outConn.handle, L"GET", wtarget.c_str(), nullptr,
                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (req.handle == nullptr)
        throw makeWinHttpError (GetLastError(), 0, url.host, proxy);

    // Handle redirects, cookies, and authentication manually so nothing leaks across hosts.
    DWORD disableFlags = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    WinHttpSetOption (req.handle, WINHTTP_OPTION_DISABLE_FEATURE, &disableFlags, sizeof (disableFlags));

    // Request uncompressed representation so Range offsets and Content-Length match bytes on disk.
    const wchar_t* identityHeader = L"Accept-Encoding: identity\r\n";
    WinHttpAddRequestHeaders (req.handle, identityHeader, static_cast<DWORD> (-1),
                              WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);

    for (const auto& h : extraHeaders)
    {
        WinHttpAddRequestHeaders (req.handle, h.c_str(), static_cast<DWORD> (-1),
                                  WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    auto* ctxPtr = &req.state;
    WinHttpSetOption (req.handle, WINHTTP_OPTION_CONTEXT_VALUE, &ctxPtr, sizeof (ctxPtr));
    const auto prevCb = WinHttpSetStatusCallback (req.handle, &AsyncState::callback,
                                                  WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS
                                                      | WINHTTP_CALLBACK_FLAG_SECURE_FAILURE
                                                      | WINHTTP_CALLBACK_FLAG_HANDLES,
                                                  0);
    if (prevCb == WINHTTP_INVALID_STATUS_CALLBACK)
        throw makeWinHttpError (GetLastError(), 0, url.host, proxy);
    req.callbackInstalled = true;

    req.state.resetWait();
    const BOOL sendOk = WinHttpSendRequest (req.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                            WINHTTP_NO_REQUEST_DATA, 0, 0,
                                            reinterpret_cast<DWORD_PTR> (&req.state));
    if (! sendOk && GetLastError() != ERROR_IO_PENDING)
        throw makeWinHttpError (GetLastError(), req.secureFlags(), url.host, proxy);

    auto ev = req.wait (cancel);
    if (ev != AsyncState::Event::SendComplete)
        throw makeWinHttpError (req.state.lastError, req.secureFlags(), url.host, proxy);

    req.state.resetWait();
    const BOOL recvOk = WinHttpReceiveResponse (req.handle, nullptr);
    if (! recvOk && GetLastError() != ERROR_IO_PENDING)
        throw makeWinHttpError (GetLastError(), req.secureFlags(), url.host, proxy);

    ev = req.wait (cancel);
    if (ev != AsyncState::Event::HeadersAvailable)
        throw makeWinHttpError (req.state.lastError, req.secureFlags(), url.host, proxy);

    outHeaders = readResponseHeaders (req.handle);
    if (outHeaders.status <= 0)
        throw HttpError (HttpError::Kind::Protocol, 0, "服务器 " + url.host + " 未返回有效的 HTTP 状态码。");
}

bool isRedirectStatus (int status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

std::vector<std::wstring> buildRangeHeaders (std::int64_t existingSize, const std::string& ifRange)
{
    std::vector<std::wstring> h;
    if (existingSize > 0 && ! ifRange.empty())
    {
        h.push_back (utf8ToWide ("Range: bytes=" + std::to_string (existingSize) + "-\r\n"));
        h.push_back (utf8ToWide ("If-Range: " + ifRange + "\r\n"));
    }
    return h;
}

std::chrono::milliseconds backoffForAttempt (int attempt)
{
    // 1 s, 3 s, 9 s ...
    int seconds = 1;
    for (int i = 0; i < attempt && seconds < 81; ++i)
        seconds *= 3;
    return std::chrono::seconds (seconds);
}

std::chrono::milliseconds waitTimeForRetry (const ParsedHeaders& headers, int attempt, bool& exceededLimit, int& requestedSec)
{
    exceededLimit = false;
    requestedSec = 0;
    const std::string retryAfter = headers.get ("retry-after");
    if (! retryAfter.empty())
    {
        if (auto sec = parseRetryAfterSeconds (retryAfter, exceededLimit))
        {
            requestedSec = *sec;
            return std::chrono::seconds (*sec);
        }
    }
    return backoffForAttempt (attempt);
}

std::int64_t readChunk (AsyncRequest& req, const ParsedUrl& url, const ProxyConfig& proxy, const std::atomic<bool>* cancel)
{
    if (isCancelled (cancel))
        throw HttpError (HttpError::Kind::Cancelled, 0, "已取消下载。");

    const auto complete = [&] (BOOL started, AsyncState::Event expected)
    {
        if (! started && GetLastError() != ERROR_IO_PENDING)
            throw makeWinHttpError (GetLastError(), req.secureFlags(), url.host, proxy);
        if (req.wait (cancel) != expected)
            throw makeWinHttpError (req.state.lastError, req.secureFlags(), url.host, proxy);
    };

    // WinHttpReadData alone waits until the buffer is full. Asking first returns what has arrived, so that on a slow
    // connection progress keeps moving and little is lost when the program is closed.
    req.state.resetWait();
    complete (WinHttpQueryDataAvailable (req.handle, nullptr), AsyncState::Event::DataAvailable);
    const DWORD available = std::min (req.state.bytesAvailable, static_cast<DWORD> (req.state.buffer.size()));
    if (available == 0)
        return 0;

    req.state.resetWait();
    complete (WinHttpReadData (req.handle, req.state.buffer.data(), available, nullptr), AsyncState::Event::ReadComplete);
    return static_cast<std::int64_t> (req.state.bytesRead);
}

bool isRetryableStatus (int status)
{
    return status == 429 || (status >= 500 && status <= 599);
}

} // namespace

bool isAllowedUrl (const std::string& url)
{
    ParsedUrl parsed;
    if (! parseUrl (url, parsed))
        return false;
    if (parsed.secure)
        return true;
    return parsed.scheme == "http" && isLoopbackHost (parsed.host);
}

Http::Http (HttpSettings s) : settings_ (std::move (s)) {}

Http::Response Http::get (const std::string& initialUrl, std::size_t maxBytes, const std::atomic<bool>* cancel) const
{
    if (! isAllowedUrl (initialUrl))
        throw HttpError (HttpError::Kind::Redirect, 0, "只允许通过 HTTPS 下载（本机测试除外），已拒绝访问该地址。");

    const ProxyConfig proxy = parseProxyConfig (settings_.proxy);
    const int maxRetries = std::max (0, settings_.retries);

    for (int attempt = 0; ; ++attempt)
    {
        if (isCancelled (cancel))
            throw HttpError (HttpError::Kind::Cancelled, 0, "已取消下载。");

        try
        {
            ScopedWinHttp session = openSession (settings_, proxy);
            std::string currentUrl = initialUrl;
            std::set<std::string> visited;
            int redirectCount = 0;

            for (;;)
            {
                ParsedUrl parsed;
                if (! parseUrl (currentUrl, parsed) || ! isAllowedUrl (currentUrl))
                    throw HttpError (HttpError::Kind::Redirect, 0, "跳转到了不安全的地址，已停止连接。");

                visited.insert (parsed.normalized);

                ScopedWinHttp conn;
                AsyncRequest req;
                ParsedHeaders headers;
                sendAndReceiveHeaders (session.handle, parsed, proxy, {}, cancel, conn, req, headers);

                if (isRedirectStatus (headers.status))
                {
                    if (redirectCount >= kMaxRedirects)
                        throw HttpError (HttpError::Kind::Redirect, headers.status, "重定向次数过多（超过 5 次），已停止连接。");
                    const std::string loc = headers.get ("location");
                    if (loc.empty())
                        throw HttpError (HttpError::Kind::Redirect, headers.status, "服务器返回了跳转状态，但没有提供目标地址。");
                    const std::string nextUrl = resolveRedirectUrl (parsed, loc);
                    if (! isAllowedUrl (nextUrl))
                        throw HttpError (HttpError::Kind::Redirect, headers.status, "服务器试图跳转到非 HTTPS 或不安全的地址，已拒绝连接。");
                    ParsedUrl nextParsed;
                    if (! parseUrl (nextUrl, nextParsed))
                        throw HttpError (HttpError::Kind::Redirect, headers.status, "跳转地址格式无效，已停止连接。");
                    if (visited.contains (nextParsed.normalized))
                        throw HttpError (HttpError::Kind::Redirect, headers.status, "检测到重定向循环，已停止连接。");
                    currentUrl = nextParsed.normalized;
                    ++redirectCount;
                    continue;
                }

                if (isRetryableStatus (headers.status) && attempt < maxRetries)
                {
                    bool tooLong = false;
                    int reqSec = 0;
                    const auto waitMs = waitTimeForRetry (headers, attempt, tooLong, reqSec);
                    if (tooLong)
                        throw makeStatusError (headers.status,
                                               "服务器要求等待 " + std::to_string (reqSec) + " 秒后再重试，已停止请求。");
                    req.closeAndWait();
                    sleepCancellable (waitMs, cancel);
                    break; // next retry attempt
                }

                const std::string clHeader = headers.get ("content-length");
                std::optional<std::int64_t> expectedLen;
                if (! clHeader.empty())
                {
                    expectedLen = parseStrictInt64 (clHeader);
                    if (! expectedLen)
                        throw HttpError (HttpError::Kind::Protocol, headers.status, "服务器返回了无效的 Content-Length。");
                    if (static_cast<std::uint64_t> (*expectedLen) > static_cast<std::uint64_t> (maxBytes))
                        throw HttpError (HttpError::Kind::TooLarge, headers.status, "响应内容超过允许的大小上限，已停止下载。");
                }

                Response resp;
                resp.status = headers.status;
                resp.headers = std::move (headers.headers);

                if (headers.status != 204 && headers.status != 304)
                {
                    for (;;)
                    {
                        const std::int64_t got = readChunk (req, parsed, proxy, cancel);
                        if (got == 0)
                            break;
                        if (static_cast<std::uint64_t> (got) > static_cast<std::uint64_t> (maxBytes)
                            || resp.body.size() > maxBytes - static_cast<std::size_t> (got))
                        {
                            throw HttpError (HttpError::Kind::TooLarge, resp.status, "响应内容超过允许的大小上限，已停止下载。");
                        }
                        resp.body.append (req.state.buffer.data(), static_cast<std::size_t> (got));
                    }
                    if (expectedLen && static_cast<std::int64_t> (resp.body.size()) != *expectedLen)
                        throw HttpError (HttpError::Kind::NoConnection, resp.status, "连接中途断开，收到的数据不完整，请重试。");
                }
                return resp;
            }
        }
        catch (const HttpError& e)
        {
            if (e.kind == HttpError::Kind::NoConnection && attempt < maxRetries)
            {
                sleepCancellable (backoffForAttempt (attempt), cancel);
                continue;
            }
            throw;
        }
    }
}

void Http::download (const std::string& initialUrl, const std::filesystem::path& target, std::int64_t maxBytes,
                     const std::function<void (std::int64_t, std::int64_t)>& progress, const std::atomic<bool>* cancel) const
{
    if (! isAllowedUrl (initialUrl))
        throw HttpError (HttpError::Kind::Redirect, 0, "只允许通过 HTTPS 下载（本机测试除外），已拒绝访问该地址。");
    if (maxBytes < 0)
        throw HttpError (HttpError::Kind::TooLarge, 0, "文件大小上限无效，已停止下载。");

    const ProxyConfig proxy = parseProxyConfig (settings_.proxy);
    const std::filesystem::path metaPath = metaPathFor (target);
    const int maxRetries = std::max (0, settings_.retries);

    if (const auto parent = target.parent_path(); ! parent.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories (parent, ec);
        if (ec)
            throw makeDiskError (static_cast<DWORD> (ec.value()), "创建下载目录");
    }

    bool forceFresh = false;
    bool restartedForRange = false;

    for (int attempt = 0; ; ++attempt)
    {
        if (isCancelled (cancel))
            throw HttpError (HttpError::Kind::Cancelled, 0, "已取消下载。");

        try
        {
            std::int64_t existingSize = 0;
            PartialMeta savedMeta;
            if (! forceFresh)
            {
                const auto metaOpt = readMeta (metaPath);
                const std::uint64_t diskSize = getFileSizeQuietly (target);
                if (metaOpt && metaOpt->url == initialUrl && ! metaOpt->ifRangeValue().empty()
                    && diskSize > 0 && diskSize <= static_cast<std::uint64_t> (maxBytes)
                    && (metaOpt->total < 0 || diskSize <= static_cast<std::uint64_t> (metaOpt->total)))
                {
                    existingSize = static_cast<std::int64_t> (diskSize);
                    savedMeta = *metaOpt;
                }
            }
            const bool tryingResume = (existingSize > 0);
            const std::string ifRangeVal = tryingResume ? savedMeta.ifRangeValue() : std::string {};

            ScopedWinHttp session = openSession (settings_, proxy);
            std::string currentUrl = initialUrl;
            ParsedUrl originUrl;
            parseUrl (initialUrl, originUrl);
            std::set<std::string> visited;
            int redirectCount = 0;
            bool needRetry = false;
            bool retryWithoutConsuming = false;
            bool crossOrigin = false;

            for (;;)
            {
                ParsedUrl parsed;
                if (! parseUrl (currentUrl, parsed) || ! isAllowedUrl (currentUrl))
                    throw HttpError (HttpError::Kind::Redirect, 0, "跳转到了不安全的地址，已停止连接。");

                visited.insert (parsed.normalized);
                if (! sameOrigin (parsed, originUrl))
                    crossOrigin = true;

                // On cross-host redirects never carry custom headers; If-Range/Range are standard conditional headers,
                // and a response ETag mismatch restarts cleanly from byte 0.
                const auto extraHeaders = tryingResume ? buildRangeHeaders (existingSize, ifRangeVal) : std::vector<std::wstring> {};
                ScopedWinHttp conn;
                AsyncRequest req;
                ParsedHeaders headers;
                sendAndReceiveHeaders (session.handle, parsed, proxy, extraHeaders, cancel, conn, req, headers);

                if (isRedirectStatus (headers.status))
                {
                    if (redirectCount >= kMaxRedirects)
                        throw HttpError (HttpError::Kind::Redirect, headers.status, "重定向次数过多（超过 5 次），已停止连接。");
                    const std::string loc = headers.get ("location");
                    if (loc.empty())
                        throw HttpError (HttpError::Kind::Redirect, headers.status, "服务器返回了跳转状态，但没有提供目标地址。");
                    const std::string nextUrl = resolveRedirectUrl (parsed, loc);
                    if (! isAllowedUrl (nextUrl))
                        throw HttpError (HttpError::Kind::Redirect, headers.status, "服务器试图跳转到非 HTTPS 或不安全的地址，已拒绝连接。");
                    ParsedUrl nextParsed;
                    if (! parseUrl (nextUrl, nextParsed))
                        throw HttpError (HttpError::Kind::Redirect, headers.status, "跳转地址格式无效，已停止连接。");
                    if (visited.contains (nextParsed.normalized))
                        throw HttpError (HttpError::Kind::Redirect, headers.status, "检测到重定向循环，已停止连接。");
                    currentUrl = nextParsed.normalized;
                    ++redirectCount;
                    continue;
                }

                if (isRetryableStatus (headers.status))
                {
                    if (attempt < maxRetries)
                    {
                        bool tooLong = false;
                        int reqSec = 0;
                        const auto waitMs = waitTimeForRetry (headers, attempt, tooLong, reqSec);
                        if (tooLong)
                            throw makeStatusError (headers.status,
                                                   "服务器要求等待 " + std::to_string (reqSec) + " 秒后再重试，已停止下载。");
                        req.closeAndWait();
                        sleepCancellable (waitMs, cancel);
                        needRetry = true;
                        break;
                    }
                    throw makeStatusError (headers.status);
                }

                const std::string encoding = toLowerAscii (headers.get ("content-encoding"));
                if (! encoding.empty() && encoding != "identity")
                    throw HttpError (HttpError::Kind::Protocol, headers.status, "服务器返回了未请求的压缩编码（" + encoding + "），已停止下载。");

                const std::string respEtag = headers.get ("etag");
                const std::string respLastMod = headers.get ("last-modified");
                const std::string clHeader = headers.get ("content-length");
                std::optional<std::int64_t> contentLen;
                if (! clHeader.empty())
                {
                    contentLen = parseStrictInt64 (clHeader);
                    if (! contentLen)
                        throw HttpError (HttpError::Kind::Protocol, headers.status, "服务器返回了无效的 Content-Length。");
                }

                if (headers.status == 416 && tryingResume)
                {
                    const auto cr = parseContentRange (headers.get ("content-range"));
                    const bool etagOk = respEtag.empty() || savedMeta.etag.empty() || respEtag == savedMeta.etag;
                    if (cr && cr->unsatisfied && cr->total == existingSize && etagOk)
                    {
                        if (progress)
                            progress (existingSize, existingSize);
                        removeQuietly (metaPath);
                        return;
                    }
                    if (! restartedForRange)
                    {
                        restartedForRange = true;
                        forceFresh = true;
                        removeQuietly (target);
                        removeQuietly (metaPath);
                        existingSize = 0;
                        needRetry = true;
                        retryWithoutConsuming = true;
                        break;
                    }
                    throw makeStatusError (headers.status);
                }

                if (headers.status != 200 && headers.status != 206)
                    throw makeStatusError (headers.status);

                bool appending = false;
                std::int64_t totalSize = -1;
                std::int64_t expectedReceive = -1;

                if (headers.status == 206)
                {
                    if (! tryingResume)
                        throw HttpError (HttpError::Kind::Protocol, headers.status, "未请求断点续传，但服务器返回了 206 分段响应。");

                    const auto cr = parseContentRange (headers.get ("content-range"));
                    const bool etagChanged = ! respEtag.empty() && ! savedMeta.etag.empty() && respEtag != savedMeta.etag;
                    const bool badOriginEtag = crossOrigin && respEtag.empty() && ! savedMeta.etag.empty();

                    if (! cr || cr->unsatisfied || cr->start != existingSize || etagChanged || badOriginEtag)
                    {
                        if (! restartedForRange)
                        {
                            restartedForRange = true;
                            forceFresh = true;
                            removeQuietly (target);
                            removeQuietly (metaPath);
                            existingSize = 0;
                            needRetry = true;
                            retryWithoutConsuming = true;
                            break;
                        }
                        throw HttpError (HttpError::Kind::Protocol, headers.status, "服务器的断点续传响应与本地记录不符，请重新下载。");
                    }

                    expectedReceive = cr->end - cr->start + 1;
                    if (contentLen && *contentLen != expectedReceive)
                        throw HttpError (HttpError::Kind::Protocol, headers.status, "服务器返回的 Content-Length 与 Content-Range 不符。");

                    totalSize = cr->total >= 0 ? cr->total : -1;
                    if (totalSize > maxBytes || existingSize > maxBytes || expectedReceive > maxBytes - existingSize)
                    {
                        removeQuietly (target);
                        removeQuietly (metaPath);
                        throw HttpError (HttpError::Kind::TooLarge, headers.status, "文件超过允许的大小上限，已停止下载。");
                    }
                    appending = true;
                }
                else
                {
                    if (contentLen)
                    {
                        if (*contentLen > maxBytes)
                        {
                            removeQuietly (target);
                            removeQuietly (metaPath);
                            throw HttpError (HttpError::Kind::TooLarge, headers.status, "文件超过允许的大小上限，已停止下载。");
                        }
                        totalSize = *contentLen;
                        expectedReceive = *contentLen;
                    }
                    appending = false;
                }

                ScopedFile file;
                if (appending)
                {
                    file.reset (CreateFileW (target.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
                    if (! file)
                        throw makeDiskError (GetLastError(), "打开续传文件");
                    LARGE_INTEGER li {};
                    li.QuadPart = existingSize;
                    if (! SetFilePointerEx (file.handle, li, nullptr, FILE_BEGIN))
                        throw makeDiskError (GetLastError(), "定位续传文件");
                }
                else
                {
                    file.reset (CreateFileW (target.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
                    if (! file)
                        throw makeDiskError (GetLastError(), "创建下载文件");
                }

                // Persist validator before streaming so a crash or disconnect mid-body can resume cleanly.
                PartialMeta newMeta;
                newMeta.url = initialUrl;
                newMeta.etag = appending && respEtag.empty() ? savedMeta.etag : respEtag;
                newMeta.lastModified = appending && respLastMod.empty() ? savedMeta.lastModified : respLastMod;
                newMeta.total = totalSize;
                if (! newMeta.ifRangeValue().empty())
                    writeMeta (metaPath, newMeta);
                else
                    removeQuietly (metaPath);

                forceFresh = false;
                std::int64_t received = appending ? existingSize : 0;
                std::int64_t bodyBytes = 0;
                auto lastProgressTime = std::chrono::steady_clock::now() - std::chrono::milliseconds (kProgressIntervalMs);

                auto report = [&] (bool force)
                {
                    if (! progress)
                        return;
                    const auto now = std::chrono::steady_clock::now();
                    if (force || now - lastProgressTime >= std::chrono::milliseconds (kProgressIntervalMs))
                    {
                        lastProgressTime = now;
                        progress (received, totalSize);
                    }
                };

                report (true);

                for (;;)
                {
                    const std::int64_t got = readChunk (req, parsed, proxy, cancel);
                    if (got == 0)
                        break;

                    if (got > maxBytes || received > maxBytes - got)
                    {
                        file.reset();
                        removeQuietly (target);
                        removeQuietly (metaPath);
                        throw HttpError (HttpError::Kind::TooLarge, headers.status, "文件超过允许的大小上限，已停止下载。");
                    }

                    if (expectedReceive >= 0 && bodyBytes + got > expectedReceive)
                    {
                        file.reset();
                        removeQuietly (target);
                        removeQuietly (metaPath);
                        throw HttpError (HttpError::Kind::Protocol, headers.status, "服务器发送的数据超过声明长度，已停止下载。");
                    }

                    DWORD written = 0;
                    if (! WriteFile (file.handle, req.state.buffer.data(), static_cast<DWORD> (got), &written, nullptr)
                        || written != static_cast<DWORD> (got))
                    {
                        const DWORD err = GetLastError();
                        file.reset();
                        throw makeDiskError (err, "写入下载文件");
                    }

                    bodyBytes += got;
                    received += got;
                    report (false);
                }

                if (! FlushFileBuffers (file.handle))
                {
                    const DWORD err = GetLastError();
                    file.reset();
                    throw makeDiskError (err, "保存下载文件");
                }
                file.reset();

                if (expectedReceive >= 0 && bodyBytes < expectedReceive)
                    throw HttpError (HttpError::Kind::NoConnection, headers.status, "连接中途断开，已保留已下载部分，可重试续传。");

                if (totalSize >= 0 && received != totalSize)
                    throw HttpError (HttpError::Kind::NoConnection, headers.status, "文件长度与服务器声明不符，已保留已下载部分，可重试续传。");

                removeQuietly (metaPath);
                report (true);
                return;
            }

            if (needRetry)
            {
                if (retryWithoutConsuming)
                    --attempt; // Range restart itself does not consume a retry slot.
                continue;
            }
        }
        catch (const HttpError& e)
        {
            if (e.kind == HttpError::Kind::NoConnection && attempt < maxRetries)
            {
                sleepCancellable (backoffForAttempt (attempt), cancel);
                continue;
            }
            throw;
        }
    }
}

} // namespace bl
