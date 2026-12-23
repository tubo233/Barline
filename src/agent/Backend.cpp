#include "Backend.h"
#include "AgentUtil.h"

#include "core/Midi.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>

#ifdef _WIN32
 #include <windows.h>
#endif

namespace bl
{

namespace
{

Json unreachableError (const std::string& msg)
{
    return {
        { "ok", false },
        { "error", msg },
        { "code", "unreachable" }
    };
}

struct FileFingerprint
{
    std::uintmax_t size = 0;
    std::filesystem::file_time_type mtime {};
    std::array<std::uint8_t, 32> sha256 {};

    bool operator== (const FileFingerprint& other) const = default;
};

FileFingerprint computeFingerprint (const std::filesystem::path& path)
{
    std::error_code ec;
    FileFingerprint fp;
    fp.size = std::filesystem::file_size (path, ec);
    if (ec)
        throw EditError ("无法获取文件大小：" + toUtf8 (path) + "（" + ec.message() + "）");
    fp.mtime = std::filesystem::last_write_time (path, ec);
    if (ec)
        throw EditError ("无法获取文件修改时间：" + toUtf8 (path) + "（" + ec.message() + "）");

    std::ifstream in (path, std::ios::binary);
    if (! in)
        throw EditError ("无法打开文件校验：" + toUtf8 (path));

    agent::Sha256 hasher;
    char buf[65536];
    while (in)
    {
        in.read (buf, sizeof (buf));
        const auto got = in.gcount();
        if (got > 0)
            hasher.update (buf, static_cast<std::size_t> (got));
    }
    if (! in.eof())
        throw EditError ("读取文件校验失败：" + toUtf8 (path));
    fp.sha256 = hasher.finish();
    return fp;
}

void saveProjectAtomic (const Project& project, const std::filesystem::path& path)
{
    static std::atomic<std::uint64_t> counter { 0 };
    const auto seq = ++counter;
#ifdef _WIN32
    const auto pid = static_cast<unsigned long> (GetCurrentProcessId());
#else
    const unsigned long pid = 0;
#endif
    const auto parent = path.parent_path();
    std::error_code ec;
    if (! parent.empty() && ! std::filesystem::exists (parent, ec))
        throw EditError ("保存目录不存在：" + toUtf8 (parent));

    std::filesystem::path tempPath = path;
    tempPath += ".tmp." + std::to_string (pid) + "." + std::to_string (seq);

    // Reuse ProjectFile's readable JSON writer on a process-unique temp file, then replace atomically.
    try
    {
        saveProject (project, tempPath);
    }
    catch (...)
    {
        std::error_code rmEc;
        std::filesystem::remove (tempPath, rmEc);
        throw;
    }

#ifdef _WIN32
    const std::wstring src = tempPath.wstring();
    const std::wstring dst = path.wstring();
    if (! MoveFileExW (src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        const DWORD err = GetLastError();
        std::error_code rmEc;
        std::filesystem::remove (tempPath, rmEc);
        throw EditError ("无法原子替换目标文件 " + toUtf8 (path) + "（错误码 " + std::to_string (err) + "）");
    }
#else
    std::filesystem::rename (tempPath, path, ec);
    if (ec)
    {
        std::error_code rmEc;
        std::filesystem::remove (tempPath, rmEc);
        throw EditError ("无法替换目标文件 " + toUtf8 (path) + "：" + ec.message());
    }
#endif
}

std::string extractOpenFile (const Json& overview)
{
    if (! overview.is_object())
        return {};
    for (const char* key : { "file", "path", "current_file" })
    {
        if (auto it = overview.find (key); it != overview.end() && it->is_string())
            return it->get<std::string>();
    }
    return {};
}

class LiveBackend final : public Backend
{
public:
    LiveBackend (std::string client, std::string pipeName, std::unique_ptr<IpcClient> initial = nullptr)
        : client_ (std::move (client))
        , pipeName_ (std::move (pipeName))
        , ipc_ (std::move (initial))
    {
    }

    Json call (const std::string& op, const Json& args) override
    {
        std::lock_guard<std::mutex> lk (mu_);
        if (! ipc_)
        {
            ipc_ = IpcClient::connect (pipeName_);
            if (! ipc_)
                return unreachableError ("无法连接到正在运行的 Barline（管道 " + pipeName_ + "）。请确认程序已启动且允许 Agent 访问。");
        }

        try
        {
            return ipc_->call (client_, op, args);
        }
        catch (const EditError& firstErr)
        {
            // Reconnect once in case the app was restarted between calls.
            ipc_ = IpcClient::connect (pipeName_);
            if (! ipc_)
                return unreachableError (std::string ("与 Barline 的连接已中断，重试连接失败：") + firstErr.what());
            try
            {
                return ipc_->call (client_, op, args);
            }
            catch (const EditError& retryErr)
            {
                ipc_.reset();
                return unreachableError (std::string ("与 Barline 的连接已中断：") + retryErr.what());
            }
        }
    }

    std::string describe() const override
    {
        return "正在运行的 Barline";
    }

    bool live() const override { return true; }

private:
    std::string client_;
    std::string pipeName_;
    std::unique_ptr<IpcClient> ipc_;
    std::mutex mu_;
};

class ErrorBackend final : public Backend
{
public:
    explicit ErrorBackend (std::string message)
        : message_ (std::move (message))
    {
    }

    Json call (const std::string&, const Json&) override
    {
        return unreachableError (message_);
    }

    std::string describe() const override
    {
        return "无连接";
    }

    bool live() const override { return false; }

private:
    std::string message_;
};

class FileBackend final : public Backend
{
public:
    FileBackend (std::string client, std::filesystem::path file, OpServices& services)
        : actor_ (client.empty() ? Actor::user() : Actor::agent (std::move (client)))
        , file_ (std::move (file))
        , services_ (services)
    {
        session_.setAgentMode (AgentMode::Direct);
    }

    Json call (const std::string& op, const Json& args) override
    {
        std::lock_guard<std::mutex> lk (mu_);
        try
        {
            if (! loaded_)
                loadLocked();

            const OpSpec* spec = findOp (op);
            const bool isBatchDryRun = op == "batch" && args.is_object() && args.value ("dry_run", false);

            if (isMidi_)
            {
                const bool isSaveWithPath = op == "save_project" && args.is_object()
                    && args.contains ("path") && args["path"].is_string()
                    && ! args["path"].get<std::string>().empty();
                if (isSaveWithPath)
                {
                    const auto dst = fromUtf8 (args["path"].get<std::string>());
                    if (agent::isMidiPath (dst))
                        return { { "ok", false }, { "error", "save_project 只能保存为 .barline 工程文件；如需导出 MIDI，请使用 export_midi。" } };
                }
                else if (spec && ! spec->readOnly && ! isBatchDryRun)
                {
                    return { { "ok", false },
                             { "error", "当前打开的是只读的 MIDI 文件（" + agent::pathToGenericUtf8 (file_)
                                        + "）。请先调用 save_project 并指定 .barline 路径保存，然后再修改。" } };
                }
            }

            if (op == "save_project" && args.is_object())
            {
                bool validKeys = true;
                for (const auto& [k, v] : args.items())
                {
                    if (k != "path" && k != "overwrite")
                        validKeys = false;
                    else if (k == "path" && ! v.is_string())
                        validKeys = false;
                    else if (k == "overwrite" && ! v.is_boolean())
                        validKeys = false;
                }
                const bool hasPath = validKeys && args.contains ("path") && ! args["path"].get<std::string>().empty();
                const auto target = hasPath ? fromUtf8 (args["path"].get<std::string>()) : file_;
                if (validKeys && ! isMidi_ && ! target.empty() && agent::pathsReferToSameFile (target, file_))
                {
                    checkExternalModificationLocked();
                    // Write atomically via our PID-scoped temp helper instead of letting Ops.cpp overwrite directly.
                    saveProjectAtomic (*session_.project(), target);
                    session_.markSaved();
                    savedFingerprint_ = computeFingerprint (target);
                    currentFile_ = target;
                    file_ = target;
                    return {
                        { "ok", true },
                        { "revision", session_.revision() },
                        { "changed", false },
                        { "to_draft", false },
                        { "path", agent::pathToGenericUtf8 (target) }
                    };
                }
            }

            // Detect external modification before mutating the in-memory session so history stays clean on conflict.
            if (! isMidi_ && spec && ! spec->readOnly && ! isBatchDryRun
                && op != "open_project" && op != "new_project" && op != "save_project"
                && ! (op == "import_midi" && args.is_object() && args.value ("mode", "") == "new"))
            {
                checkExternalModificationLocked();
            }

            const auto beforeRev = session_.revision();
            const auto beforeFile = currentFile_;
            OpContext ctx { session_, services_, actor_, currentFile_ };
            Json res = runOp (ctx, op, args);

            if (! res.value ("ok", false))
                return res;

            if (op == "open_project")
            {
                file_ = ctx.currentFile;
                currentFile_ = ctx.currentFile;
                isMidi_ = false;
                savedFingerprint_ = computeFingerprint (file_);
                return res;
            }
            if (op == "save_project")
            {
                file_ = ctx.currentFile;
                currentFile_ = ctx.currentFile;
                isMidi_ = false;
                savedFingerprint_ = computeFingerprint (file_);
                return res;
            }
            if (op == "new_project" || (op == "import_midi" && args.is_object() && args.value ("mode", "") == "new"))
            {
                currentFile_.clear();
                file_.clear();
                isMidi_ = false;
                savedFingerprint_.reset();
                return res;
            }

            currentFile_ = ctx.currentFile;
            const bool docChanged = session_.dirty() || (session_.revision() != beforeRev && beforeFile == currentFile_);
            if (docChanged && ! isMidi_ && ! file_.empty())
            {
                checkExternalModificationLocked();
                saveProjectAtomic (*session_.project(), file_);
                session_.markSaved();
                savedFingerprint_ = computeFingerprint (file_);
            }
            return res;
        }
        catch (const EditError& e)
        {
            return { { "ok", false }, { "error", e.what() } };
        }
        catch (const std::exception& e)
        {
            return { { "ok", false }, { "error", e.what() } };
        }
    }

    std::string describe() const override
    {
        std::lock_guard<std::mutex> lk (mu_);
        return "工程文件 " + agent::pathToGenericUtf8 (file_);
    }

    bool live() const override { return false; }

private:
    void loadLocked()
    {
        std::error_code ec;
        if (! std::filesystem::exists (file_, ec))
            throw EditError ("工程文件不存在：" + agent::pathToGenericUtf8 (file_));

        if (agent::isMidiPath (file_))
        {
            MidiImportReport report;
            auto proj = importMidiFile (file_, &report);
            session_.replace (proj, "导入 MIDI");
            isMidi_ = true;
            currentFile_.clear();
            savedFingerprint_.reset();
            loaded_ = true;
            return;
        }

        const auto fp = computeFingerprint (file_);
        auto proj = loadProject (file_);
        session_.replace (proj, "打开工程");
        isMidi_ = false;
        currentFile_ = file_;
        savedFingerprint_ = fp;
        loaded_ = true;
    }

    void checkExternalModificationLocked() const
    {
        if (! savedFingerprint_ || file_.empty())
            return;
        std::error_code ec;
        if (! std::filesystem::exists (file_, ec))
            throw EditError ("工程文件已被外部删除或移动：" + agent::pathToGenericUtf8 (file_)
                             + "。请使用 save_project 另存为新路径。");
        const auto current = computeFingerprint (file_);
        if (! (current == *savedFingerprint_))
            throw EditError ("工程文件已被外部修改：" + agent::pathToGenericUtf8 (file_)
                             + "。为避免覆盖他处修改，已拒绝保存；请重新打开或另存为其他路径。");
    }

    Actor actor_;
    std::filesystem::path file_;
    std::filesystem::path currentFile_;
    OpServices& services_;
    Session session_;
    bool loaded_ = false;
    bool isMidi_ = false;
    std::optional<FileFingerprint> savedFingerprint_;
    mutable std::mutex mu_;
};

} // namespace

std::unique_ptr<Backend> liveBackend (const std::string& client, const std::string& pipeName)
{
    return std::make_unique<LiveBackend> (client, pipeName);
}

std::unique_ptr<Backend> fileBackend (const std::string& client, const std::filesystem::path& file, OpServices& services)
{
    return std::make_unique<FileBackend> (client, file, services);
}

std::unique_ptr<Backend> chooseBackend (const std::string& client, const std::optional<std::filesystem::path>& file, OpServices& services)
{
    const std::string pipeName = defaultPipeName();
    auto ipc = IpcClient::connect (pipeName);

    if (file.has_value())
    {
        if (ipc)
        {
            try
            {
                const Json overview = ipc->call (client, "get_overview", Json::object());
                const std::string openFile = extractOpenFile (overview);
                if (! openFile.empty() && agent::pathsReferToSameFile (fromUtf8 (openFile), *file))
                    return std::make_unique<LiveBackend> (client, pipeName, std::move (ipc));
            }
            catch (const EditError&)
            {
                // If probing the running app fails, fall through to file mode.
            }
        }
        return fileBackend (client, *file, services);
    }

    if (ipc)
        return std::make_unique<LiveBackend> (client, pipeName, std::move (ipc));

    return std::make_unique<ErrorBackend> (
        "未检测到正在运行的 Barline（管道 " + pipeName
        + "）。请先启动 Barline 并确认已开启 Agent 访问，或使用 --file <工程文件.barline|.mid> 直接操作文件。");
}

} // namespace bl
