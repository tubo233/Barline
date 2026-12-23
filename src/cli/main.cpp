#include "agent/AgentUtil.h"
#include "agent/Cli.h"
#include "app/Services.h"
#include "core/Paths.h"

#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
 #include <fcntl.h>
 #include <io.h>
 #include <windows.h>
#endif

namespace
{

// Listing every installed sound takes a moment, and most commands go to the running program or only touch notes.
// `screenshot`, `transport` and `suggest_sound_download` need the window and stay empty.
bl::OpServices lazyServices()
{
    using bl::Json;
    struct Lazy
    {
        std::once_flag once;
        std::unique_ptr<bl::Services> services;
        bl::OpServices ops;

        bl::OpServices& get()
        {
            std::call_once (once, [this]
            {
                services = std::make_unique<bl::Services> (bl::Settings::load());
                ops = services->ops();
            });
            return ops;
        }
    };
    const auto lazy = std::make_shared<Lazy>();

    bl::OpServices o;
    o.renderPreview = [lazy] (const bl::Project& p, const Json& args) { return lazy->get().renderPreview (p, args); };
    o.searchSounds = [lazy] (const Json& args) { return lazy->get().searchSounds (args); };
    o.soundExists = [lazy] (const bl::SoundRef& ref) { return lazy->get().soundExists (ref); };
    o.exportAudio = [lazy] (const bl::Project& p, const Json& args) { return lazy->get().exportAudio (p, args); };
    o.exportScore = [lazy] (const bl::Project& p, const Json& args) { return lazy->get().exportScore (p, args); };
    return o;
}

std::filesystem::path findGuidePath()
{
    const auto inResources = bl::resourceDir() / "AGENT.md";
    std::error_code ec;
    if (std::filesystem::exists (inResources, ec))
        return inResources;

    const auto exe = bl::executableDir();
    for (const auto& candidate : {
             exe / "AGENT.md",
             exe / "docs" / "AGENT.md",
             exe / ".." / ".." / ".." / "docs" / "AGENT.md",
             exe / ".." / ".." / "docs" / "AGENT.md"
         })
    {
        if (std::filesystem::exists (candidate, ec))
            return candidate;
    }
    return inResources;
}

#ifdef _WIN32
bool isRealConsole (DWORD stdHandleId, HANDLE& outHandle)
{
    outHandle = GetStdHandle (stdHandleId);
    if (outHandle == nullptr || outHandle == INVALID_HANDLE_VALUE)
        return false;
    if (GetFileType (outHandle) != FILE_TYPE_CHAR)
        return false;
    DWORD mode = 0;
    return GetConsoleMode (outHandle, &mode) != FALSE;
}

void writeUtf8ToConsoleOrStream (HANDLE consoleHandle, bool useConsole, std::ostream& stream, const std::string& utf8)
{
    if (utf8.empty())
        return;
    if (useConsole)
    {
        const std::wstring wide = bl::agent::utf8ToWide (utf8);
        DWORD written = 0;
        WriteConsoleW (consoleHandle, wide.data(), static_cast<DWORD> (wide.size()), &written, nullptr);
        return;
    }
    stream.write (utf8.data(), static_cast<std::streamsize> (utf8.size()));
    stream.flush();
}

struct ConsoleCpGuard
{
    UINT oldOutCp = 0;
    UINT oldInCp = 0;
    bool changed = false;

    explicit ConsoleCpGuard (bool active)
    {
        if (! active)
            return;
        oldOutCp = GetConsoleOutputCP();
        oldInCp = GetConsoleCP();
        SetConsoleOutputCP (CP_UTF8);
        SetConsoleCP (CP_UTF8);
        changed = true;
    }

    ~ConsoleCpGuard()
    {
        if (! changed)
            return;
        if (oldOutCp != 0)
            SetConsoleOutputCP (oldOutCp);
        if (oldInCp != 0)
            SetConsoleCP (oldInCp);
    }
};
#endif

} // namespace

#ifdef _WIN32
int wmain (int argc, wchar_t** argv)
{
    _setmode (_fileno (stdin), _O_BINARY);
    _setmode (_fileno (stdout), _O_BINARY);
    _setmode (_fileno (stderr), _O_BINARY);

    std::vector<std::string> args;
    args.reserve (static_cast<std::size_t> (argc > 1 ? argc - 1 : 0));
    for (int i = 1; i < argc; ++i)
        args.push_back (bl::agent::wideToUtf8 (argv[i]));

    auto services = lazyServices();
    const auto guide = findGuidePath();

    // MCP mode streams directly over binary stdin/stdout with no buffering or extra output.
    if (! args.empty() && args[0] == "mcp")
        return bl::runCli (args, std::cin, std::cout, std::cerr, services, guide);

    HANDLE hOut = nullptr;
    HANDLE hErr = nullptr;
    const bool outConsole = isRealConsole (STD_OUTPUT_HANDLE, hOut);
    const bool errConsole = isRealConsole (STD_ERROR_HANDLE, hErr);
    ConsoleCpGuard cpGuard (outConsole || errConsole);

    std::ostringstream outBuf;
    std::ostringstream errBuf;
    const int code = bl::runCli (args, std::cin, outBuf, errBuf, services, guide);
    writeUtf8ToConsoleOrStream (hOut, outConsole, std::cout, outBuf.str());
    writeUtf8ToConsoleOrStream (hErr, errConsole, std::cerr, errBuf.str());
    return code;
}
#else
int main (int argc, char** argv)
{
    std::vector<std::string> args;
    args.reserve (static_cast<std::size_t> (argc > 1 ? argc - 1 : 0));
    for (int i = 1; i < argc; ++i)
        args.emplace_back (argv[i]);

    auto services = lazyServices();
    return bl::runCli (args, std::cin, std::cout, std::cerr, services, findGuidePath());
}
#endif
