#include "Ipc.h"
#include "AgentUtil.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
 #include <windows.h>
 #include <aclapi.h>
 #include <sddl.h>
 #pragma comment(lib, "advapi32.lib")
#endif

namespace bl
{

namespace
{

constexpr std::uint32_t kMaxMessageBytes = 64u * 1024u * 1024u;
constexpr DWORD kPipeBufferBytes = 64u * 1024u;
constexpr std::size_t kIoChunkBytes = 1024u * 1024u;
constexpr auto kServerStopJoinTimeout = std::chrono::milliseconds (1000);

#ifdef _WIN32

struct LocalFreeDeleter
{
    void operator() (void* p) const noexcept
    {
        if (p != nullptr)
            LocalFree (p);
    }
};

struct HandleCloser
{
    HANDLE h = nullptr;
    ~HandleCloser()
    {
        if (h != nullptr && h != INVALID_HANDLE_VALUE)
            CloseHandle (h);
    }
};

std::vector<std::uint8_t> queryTokenUser (HANDLE token)
{
    DWORD needed = 0;
    GetTokenInformation (token, TokenUser, nullptr, 0, &needed);
    if (needed == 0)
        return {};
    std::vector<std::uint8_t> buf (needed);
    if (! GetTokenInformation (token, TokenUser, buf.data(), needed, &needed))
        return {};
    return buf;
}

std::vector<std::uint8_t> currentProcessUserBuf()
{
    HANDLE rawToken = nullptr;
    if (! OpenProcessToken (GetCurrentProcess(), TOKEN_QUERY, &rawToken))
        return {};
    HandleCloser tok { rawToken };
    return queryTokenUser (rawToken);
}

bool buildUserOnlySecurity (std::vector<std::uint8_t>& userBuf,
                            std::vector<std::uint8_t>& sysSidBuf,
                            SECURITY_DESCRIPTOR& sd,
                            std::unique_ptr<ACL, LocalFreeDeleter>& aclHolder,
                            SECURITY_ATTRIBUTES& sa)
{
    userBuf = currentProcessUserBuf();
    if (userBuf.empty())
        return false;
    PSID userSid = reinterpret_cast<TOKEN_USER*> (userBuf.data())->User.Sid;

    DWORD sysSidSize = SECURITY_MAX_SID_SIZE;
    sysSidBuf.assign (sysSidSize, 0);
    if (! CreateWellKnownSid (WinLocalSystemSid, nullptr, sysSidBuf.data(), &sysSidSize))
        return false;
    PSID sysSid = sysSidBuf.data();

    EXPLICIT_ACCESS_W ea[2] {};
    ea[0].grfAccessPermissions = FILE_ALL_ACCESS;
    ea[0].grfAccessMode = GRANT_ACCESS;
    ea[0].grfInheritance = NO_INHERITANCE;
    ea[0].Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea[0].Trustee.TrusteeType = TRUSTEE_IS_USER;
    ea[0].Trustee.ptstrName = static_cast<LPWSTR> (userSid);

    ea[1].grfAccessPermissions = FILE_ALL_ACCESS;
    ea[1].grfAccessMode = GRANT_ACCESS;
    ea[1].grfInheritance = NO_INHERITANCE;
    ea[1].Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea[1].Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
    ea[1].Trustee.ptstrName = static_cast<LPWSTR> (sysSid);

    PACL rawAcl = nullptr;
    if (SetEntriesInAclW (2, ea, nullptr, &rawAcl) != ERROR_SUCCESS || rawAcl == nullptr)
        return false;
    aclHolder.reset (rawAcl);

    if (! InitializeSecurityDescriptor (&sd, SECURITY_DESCRIPTOR_REVISION))
        return false;
    if (! SetSecurityDescriptorDacl (&sd, TRUE, rawAcl, FALSE))
        return false;
    SetSecurityDescriptorControl (&sd, SE_DACL_PROTECTED, SE_DACL_PROTECTED);

    sa.nLength = sizeof (SECURITY_ATTRIBUTES);
    sa.lpSecurityDescriptor = &sd;
    sa.bInheritHandle = FALSE;
    return true;
}

bool verifyServerSameUser (HANDLE pipe)
{
    ULONG serverPid = 0;
    if (! GetNamedPipeServerProcessId (pipe, &serverPid) || serverPid == 0)
        return false;

    HANDLE rawProc = OpenProcess (PROCESS_QUERY_LIMITED_INFORMATION, FALSE, serverPid);
    if (rawProc == nullptr)
        return false;
    HandleCloser proc { rawProc };

    HANDLE rawServerTok = nullptr;
    if (! OpenProcessToken (rawProc, TOKEN_QUERY, &rawServerTok))
        return false;
    HandleCloser serverTok { rawServerTok };

    const auto selfBuf = currentProcessUserBuf();
    const auto srvBuf = queryTokenUser (rawServerTok);
    if (selfBuf.empty() || srvBuf.empty())
        return false;

    PSID selfSid = reinterpret_cast<const TOKEN_USER*> (selfBuf.data())->User.Sid;
    PSID srvSid = reinterpret_cast<const TOKEN_USER*> (srvBuf.data())->User.Sid;
    return EqualSid (selfSid, srvSid) != FALSE;
}

HANDLE createPipeInstance (const std::wstring& pipePath, bool firstInstance, DWORD& lastErr)
{
    std::vector<std::uint8_t> userBuf;
    std::vector<std::uint8_t> sysSidBuf;
    SECURITY_DESCRIPTOR sd {};
    std::unique_ptr<ACL, LocalFreeDeleter> acl;
    SECURITY_ATTRIBUTES sa {};
    if (! buildUserOnlySecurity (userBuf, sysSidBuf, sd, acl, sa))
    {
        lastErr = GetLastError();
        return INVALID_HANDLE_VALUE;
    }

    DWORD openMode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
    if (firstInstance)
        openMode |= FILE_FLAG_FIRST_PIPE_INSTANCE;

    const DWORD pipeMode = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS;
    HANDLE h = CreateNamedPipeW (pipePath.c_str(), openMode, pipeMode, PIPE_UNLIMITED_INSTANCES,
                                 kPipeBufferBytes, kPipeBufferBytes, 0, &sa);
    lastErr = h == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    return h;
}

void writeLe32 (std::uint8_t out[4], std::uint32_t v)
{
    out[0] = static_cast<std::uint8_t> (v & 0xFFu);
    out[1] = static_cast<std::uint8_t> ((v >> 8) & 0xFFu);
    out[2] = static_cast<std::uint8_t> ((v >> 16) & 0xFFu);
    out[3] = static_cast<std::uint8_t> ((v >> 24) & 0xFFu);
}

std::uint32_t readLe32 (const std::uint8_t in[4])
{
    return static_cast<std::uint32_t> (in[0])
         | (static_cast<std::uint32_t> (in[1]) << 8)
         | (static_cast<std::uint32_t> (in[2]) << 16)
         | (static_cast<std::uint32_t> (in[3]) << 24);
}

bool clientIoExact (HANDLE pipe, HANDLE ioEvent, bool isWrite, void* buf, std::size_t totalBytes)
{
    auto* ptr = static_cast<std::uint8_t*> (buf);
    std::size_t offset = 0;
    while (offset < totalBytes)
    {
        const DWORD chunk = static_cast<DWORD> (std::min (totalBytes - offset, kIoChunkBytes));
        ResetEvent (ioEvent);
        OVERLAPPED ov {};
        ov.hEvent = ioEvent;
        DWORD transferred = 0;
        const BOOL ok = isWrite
            ? WriteFile (pipe, ptr + offset, chunk, &transferred, &ov)
            : ReadFile (pipe, ptr + offset, chunk, &transferred, &ov);
        if (! ok)
        {
            const DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING)
                return false;
            const DWORD w = WaitForSingleObject (ioEvent, INFINITE);
            if (w != WAIT_OBJECT_0 || ! GetOverlappedResult (pipe, &ov, &transferred, FALSE))
                return false;
        }
        if (transferred == 0)
            return false;
        offset += transferred;
    }
    return true;
}

std::string formatWinError (DWORD err)
{
    wchar_t* msg = nullptr;
    const DWORD len = FormatMessageW (
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, err, 0, reinterpret_cast<LPWSTR> (&msg), 0, nullptr);
    std::unique_ptr<wchar_t, LocalFreeDeleter> holder (msg);
    if (len == 0 || msg == nullptr)
        return "错误码 " + std::to_string (err);
    std::string out = agent::wideToUtf8 (std::wstring_view (msg, len));
    while (! out.empty() && (out.back() == '\r' || out.back() == '\n' || out.back() == ' '))
        out.pop_back();
    return out;
}

#endif // _WIN32

std::string dumpSafeJson (const Json& j)
{
    return j.dump (-1, ' ', false, Json::error_handler_t::replace);
}

} // namespace

