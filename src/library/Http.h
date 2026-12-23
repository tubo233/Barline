// HTTPS downloads through WinHTTP: proxy support, resume, cancel. Certificates are always fully validated.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>

namespace bl
{

struct HttpError : std::runtime_error // message is ready to show: what failed and what the user can do about it
{
    enum class Kind : std::uint8_t { Cancelled, NoConnection, Proxy, Certificate, Status, Redirect, TooLarge, Disk, Protocol };
    HttpError (Kind k, int status, const std::string& m) : std::runtime_error (m), kind (k), statusCode (status) {}
    Kind kind;
    int statusCode;
};

struct HttpSettings
{
    // "" = system settings, "direct" = no proxy, otherwise "http://host:port"
    std::string proxy;
    int connectTimeoutMs = 15000;
    int idleTimeoutMs = 30000; // without receiving any data
    int retries = 3; // for connection failures, 429 and 5xx; honours Retry-After, otherwise 1, 3, 9 s
};

class Http
{
public:
    explicit Http (HttpSettings);

    struct Response { int status = 0; std::string body; std::map<std::string, std::string> headers; }; // lower-case names

    // Small documents. More than maxBytes -> TooLarge.
    Response get (const std::string& url, std::size_t maxBytes = 8 * 1024 * 1024, const std::atomic<bool>* cancel = nullptr) const;

    // Downloads to `target`. An existing partial file is continued with a Range request, guarded by If-Range with the
    // validator saved in "<target>.meta"; if the server sends the whole file instead, it starts over.
    // progress(received, total or -1) is called about 10 times per second.
    void download (const std::string& url, const std::filesystem::path& target, std::int64_t maxBytes,
                   const std::function<void (std::int64_t, std::int64_t)>& progress, const std::atomic<bool>* cancel) const;

private:
    HttpSettings settings_;
};

// Only https is accepted, except http to localhost (tests). Redirects are followed (at most 5) under the same rule.
bool isAllowedUrl (const std::string&);

} // namespace bl
