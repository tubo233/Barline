// Free sounds that can be downloaded.
#pragma once

#include "Http.h"

#include "core/Model.h"

#include <chrono>
#include <optional>
#include <vector>

namespace bl
{

struct PackFile
{
    std::string path; // relative, forward slashes; also the path below the pack's folder
    std::string url; // empty = raw file of repo/commit
    std::int64_t size = 0; // 0 = unknown
    std::string sha1; // Git blob hash: sha1("blob <size>\0" + content)
    std::string sha256; // of the content
};

struct SoundPack
{
    std::string id; // folder name below the library directory
    std::string name, englishName, collection, author;
    std::string license, licenseUrl, terms, page;
    Family family = Family::Other;
    enum class Kind : std::uint8_t { SoundFont, Sfz } kind = Kind::SoundFont;
    std::string repo, commit;
    std::vector<PackFile> files;
    struct Open { std::string articulation, path; };
    std::vector<Open> open; // what becomes playable: .sf2/.sf3/.sfz
    std::int64_t totalSize = 0;

    // false = found by online search. The licence is only what the uploader stated; such labels are often wrong, and the
    // user interface has to say so. Curated packs were checked by us.
    bool curated = true;
    std::string statedLicense; // search results: the site's label
    std::string externalPage; // set when there is no direct download: open this page in the browser instead

    std::string fileUrl (const PackFile&) const;
};

// resources/catalog.json. Throws EditError if it is damaged.
std::vector<SoundPack> loadCatalog (const std::filesystem::path&);
// Every word must occur in the names, family, collection, articulations or a built-in Chinese/English synonym list.
std::vector<SoundPack> searchCatalog (const std::vector<SoundPack>&, const std::string& query, std::optional<Family> = {});

// musical-artifacts.com, only sf2/sf3/sfz. Requests are at least 5 seconds apart (robots.txt) and cached for the session.
// Entries labelled copyrighted, "gray", non-commercial-unknown or without a licence are left out unless includeUnclear.
struct OnlineSearch
{
    std::string query;
    std::string format = "sf2"; // sf2, sf3, sfz
    bool includeUnclear = false;
};
struct OnlineResult { std::vector<SoundPack> packs; int hidden = 0; }; // hidden = left out because of their licence
OnlineResult searchOnline (const Http&, const OnlineSearch&, const std::atomic<bool>* cancel = nullptr,
                           const std::string& baseUrl = "https://musical-artifacts.com");

// Allows tests to inject the minimum gap, clock, and sleep callback for searchOnline without waiting 5 seconds.
struct OnlineSearchClock
{
    std::chrono::milliseconds minInterval { 5000 };
    std::function<std::chrono::steady_clock::time_point()> now;
    std::function<void (std::chrono::milliseconds)> sleep;
};
void setOnlineSearchClockForTest (OnlineSearchClock);
void clearOnlineSearchCacheForTest();

} // namespace bl