std::string defaultPipeName()
{
    const std::string overrideName = agent::getEnvUtf8 ("BARLINE_PIPE");
    if (! overrideName.empty())
    {
        const std::string normalized = agent::normalizeLocalPipeName (overrideName);
        return normalized.empty() ? overrideName : normalized;
    }

#ifdef _WIN32
    agent::Sha256 hasher;
    HANDLE rawToken = nullptr;
    if (OpenProcessToken (GetCurrentProcess(), TOKEN_QUERY, &rawToken))
    {
        HandleCloser tok { rawToken };
        const auto userBuf = queryTokenUser (rawToken);
        if (! userBuf.empty())
        {
            PSID sid = reinterpret_cast<const TOKEN_USER*> (userBuf.data())->User.Sid;
            hasher.update (sid, GetLengthSid (sid));
        }
        TOKEN_STATISTICS stats {};
        DWORD got = 0;
        if (GetTokenInformation (rawToken, TokenStatistics, &stats, sizeof (stats), &got))
            hasher.update (&stats.AuthenticationId, sizeof (stats.AuthenticationId));
    }
    const auto digest = hasher.finish();
    return "\\\\.\\pipe\\barline-" + agent::Sha256::toHex (digest, 8);
#else
    return "\\\\.\\pipe\\barline-local";
#endif
}

