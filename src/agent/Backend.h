// Where commands from the command line and from MCP clients are carried out.
#pragma once

#include "Ipc.h"

#include "core/Ops.h"

#include <optional>

namespace bl
{

class Backend
{
public:
    virtual ~Backend() = default;
    virtual Json call (const std::string& op, const Json& args) = 0; // {"ok":...}; never throws
    virtual std::string describe() const = 0; // "正在运行的 Barline" or "工程文件 D:/x.barline"
    virtual bool live() const = 0; // true = the program with its window
};

// The running program. Reconnects once if the program was restarted in between.
std::unique_ptr<Backend> liveBackend (const std::string& client, const std::string& pipeName);

// Works directly on a project file: loads it on the first call and saves after every successful change, atomically and
// only if the file was not changed by someone else in the meantime (compares size, time and hash; otherwise an error).
// `file` may be a .mid file: reading works, and changes require save_project with a path first.
// Undo works within one process. AgentMode is Direct. `services` supplies rendering and export.
std::unique_ptr<Backend> fileBackend (const std::string& client, const std::filesystem::path& file, OpServices& services);

// Chooses: an explicit file -> fileBackend, unless the running program has exactly this file open -> liveBackend.
// No file -> liveBackend if the program runs, otherwise an error backend that explains both ways.
std::unique_ptr<Backend> chooseBackend (const std::string& client, const std::optional<std::filesystem::path>& file, OpServices& services);

} // namespace bl
