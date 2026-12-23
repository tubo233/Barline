#include "agent/AgentUtil.h"
#include "agent/Backend.h"
#include "agent/Cli.h"
#include "agent/Ipc.h"
#include "agent/Mcp.h"
#include "core/Midi.h"
#include "core/Ops.h"
#include "core/Paths.h"
#include "core/ProjectFile.h"
#include "core/Session.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
 #include <windows.h>
 #include <aclapi.h>
 #pragma comment(lib, "advapi32.lib")
#endif

using namespace bl;

namespace
{

std::string uniquePipeName (const std::string& tag)
{
    static std::atomic<std::uint64_t> seq { 0 };
    std::random_device rd;
    const auto r = (static_cast<std::uint64_t> (rd()) << 32) ^ static_cast<std::uint64_t> (rd());
    return "\\\\.\\pipe\\barline-test-" + tag + "-" + std::to_string (GetCurrentProcessId()) + "-"
         + std::to_string (++seq) + "-" + std::to_string (r);
}

struct TempDir
{
    std::filesystem::path path;

    explicit TempDir (const std::string& tag)
    {
        std::random_device rd;
        path = std::filesystem::temp_directory_path()
             / ("barline_agent_test_" + tag + "_" + std::to_string (GetCurrentProcessId()) + "_" + std::to_string (rd()));
        std::filesystem::create_directories (path);
    }

    ~TempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all (path, ec);
    }
};

struct ScopedEnvVar
{
    std::wstring name;
    std::wstring oldVal;
    bool hadOld = false;

    ScopedEnvVar (const std::string& n, const std::string& val)
        : name (agent::utf8ToWide (n))
    {
        const DWORD len = GetEnvironmentVariableW (name.c_str(), nullptr, 0);
        if (len > 0)
        {
            oldVal.resize (len);
            GetEnvironmentVariableW (name.c_str(), oldVal.data(), len);
            if (! oldVal.empty() && oldVal.back() == L'\0')
                oldVal.pop_back();
            hadOld = true;
        }
        SetEnvironmentVariableW (name.c_str(), agent::utf8ToWide (val).c_str());
    }

    ~ScopedEnvVar()
    {
        SetEnvironmentVariableW (name.c_str(), hadOld ? oldVal.c_str() : nullptr);
    }
};

// Synchronized in-memory byte queue stream for interactive MCP tests.
class QueueStreambuf final : public std::streambuf
{
public:
    void push (const std::string& s)
    {
        {
            std::lock_guard<std::mutex> lk (mu_);
            for (char c : s)
                data_.push_back (c);
        }
        cv_.notify_all();
    }

    void close()
    {
        {
            std::lock_guard<std::mutex> lk (mu_);
            closed_ = true;
        }
        cv_.notify_all();
    }

    std::string readLine()
    {
        std::unique_lock<std::mutex> lk (mu_);
        std::string line;
        for (;;)
        {
            cv_.wait (lk, [&] { return ! data_.empty() || closed_; });
            if (data_.empty() && closed_)
                return line;
            const char c = data_.front();
            data_.pop_front();
            if (c == '\n')
                return line;
            line.push_back (c);
        }
    }

    bool waitHasLine (int timeoutMs)
    {
        std::unique_lock<std::mutex> lk (mu_);
        return cv_.wait_for (lk, std::chrono::milliseconds (timeoutMs), [&]
        {
            for (char c : data_)
                if (c == '\n')
                    return true;
            return false;
        });
    }

protected:
    int_type underflow() override
    {
        std::unique_lock<std::mutex> lk (mu_);
        cv_.wait (lk, [&] { return ! data_.empty() || closed_; });
        if (data_.empty())
            return traits_type::eof();
        ch_ = data_.front();
        data_.pop_front();
        setg (&ch_, &ch_, &ch_ + 1);
        return traits_type::to_int_type (ch_);
    }

    int_type overflow (int_type c) override
    {
        if (traits_type::eq_int_type (c, traits_type::eof()))
            return traits_type::not_eof (c);
        {
            std::lock_guard<std::mutex> lk (mu_);
            data_.push_back (traits_type::to_char_type (c));
        }
        cv_.notify_all();
        return c;
    }

    std::streamsize xsputn (const char* s, std::streamsize n) override
    {
        {
            std::lock_guard<std::mutex> lk (mu_);
            for (std::streamsize i = 0; i < n; ++i)
                data_.push_back (s[i]);
        }
        cv_.notify_all();
        return n;
    }

private:
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<char> data_;
    bool closed_ = false;
    char ch_ = 0;
};

Json makeTestProject (const std::filesystem::path& file)
{
    auto p = std::make_shared<Project>();
    p->title = "测试工程";
    p->tempos = { { 0, 120.0 } };
    p->timeSigs = { { 0, 4, 4 } };
    auto t = std::make_shared<Track>();
    t->id = 1;
    t->name = "钢琴";
    t->family = Family::Keys;
    t->arts.push_back ({ "默认", { "sf2:default", "0:0" }, 0, 0, -1 });
    t->notes.push_back ({ 2, 0, 480, 60, 96, 64, 0 });
    t->notes.push_back ({ 3, 480, 480, 64, 90, 64, 0 });
    p->tracks.push_back (t);
    p->nextId = 10;
    saveProject (*p, file);
    return projectToJson (*p);
}

void writeRawLe32 (HANDLE h, std::uint32_t v)
{
    std::uint8_t b[4] {
        static_cast<std::uint8_t> (v & 0xFFu),
        static_cast<std::uint8_t> ((v >> 8) & 0xFFu),
        static_cast<std::uint8_t> ((v >> 16) & 0xFFu),
        static_cast<std::uint8_t> ((v >> 24) & 0xFFu)
    };
    DWORD written = 0;
    WriteFile (h, b, 4, &written, nullptr);
}

bool readRawExact (HANDLE h, void* buf, DWORD len)
{
    auto* p = static_cast<std::uint8_t*> (buf);
    DWORD gotTotal = 0;
    while (gotTotal < len)
    {
        DWORD got = 0;
        if (! ReadFile (h, p + gotTotal, len - gotTotal, &got, nullptr) || got == 0)
            return false;
        gotTotal += got;
    }
    return true;
}

bool writeRawFrame (HANDLE h, const std::string& body)
{
    writeRawLe32 (h, static_cast<std::uint32_t> (body.size()));
    DWORD written = 0;
    return WriteFile (h, body.data(), static_cast<DWORD> (body.size()), &written, nullptr) != FALSE
        && written == body.size();
}

