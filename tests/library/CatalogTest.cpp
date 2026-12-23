#include "library/Catalog.h"
#include "core/Paths.h"
#include "core/ProjectEditor.h"
#include "LocalHttpServer.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace bl;
using namespace bl::test;

TEST_CASE ("loads real catalog.json and validates all 52 packs")
{
    const auto catalogPath = resourceDir() / "catalog.json";
    REQUIRE (std::filesystem::exists (catalogPath));

    const auto packs = loadCatalog (catalogPath);
    REQUIRE (packs.size() == 52);

    bool foundEncodedSpecial = false;
    for (const auto& p : packs)
    {
        CHECK (p.curated);
        CHECK_FALSE (p.id.empty());
        CHECK_FALSE (p.name.empty());
        CHECK_FALSE (p.files.empty());

        std::int64_t sum = 0;
        for (const auto& f : p.files)
        {
            sum += f.size;
            const std::string url = p.fileUrl (f);
            CHECK (isAllowedUrl (url));
            if (f.url.empty())
            {
                const std::string prefix = "https://raw.githubusercontent.com/" + p.repo + "/" + p.commit + "/";
                CHECK (url.starts_with (prefix));
                const std::string encodedPath = url.substr (prefix.size());
                CHECK (encodedPath.find (' ') == std::string::npos);
                CHECK (encodedPath.find ('#') == std::string::npos);
                CHECK (encodedPath.find (',') == std::string::npos);
                CHECK (encodedPath.find ('(') == std::string::npos);
                CHECK (encodedPath.find (')') == std::string::npos);
                CHECK (encodedPath.find ('\'') == std::string::npos);
                CHECK (encodedPath.find ('+') == std::string::npos);
                if (f.path.find (' ') != std::string::npos && f.path.find ('#') != std::string::npos)
                    foundEncodedSpecial = true;
            }
        }
        CHECK (p.totalSize == sum);
    }
    CHECK (foundEncodedSpecial);

    // Explicit encoding check for all special characters requested.
    SoundPack sample;
    sample.repo = "org/repo";
    sample.commit = "abc123";
    PackFile pf;
    pf.path = "dir/A#1, (b)'+c.wav";
    CHECK (sample.fileUrl (pf) == "https://raw.githubusercontent.com/org/repo/abc123/dir/A%231%2C%20%28b%29%27%2Bc.wav");
}

TEST_CASE ("damaged catalog throws EditError")
{
    const auto tmp = std::filesystem::temp_directory_path() / "barline_bad_catalog.json";
    {
        std::ofstream out (tmp, std::ios::binary);
        out << "{not valid json";
    }
    CHECK_THROWS_AS (loadCatalog (tmp), EditError);
    std::error_code ec;
    std::filesystem::remove (tmp, ec);
}

TEST_CASE ("Chinese and English catalog search")
{
    const auto packs = loadCatalog (resourceDir() / "catalog.json");

    const auto zhViolin = searchCatalog (packs, "小提琴");
    const auto enViolin = searchCatalog (packs, "violin");
    REQUIRE (zhViolin.size() >= 3);
    CHECK (zhViolin.size() == enViolin.size());

    const auto zither = searchCatalog (packs, "筝");
    REQUIRE_FALSE (zither.empty());
    bool hasDanTranh = false;
    for (const auto& p : zither)
        if (p.id == "dan-tranh")
            hasDanTranh = true;
    CHECK (hasDanTranh);

    // "harp" is not a harpsichord.
    const auto harps = searchCatalog (packs, "竖琴");
    REQUIRE_FALSE (harps.empty());
    for (const auto& h : harps)
        CHECK (h.id.find ("harpsichord") == std::string::npos);
    CHECK (searchCatalog (packs, "harp").front().id.find ("harpsichord") == std::string::npos);
    CHECK_FALSE (searchCatalog (packs, "harpsi").empty()); // while typing

    const auto pianos = searchCatalog (packs, "piano");
    REQUIRE (pianos.size() >= 3);
    for (const auto& p : pianos)
        CHECK (p.family == Family::Keys);

    const auto filtered = searchCatalog (packs, "piano", Family::Drums);
    CHECK (filtered.empty());

    const auto soloViolin = searchCatalog (packs, "solo violin");
    REQUIRE (soloViolin.size() >= 2);
}

