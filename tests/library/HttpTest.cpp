#include "library/Http.h"
#include "LocalHttpServer.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

using namespace bl;
using namespace bl::test;

namespace
{

struct TempDir
{
    std::filesystem::path path;
    explicit TempDir (const std::string& tag)
    {
        static std::atomic<int> counter { 0 };
        path = std::filesystem::temp_directory_path()
               / ("barline_http_test_" + tag + "_" + std::to_string (++counter));
        std::error_code ec;
        std::filesystem::remove_all (path, ec);
        std::filesystem::create_directories (path, ec);
    }
    ~TempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all (path, ec);
    }
};

std::string readAllFile (const std::filesystem::path& p)
{
    std::ifstream in (p, std::ios::binary);
    return { std::istreambuf_iterator<char> (in), std::istreambuf_iterator<char>() };
}

HttpSettings directSettings (int retries = 1)
{
    HttpSettings s;
    s.proxy = "direct";
    s.connectTimeoutMs = 3000;
    s.idleTimeoutMs = 5000;
    s.retries = retries;
    return s;
}

} // namespace

TEST_CASE ("isAllowedUrl enforces https except loopback")
{
    CHECK (isAllowedUrl ("https://example.com/a.sf2"));
    CHECK (isAllowedUrl ("https://raw.githubusercontent.com/repo/commit/a%20b.sfz"));
    CHECK (isAllowedUrl ("http://127.0.0.1:8080/test"));
    CHECK (isAllowedUrl ("http://localhost:1234/test"));
    CHECK (isAllowedUrl ("http://[::1]:1234/test"));

    CHECK_FALSE (isAllowedUrl ("http://example.com/a.sf2"));
    CHECK_FALSE (isAllowedUrl ("http://127.0.0.1.evil.com/a.sf2"));
    CHECK_FALSE (isAllowedUrl ("http://localhost.evil.com/a.sf2"));
    CHECK_FALSE (isAllowedUrl ("http://localhost\\@evil.com/a.sf2"));
    CHECK_FALSE (isAllowedUrl ("https://user:pass@example.com/a.sf2"));
    CHECK_FALSE (isAllowedUrl ("file:///C:/Windows/win.ini"));
    CHECK_FALSE (isAllowedUrl ("ftp://example.com/a.sf2"));
    CHECK_FALSE (isAllowedUrl ("javascript:alert(1)"));
    CHECK_FALSE (isAllowedUrl (""));
}

TEST_CASE ("User-Agent is fixed without user info")
{
    LocalHttpServer srv;
    srv.route ("/ua", [] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 200, "OK", { { "Content-Type", "text/plain" } }, "ok");
    });

    Http http (directSettings (0));
    const auto resp = http.get (srv.url ("/ua"));
    REQUIRE (resp.status == 200);
    REQUIRE (resp.body == "ok");

    const auto reqs = srv.requests();
    REQUIRE (reqs.size() == 1);
    CHECK (reqs[0].header ("user-agent") == "Barline/0.1.0");
}