#ifdef _WIN32

struct IpcServer::Impl
{
    struct Connection
    {
        std::mutex handleMu;
        HANDLE pipe = INVALID_HANDLE_VALUE;
        HANDLE stopEvent = nullptr;
        HANDLE ioEvent = nullptr;
        bool stopping = false;
        bool ioActive = false;

        std::mutex doneMu;
        std::condition_variable doneCv;
        std::atomic<bool> finished { false };
        std::thread thread;

        explicit Connection (HANDLE p)
            : pipe (p)
            , stopEvent (CreateEventW (nullptr, TRUE, FALSE, nullptr))
            , ioEvent (CreateEventW (nullptr, TRUE, FALSE, nullptr))
        {
        }

        ~Connection()
        {
            if (pipe != INVALID_HANDLE_VALUE)
                CloseHandle (pipe);
            if (stopEvent != nullptr)
                CloseHandle (stopEvent);
            if (ioEvent != nullptr)
                CloseHandle (ioEvent);
        }

        void disconnect()
        {
            std::lock_guard<std::mutex> lk (handleMu);
            stopping = true;
            if (stopEvent != nullptr)
                SetEvent (stopEvent);
            if (pipe != INVALID_HANDLE_VALUE)
            {
                CancelIoEx (pipe, nullptr);
                DisconnectNamedPipe (pipe);
                // If no overlapped call is currently active (e.g. inside Handler), close now so the pipe name frees immediately.
                if (! ioActive)
                {
                    CloseHandle (pipe);
                    pipe = INVALID_HANDLE_VALUE;
                }
            }
        }

        bool isStopping()
        {
            std::lock_guard<std::mutex> lk (handleMu);
            return stopping;
        }