std::string readRawFrame (HANDLE h)
{
    std::uint8_t hdr[4] {};
    if (! readRawExact (h, hdr, 4))
        return {};
    const std::uint32_t len = static_cast<std::uint32_t> (hdr[0])
        | (static_cast<std::uint32_t> (hdr[1]) << 8)
        | (static_cast<std::uint32_t> (hdr[2]) << 16)
        | (static_cast<std::uint32_t> (hdr[3]) << 24);
    if (len == 0 || len > 64u * 1024u * 1024u)
        return {};
    std::string body (len, '\0');
    if (! readRawExact (h, body.data(), len))
        return {};
    return body;
}

struct SubprocessResult
{
    DWORD exitCode = 0;
    std::string out;
    std::string err;
};

SubprocessResult runProcess (const std::filesystem::path& exe,
                             const std::vector<std::string>& args,
                             const std::string& stdinData)
{
    auto quoteArg = [] (const std::wstring& a) -> std::wstring
    {
        if (a.find_first_of (L" \t\"") == std::wstring::npos && ! a.empty())
            return a;
        std::wstring q = L"\"";
        std::size_t backslashes = 0;
        for (wchar_t ch : a)
        {
            if (ch == L'\\') { ++backslashes; }
            else if (ch == L'"') { q.append (backslashes * 2 + 1, L'\\'); q.push_back (L'"'); backslashes = 0; }
            else { q.append (backslashes, L'\\'); backslashes = 0; q.push_back (ch); }
        }
        q.append (backslashes * 2, L'\\');
        q.push_back (L'"');
        return q;
    };

    std::wstring cmdLine = quoteArg (exe.wstring());
    for (const auto& a : args)
    {
        cmdLine.push_back (L' ');
        cmdLine += quoteArg (agent::utf8ToWide (a));
    }

    SECURITY_ATTRIBUTES sa { sizeof (SECURITY_ATTRIBUTES), nullptr, TRUE };
    HANDLE inR = nullptr, inW = nullptr;
    HANDLE outR = nullptr, outW = nullptr;
    HANDLE errR = nullptr, errW = nullptr;
    REQUIRE (CreatePipe (&inR, &inW, &sa, 0));
    REQUIRE (CreatePipe (&outR, &outW, &sa, 0));
    REQUIRE (CreatePipe (&errR, &errW, &sa, 0));
    SetHandleInformation (inW, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation (outR, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation (errR, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si {};
    si.cb = sizeof (si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = inR;
    si.hStdOutput = outW;
    si.hStdError = errW;

    PROCESS_INFORMATION pi {};
    const BOOL ok = CreateProcessW (exe.c_str(), cmdLine.data(), nullptr, nullptr, TRUE,
                                    CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle (inR);
    CloseHandle (outW);
    CloseHandle (errW);
    REQUIRE (ok);

    std::string outBuf, errBuf;
    std::thread outReader ([&]
    {
        char tmp[4096];
        DWORD got = 0;
        while (ReadFile (outR, tmp, sizeof (tmp), &got, nullptr) && got > 0)
            outBuf.append (tmp, got);
    });
    std::thread errReader ([&]
    {
        char tmp[4096];
        DWORD got = 0;
        while (ReadFile (errR, tmp, sizeof (tmp), &got, nullptr) && got > 0)
            errBuf.append (tmp, got);
    });

    if (! stdinData.empty())
    {
        std::size_t off = 0;
        while (off < stdinData.size())
        {
            DWORD wrote = 0;
            const DWORD chunk = static_cast<DWORD> (std::min<std::size_t> (stdinData.size() - off, 65536));
            if (! WriteFile (inW, stdinData.data() + off, chunk, &wrote, nullptr) || wrote == 0)
                break;
            off += wrote;
        }
    }
    CloseHandle (inW);

    WaitForSingleObject (pi.hProcess, 15000);
    SubprocessResult res;
    GetExitCodeProcess (pi.hProcess, &res.exitCode);
    CloseHandle (pi.hThread);
    CloseHandle (pi.hProcess);
    outReader.join();
    errReader.join();
    CloseHandle (outR);
    CloseHandle (errR);
    res.out = std::move (outBuf);
    res.err = std::move (errBuf);
    return res;
}

std::vector<Json> parseJsonLines (const std::string& text)
{
    std::vector<Json> out;
    std::size_t pos = 0;
    while (pos < text.size())
    {
        const auto nl = text.find ('\n', pos);
        const std::string line = nl == std::string::npos ? text.substr (pos) : text.substr (pos, nl - pos);
        if (! line.empty())
            out.push_back (Json::parse (line));
        if (nl == std::string::npos)
            break;
        pos = nl + 1;
    }
    return out;
}

bool isUserOnlyName (const std::string& name)
{
    return name == "set_agent_mode" || name == "accept_draft" || name == "discard_draft";
}

} // namespace

// ============================================================ IPC tests

TEST_CASE ("IPC round-trip, Chinese UTF-8, 20 MB message, and exclusive pipe ownership")
{
    const std::string pipe = uniquePipeName ("basic");
    IpcServer server (pipe, [] (const std::string& client, const std::string& op, const Json& args) -> Json
    {
        if (op == "echo")
            return { { "ok", true }, { "client", client }, { "args", args } };
        return { { "ok", false }, { "error", "未知：" + op } };
    });

    // FILE_FLAG_FIRST_PIPE_INSTANCE must prevent a second server from claiming the same pipe name.
    CHECK_THROWS_AS (IpcServer (pipe, [] (const std::string&, const std::string&, const Json&) { return Json { { "ok", true } }; }),
                     EditError);

    auto client = IpcClient::connect (pipe);
    REQUIRE (client != nullptr);

    // Chinese UTF-8 round-trip
    const Json r1 = client->call ("助手甲", "echo", { { "title", "春江花月夜" }, { "note", "笛子@轮指" } });
    REQUIRE (r1["ok"] == true);
    CHECK (r1["client"] == "助手甲");
    CHECK (r1["args"]["title"] == "春江花月夜");
    CHECK (r1["args"]["note"] == "笛子@轮指");

    // 20 MB message round-trip
    const std::string big (20u * 1024u * 1024u, 'A');
    const Json r2 = client->call ("big-test", "echo", { { "payload", big } });
    REQUIRE (r2["ok"] == true);
    CHECK (r2["args"]["payload"].get_ref<const std::string&>().size() == big.size());
    CHECK (r2["args"]["payload"].get_ref<const std::string&>() == big);

    client.reset();
    for (int i = 0; i < 50 && server.connections() > 0; ++i)
        std::this_thread::sleep_for (std::chrono::milliseconds (10));
    CHECK (server.connections() == 0);
}

TEST_CASE ("IPC explicit DACL allows only current user and SYSTEM")
{
    const std::string pipe = uniquePipeName ("dacl");
    IpcServer server (pipe, [] (const std::string&, const std::string&, const Json&) -> Json
    {
        return { { "ok", true } };
    });

    const std::wstring wpipe = agent::utf8ToWide (pipe);
    HANDLE hPipe = CreateFileW (wpipe.c_str(), GENERIC_READ | READ_CONTROL, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE (hPipe != INVALID_HANDLE_VALUE);

    PSECURITY_DESCRIPTOR sd = nullptr;
    PACL dacl = nullptr;
    const DWORD status = GetSecurityInfo (hPipe, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION,
                                          nullptr, nullptr, &dacl, nullptr, &sd);
    REQUIRE (status == ERROR_SUCCESS);
    REQUIRE (sd != nullptr);

    BOOL present = FALSE;
    BOOL defaulted = TRUE;
    PACL gotDacl = nullptr;
    REQUIRE (GetSecurityDescriptorDacl (sd, &present, &gotDacl, &defaulted));
    CHECK (present == TRUE);
    CHECK (defaulted == FALSE);
    REQUIRE (gotDacl != nullptr);

    HANDLE tok = nullptr;
    REQUIRE (OpenProcessToken (GetCurrentProcess(), TOKEN_QUERY, &tok));
    DWORD need = 0;
    GetTokenInformation (tok, TokenUser, nullptr, 0, &need);
    std::vector<std::uint8_t> userBuf (need);
    REQUIRE (GetTokenInformation (tok, TokenUser, userBuf.data(), need, &need));
    CloseHandle (tok);
    PSID curUserSid = reinterpret_cast<TOKEN_USER*> (userBuf.data())->User.Sid;

    std::uint8_t sysSidBuf[SECURITY_MAX_SID_SIZE] {};
    DWORD sysSize = sizeof (sysSidBuf);
    REQUIRE (CreateWellKnownSid (WinLocalSystemSid, nullptr, sysSidBuf, &sysSize));

    ACL_SIZE_INFORMATION info {};
    REQUIRE (GetAclInformation (gotDacl, &info, sizeof (info), AclSizeInformation));
    CHECK (info.AceCount == 2);

    bool sawUser = false;
    bool sawSystem = false;
    for (DWORD i = 0; i < info.AceCount; ++i)
    {
        void* rawAce = nullptr;
        REQUIRE (GetAce (gotDacl, i, &rawAce));
        auto* hdr = static_cast<PACE_HEADER> (rawAce);
        REQUIRE (hdr->AceType == ACCESS_ALLOWED_ACE_TYPE);
        PSID aceSid = &static_cast<ACCESS_ALLOWED_ACE*> (rawAce)->SidStart;
        if (EqualSid (aceSid, curUserSid))
            sawUser = true;
        else if (EqualSid (aceSid, sysSidBuf))
            sawSystem = true;
        else
            FAIL ("Unexpected SID in pipe DACL");
    }
    CHECK (sawUser);
    CHECK (sawSystem);

    LocalFree (sd);
    CloseHandle (hPipe);
}

TEST_CASE ("IPC 16 concurrent clients x 200 requests")
{
    const std::string pipe = uniquePipeName ("conc");
    std::atomic<int> handled { 0 };
    IpcServer server (pipe, [&] (const std::string& client, const std::string& op, const Json& args) -> Json
    {
        handled.fetch_add (1);
        return { { "ok", true }, { "c", client }, { "op", op }, { "n", args["n"] } };
    });

    constexpr int kClients = 16;
    constexpr int kCalls = 200;
    std::atomic<bool> failed { false };
    std::vector<std::thread> threads;
    threads.reserve (kClients);

    for (int ci = 0; ci < kClients; ++ci)
    {
        threads.emplace_back ([&, ci]
        {
            auto c = IpcClient::connect (pipe, 5000);
            if (! c)
            {
                failed.store (true);
                return;
            }
            const std::string cname = "client-" + std::to_string (ci);
            for (int k = 0; k < kCalls; ++k)
            {
                try
                {
                    const Json r = c->call (cname, "ping", { { "n", k } });
                    if (r.value ("ok", false) != true || r.value ("c", "") != cname || r.value ("n", -1) != k)
                    {
                        failed.store (true);
                        return;
                    }
                }
                catch (...)
                {
                    failed.store (true);
                    return;
                }
            }
        });
    }
    for (auto& t : threads)
        t.join();

    CHECK_FALSE (failed.load());
    CHECK (handled.load() == kClients * kCalls);
    for (int i = 0; i < 50 && server.connections() > 0; ++i)
        std::this_thread::sleep_for (std::chrono::milliseconds (10));
    CHECK (server.connections() == 0);
}

TEST_CASE ("IPC handles oversized header, bad JSON, deep JSON, and client drop")
{
    const std::string pipe = uniquePipeName ("bad");
    IpcServer server (pipe, [] (const std::string&, const std::string& op, const Json&) -> Json
    {
        return { { "ok", true }, { "op", op } };
    });

    const std::wstring wpipe = agent::utf8ToWide (pipe);

    // Oversized length header (100 MB) must be rejected without crashing or allocating.
    {
        HANDLE h = CreateFileW (wpipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        REQUIRE (h != INVALID_HANDLE_VALUE);
        writeRawLe32 (h, 100u * 1024u * 1024u);
        std::uint8_t dummy = 0;
        DWORD got = 0;
        CHECK_FALSE ((ReadFile (h, &dummy, 1, &got, nullptr) && got > 0));
        CloseHandle (h);
    }

    // Zero length header rejected.
    {
        HANDLE h = CreateFileW (wpipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        REQUIRE (h != INVALID_HANDLE_VALUE);
        writeRawLe32 (h, 0);
        std::uint8_t dummy = 0;
        DWORD got = 0;
        CHECK_FALSE ((ReadFile (h, &dummy, 1, &got, nullptr) && got > 0));
        CloseHandle (h);
    }

    // Bad JSON and depth > 64 return ok:false error responses.
    {
        HANDLE h = CreateFileW (wpipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        REQUIRE (h != INVALID_HANDLE_VALUE);
        REQUIRE (writeRawFrame (h, "{not json"));
        const Json badResp = Json::parse (readRawFrame (h));
        CHECK (badResp["result"]["ok"] == false);

        std::string deep;
        deep.append (70, '[');
        deep.append (70, ']');
        REQUIRE (writeRawFrame (h, "{\"id\":2,\"op\":\"x\",\"args\":{\"d\":" + deep + "}}"));
        const Json deepResp = Json::parse (readRawFrame (h));
        CHECK (deepResp["result"]["ok"] == false);

        // Client disconnects mid-frame (declares 100 bytes, sends 4, closes).
        writeRawLe32 (h, 100);
        DWORD w = 0;
        WriteFile (h, "abcd", 4, &w, nullptr);
        CloseHandle (h);
    }

    // Server must still serve healthy clients afterward.
    auto okClient = IpcClient::connect (pipe);
    REQUIRE (okClient != nullptr);
    const Json okResp = okClient->call ("ok", "still_alive", Json::object());
    CHECK (okResp["ok"] == true);
    CHECK (okResp["op"] == "still_alive");
}

TEST_CASE ("IPC server destruction while handler waits on caller thread does not deadlock")
{
    const std::string pipe = uniquePipeName ("dtor");
    std::mutex mu;
    std::condition_variable cv;
    bool entered = false;
    bool release = false;

    auto server = std::make_unique<IpcServer> (pipe, [&] (const std::string&, const std::string&, const Json&) -> Json
    {
        {
            std::lock_guard<std::mutex> lk (mu);
            entered = true;
        }
        cv.notify_all();
        std::unique_lock<std::mutex> lk (mu);
        cv.wait (lk, [&] { return release; });
        return { { "ok", true } };
    });

    std::atomic<bool> clientThrew { false };
    std::thread clientThread ([&]
    {
        auto c = IpcClient::connect (pipe);
        if (! c)
            return;
        try
        {
            (void) c->call ("x", "block", Json::object());
        }
        catch (const EditError&)
        {
            clientThrew.store (true);
        }
    });

    {
        std::unique_lock<std::mutex> lk (mu);
        REQUIRE (cv.wait_for (lk, std::chrono::seconds (3), [&] { return entered; }));
    }

    const auto t0 = std::chrono::steady_clock::now();
    server.reset(); // caller thread destroys server while handler is blocked waiting on `release`
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds> (
        std::chrono::steady_clock::now() - t0).count();

    clientThread.join();
    {
        std::lock_guard<std::mutex> lk (mu);
        release = true;
    }
    cv.notify_all();
    std::this_thread::sleep_for (std::chrono::milliseconds (30));

    CHECK (clientThrew.load());
    CHECK (elapsedMs < 5000);
}

TEST_CASE ("liveBackend reconnects once when server restarts")
{
    const std::string pipe = uniquePipeName ("restart");
    auto s1 = std::make_unique<IpcServer> (pipe, [] (const std::string&, const std::string&, const Json&) -> Json
    {
        return { { "ok", true }, { "gen", 1 } };
    });

    auto backend = liveBackend ("reconn", pipe);
    CHECK (backend->live());
    CHECK (backend->describe() == "正在运行的 Barline");
    CHECK (backend->call ("ping", Json::object())["gen"] == 1);

    s1.reset();
    auto s2 = std::make_unique<IpcServer> (pipe, [] (const std::string&, const std::string&, const Json&) -> Json
    {
        return { { "ok", true }, { "gen", 2 } };
    });
    const Json r2 = backend->call ("ping", Json::object());
    CHECK (r2["ok"] == true);
    CHECK (r2["gen"] == 2);
}

// ============================================================ MCP tests

TEST_CASE ("MCP protocol script: versions, errors, schemas, tools/call, resources, and notifications")
{
    TempDir dir ("mcp");
    const auto guideFile = dir.path / "AGENT.md";
    {
        std::ofstream f (guideFile, std::ios::binary);
        f << "# 测试指南\n";
    }

    std::atomic<int> connectCount { 0 };
    std::atomic<bool> failUnreachableOnce { false };
    std::string seenClient;

    struct StubBackend final : public Backend
    {
        std::atomic<bool>& failFlag;
        explicit StubBackend (std::atomic<bool>& f) : failFlag (f) {}
        Json call (const std::string& op, const Json& args) override
        {
            if (failFlag.exchange (false))
                return { { "ok", false }, { "error", "断线" }, { "code", "unreachable" } };
            if (op == "get_overview")
                return { { "ok", true }, { "title", "测试" }, { "revision", 1 }, { "bars", 4 } };
            if (op == "get_notes")
                return { { "ok", true }, { "track_id", 1 }, { "track_name", "钢琴" }, { "text", "1:1 C4 1 v96\n1:2 E4 1\n" } };
            if (op == "screenshot")
                return { { "ok", true }, { "view", args.value ("view", "window") }, { "png_base64", "AAAA" }, { "mime_type", "image/png" } };
            if (op == "render_preview")
                return { { "ok", true }, { "path", "D:/p.wav" }, { "lufs", -14.2 }, { "true_peak", -1.1 } };
            if (op == "write_notes")
                return { { "ok", false }, { "error", "找不到轨道 \"不存在\"" } };
            return { { "ok", true }, { "op", op } };
        }
        std::string describe() const override { return "stub"; }
        bool live() const override { return false; }
    };

    McpOptions opts;
    opts.guide = guideFile;
    opts.connect = [&] (const std::string& client) -> std::unique_ptr<Backend>
    {
        connectCount.fetch_add (1);
        seenClient = client;
        return std::make_unique<StubBackend> (failUnreachableOnce);
    };

    std::ostringstream script;
    // Supported versions + unsupported version
    script << R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","clientInfo":{"name":"claude-test"}}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":2,"method":"initialize","params":{"protocolVersion":"2025-03-26"}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":3,"method":"initialize","params":{"protocolVersion":"2025-06-18"}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":4,"method":"initialize","params":{"protocolVersion":"2099-01-01"}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":5,"method":"initialize","params":{"protocolVersion":"2025-11-25"}})" << '\n';
    // Notifications (must produce NO output)
    script << R"({"jsonrpc":"2.0","method":"notifications/initialized"})" << '\n';
    script << R"({"jsonrpc":"2.0","method":"notifications/unknown","params":{"a":1}})" << '\n';
    // Unknown method, batch, malformed
    script << R"({"jsonrpc":"2.0","id":6,"method":"no_such/method"})" << '\n';
    script << R"([{"jsonrpc":"2.0","id":7,"method":"ping"}])" << '\n';
    script << R"({broken json)" << '\n';
    script << R"({"jsonrpc":"1.0","id":8,"method":"ping"})" << '\n';
    // tools/list
    script << R"({"jsonrpc":"2.0","id":9,"method":"tools/list"})" << '\n';
    // First tool call connects lazily
    script << R"({"jsonrpc":"2.0","id":10,"method":"tools/call","params":{"name":"get_overview","arguments":{}}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"get_notes","arguments":{"track":1,"from_bar":1,"to_bar":2}}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":12,"method":"tools/call","params":{"name":"screenshot","arguments":{"view":"timeline"}}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":13,"method":"tools/call","params":{"name":"render_preview","arguments":{"from_bar":1,"to_bar":4}}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":14,"method":"tools/call","params":{"name":"write_notes","arguments":{"track":"不存在","text":"1:1 C4 1","mode":"add"}}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":15,"method":"tools/call","params":{"name":"accept_draft","arguments":{}}})" << '\n';
    // Resources
    script << R"({"jsonrpc":"2.0","id":16,"method":"resources/list"})" << '\n';
    script << R"({"jsonrpc":"2.0","id":17,"method":"resources/read","params":{"uri":"barline://guide"}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":18,"method":"resources/read","params":{"uri":"barline://project/overview"}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":19,"method":"resources/read","params":{"uri":"barline://nope"}})" << '\n';

    std::istringstream in (script.str());
    std::ostringstream out;
    CHECK (runMcpServer (in, out, opts) == 0);

    const std::string rawOut = out.str();
    CHECK (rawOut.find ('\r') == std::string::npos); // LF only
    const auto msgs = parseJsonLines (rawOut);

    std::map<int, Json> byId;
    int nullIdCount = 0;
    for (const auto& m : msgs)
    {
        if (m["id"].is_null())
            ++nullIdCount;
        else
            byId[m["id"].get<int>()] = m;
    }

    CHECK (nullIdCount == 2); // batch + broken json
    CHECK (byId[1]["result"]["protocolVersion"] == "2024-11-05");
    CHECK (byId[2]["result"]["protocolVersion"] == "2025-03-26");
    CHECK (byId[3]["result"]["protocolVersion"] == "2025-06-18");
    CHECK (byId[4]["result"]["protocolVersion"] == "2025-11-25");
    CHECK (byId[5]["result"]["protocolVersion"] == "2025-11-25");
    const std::string instr = byId[5]["result"]["instructions"].get<std::string>();
    CHECK (! instr.empty());
    CHECK (instr.size() <= 2000);

    CHECK (byId[6]["error"]["code"] == -32601);
    CHECK (byId[8]["error"]["code"] == -32600);

    // tools/list validation: 43 tools, valid schema, English descriptions, no userOnly
    const auto& tools = byId[9]["result"]["tools"];
    CHECK (tools.size() == allOps().size() - 3);
    for (const auto& t : tools)
    {
        const std::string name = t["name"].get<std::string>();
        CHECK_FALSE (isUserOnlyName (name));
        const std::string desc = t["description"].get<std::string>();
        CHECK (! desc.empty());
        // Verify tool description contains ASCII English text rather than untranslated Chinese.
        bool hasAsciiLetter = false;
        for (unsigned char ch : desc)
            if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'))
                hasAsciiLetter = true;
        CHECK (hasAsciiLetter);
        CHECK (t["inputSchema"]["type"] == "object");
        CHECK (t["inputSchema"]["additionalProperties"] == false);
        CHECK (t["inputSchema"].contains ("properties"));
        CHECK (t["annotations"]["openWorldHint"] == false);
    }

    // tools/call results (negotiated version is 2025-11-25 >= 2025-06-18)
    CHECK (byId[10]["result"]["isError"] == false);
    CHECK (byId[10]["result"].contains ("structuredContent"));
    CHECK (byId[11]["result"]["content"][0]["text"] == "1:1 C4 1 v96\n1:2 E4 1\n"); // unescaped!
    CHECK (byId[12]["result"]["content"][0]["type"] == "image");
    CHECK (byId[12]["result"]["content"][0]["data"] == "AAAA");
    CHECK (byId[13]["result"]["content"][0]["text"].get<std::string>().find ("-14.2") != std::string::npos);
    CHECK (byId[14]["result"]["isError"] == true);
    CHECK (byId[14]["result"]["content"][0]["text"].get<std::string>().find ("找不到轨道") != std::string::npos);
    CHECK (byId[15]["result"]["isError"] == true);
    CHECK (connectCount.load() == 1);
    CHECK (seenClient == "claude-test");

    // resources
    CHECK (byId[16]["result"]["resources"].size() == 2);
    CHECK (byId[17]["result"]["contents"][0]["text"] == "# 测试指南\n");
    CHECK (byId[18]["result"]["contents"][0]["mimeType"] == "application/json");
    CHECK (byId[19]["error"]["code"] == -32002);

    // Reconnect after unreachable failure; also verify no structuredContent before 2025-06-18.
    failUnreachableOnce.store (true);
    connectCount.store (0);
    std::istringstream in2 (
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26"}})" "\n"
        R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"get_overview","arguments":{}}})" "\n"
        R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"get_overview","arguments":{}}})" "\n");
    std::ostringstream out2;
    REQUIRE (runMcpServer (in2, out2, opts) == 0);
    const auto r2 = parseJsonLines (out2.str());
    REQUIRE (r2.size() == 3);
    CHECK (r2[1]["result"]["isError"] == true);
    CHECK (r2[2]["result"]["isError"] == false);
    CHECK_FALSE (r2[2]["result"].contains ("structuredContent"));
    CHECK (connectCount.load() == 2);
}

TEST_CASE ("MCP responds to ping immediately while a tool call is running, and honors cancellation")
{
    QueueStreambuf inBuf;
    QueueStreambuf outBuf;
    std::istream in (&inBuf);
    std::ostream out (&outBuf);

    std::mutex mu;
    std::condition_variable cv;
    bool callStarted = false;
    bool callRelease = false;

    struct BlockingBackend final : public Backend
    {
        std::mutex& mu;
        std::condition_variable& cv;
        bool& started;
        bool& release;
        BlockingBackend (std::mutex& m, std::condition_variable& c, bool& s, bool& r)
            : mu (m), cv (c), started (s), release (r) {}
        Json call (const std::string&, const Json&) override
        {
            {
                std::lock_guard<std::mutex> lk (mu);
                started = true;
            }
            cv.notify_all();
            std::unique_lock<std::mutex> lk (mu);
            cv.wait (lk, [&] { return release; });
            return { { "ok", true }, { "done", true } };
        }
        std::string describe() const override { return "blocking"; }
        bool live() const override { return false; }
    };

    McpOptions opts;
    opts.connect = [&] (const std::string&) { return std::make_unique<BlockingBackend> (mu, cv, callStarted, callRelease); };

    std::thread serverThread ([&] { runMcpServer (in, out, opts); });
    struct ThreadGuard
    {
        std::mutex& mu;
        std::condition_variable& cv;
        bool& release;
        QueueStreambuf& inBuf;
        std::thread& t;
        ~ThreadGuard()
        {
            {
                std::lock_guard<std::mutex> lk (mu);
                release = true;
            }
            cv.notify_all();
            inBuf.close();
            if (t.joinable())
                t.join();
        }
    } guard { mu, cv, callRelease, inBuf, serverThread };

    inBuf.push (R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"get_overview","arguments":{}}})" "\n");
    {
        std::unique_lock<std::mutex> lk (mu);
        REQUIRE (cv.wait_for (lk, std::chrono::seconds (3), [&] { return callStarted; }));
    }

    // Send ping while id=1 is blocked.
    inBuf.push (R"({"jsonrpc":"2.0","id":99,"method":"ping"})" "\n");
    REQUIRE (outBuf.waitHasLine (2000));
    const Json pingResp = Json::parse (outBuf.readLine());
    CHECK (pingResp["id"] == 99);
    CHECK (pingResp.contains ("result"));

    // Cancel id=1 before releasing it.
    inBuf.push (R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":1}})" "\n");
    inBuf.push (R"({"jsonrpc":"2.0","id":100,"method":"ping"})" "\n");
    REQUIRE (outBuf.waitHasLine (2000));
    const Json ping2 = Json::parse (outBuf.readLine());
    CHECK (ping2["id"] == 100);

    {
        std::lock_guard<std::mutex> lk (mu);
        callRelease = true;
    }
    cv.notify_all();
    inBuf.close();
    serverThread.join();

    // id=1 was cancelled, so no response should have been written.
    CHECK_FALSE (outBuf.waitHasLine (50));
}

// ============================================================ Real barline-cli.exe subprocess test

TEST_CASE ("Subprocess barline-cli.exe mcp --file full workflow")
{
    TempDir dir ("subproc");
    const auto projFile = dir.path / "子进程测试.barline";
    makeTestProject (projFile);
    const std::string projUtf8 = agent::pathToGenericUtf8 (projFile);

    const auto cliExe = executableDir() / "barline-cli.exe";
    REQUIRE (std::filesystem::exists (cliExe));

    std::ostringstream script;
    script << R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","clientInfo":{"name":"subproc-agent"}}})" << '\n';
    script << R"({"jsonrpc":"2.0","method":"notifications/initialized"})" << '\n';
    script << R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"get_overview","arguments":{}}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"get_notes","arguments":{"track":1,"from_bar":1,"to_bar":2}}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"write_notes","arguments":{"track":1,"mode":"add","text":"1:3 G4 1 v88"}}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"undo","arguments":{}}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"write_notes","arguments":{"track":1,"mode":"add","text":"1:4 A4 1 v92"}}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"save_project","arguments":{}}})" << '\n';
    script << R"({"jsonrpc":"2.0","id":8,"method":"resources/read","params":{"uri":"barline://guide"}})" << '\n';

    const auto proc = runProcess (cliExe, { "mcp", "--file", projUtf8 }, script.str());
    INFO ("stderr=" << proc.err);
    CHECK (proc.exitCode == 0);
    CHECK (proc.out.find ('\r') == std::string::npos);

    const auto replies = parseJsonLines (proc.out);
    REQUIRE (replies.size() == 8);
    CHECK (replies[1]["result"]["isError"] == false);
    CHECK (replies[2]["result"]["content"][0]["text"].get<std::string>().find ("C4") != std::string::npos);
    CHECK (replies[3]["result"]["isError"] == false);
    CHECK (replies[4]["result"]["isError"] == false);
    CHECK (replies[5]["result"]["isError"] == false);
    CHECK (replies[6]["result"]["isError"] == false);
    CHECK (replies[7]["result"]["contents"][0]["text"].get<std::string>().find ("Barline") != std::string::npos);

    // Reload from disk: initial 2 notes + A4 (G4 was undone).
    const auto reloaded = loadProject (projFile);
    REQUIRE (reloaded->tracks.size() == 1);
    REQUIRE (reloaded->tracks[0]->notes.size() == 3);
    CHECK (reloaded->tracks[0]->notes[2].pitch == 69); // A4
}

