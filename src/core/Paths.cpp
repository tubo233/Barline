#include "Paths.h"

#include <cstdlib>

#ifdef _WIN32
 #include <windows.h>
#endif

namespace bl
{

std::filesystem::path executableDir()
{
#ifdef _WIN32
    std::wstring buffer (32768, L'\0');
    buffer.resize (GetModuleFileNameW (nullptr, buffer.data(), static_cast<DWORD> (buffer.size())));
    return std::filesystem::path (buffer).parent_path();
#else
    return std::filesystem::canonical ("/proc/self/exe").parent_path();
#endif
}

std::filesystem::path resourceDir()
{
    if (const char* env = std::getenv ("BARLINE_RESOURCES"); env != nullptr && *env != 0)
        return fromUtf8 (env);
    return executableDir() / "Resources";
}

std::string toUtf8 (const std::filesystem::path& p)
{
    const auto s = p.u8string();
    return { s.begin(), s.end() };
}

std::filesystem::path fromUtf8 (const std::string& s)
{
    return std::filesystem::path (std::u8string (s.begin(), s.end()));
}

} // namespace bl