        bool ioExact (bool isWrite, void* buf, std::size_t totalBytes)
        {
            auto* ptr = static_cast<std::uint8_t*> (buf);
            std::size_t offset = 0;
            while (offset < totalBytes)
            {
                const DWORD chunk = static_cast<DWORD> (std::min (totalBytes - offset, kIoChunkBytes));
                HANDLE localPipe = INVALID_HANDLE_VALUE;
                {
                    std::lock_guard<std::mutex> lk (handleMu);
                    if (stopping || pipe == INVALID_HANDLE_VALUE)
                        return false;
                    ioActive = true;
                    localPipe = pipe;
                }

                ResetEvent (ioEvent);
                OVERLAPPED ov {};
                ov.hEvent = ioEvent;
                DWORD transferred = 0;
                bool ok = true;

                const BOOL started = isWrite
                    ? WriteFile (localPipe, ptr + offset, chunk, &transferred, &ov)
                    : ReadFile (localPipe, ptr + offset, chunk, &transferred, &ov);

                if (! started)
                {
                    const DWORD err = GetLastError();
                    if (err != ERROR_IO_PENDING)
                    {
                        ok = false;
                    }
                    else
                    {
                        HANDLE waits[2] { ioEvent, stopEvent };
                        const DWORD w = WaitForMultipleObjects (2, waits, FALSE, INFINITE);
                        if (w == WAIT_OBJECT_0)
                        {
                            ok = GetOverlappedResult (localPipe, &ov, &transferred, FALSE) != FALSE;
                        }
                        else
                        {
                            CancelIoEx (localPipe, &ov);
                            GetOverlappedResult (localPipe, &ov, &transferred, TRUE);
                            ok = false;
                        }
                    }
                }

                {
                    std::lock_guard<std::mutex> lk (handleMu);
                    ioActive = false;
                    if (stopping)
                        ok = false;
                }

                if (! ok || transferred == 0)
                    return false;
                offset += transferred;
            }
            return true;
        }

        bool sendJson (const Json& msg)
        {
            std::string body = dumpSafeJson (msg);
            if (body.size() > kMaxMessageBytes)
            {
                const Json id = msg.contains ("id") ? msg["id"] : Json (nullptr);
                body = dumpSafeJson ({ { "id", id }, { "result", { { "ok", false }, { "error", "响应消息超过 64 MB 上限" } } } });
            }
            std::uint8_t header[4] {};
            writeLe32 (header, static_cast<std::uint32_t> (body.size()));
            return ioExact (true, header, 4) && ioExact (true, body.data(), body.size());
        }

        void closePipeNow()
        {
            std::lock_guard<std::mutex> lk (handleMu);
            if (pipe != INVALID_HANDLE_VALUE)
            {
                DisconnectNamedPipe (pipe);
                CloseHandle (pipe);
                pipe = INVALID_HANDLE_VALUE;
            }
        }
    };

    std::string pipePathUtf8;
    std::wstring pipePathWide;
    std::shared_ptr<Handler> handler;
    HANDLE stopEvent = nullptr;
    HANDLE connectEvent = nullptr;
    HANDLE initialPipe = INVALID_HANDLE_VALUE;

    std::atomic<bool> stopping { false };
    std::atomic<int> activeConnections { 0 };
    std::thread acceptThread;

    std::mutex connsMu;
    std::vector<std::shared_ptr<Connection>> conns;

    Impl (std::string name, Handler fn)
        : pipePathUtf8 (agent::normalizeLocalPipeName (name))
        , handler (std::make_shared<Handler> (std::move (fn)))
    {
        if (pipePathUtf8.empty())
            throw EditError ("无效的本地管道名称：" + name);
        pipePathWide = agent::utf8ToWide (pipePathUtf8);

        DWORD err = ERROR_SUCCESS;
        initialPipe = createPipeInstance (pipePathWide, true, err);
        if (initialPipe == INVALID_HANDLE_VALUE)
            throw EditError ("无法创建命名管道 " + pipePathUtf8 + "（可能已有另一实例运行）：" + formatWinError (err));

        stopEvent = CreateEventW (nullptr, TRUE, FALSE, nullptr);
        connectEvent = CreateEventW (nullptr, TRUE, FALSE, nullptr);
        if (stopEvent == nullptr || connectEvent == nullptr)
        {
            CloseHandle (initialPipe);
            initialPipe = INVALID_HANDLE_VALUE;
            if (stopEvent != nullptr) CloseHandle (stopEvent);
            if (connectEvent != nullptr) CloseHandle (connectEvent);
            throw EditError ("无法创建管道同步事件");
        }

        acceptThread = std::thread ([this] { acceptLoop(); });
    }

    ~Impl()
    {
        stop();
    }

    void reapFinishedLocked()
    {
        auto it = conns.begin();
        while (it != conns.end())
        {
            if ((*it)->finished.load())
            {
                if ((*it)->thread.joinable())
                    (*it)->thread.join();
                it = conns.erase (it);
            }
            else
            {
                ++it;
            }
        }
    }