// ============================================================ CLI tests

TEST_CASE ("CLI conversions, @file, exit codes, and --client attribution")
{
    TempDir dir ("cli");
    const auto projFile = dir.path / "命令行测试.barline";
    makeTestProject (projFile);
    const std::string projUtf8 = agent::pathToGenericUtf8 (projFile);

    const auto notesFile = dir.path / "音符.txt";
    {
        std::ofstream f (notesFile, std::ios::binary);
        f << "# 中文注释\n2:1 G4 1 v85\n2:2 B4 1 v90\n";
    }

    const std::string testPipe = uniquePipeName ("cli-unreach");
    ScopedEnvVar pipeEnv ("BARLINE_PIPE", testPipe);
    OpServices services;

    auto run = [&] (const std::vector<std::string>& args, const std::string& inStr = {})
    {
        std::istringstream in (inStr);
        std::ostringstream out, err;
        const int code = runCli (args, in, out, err, services, {});
        return std::tuple<int, std::string, std::string> (code, out.str(), err.str());
    };

    // Help, ops, unknown op
    CHECK (std::get<0> (run ({})) == 0);
    CHECK (std::get<0> (run ({ "ops" })) == 0);
    {
        auto [code, out, err] = run ({ "ops", "--json" });
        CHECK (code == 0);
        CHECK (Json::parse (out).size() == allOps().size());
    }
    CHECK (std::get<0> (run ({ "help", "write_notes" })) == 0);
    CHECK (std::get<0> (run ({ "nonexistent_op" })) == 2);
    CHECK (std::get<0> (run ({ "status" })) == 3);
    CHECK (std::get<0> (run ({ "get_overview" })) == 3); // no --file and no server

    // @file notes + Chinese args
    {
        auto [code, out, err] = run ({ "write_notes", "--file", projUtf8, "--track", "钢琴",
                                       "--mode", "add", "--text", "@" + agent::pathToGenericUtf8 (notesFile) });
        INFO (err);
        CHECK (code == 0);
        CHECK (Json::parse (out)["added"] == 2);
    }

    // Negative integer, number, boolean, array conversions
    {
        auto [code, out, err] = run ({ "update_notes", "--file", projUtf8, "--track", "1",
                                       "--from-bar", "1", "--to-bar", "1", "--transpose", "-2" });
        INFO (err);
        CHECK (code == 0);
    }
    {
        auto [code, out, err] = run ({ "set_mix", "--file", projUtf8, "--track", "1",
                                       "--gain-db", "-3.5", "--mute" });
        INFO (err);
        CHECK (code == 0);
    }
    {
        auto [code, out, err] = run ({ "set_mix", "--file", projUtf8, "--track", "1", "--no-mute" });
        INFO (err);
        CHECK (code == 0);
    }
    {
        auto [code, out, err] = run ({ "quantize", "--file", projUtf8, "--tracks", "1,钢琴", "--grid", "1/8" });
        INFO (err);
        CHECK (code == 0);
    }

    // --args @file.json and --args - (stdin)
    const auto argsFile = dir.path / "args.json";
    {
        std::ofstream f (argsFile, std::ios::binary);
        f << R"({"title":"来自文件"})";
    }
    CHECK (std::get<0> (run ({ "set_song", "--file", projUtf8, "--args", "@" + agent::pathToGenericUtf8 (argsFile) })) == 0);
    CHECK (loadProject (projFile)->title == "来自文件");
    CHECK (std::get<0> (run ({ "set_song", "--file", projUtf8, "--args", "-" }, R"({"title":"来自标准输入"})")) == 0);
    CHECK (loadProject (projFile)->title == "来自标准输入");

    // Op failure exit code 1 vs usage error exit code 2
    CHECK (std::get<0> (run ({ "get_notes", "--file", projUtf8, "--track", "不存在", "--from-bar", "1", "--to-bar", "1" })) == 1);
    CHECK (std::get<0> (run ({ "get_notes", "--file", projUtf8, "--track", "1", "--from-bar", "abc", "--to-bar", "1" })) == 2);

    // --client blocks userOnly ops, without --client allows userOnly ops
    CHECK (std::get<0> (run ({ "set_agent_mode", "--file", projUtf8, "--mode", "draft", "--client", "my-bot" })) == 1);
    CHECK (std::get<0> (run ({ "set_agent_mode", "--file", projUtf8, "--mode", "draft" })) == 0);

    // Persistent session over IPC to verify --client / BARLINE_CLIENT attribution and undo permissions.
    Session liveSession;
    liveSession.replace (loadProject (projFile), "open");
    std::mutex liveMu;
    IpcServer fakeApp (testPipe, [&] (const std::string& client, const std::string& op, const Json& args) -> Json
    {
        std::lock_guard<std::mutex> lk (liveMu);
        const Actor actor = client.empty() ? Actor::user() : Actor::agent (client);
        OpContext ctx { liveSession, services, actor, projFile };
        Json res = runOp (ctx, op, args);
        if (op == "get_overview" && res.value ("ok", false))
            res["file"] = projUtf8;
        return res;
    });

    // User edits -> agent cannot undo user's edit; agent edits -> recorded with agent name and agent can undo its own edit.
    CHECK (std::get<0> (run ({ "set_song", "--title", "用户改动" })) == 0);
    CHECK (std::get<0> (run ({ "undo", "--client", "my-bot" })) == 1);
    CHECK (std::get<0> (run ({ "set_agent_mode", "--mode", "draft", "--client", "my-bot" })) == 1);
    CHECK (std::get<0> (run ({ "set_song", "--title", "助手改动", "--client", "my-bot" })) == 0);
    {
        auto [hc, hout, herr] = run ({ "get_history" });
        CHECK (hc == 0);
        const Json hist = Json::parse (hout);
        REQUIRE (! hist["entries"].empty());
        CHECK (hist["entries"].back()["actor"] == "agent:my-bot");
    }
    CHECK (std::get<0> (run ({ "undo", "--client", "my-bot" })) == 0);
    {
        ScopedEnvVar clientEnv ("BARLINE_CLIENT", "env-bot");
        CHECK (std::get<0> (run ({ "set_song", "--title", "环境变量助手" })) == 0);
        auto [hc, hout, herr] = run ({ "get_history" });
        CHECK (hc == 0);
        CHECK (Json::parse (hout)["entries"].back()["actor"] == "agent:env-bot");
    }
    // User (via empty --client) can undo agent's edit.
    CHECK (std::get<0> (run ({ "undo", "--client", "" })) == 0);

    // chooseBackend selects liveBackend when running program has the same file open
    auto chosenSame = chooseBackend ("c", projFile, services);
    CHECK (chosenSame->live());
    auto chosenOther = chooseBackend ("c", dir.path / "other.barline", services);
    CHECK_FALSE (chosenOther->live());

    auto [sc, sout, serr] = run ({ "status" });
    CHECK (sc == 0);
    CHECK (Json::parse (sout)["running"] == true);
    CHECK (Json::parse (sout)["file"] == projUtf8);
}

