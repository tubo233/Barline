#include "core/Paths.h"

#include <catch2/catch_test_macros.hpp>

#include <fstream>

#ifdef _WIN32
 #include <windows.h>
#endif

using namespace bl;

TEST_CASE ("narrow paths are UTF-8 for third-party code too")
{
#ifdef _WIN32
    CHECK (GetACP() == CP_UTF8);
#endif
    const auto dir = std::filesystem::temp_directory_path() / fromUtf8 ("barline 测试 é");
    std::filesystem::create_directories (dir);
    const auto file = toUtf8 (dir / fromUtf8 ("琵琶.txt"));
    std::ofstream (file) << "ok"; // opens by narrow string, as Verovio does
    CHECK (std::filesystem::exists (fromUtf8 (file)));
    std::filesystem::remove_all (dir);
}

TEST_CASE ("resources are next to the program")
{
    CHECK (std::filesystem::exists (resourceDir() / "verovio" / "fonts"));
}