    void acceptLoop()
    {
        HANDLE pending = initialPipe;
        initialPipe = INVALID_HANDLE_VALUE;

        while (! stopping.load() && pending != INVALID_HANDLE_VALUE)
        {
            ResetEvent (connectEvent);
            OVERLAPPED ov {};
            ov.hEvent = connectEvent;

            const BOOL connectedNow = ConnectNamedPipe (pending, &ov);
            bool gotClient = false;
            if (connectedNow)
            {
                gotClient = true;
            }
            else
            {
                const DWORD err = GetLastError();
                if (err == ERROR_PIPE_CONNECTED)
                {
                    gotClient = true;
                }
                else if (err == ERROR_IO_PENDING)
                {
                    HANDLE waits[2] { connectEvent, stopEvent };
                    const DWORD w = WaitForMultipleObjects (2, waits, FALSE, INFINITE);
                    if (w == WAIT_OBJECT_0)
                    {
                        DWORD dummy = 0;
                        gotClient = GetOverlappedResult (pending, &ov, &dummy, FALSE) != FALSE;
                    }
                    else
                    {
                        CancelIoEx (pending, &ov);
                        DWORD dummy = 0;
                        GetOverlappedResult (pending, &ov, &dummy, TRUE);
                        break;
                    }
                }
                else if (err == ERROR_NO_DATA)
                {
                    DisconnectNamedPipe (pending);
                    continue;
                }
                else
                {
                    break;
                }
            }

            if (! gotClient || stopping.load())
                break;

            // Keep a listening handle alive before handing this instance off so no other process can claim the name.
            DWORD createErr = ERROR_SUCCESS;
            HANDLE nextPipe = createPipeInstance (pipePathWide, false, createErr);

            auto conn = std::make_shared<Connection> (pending);
            pending = nextPipe;

            {
                std::lock_guard<std::mutex> lk (connsMu);
                reapFinishedLocked();
                conns.push_back (conn);
            }

            activeConnections.fetch_add (1);
            auto fnCopy = handler;
            conn->thread = std::thread ([this, conn, fnCopy]
            {
                serveClient (conn, fnCopy);
            });
        }

        if (pending != INVALID_HANDLE_VALUE)
            CloseHandle (pending);
    }

    void serveClient (std::shared_ptr<Connection> conn, std::shared_ptr<Handler> fn)
    {
        std::atomic<int>* counter = &activeConnections;
        struct Guard
        {
            std::shared_ptr<Connection> conn;
            std::atomic<int>* counter;
            ~Guard()
            {
                conn->closePipeNow();
                counter->fetch_sub (1);
                {
                    std::lock_guard<std::mutex> lk (conn->doneMu);
                    conn->finished.store (true);
                }
                conn->doneCv.notify_all();
            }
        } guard { conn, counter };

        while (! conn->isStopping())
        {
            std::uint8_t header[4] {};
            if (! conn->ioExact (false, header, 4))
                break;

            const std::uint32_t len = readLe32 (header);
            if (len == 0 || len > kMaxMessageBytes)
                break;

            std::string body (len, '\0');
            if (! conn->ioExact (false, body.data(), len))
                break;

            if (! agent::checkJsonDepth (body, agent::kMaxJsonDepth))
            {
                if (! conn->sendJson ({ { "id", nullptr },
                                        { "result", { { "ok", false }, { "error", "请求 JSON 嵌套深度超过限制（64）" } } } }))
                    break;
                continue;
            }

            Json req;
            try
            {
                req = Json::parse (body);
            }
            catch (const Json::exception& e)
            {
                if (! conn->sendJson ({ { "id", nullptr },
                                        { "result", { { "ok", false }, { "error", std::string ("请求 JSON 解析失败：") + e.what() } } } }))
                    break;
                continue;
            }

            if (! req.is_object())
            {
                if (! conn->sendJson ({ { "id", nullptr },
                                        { "result", { { "ok", false }, { "error", "请求必须是 JSON 对象" } } } }))
                    break;
                continue;
            }

            const Json id = req.contains ("id") ? req["id"] : Json (nullptr);
            if (! req.contains ("op") || ! req["op"].is_string() || req["op"].get<std::string>().empty())
            {
                if (! conn->sendJson ({ { "id", id },
                                        { "result", { { "ok", false }, { "error", "请求缺少有效的 op 字段" } } } }))
                    break;
                continue;
            }

            Json args = Json::object();
            if (auto it = req.find ("args"); it != req.end() && ! it->is_null())
            {
                if (! it->is_object())
                {
                    if (! conn->sendJson ({ { "id", id },
                                            { "result", { { "ok", false }, { "error", "请求 args 字段必须是对象" } } } }))
                        break;
                    continue;
                }
                args = *it;
            }

            const std::string op = req["op"].get<std::string>();
            const std::string client = (req.contains ("client") && req["client"].is_string())
                ? req["client"].get<std::string>()
                : std::string {};

            Json result;
            try
            {
                result = (*fn) (client, op, args);
                if (! result.is_object())
                    result = Json { { "ok", true }, { "result", std::move (result) } };
            }
            catch (const std::exception& e)
            {
                result = { { "ok", false }, { "error", e.what() } };
            }
            catch (...)
            {
                result = { { "ok", false }, { "error", "处理请求时发生未知错误" } };
            }

            if (conn->isStopping())
                break;
            if (! conn->sendJson ({ { "id", id }, { "result", std::move (result) } }))
                break;
        }
    }