// ============================================================ File backend tests

TEST_CASE ("FileBackend: external modification conflict, atomic write, and read-only .mid")
{
    TempDir dir ("file");
    const auto projFile = dir.path / "song.barline";
    makeTestProject (projFile);
    OpServices services;

    auto fb = fileBackend ("tester", projFile, services);
    REQUIRE (fb->call ("get_overview", Json::object())["ok"] == true);

    // Edit saves atomically with no leftover temp files.
    REQUIRE (fb->call ("set_song", { { "title", "改名后" } })["ok"] == true);
    for (const auto& entry : std::filesystem::directory_iterator (dir.path))
        CHECK (entry.path().filename().string().find (".tmp.") == std::string::npos);
    CHECK (loadProject (projFile)->title == "改名后");

    // External modification must block saving so outside edits are never overwritten.
    {
        std::ofstream f (projFile, std::ios::binary | std::ios::app);
        f << " \n";
    }
    const Json conflict = fb->call ("set_song", { { "title", "不应覆盖" } });
    CHECK (conflict["ok"] == false);
    CHECK (conflict["error"].get<std::string>().find ("外部修改") != std::string::npos);
    CHECK (loadProject (projFile)->title == "改名后");

    // Same-size 1-byte modification with preserved mtime must still be caught by SHA-256.
    const auto sameSizeFile = dir.path / "samesize.barline";
    makeTestProject (sameSizeFile);
    auto fb2 = fileBackend ("tester", sameSizeFile, services);
    REQUIRE (fb2->call ("get_overview", Json::object())["ok"] == true);
    {
        const auto origTime = std::filesystem::last_write_time (sameSizeFile);
        std::string raw = agent::readTextFileUtf8 (sameSizeFile);
        const auto ppqPos = raw.find ("\"ppq\": 960");
        REQUIRE (ppqPos != std::string::npos);
        raw[ppqPos + 9] = '1'; // 960 -> 961 (same file size)
        {
            std::ofstream out (sameSizeFile, std::ios::binary | std::ios::trunc);
            out.write (raw.data(), static_cast<std::streamsize> (raw.size()));
        }
        std::filesystem::last_write_time (sameSizeFile, origTime);
    }
    CHECK (fb2->call ("set_song", { { "title", "不应覆盖2" } })["ok"] == false);
    CHECK (loadProject (sameSizeFile)->ppq == 961);

    // mtime-only change with identical bytes must also be rejected.
    const auto touchedFile = dir.path / "touched.barline";
    makeTestProject (touchedFile);
    auto fb3 = fileBackend ("tester", touchedFile, services);
    REQUIRE (fb3->call ("get_overview", Json::object())["ok"] == true);
    const auto tOrig = std::filesystem::last_write_time (touchedFile);
    std::filesystem::last_write_time (touchedFile, tOrig + std::chrono::seconds (5));
    CHECK (fb3->call ("set_song", { { "title", "不应覆盖3" } })["ok"] == false);

    // .mid read-only check
    const auto midFile = dir.path / "readonly.mid";
    exportMidiFile (*loadProject (projFile), midFile);
    auto midFb = fileBackend ("tester", midFile, services);
    CHECK (midFb->call ("get_overview", Json::object())["ok"] == true);
    const Json blocked = midFb->call ("set_song", { { "title", "禁止" } });
    CHECK (blocked["ok"] == false);
    CHECK (blocked["error"].get<std::string>().find ("save_project") != std::string::npos);
    CHECK (midFb->call ("save_project", { { "path", agent::pathToGenericUtf8 (midFile) } })["ok"] == false);

    const auto converted = dir.path / "converted.barline";
    REQUIRE (midFb->call ("save_project", { { "path", agent::pathToGenericUtf8 (converted) } })["ok"] == true);
    REQUIRE (midFb->call ("set_song", { { "title", "可修改" } })["ok"] == true);
    CHECK (loadProject (converted)->title == "可修改");
}

