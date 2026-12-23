// Local connection between the running program and its helpers (command line, MCP server).
//
// Transport: a named pipe that only the current Windows user can open (explicit DACL, PIPE_REJECT_REMOTE_CLIENTS). The
// name contains a hash of the user's SID and the logon session. Messages are UTF-8 JSON, each preceded by its length as a
// 32-bit little-endian integer; at most 64 MB.
//
// Request:  {"id": 7, "op": "get_overview", "args": {...}, "client": "claude-code"}
// Response: {"id": 7, "result": {"ok": true, ...}}
#pragma once

#include "core/ProjectFile.h"

#include <functional>
#include <memory>
#include <string>

namespace bl
{

std::string defaultPipeName(); // $BARLINE_PIPE overrides it (tests, several instances)

class IpcServer
{
public:
    // Called on a connection's own thread, one request at a time per connection; blocks until the result is ready.
    using Handler = std::function<Json (const std::string& client, const std::string& op, const Json& args)>;

    IpcServer (std::string pipeName, Handler); // starts listening; throws EditError if another instance owns the name
    ~IpcServer(); // disconnects everybody and joins the threads, also while a handler is waiting for the caller's thread
    int connections() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class IpcClient
{
public:
    // nullptr if no program is running. Waits up to timeoutMs while all pipe instances are busy.
    static std::unique_ptr<IpcClient> connect (const std::string& pipeName, int timeoutMs = 2000);
    ~IpcClient();
    Json call (const std::string& client, const std::string& op, const Json& args); // throws EditError if the program goes away

private:
    IpcClient();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace bl