    void stop()
    {
        if (stopping.exchange (true))
            return;

        if (stopEvent != nullptr)
            SetEvent (stopEvent);
        if (acceptThread.joinable())
            acceptThread.join();

        std::vector<std::shared_ptr<Connection>> snapshot;
        {
            std::lock_guard<std::mutex> lk (connsMu);
            snapshot.swap (conns);
        }

        for (auto& conn : snapshot)
            conn->disconnect();

        // A handler may be waiting on the caller's thread (e.g. the UI message loop), so wait with a bounded deadline
        // before detaching rather than deadlocking shutdown. Detached threads only touch their shared_ptr<Connection>.
        const auto deadline = std::chrono::steady_clock::now() + kServerStopJoinTimeout;
        for (auto& conn : snapshot)
        {
            bool done = conn->finished.load();
            if (! done)
            {
                std::unique_lock<std::mutex> lk (conn->doneMu);
                done = conn->doneCv.wait_until (lk, deadline, [&conn] { return conn->finished.load(); });
            }
            if (conn->thread.joinable())
            {
                if (done)
                    conn->thread.join();
                else
                    conn->thread.detach();
            }
        }

        if (initialPipe != INVALID_HANDLE_VALUE)
        {
            CloseHandle (initialPipe);
            initialPipe = INVALID_HANDLE_VALUE;
        }
        if (stopEvent != nullptr)
        {
            CloseHandle (stopEvent);
            stopEvent = nullptr;
        }
        if (connectEvent != nullptr)
        {
            CloseHandle (connectEvent);
            connectEvent = nullptr;
        }
    }
};

struct IpcClient::Impl
{
    HANDLE pipe = INVALID_HANDLE_VALUE;
    HANDLE ioEvent = nullptr;
    std::mutex mu;
    std::uint64_t nextId = 1;

    explicit Impl (HANDLE p)
        : pipe (p)
        , ioEvent (CreateEventW (nullptr, TRUE, FALSE, nullptr))
    {
    }

    ~Impl()
    {
        std::lock_guard<std::mutex> lk (mu);
        if (pipe != INVALID_HANDLE_VALUE)
            CloseHandle (pipe);
        if (ioEvent != nullptr)
            CloseHandle (ioEvent);
    }
};

IpcServer::IpcServer (std::string pipeName, Handler handler)
    : impl_ (std::make_unique<Impl> (std::move (pipeName), std::move (handler)))
{
}

IpcServer::~IpcServer() = default;

int IpcServer::connections() const
{
    return impl_ ? impl_->activeConnections.load() : 0;
}

IpcClient::IpcClient() = default;
IpcClient::~IpcClient() = default;

