// Where the program finds its own files. All narrow strings in Barline are UTF-8; resources/utf8.manifest makes that the
// process code page too, so that third-party code that opens files by narrow path works in any folder.
#pragma once

#include <filesystem>
#include <string>

namespace bl
{

// $BARLINE_RESOURCES if set, else "Resources" next to the executable. Contains verovio/ (music fonts) and kong/.
std::filesystem::path resourceDir();
std::filesystem::path executableDir();

std::string toUtf8 (const std::filesystem::path&);
std::filesystem::path fromUtf8 (const std::string&);

} // namespace bl