TEST_CASE ("disconnect resumes without re-downloading existing bytes")
{
    LocalHttpServer srv;
    const std::string payload = makeValidSf2Bytes (20000);
    std::atomic<int> hits { 0 };
    std::atomic<std::int64_t> bytesSent { 0 };

    srv.route ("/file.sf2", [&] (const HttpRequest& req, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        const int n = ++hits;
        std::int64_t start = 0;
        const bool hasRange = parseRangeStart (req.header ("range"), start)
                              && req.header ("if-range") == "\"v1\"";

        if (n == 1)
        {
            const std::size_t part = 6000;
            std::ostringstream oss;
            oss << "HTTP/1.1 200 OK\r\n"
                << "ETag: \"v1\"\r\n"
                << "Accept-Ranges: bytes\r\n"
                << "Content-Length: " << payload.size() << "\r\n"
                << "Connection: close\r\n\r\n";
            const std::string head = oss.str();
            writeAll (sock, head.data(), head.size());
            writeAll (sock, payload.data(), part);
            bytesSent += static_cast<std::int64_t> (part);
            return;
        }

        REQUIRE (hasRange);
        REQUIRE (start == 6000);
        const std::string rest = payload.substr (static_cast<std::size_t> (start));
        std::ostringstream oss;
        oss << "HTTP/1.1 206 Partial Content\r\n"
            << "ETag: \"v1\"\r\n"
            << "Content-Range: bytes " << start << "-" << (payload.size() - 1) << "/" << payload.size() << "\r\n"
            << "Content-Length: " << rest.size() << "\r\n"
            << "Connection: close\r\n\r\n";
        const std::string head = oss.str();
        writeAll (sock, head.data(), head.size());
        writeAll (sock, rest.data(), rest.size());
        bytesSent += static_cast<std::int64_t> (rest.size());
    });

    TempDir tmp ("resume");
    const auto target = tmp.path / "out.sf2";
    const auto meta = tmp.path / "out.sf2.meta";

    // First call with retries=0 simulates a mid-download drop and leaves partial + .meta.
    Http noRetry (directSettings (0));
    REQUIRE_THROWS_AS (noRetry.download (srv.url ("/file.sf2"), target, 1024 * 1024, nullptr, nullptr), HttpError);
    REQUIRE (std::filesystem::exists (target));
    REQUIRE (std::filesystem::exists (meta));
    REQUIRE (std::filesystem::file_size (target) == 6000);

    // Second call continues from byte 6000 using Range + If-Range.
    Http http (directSettings (0));
    http.download (srv.url ("/file.sf2"), target, 1024 * 1024, nullptr, nullptr);
    CHECK (readAllFile (target) == payload);
    CHECK_FALSE (std::filesystem::exists (meta));
    CHECK (bytesSent.load() == static_cast<std::int64_t> (payload.size()));
}

TEST_CASE ("ETag change and unsupported Range restart cleanly")
{
    LocalHttpServer srv;
    const std::string oldData = makeValidSf2Bytes (8000);
    std::string newData = makeValidSf2Bytes (9000);
    newData[50] = 'X';
    std::atomic<int> hits { 0 };

    srv.route ("/etag.sf2", [&] (const HttpRequest& req, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        if (++hits == 1)
        {
            std::ostringstream oss;
            oss << "HTTP/1.1 200 OK\r\nETag: \"v1\"\r\nContent-Length: " << oldData.size() << "\r\nConnection: close\r\n\r\n";
            const auto h = oss.str();
            writeAll (sock, h.data(), h.size());
            writeAll (sock, oldData.data(), 3000);
            return;
        }
        CHECK (req.header ("if-range") == "\"v1\"");
        sendResponse (sock, 200, "OK", { { "ETag", "\"v2\"" } }, newData);
    });

    srv.route ("/norang.sf2", [&] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 200, "OK", { { "ETag", "\"v1\"" } }, newData);
    });

    TempDir tmp ("etag");
    Http http (directSettings (0));
    const auto target = tmp.path / "a.sf2";
    REQUIRE_THROWS_AS (http.download (srv.url ("/etag.sf2"), target, 1024 * 1024, nullptr, nullptr), HttpError);
    REQUIRE (std::filesystem::file_size (target) == 3000);

    http.download (srv.url ("/etag.sf2"), target, 1024 * 1024, nullptr, nullptr);
    CHECK (readAllFile (target) == newData);

    // Buggy server replying 206 with a mismatched ETag must restart from byte 0.
    std::atomic<int> badHits { 0 };
    srv.route ("/bad206.sf2", [&] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        const int n = ++badHits;
        if (n == 1)
        {
            std::ostringstream oss;
            oss << "HTTP/1.1 200 OK\r\nETag: \"a\"\r\nContent-Length: " << oldData.size() << "\r\nConnection: close\r\n\r\n";
            const auto h = oss.str();
            writeAll (sock, h.data(), h.size());
            writeAll (sock, oldData.data(), 2000);
        }
        else if (n == 2)
        {
            const std::string tail = newData.substr (2000);
            sendResponse (sock, 206, "Partial Content",
                          { { "ETag", "\"b\"" }, { "Content-Range", "bytes 2000-8999/9000" } }, tail);
        }
        else
        {
            sendResponse (sock, 200, "OK", { { "ETag", "\"b\"" } }, newData);
        }
    });

    const auto badTarget = tmp.path / "b.sf2";
    REQUIRE_THROWS_AS (http.download (srv.url ("/bad206.sf2"), badTarget, 1024 * 1024, nullptr, nullptr), HttpError);
    http.download (srv.url ("/bad206.sf2"), badTarget, 1024 * 1024, nullptr, nullptr);
    CHECK (readAllFile (badTarget) == newData);
}

