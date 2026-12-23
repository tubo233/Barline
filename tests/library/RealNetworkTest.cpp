// Real downloads. Hidden; run with  BARLINE_PROXY=http://host:port test_library [real]
#include "core/Paths.h"
#include "library/Installer.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

using namespace bl;

namespace
{
HttpSettings network()
{
    const char* proxy = std::getenv ("BARLINE_PROXY");
    return { proxy != nullptr ? proxy : "" };
}

const SoundPack& pick (const std::vector<SoundPack>& catalog, const std::string& id)
{
    for (const auto& p : catalog)
        if (p.id == id)
            return p;
    throw std::runtime_error (id);
}

Transfer wait (const Installer& installer, const std::string& id, std::int64_t untilBytes = -1)
{
    const auto start = std::chrono::steady_clock::now();
    for (;;)
    {
        for (const auto& t : installer.transfers())
            if (t.packId == id)
            {
                if (t.state == Transfer::State::Done || t.state == Transfer::State::Failed || t.state == Transfer::State::Cancelled)
                    return t;
                if (untilBytes >= 0 && t.received >= untilBytes)
                    return t;
            }
        if (std::chrono::steady_clock::now() - start > std::chrono::seconds (100))
            throw std::runtime_error ("timeout");
        std::this_thread::sleep_for (std::chrono::milliseconds (50));
    }
}
} // namespace

TEST_CASE ("downloads curated packs from the real servers", "[.real]")
{
    const auto dir = std::filesystem::temp_directory_path() / fromUtf8 ("barline 下载测试");
    std::filesystem::remove_all (dir);
    const auto catalog = loadCatalog (resourceDir() / "catalog.json");

    SECTION ("an SFZ instrument, file by file")
    {
        Installer installer (dir, network());
        installer.start (pick (catalog, "darbuka"));
        const auto t = wait (installer, "darbuka");
        INFO (t.error);
        REQUIRE (t.state == Transfer::State::Done);
        REQUIRE (installer.installed().size() == 1);
        const auto pack = installer.installed().front();
        CHECK (std::filesystem::exists (pack.folder / fromUtf8 (pack.pack.open.front().path)));
        CHECK (pack.pack.license == "CC0 1.0");
        if (const char* keep = std::getenv ("BARLINE_TEST_KEEP")) // to try the packs in the program
            std::filesystem::copy (dir, fromUtf8 (keep), std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
        installer.uninstall ("darbuka");
        CHECK (installer.installed().empty());
    }

    SECTION ("a SoundFont, interrupted and resumed")
    {
        std::int64_t before = 0;
        {
            Installer installer (dir, network());
            installer.start (pick (catalog, "musescore-general"));
            const auto t = wait (installer, "musescore-general", 6'000'000);
            INFO (t.error);
            REQUIRE (t.state == Transfer::State::Running);
            before = t.received;
        }
        Installer installer (dir, network());
        CHECK (installer.installed().empty());
        installer.start (pick (catalog, "musescore-general"));
        std::int64_t first = 0;
        for (int i = 0; i < 400 && first == 0; ++i, std::this_thread::sleep_for (std::chrono::milliseconds (20)))
            for (const auto& t : installer.transfers())
                first = t.received;
        const auto t = wait (installer, "musescore-general");
        INFO (t.error);
        REQUIRE (t.state == Transfer::State::Done);
        CHECK (first >= before - 1'000'000); // continued instead of starting over
        std::printf ("interrupted at %lld, resumed at %lld\n", static_cast<long long> (before), static_cast<long long> (first));
        CHECK (std::filesystem::file_size (dir / "musescore-general" / "MuseScore_General.sf3") == 39900972);
    }
    std::filesystem::remove_all (dir);
}

TEST_CASE ("searches the real online archive", "[.real]")
{
    const Http http (network());
    const auto result = searchOnline (http, { "erhu", "sf2", false });
    for (const auto& p : result.packs)
        std::printf ("%s | %s | %s\n", p.name.c_str(), p.statedLicense.c_str(), p.files.empty() ? p.externalPage.c_str() : p.files.front().url.c_str());
    std::printf ("hidden: %d\n", result.hidden);
    CHECK (! result.packs.empty());
    CHECK (result.hidden > 0);
    for (const auto& p : result.packs)
        CHECK_FALSE (p.curated);
}