std::unique_ptr<IpcClient> IpcClient::connect (const std::string& pipeName, int timeoutMs)
{
    const std::string normalized = agent::normalizeLocalPipeName (pipeName);
    if (normalized.empty())
        return nullptr;

    const std::wstring widePath = agent::utf8ToWide (normalized);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds (std::max (0, timeoutMs));

    for (;;)
    {
        HANDLE h = CreateFileW (widePath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (h != INVALID_HANDLE_VALUE)
        {
            if (! verifyServerSameUser (h))
            {
                CloseHandle (h);
                return nullptr;
            }
            auto client = std::unique_ptr<IpcClient> (new IpcClient());
            client->impl_ = std::make_unique<Impl> (h);
            return client;
        }

        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_ACCESS_DENIED)
            return nullptr;
        if (err != ERROR_PIPE_BUSY)
            return nullptr;

        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            return nullptr;
        const auto remMs = std::chrono::duration_cast<std::chrono::milliseconds> (deadline - now).count();
        if (! WaitNamedPipeW (widePath.c_str(), static_cast<DWORD> (std::max<std::int64_t> (1, remMs))))
        {
            const DWORD waitErr = GetLastError();
            if (waitErr == ERROR_FILE_NOT_FOUND || waitErr == ERROR_ACCESS_DENIED)
                return nullptr;
            if (std::chrono::steady_clock::now() >= deadline)
                return nullptr;
        }
    }
}

Json IpcClient::call (const std::string& client, const std::string& op, const Json& args)
{
    if (! impl_)
        throw EditError ("未连接到 Barline 管道");

    std::lock_guard<std::mutex> lk (impl_->mu);
    if (impl_->pipe == INVALID_HANDLE_VALUE || impl_->ioEvent == nullptr)
        throw EditError ("管道连接已关闭");

    const std::uint64_t id = impl_->nextId++;
    const Json req {
        { "id", id },
        { "op", op },
        { "args", args.is_object() ? args : Json::object() },
        { "client", client }
    };
    const std::string body = dumpSafeJson (req);
    if (body.size() > kMaxMessageBytes)
        throw EditError ("请求消息超过 64 MB 上限");

    std::uint8_t header[4] {};
    writeLe32 (header, static_cast<std::uint32_t> (body.size()));
    if (! clientIoExact (impl_->pipe, impl_->ioEvent, true, header, 4)
        || ! clientIoExact (impl_->pipe, impl_->ioEvent, true, const_cast<char*> (body.data()), body.size()))
        throw EditError ("与 Barline 的连接已断开（发送失败）");

    std::uint8_t respHeader[4] {};
    if (! clientIoExact (impl_->pipe, impl_->ioEvent, false, respHeader, 4))
        throw EditError ("与 Barline 的连接已断开（读取响应头失败）");

    const std::uint32_t respLen = readLe32 (respHeader);
    if (respLen == 0 || respLen > kMaxMessageBytes)
        throw EditError ("收到无效的响应长度：" + std::to_string (respLen));

    std::string respBody (respLen, '\0');
    if (! clientIoExact (impl_->pipe, impl_->ioEvent, false, respBody.data(), respLen))
        throw EditError ("与 Barline 的连接已断开（读取响应体失败）");

    if (! agent::checkJsonDepth (respBody, agent::kMaxJsonDepth))
        throw EditError ("响应 JSON 嵌套深度超过限制（64）");

    Json resp;
    try
    {
        resp = Json::parse (respBody);
    }
    catch (const Json::exception& e)
    {
        throw EditError (std::string ("响应 JSON 解析失败：") + e.what());
    }

    if (! resp.is_object() || ! resp.contains ("result") || ! resp["result"].is_object())
        throw EditError ("收到格式无效的响应");

    return resp["result"];
}

#else

struct IpcServer::Impl {};
struct IpcClient::Impl {};

IpcServer::IpcServer (std::string, Handler) { throw EditError ("当前平台不支持 Windows 命名管道"); }
IpcServer::~IpcServer() = default;
int IpcServer::connections() const { return 0; }
IpcClient::IpcClient() = default;
IpcClient::~IpcClient() = default;
std::unique_ptr<IpcClient> IpcClient::connect (const std::string&, int) { return nullptr; }
Json IpcClient::call (const std::string&, const std::string&, const Json&) { throw EditError ("当前平台不支持 Windows 命名管道"); }

#endif // _WIN32

} // namespace bl