TEST_CASE ("redirects enforce rules and handle loops")
{
    LocalHttpServer srv;

    srv.route ("/same", [] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 302, "Found", { { "Location", "/final" } }, "");
    });
    srv.route ("/cross", [&] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 307, "Temporary Redirect", { { "Location", srv.localhostUrl ("/final") } }, "");
    });
    srv.route ("/final", [] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 200, "OK", {}, "reached");
    });
    srv.route ("/evil", [] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 302, "Found", { { "Location", "http://example.com/steal" } }, "");
    });
    srv.route ("/file", [] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 302, "Found", { { "Location", "file:///C:/Windows/win.ini" } }, "");
    });
    srv.route ("/loop1", [] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 302, "Found", { { "Location", "/loop2" } }, "");
    });
    srv.route ("/loop2", [] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 302, "Found", { { "Location", "/loop1" } }, "");
    });
    for (int i = 0; i < 7; ++i)
    {
        srv.route ("/hop" + std::to_string (i), [i] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
        {
            sendResponse (sock, 302, "Found", { { "Location", "/hop" + std::to_string (i + 1) } }, "");
        });
    }
    srv.route ("/hop7", [] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 200, "OK", {}, "too far");
    });

    Http http (directSettings (0));
    CHECK (http.get (srv.url ("/same")).body == "reached");
    CHECK (http.get (srv.url ("/cross")).body == "reached");

    for (const char* bad : { "/evil", "/file", "/loop1", "/hop0" })
    {
        try
        {
            (void) http.get (srv.url (bad));
            FAIL (std::string ("expected redirect failure for ") + bad);
        }
        catch (const HttpError& e)
        {
            CHECK (e.kind == HttpError::Kind::Redirect);
        }
    }
}

TEST_CASE ("HTTP error statuses, Retry-After, and 500 recovery")
{
    LocalHttpServer srv;
    std::atomic<int> hits429 { 0 };
    std::atomic<int> hits500 { 0 };

    srv.route ("/404", [] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 404, "Not Found", {}, "missing");
    });
    srv.route ("/429", [&] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        if (++hits429 == 1)
            sendResponse (sock, 429, "Too Many Requests", { { "Retry-After", "0" } }, "slow down");
        else
            sendResponse (sock, 200, "OK", {}, "recovered-429");
    });
    srv.route ("/500", [&] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        if (++hits500 == 1)
            sendResponse (sock, 500, "Internal Server Error", {}, "oops");
        else
            sendResponse (sock, 200, "OK", {}, "recovered-500");
    });

    TempDir tmp ("status");
    Http http (directSettings (2));

    try
    {
        http.download (srv.url ("/404"), tmp.path / "x.sf2", 1024, nullptr, nullptr);
        FAIL ("expected 404 failure");
    }
    catch (const HttpError& e)
    {
        CHECK (e.kind == HttpError::Kind::Status);
        CHECK (e.statusCode == 404);
    }

    CHECK (http.get (srv.url ("/429")).body == "recovered-429");
    CHECK (hits429.load() == 2);

    CHECK (http.get (srv.url ("/500")).body == "recovered-500");
    CHECK (hits500.load() == 2);
}

