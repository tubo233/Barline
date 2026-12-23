#pragma once

#include <juce_core/juce_core.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace bl::test
{

struct HttpRequest
{
    std::string method;
    std::string target; // path + ?query
    std::string path; // path without ?query
    std::string query;
    std::map<std::string, std::string> headers; // lower-case names

    std::string header (const std::string& lowerName) const
    {
        const auto it = headers.find (lowerName);
        return it == headers.end() ? std::string {} : it->second;
    }
};

inline std::string toLower (std::string s)
{
    for (char& c : s)
        c = static_cast<char> (std::tolower (static_cast<unsigned char> (c)));
    return s;
}

inline std::string trim (std::string s)
{
    while (! s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
        s.erase (s.begin());
    while (! s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.pop_back();
    return s;
}

inline bool writeAll (juce::StreamingSocket& sock, const void* data, std::size_t len, const std::atomic<bool>* stop = nullptr)
{
    const auto* p = static_cast<const char*> (data);
    std::size_t sent = 0;
    while (sent < len)
    {
        if (stop != nullptr && stop->load (std::memory_order_relaxed))
            return false;
        const int chunk = static_cast<int> (std::min<std::size_t> (len - sent, 65536));
        const int n = sock.write (p + sent, chunk);
        if (n <= 0)
            return false;
        sent += static_cast<std::size_t> (n);
    }
    return true;
}

inline bool sendResponse (juce::StreamingSocket& sock, int status, const std::string& reason,
                          const std::vector<std::pair<std::string, std::string>>& headers,
                          const std::string& body, bool includeContentLength = true)
{
    std::ostringstream oss;
    oss << "HTTP/1.1 " << status << " " << reason << "\r\n";
    for (const auto& [k, v] : headers)
        oss << k << ": " << v << "\r\n";
    if (includeContentLength)
        oss << "Content-Length: " << body.size() << "\r\n";
    oss << "Connection: close\r\n\r\n";
    const std::string head = oss.str();
    if (! writeAll (sock, head.data(), head.size()))
        return false;
    return body.empty() || writeAll (sock, body.data(), body.size());
}

inline bool parseRangeStart (const std::string& headerVal, std::int64_t& outStart)
{
    const std::string low = toLower (trim (headerVal));
    if (! low.starts_with ("bytes="))
        return false;
    const auto dash = low.find ('-', 6);
    if (dash == std::string::npos)
        return false;
    try
    {
        outStart = std::stoll (low.substr (6, dash - 6));
        return outStart >= 0;
    }
    catch (...)
    {
        return false;
    }
}

class LocalHttpServer
{
public:
    using Handler = std::function<void (const HttpRequest&, juce::StreamingSocket&, const std::atomic<bool>& stop)>;

    LocalHttpServer()
    {
        listener_.createListener (0, "127.0.0.1");
        port_ = listener_.getBoundPort();
        acceptThread_ = std::thread ([this] { acceptLoop(); });
    }

    ~LocalHttpServer()
    {
        stop_.store (true, std::memory_order_relaxed);
        listener_.close();
        if (acceptThread_.joinable())
            acceptThread_.join();
        std::vector<std::thread> workers;
        {
            std::lock_guard<std::mutex> lk (mu_);
            workers.swap (workers_);
        }
        for (auto& t : workers)
            if (t.joinable())
                t.join();
    }

    int port() const { return port_; }
    std::string url (const std::string& path = "/") const { return "http://127.0.0.1:" + std::to_string (port_) + path; }
    std::string localhostUrl (const std::string& path = "/") const { return "http://localhost:" + std::to_string (port_) + path; }

    void route (const std::string& path, Handler h)
    {
        std::lock_guard<std::mutex> lk (mu_);
        routes_[path] = std::move (h);
    }

    void setDefaultHandler (Handler h)
    {
        std::lock_guard<std::mutex> lk (mu_);
        defaultHandler_ = std::move (h);
    }

    std::vector<HttpRequest> requests() const
    {
        std::lock_guard<std::mutex> lk (mu_);
        return recorded_;
    }

    void clearRequests()
    {
        std::lock_guard<std::mutex> lk (mu_);
        recorded_.clear();
    }

    const std::atomic<bool>& stopFlag() const { return stop_; }

private:
    void acceptLoop()
    {
        while (! stop_.load (std::memory_order_relaxed))
        {
            juce::StreamingSocket* client = listener_.waitForNextConnection();
            if (client == nullptr)
                break;
            std::lock_guard<std::mutex> lk (mu_);
            workers_.emplace_back ([this, client]
            {
                std::unique_ptr<juce::StreamingSocket> owned (client);
                handleClient (*owned);
            });
        }
    }

    void handleClient (juce::StreamingSocket& sock)
    {
        std::string buf;
        char tmp[4096];
        while (buf.find ("\r\n\r\n") == std::string::npos && buf.size() < 65536)
        {
            if (stop_.load (std::memory_order_relaxed))
                return;
            const int ready = sock.waitUntilReady (true, 200);
            if (ready < 0)
                return;
            if (ready == 0)
                continue;
            const int got = sock.read (tmp, sizeof (tmp), false);
            if (got <= 0)
                return;
            buf.append (tmp, static_cast<std::size_t> (got));
        }

        const auto headerEnd = buf.find ("\r\n\r\n");
        if (headerEnd == std::string::npos)
            return;

        HttpRequest req;
        std::istringstream lines (buf.substr (0, headerEnd));
        std::string line;
        if (! std::getline (lines, line))
            return;
        line = trim (line);
        {
            std::istringstream first (line);
            std::string version;
            first >> req.method >> req.target >> version;
        }
        const auto qPos = req.target.find ('?');
        if (qPos == std::string::npos)
        {
            req.path = req.target;
        }
        else
        {
            req.path = req.target.substr (0, qPos);
            req.query = req.target.substr (qPos + 1);
        }

        while (std::getline (lines, line))
        {
            line = trim (line);
            const auto colon = line.find (':');
            if (colon == std::string::npos)
                continue;
            req.headers[toLower (trim (line.substr (0, colon)))] = trim (line.substr (colon + 1));
        }

        Handler handler;
        {
            std::lock_guard<std::mutex> lk (mu_);
            recorded_.push_back (req);
            if (const auto it = routes_.find (req.path); it != routes_.end())
                handler = it->second;
            else
                handler = defaultHandler_;
        }

        if (handler)
            handler (req, sock, stop_);
        else
            sendResponse (sock, 404, "Not Found", { { "Content-Type", "text/plain" } }, "not found");
        sock.close();
    }

    juce::StreamingSocket listener_;
    int port_ = -1;
    std::atomic<bool> stop_ { false };
    std::thread acceptThread_;
    mutable std::mutex mu_;
    std::vector<std::thread> workers_;
    std::map<std::string, Handler> routes_;
    Handler defaultHandler_;
    std::vector<HttpRequest> recorded_;
};

// Minimal raw ZIP writer for building normal and adversarial test archives.
struct TestZipEntry
{
    std::string name;
    std::string data;
    std::uint16_t flags = 0; // bit 0 = encrypted
    std::uint16_t method = 0; // 0 = STORE, 8 = DEFLATE (pre-compressed raw deflate if compress == false)
    std::uint32_t extAttr = 0;
    std::uint16_t versionMadeBy = 20; // (3 << 8) | 20 for Unix
    bool deflateCompress = false;
    bool spoofUncompressedSize = false;
    std::uint32_t spoofedSize = 0;
    std::uint16_t localFlagsOverride = 0;
    bool overrideLocalFlags = false;
};

inline std::uint32_t testCrc32 (const std::string& data)
{
    std::uint32_t c = 0xFFFFFFFFu;
    for (unsigned char b : data)
    {
        c ^= b;
        for (int k = 0; k < 8; ++k)
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
    }
    return c ^ 0xFFFFFFFFu;
}

inline void appendU16 (std::string& out, std::uint16_t v)
{
    out.push_back (static_cast<char> (v & 0xFFu));
    out.push_back (static_cast<char> ((v >> 8) & 0xFFu));
}

inline void appendU32 (std::string& out, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i)
        out.push_back (static_cast<char> ((v >> (i * 8)) & 0xFFu));
}

inline std::string buildTestZip (const std::vector<TestZipEntry>& entries)
{
    std::string out;
    std::string cd;

    for (const auto& e : entries)
    {
        std::string payload = e.data;
        std::uint16_t method = e.method;
        if (e.deflateCompress)
        {
            juce::MemoryOutputStream mos;
            {
                juce::GZIPCompressorOutputStream gz (mos, 9, -15);
                if (! e.data.empty())
                    gz.write (e.data.data(), e.data.size());
                gz.flush();
            }
            payload.assign (static_cast<const char*> (mos.getData()), mos.getDataSize());
            method = 8;
        }

        const std::uint32_t crc = testCrc32 (e.data);
        const std::uint32_t compSize = static_cast<std::uint32_t> (payload.size());
        const std::uint32_t uncompSize = e.spoofUncompressedSize ? e.spoofedSize : static_cast<std::uint32_t> (e.data.size());
        const std::uint32_t localOff = static_cast<std::uint32_t> (out.size());
        const std::uint16_t localFlags = e.overrideLocalFlags ? e.localFlagsOverride : e.flags;

        // Local file header
        appendU32 (out, 0x04034B50u);
        appendU16 (out, 20);
        appendU16 (out, localFlags);
        appendU16 (out, method);
        appendU16 (out, 0);
        appendU16 (out, 0);
        appendU32 (out, crc);
        appendU32 (out, compSize);
        appendU32 (out, uncompSize);
        appendU16 (out, static_cast<std::uint16_t> (e.name.size()));
        appendU16 (out, 0);
        out.append (e.name);
        out.append (payload);

        // Central directory header
        appendU32 (cd, 0x02014B50u);
        appendU16 (cd, e.versionMadeBy);
        appendU16 (cd, 20);
        appendU16 (cd, e.flags);
        appendU16 (cd, method);
        appendU16 (cd, 0);
        appendU16 (cd, 0);
        appendU32 (cd, crc);
        appendU32 (cd, compSize);
        appendU32 (cd, uncompSize);
        appendU16 (cd, static_cast<std::uint16_t> (e.name.size()));
        appendU16 (cd, 0);
        appendU16 (cd, 0);
        appendU16 (cd, 0);
        appendU16 (cd, 0);
        appendU32 (cd, e.extAttr);
        appendU32 (cd, localOff);
        cd.append (e.name);
    }

    const std::uint32_t cdOffset = static_cast<std::uint32_t> (out.size());
    out.append (cd);

    // End of central directory
    appendU32 (out, 0x06054B50u);
    appendU16 (out, 0);
    appendU16 (out, 0);
    appendU16 (out, static_cast<std::uint16_t> (entries.size()));
    appendU16 (out, static_cast<std::uint16_t> (entries.size()));
    appendU32 (out, static_cast<std::uint32_t> (cd.size()));
    appendU32 (out, cdOffset);
    appendU16 (out, 0);
    return out;
}

inline std::string makeValidSf2Bytes (std::size_t totalBytes = 1024)
{
    std::string s (std::max<std::size_t> (totalBytes, 16), '\0');
    s[0] = 'R'; s[1] = 'I'; s[2] = 'F'; s[3] = 'F';
    const std::uint32_t riffLen = static_cast<std::uint32_t> (s.size() - 8);
    s[4] = static_cast<char> (riffLen & 0xFFu);
    s[5] = static_cast<char> ((riffLen >> 8) & 0xFFu);
    s[6] = static_cast<char> ((riffLen >> 16) & 0xFFu);
    s[7] = static_cast<char> ((riffLen >> 24) & 0xFFu);
    s[8] = 's'; s[9] = 'f'; s[10] = 'b'; s[11] = 'k';
    for (std::size_t i = 12; i < s.size(); ++i)
        s[i] = static_cast<char> ((i * 37 + 13) & 0xFF);
    return s;
}

inline std::string makeValidWavBytes (std::size_t totalBytes = 256)
{
    std::string s (std::max<std::size_t> (totalBytes, 16), '\0');
    s[0] = 'R'; s[1] = 'I'; s[2] = 'F'; s[3] = 'F';
    const std::uint32_t riffLen = static_cast<std::uint32_t> (s.size() - 8);
    s[4] = static_cast<char> (riffLen & 0xFFu);
    s[5] = static_cast<char> ((riffLen >> 8) & 0xFFu);
    s[6] = static_cast<char> ((riffLen >> 16) & 0xFFu);
    s[7] = static_cast<char> ((riffLen >> 24) & 0xFFu);
    s[8] = 'W'; s[9] = 'A'; s[10] = 'V'; s[11] = 'E';
    return s;
}

} // namespace bl::test