TEST_CASE ("online search filters unclear licences, commercial rips, caches, and enforces 5s gap")
{
    clearOnlineSearchCacheForTest();

    auto fakeNow = std::chrono::steady_clock::now();
    std::vector<std::chrono::milliseconds> sleeps;
    OnlineSearchClock clock;
    clock.minInterval = std::chrono::milliseconds (5000);
    clock.now = [&] { return fakeNow; };
    clock.sleep = [&] (std::chrono::milliseconds d)
    {
        sleeps.push_back (d);
        fakeNow += d;
    };
    setOnlineSearchClockForTest (clock);

    LocalHttpServer srv;
    std::atomic<int> hits { 0 };
    const std::string payload = R"([
        {"id":1,"name":"Community Erhu","author":"Alice","license":"cc0","file":"https://example.com/erhu.sf2","file_hash":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","formats":["sf2"],"tags":["erhu"],"mirrors":[],"more_info":"https://example.com/info/1","url":"https://example.com/1","description":"Self-recorded acoustic erhu"},
        {"id":2,"name":"Clean Flute","author":"Bob","license":"by-3","file":null,"file_hash":"","formats":["sf2"],"tags":[],"mirrors":[],"more_info":"https://example.com/info/2","url":"https://example.com/2","description":"Recorded in studio"},
        {"id":3,"name":"Windows Microsoft GS Wavetable","author":"Anon","license":"public","file":"https://example.com/ms.sf2","file_hash":"","formats":["sf2"],"tags":[],"mirrors":[],"more_info":"https://example.com/info/3","url":"https://example.com/3","description":"Roland SC-55 classic"},
        {"id":4,"name":"Super Mario 64 SoundFont","author":"Anon","license":"cc0","file":"https://example.com/mario.sf2","file_hash":"","formats":["sf2"],"tags":[],"mirrors":[],"more_info":"https://example.com/info/4","url":"https://example.com/4","description":"Nintendo Pokemon ripped sounds"},
        {"id":5,"name":"Private Bank","author":"Eve","license":"copyright","file":"https://example.com/p.sf2","file_hash":"","formats":["sf2"],"tags":[],"mirrors":[],"more_info":"https://example.com/info/5","url":"https://example.com/5","description":"All rights reserved"},
        {"id":6,"name":"Gray Bank","author":"Mallory","license":"gray","file":"https://example.com/g.sf2","file_hash":"","formats":["sf2"],"tags":[],"mirrors":[],"more_info":"https://example.com/info/6","url":"https://example.com/6","description":"Unknown origin"},
        {"id":7,"name":"Mixed Bank","author":"Carol","license":"various","file":"https://example.com/v.sf2","file_hash":"","formats":["sf2"],"tags":[],"mirrors":[],"more_info":"https://example.com/info/7","url":"https://example.com/7","description":"Mixed"},
        {"id":8,"name":"No License","author":"Dan","license":"","file":"https://example.com/n.sf2","file_hash":"","formats":["sf2"],"tags":[],"mirrors":[],"more_info":"https://example.com/info/8","url":"https://example.com/8","description":"Missing license"},
        {"id":9,"name":"Kontakt Library","author":"Anon","license":"public","file":"https://example.com/k.sf2","file_hash":"","formats":["sf2"],"tags":[],"mirrors":[],"more_info":"https://example.com/info/9","url":"https://example.com/9","description":"Native Instruments rip"},
        {"id":10,"name":"Wrong Format","author":"Frank","license":"cc0","file":"https://example.com/w.sfz","file_hash":"","formats":["sfz"],"tags":[],"mirrors":[],"more_info":"https://example.com/info/10","url":"https://example.com/10","description":"SFZ only"}
    ])";

    srv.route ("/artifacts.json", [&] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        ++hits;
        sendResponse (sock, 200, "OK", { { "Content-Type", "application/json" } }, payload);
    });

    HttpSettings hs;
    hs.proxy = "direct";
    hs.retries = 0;
    Http http (hs);

    const auto res = searchOnline (http, { "erhu", "sf2", false }, nullptr, srv.url());
    REQUIRE (hits.load() == 1);
    REQUIRE (sleeps.empty());
    REQUIRE (res.packs.size() == 2);
    CHECK (res.hidden == 7);

    CHECK_FALSE (res.packs[0].curated);
    CHECK (res.packs[0].terms.find ("许可由上传者填写，未经核实") != std::string::npos);
    CHECK (res.packs[0].statedLicense == "cc0");
    REQUIRE (res.packs[0].files.size() == 1);
    CHECK (res.packs[0].files[0].sha256.size() == 64);

    CHECK (res.packs[1].files.empty());
    CHECK (res.packs[1].externalPage == "https://example.com/info/2");

    // Same query with includeUnclear=true hits cache (no extra HTTP call, no sleep).
    const auto allRes = searchOnline (http, { "erhu", "sf2", true }, nullptr, srv.url());
    CHECK (hits.load() == 1);
    CHECK (sleeps.empty());
    CHECK (allRes.packs.size() == 9);
    CHECK (allRes.hidden == 0);

    // Different uncached query must wait the full 5000 ms interval.
    (void) searchOnline (http, { "flute", "sf2", false }, nullptr, srv.url());
    CHECK (hits.load() == 2);
    REQUIRE (sleeps.size() == 1);
    CHECK (sleeps[0] == std::chrono::milliseconds (5000));

    // Restore default clock so other code isn't affected.
    setOnlineSearchClockForTest (OnlineSearchClock {});
    clearOnlineSearchCacheForTest();
}