TEST_CASE ("content length mismatch, infinite response, and slow cancel")
{
    LocalHttpServer srv;
    srv.route ("/short", [] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        const std::string h = "HTTP/1.1 200 OK\r\nContent-Length: 500\r\nConnection: close\r\n\r\nabcde";
        writeAll (sock, h.data(), h.size());
    });
    srv.route ("/overlong", [] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        const std::string h = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\n0123456789";
        writeAll (sock, h.data(), h.size());
    });
    srv.route ("/infinite", [] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>& stop)
    {
        const std::string h = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nConnection: close\r\n\r\n";
        if (! writeAll (sock, h.data(), h.size(), &stop))
            return;
        const std::string chunk (8192, 'A');
        while (writeAll (sock, chunk.data(), chunk.size(), &stop))
        {
        }
    });
    srv.route ("/slow", [] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>& stop)
    {
        const std::string h = "HTTP/1.1 200 OK\r\nContent-Length: 1000000\r\nConnection: close\r\n\r\n";
        if (! writeAll (sock, h.data(), h.size(), &stop))
            return;
        std::string chunk (64, 'S');
        for (int i = 0; i < 200 && ! stop.load(); ++i)
        {
            if (! writeAll (sock, chunk.data(), chunk.size(), &stop))
                return;
            std::this_thread::sleep_for (std::chrono::milliseconds (50));
        }
    });

    TempDir tmp ("limits");
    Http http (directSettings (0));

    REQUIRE_THROWS_AS (http.download (srv.url ("/short"), tmp.path / "s.bin", 1024, nullptr, nullptr), HttpError);

    // The message ends where Content-Length says; whatever follows on the connection is not part of the file.
    http.download (srv.url ("/overlong"), tmp.path / "o.bin", 1024, nullptr, nullptr);
    CHECK (std::filesystem::file_size (tmp.path / "o.bin") == 5);

    try
    {
        (void) http.get (srv.url ("/infinite"), 4096);
        FAIL ("expected TooLarge for infinite get");
    }
    catch (const HttpError& e)
    {
        CHECK (e.kind == HttpError::Kind::TooLarge);
    }

    try
    {
        http.download (srv.url ("/infinite"), tmp.path / "inf.bin", 4096, nullptr, nullptr);
        FAIL ("expected TooLarge for infinite download");
    }
    catch (const HttpError& e)
    {
        CHECK (e.kind == HttpError::Kind::TooLarge);
        CHECK_FALSE (std::filesystem::exists (tmp.path / "inf.bin"));
    }

    std::atomic<bool> cancel { false };
    std::thread canceller ([&]
    {
        std::this_thread::sleep_for (std::chrono::milliseconds (150));
        cancel.store (true, std::memory_order_relaxed);
    });
    const auto t0 = std::chrono::steady_clock::now();
    try
    {
        http.download (srv.url ("/slow"), tmp.path / "slow.bin", 2 * 1024 * 1024, nullptr, &cancel);
        FAIL ("expected cancellation");
    }
    catch (const HttpError& e)
    {
        CHECK (e.kind == HttpError::Kind::Cancelled);
    }
    canceller.join();
    CHECK (std::chrono::steady_clock::now() - t0 < std::chrono::seconds (2));
}

TEST_CASE ("dead explicit proxy reports actionable Chinese error")
{
    // Pick an unused port by binding then closing a socket.
    int deadPort = 0;
    {
        juce::StreamingSocket probe;
        probe.createListener (0, "127.0.0.1");
        deadPort = probe.getBoundPort();
        probe.close();
    }

    HttpSettings s;
    s.proxy = "http://127.0.0.1:" + std::to_string (deadPort);
    s.connectTimeoutMs = 1500;
    s.idleTimeoutMs = 1500;
    s.retries = 0;

    Http http (s);
    try
    {
        (void) http.get ("http://127.0.0.1:" + std::to_string (deadPort) + "/test");
        FAIL ("expected proxy failure");
    }
    catch (const HttpError& e)
    {
        CHECK (e.kind == HttpError::Kind::Proxy);
        CHECK (std::string (e.what()).find (std::to_string (deadPort)) != std::string::npos);
    }
}