// ============================================================ score18.mid parity test

TEST_CASE ("score18.mid parity across CLI, MCP, and IPC pipe")
{
    const std::string dataDir = agent::getEnvUtf8 ("BARLINE_TEST_DATA");
    if (dataDir.empty())
        SKIP ("BARLINE_TEST_DATA not set");
    const auto scoreMid = fromUtf8 (dataDir) / "score18.mid";
    if (! std::filesystem::exists (scoreMid))
        SKIP ("score18.mid not found in BARLINE_TEST_DATA");

    TempDir dir ("parity");
    const auto baseBarline = dir.path / "base.barline";
    const auto cliBarline = dir.path / "cli.barline";
    const auto mcpBarline = dir.path / "mcp.barline";
    const auto pipeBarline = dir.path / "pipe.barline";

    const auto imported = importMidiFile (scoreMid);
    saveProject (*imported, baseBarline);
    std::filesystem::copy_file (baseBarline, cliBarline);
    std::filesystem::copy_file (baseBarline, mcpBarline);
    std::filesystem::copy_file (baseBarline, pipeBarline);

    const std::string firstTrack = std::to_string (imported->tracks.front()->id);
    const std::string testPipe = uniquePipeName ("parity");
    ScopedEnvVar pipeEnv ("BARLINE_PIPE", testPipe);
    OpServices services;

    // 1. CLI
    auto runCliOk = [&] (const std::vector<std::string>& args)
    {
        std::istringstream in;
        std::ostringstream out, err;
        INFO ("CLI err=" << err.str());
        REQUIRE (runCli (args, in, out, err, services, {}) == 0);
    };
    const std::string cliPath = agent::pathToGenericUtf8 (cliBarline);
    runCliOk ({ "set_song", "--file", cliPath, "--title", "一致性测试" });
    runCliOk ({ "update_notes", "--file", cliPath, "--track", firstTrack, "--from-bar", "1", "--to-bar", "4", "--transpose", "1" });
    runCliOk ({ "quantize", "--file", cliPath, "--tracks", firstTrack, "--from-bar", "1", "--to-bar", "4", "--grid", "1/16" });
    runCliOk ({ "add_track", "--file", cliPath, "--name", "副旋律", "--notes", "1:1 C5 1 v80\n1:2 D5 1 v82" });

    // 2. MCP
    {
        std::ostringstream script;
        script << R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25","clientInfo":{"name":"parity-mcp"}}})" << '\n';
        script << Json { { "jsonrpc", "2.0" }, { "id", 2 }, { "method", "tools/call" },
                         { "params", { { "name", "set_song" }, { "arguments", { { "title", "一致性测试" } } } } } }.dump() << '\n';
        script << Json { { "jsonrpc", "2.0" }, { "id", 3 }, { "method", "tools/call" },
                         { "params", { { "name", "update_notes" }, { "arguments", { { "track", imported->tracks.front()->id }, { "from_bar", 1 }, { "to_bar", 4 }, { "transpose", 1 } } } } } }.dump() << '\n';
        script << Json { { "jsonrpc", "2.0" }, { "id", 4 }, { "method", "tools/call" },
                         { "params", { { "name", "quantize" }, { "arguments", { { "tracks", Json::array ({ imported->tracks.front()->id }) }, { "from_bar", 1 }, { "to_bar", 4 }, { "grid", "1/16" } } } } } }.dump() << '\n';
        script << Json { { "jsonrpc", "2.0" }, { "id", 5 }, { "method", "tools/call" },
                         { "params", { { "name", "add_track" }, { "arguments", { { "name", "副旋律" }, { "notes", "1:1 C5 1 v80\n1:2 D5 1 v82" } } } } } }.dump() << '\n';
        McpOptions opts;
        opts.connect = [&] (const std::string& client) { return fileBackend (client, mcpBarline, services); };
        std::istringstream in (script.str());
        std::ostringstream out;
        REQUIRE (runMcpServer (in, out, opts) == 0);
        for (const auto& m : parseJsonLines (out.str()))
            if (m["id"].get<int>() >= 2)
                REQUIRE (m["result"]["isError"] == false);
    }

    // 3. IPC pipe
    {
        Session session;
        session.replace (loadProject (pipeBarline), "open");
        std::mutex sesMu;
        IpcServer server (testPipe, [&] (const std::string& client, const std::string& op, const Json& args) -> Json
        {
            std::lock_guard<std::mutex> lk (sesMu);
            OpContext ctx { session, services, Actor::agent (client), pipeBarline };
            return runOp (ctx, op, args);
        });
        auto lb = liveBackend ("parity-ipc", testPipe);
        REQUIRE (lb->call ("set_song", { { "title", "一致性测试" } })["ok"] == true);
        REQUIRE (lb->call ("update_notes", { { "track", imported->tracks.front()->id }, { "from_bar", 1 }, { "to_bar", 4 }, { "transpose", 1 } })["ok"] == true);
        REQUIRE (lb->call ("quantize", { { "tracks", Json::array ({ imported->tracks.front()->id }) }, { "from_bar", 1 }, { "to_bar", 4 }, { "grid", "1/16" } })["ok"] == true);
        REQUIRE (lb->call ("add_track", { { "name", "副旋律" }, { "notes", "1:1 C5 1 v80\n1:2 D5 1 v82" } })["ok"] == true);
        REQUIRE (lb->call ("save_project", Json::object())["ok"] == true);
    }

    const auto pCli = loadProject (cliBarline);
    const auto pMcp = loadProject (mcpBarline);
    const auto pPipe = loadProject (pipeBarline);
    CHECK (sameContent (*pCli, *pMcp));
    CHECK (sameContent (*pMcp, *pPipe));
}
