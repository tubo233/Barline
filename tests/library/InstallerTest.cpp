#include "library/Installer.h"
#include "LocalHttpServer.h"

#include <catch2/catch_test_macros.hpp>

#include <windows.h>
#include <bcrypt.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace bl;
using namespace bl::test;

namespace
{

struct TempLib
{
    std::filesystem::path dir;
    explicit TempLib (const std::string& tag)
    {
        static std::atomic<int> counter { 0 };
        dir = std::filesystem::temp_directory_path()
              / ("barline_inst_test_" + tag + "_" + std::to_string (++counter));
        std::error_code ec;
        std::filesystem::remove_all (dir, ec);
        std::filesystem::create_directories (dir, ec);
    }
    ~TempLib()
    {
        std::error_code ec;
        std::filesystem::remove_all (dir, ec);
    }
};

std::string hashHex (const std::string& data, const wchar_t* algName, bool gitBlob)
{
    BCRYPT_ALG_HANDLE alg = nullptr;
    REQUIRE (BCryptOpenAlgorithmProvider (&alg, algName, nullptr, 0) >= 0);
    DWORD objLen = 0;
    DWORD hashLen = 0;
    DWORD cb = 0;
    REQUIRE (BCryptGetProperty (alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR> (&objLen), sizeof (objLen), &cb, 0) >= 0);
    REQUIRE (BCryptGetProperty (alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR> (&hashLen), sizeof (hashLen), &cb, 0) >= 0);
    std::vector<UCHAR> obj (objLen);
    std::vector<UCHAR> dig (hashLen);
    BCRYPT_HASH_HANDLE hh = nullptr;
    REQUIRE (BCryptCreateHash (alg, &hh, obj.data(), objLen, nullptr, 0, 0) >= 0);
    if (gitBlob)
    {
        std::string hdr = "blob " + std::to_string (data.size());
        hdr.push_back ('\0');
        REQUIRE (BCryptHashData (hh, reinterpret_cast<PUCHAR> (hdr.data()), static_cast<ULONG> (hdr.size()), 0) >= 0);
    }
    if (! data.empty())
        REQUIRE (BCryptHashData (hh, reinterpret_cast<PUCHAR> (const_cast<char*> (data.data())), static_cast<ULONG> (data.size()), 0) >= 0);
    REQUIRE (BCryptFinishHash (hh, dig.data(), hashLen, 0) >= 0);
    BCryptDestroyHash (hh);
    BCryptCloseAlgorithmProvider (alg, 0);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    for (UCHAR b : dig)
    {
        out.push_back (kHex[(b >> 4) & 0x0F]);
        out.push_back (kHex[b & 0x0F]);
    }
    return out;
}

HttpSettings fastSettings()
{
    HttpSettings s;
    s.proxy = "direct";
    s.connectTimeoutMs = 3000;
    s.idleTimeoutMs = 5000;
    s.retries = 0;
    return s;
}

Transfer waitForPack (Installer& inst, const std::string& id, int timeoutMs = 8000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds (timeoutMs);
    while (std::chrono::steady_clock::now() < deadline)
    {
        for (const auto& t : inst.transfers())
        {
            if (t.packId == id
                && (t.state == Transfer::State::Done
                    || t.state == Transfer::State::Failed
                    || t.state == Transfer::State::Cancelled))
            {
                return t;
            }
        }
        std::this_thread::sleep_for (std::chrono::milliseconds (20));
    }
    FAIL ("timed out waiting for transfer: " + id);
    return {};
}

SoundPack makeSimplePack (const std::string& id, const std::string& path, const std::string& url,
                          const std::string& data, bool withSha1 = true, bool withSha256 = false)
{
    SoundPack p;
    p.id = id;
    p.name = id;
    p.author = "Test";
    p.license = "CC0";
    p.kind = SoundPack::Kind::SoundFont;
    PackFile f;
    f.path = path;
    f.url = url;
    f.size = static_cast<std::int64_t> (data.size());
    if (withSha1)
        f.sha1 = hashHex (data, BCRYPT_SHA1_ALGORITHM, true);
    if (withSha256)
        f.sha256 = hashHex (data, BCRYPT_SHA256_ALGORITHM, false);
    p.files.push_back (f);
    p.open.push_back ({ "", path });
    p.totalSize = f.size;
    return p;
}

} // namespace

TEST_CASE ("installs verified pack, keeps shared files separate, and protects uninstall")
{
    LocalHttpServer srv;
    const std::string sf2 = makeValidSf2Bytes (2048);
    const std::string wav = makeValidWavBytes (512);
    const std::string sfz = "<region> sample=Samples\\a.wav\n";

    srv.route ("/a.sf2", [&] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 200, "OK", {}, sf2);
    });
    srv.route ("/a.sfz", [&] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 200, "OK", {}, sfz);
    });
    srv.route ("/a.wav", [&] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 200, "OK", {}, wav);
    });

    TempLib lib ("basic");
    Installer inst (lib.dir, fastSettings());

    const auto p1 = makeSimplePack ("pack-one", "a.sf2", srv.url ("/a.sf2"), sf2, true, true);
    const auto p2 = makeSimplePack ("pack-two", "a.sf2", srv.url ("/a.sf2"), sf2, true, true);
    inst.start (p1);
    inst.start (p2);
    REQUIRE (waitForPack (inst, "pack-one").state == Transfer::State::Done);
    REQUIRE (waitForPack (inst, "pack-two").state == Transfer::State::Done);

    CHECK (std::filesystem::exists (lib.dir / "pack-one" / "a.sf2"));
    CHECK (std::filesystem::exists (lib.dir / "pack-two" / "a.sf2"));
    CHECK (std::filesystem::exists (lib.dir / "pack-one" / "barline-pack.json"));

    SoundPack sfzPack;
    sfzPack.id = "sfz-pack";
    sfzPack.name = "SFZ Pack";
    sfzPack.kind = SoundPack::Kind::Sfz;
    sfzPack.files = {
        { "inst.sfz", srv.url ("/a.sfz"), static_cast<std::int64_t> (sfz.size()), hashHex (sfz, BCRYPT_SHA1_ALGORITHM, true), "" },
        { "Samples/a.wav", srv.url ("/a.wav"), static_cast<std::int64_t> (wav.size()), hashHex (wav, BCRYPT_SHA1_ALGORITHM, true), "" },
    };
    sfzPack.open = { { "normal", "inst.sfz" } };
    sfzPack.totalSize = sfzPack.files[0].size + sfzPack.files[1].size;
    inst.start (sfzPack);
    REQUIRE (waitForPack (inst, "sfz-pack").state == Transfer::State::Done);

    CHECK (inst.installed().size() == 3);

    // Uninstall refuses foreign folders without barline-pack.json.
    std::filesystem::create_directories (lib.dir / "user-folder");
    std::ofstream (lib.dir / "user-folder" / "keep.txt") << "hi";
    CHECK_THROWS (inst.uninstall ("user-folder"));
    CHECK (std::filesystem::exists (lib.dir / "user-folder" / "keep.txt"));
    CHECK (inst.installed().size() == 3);

    inst.uninstall ("pack-one");
    CHECK_FALSE (std::filesystem::exists (lib.dir / "pack-one"));
    CHECK (std::filesystem::exists (lib.dir / "pack-two" / "a.sf2"));
}

TEST_CASE ("hash failure and bad signature fail without creating target folder")
{
    LocalHttpServer srv;
    const std::string good = makeValidSf2Bytes (1024);
    const std::string badHash = makeValidSf2Bytes (1024);
    std::string corrupted = good;
    corrupted[50] ^= 0xFF;

    std::atomic<int> badHits { 0 };
    srv.route ("/badhash.sf2", [&] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        ++badHits;
        sendResponse (sock, 200, "OK", {}, corrupted);
    });
    srv.route ("/badsig.sf2", [] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 200, "OK", {}, "MZ_not_a_soundfont_binary");
    });
    srv.route ("/badsfz.sfz", [] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 200, "OK", {}, "<region> sample=..\\..\\secret.wav\n");
    });

    TempLib lib ("verify");
    Installer inst (lib.dir, fastSettings());

    const auto pHash = makeSimplePack ("bad-hash", "a.sf2", srv.url ("/badhash.sf2"), badHash, true, false);
    inst.start (pHash);
    CHECK (waitForPack (inst, "bad-hash").state == Transfer::State::Failed);
    CHECK (badHits.load() == 2); // retried once
    CHECK_FALSE (std::filesystem::exists (lib.dir / "bad-hash"));

    const std::string fake = "MZ_not_a_soundfont_binary";
    const auto pSig = makeSimplePack ("bad-sig", "a.sf2", srv.url ("/badsig.sf2"), fake, true, false);
    inst.start (pSig);
    CHECK (waitForPack (inst, "bad-sig").state == Transfer::State::Failed);
    CHECK_FALSE (std::filesystem::exists (lib.dir / "bad-sig"));

    const std::string evilSfz = "<region> sample=..\\..\\secret.wav\n";
    const auto pSfz = makeSimplePack ("bad-sfz", "a.sfz", srv.url ("/badsfz.sfz"), evilSfz, true, false);
    inst.start (pSfz);
    CHECK (waitForPack (inst, "bad-sfz").state == Transfer::State::Failed);
    CHECK_FALSE (std::filesystem::exists (lib.dir / "bad-sfz"));
}

TEST_CASE ("cancel removes partial files; destructor preserves partial for resume")
{
    LocalHttpServer srv;
    const std::string payload = makeValidSf2Bytes (50000);
    std::atomic<int> mode { 0 };

    srv.route ("/slow.sf2", [&] (const HttpRequest& req, juce::StreamingSocket& sock, const std::atomic<bool>& stop)
    {
        if (mode.load() == 0)
        {
            std::ostringstream oss;
            oss << "HTTP/1.1 200 OK\r\nETag: \"s1\"\r\nAccept-Ranges: bytes\r\nContent-Length: "
                << payload.size() << "\r\nConnection: close\r\n\r\n";
            const auto h = oss.str();
            if (! writeAll (sock, h.data(), h.size(), &stop))
                return;
            for (std::size_t off = 0; off < payload.size() && ! stop.load(); off += 1000)
            {
                const std::size_t n = std::min<std::size_t> (1000, payload.size() - off);
                if (! writeAll (sock, payload.data() + off, n, &stop))
                    return;
                std::this_thread::sleep_for (std::chrono::milliseconds (40));
            }
            return;
        }

        std::int64_t start = 0;
        if (parseRangeStart (req.header ("range"), start) && req.header ("if-range") == "\"s1\"")
        {
            const std::string tail = payload.substr (static_cast<std::size_t> (start));
            sendResponse (sock, 206, "Partial Content",
                          { { "ETag", "\"s1\"" },
                            { "Content-Range", "bytes " + std::to_string (start) + "-" + std::to_string (payload.size() - 1) + "/" + std::to_string (payload.size()) } },
                          tail);
        }
        else
        {
            sendResponse (sock, 200, "OK", { { "ETag", "\"s1\"" } }, payload);
        }
    });

    TempLib lib ("cancel");
    const auto pack = makeSimplePack ("slow-pack", "a.sf2", srv.url ("/slow.sf2"), payload, true, false);

    // 1) Explicit cancel removes partial files.
    {
        Installer inst (lib.dir, fastSettings());
        inst.start (pack);
        std::this_thread::sleep_for (std::chrono::milliseconds (150));
        inst.cancel ("slow-pack");
        CHECK (waitForPack (inst, "slow-pack").state == Transfer::State::Cancelled);
        CHECK_FALSE (std::filesystem::exists (lib.dir / ".partial" / "slow-pack"));
        CHECK_FALSE (std::filesystem::exists (lib.dir / "slow-pack"));
    }

    // 2) Shutdown keeps partial files; next Installer resumes using Range.
    {
        Installer inst1 (lib.dir, fastSettings());
        inst1.start (pack);
        std::this_thread::sleep_for (std::chrono::milliseconds (180));
    }
    REQUIRE (std::filesystem::exists (lib.dir / ".partial" / "slow-pack" / "a.sf2"));
    CHECK_FALSE (std::filesystem::exists (lib.dir / "slow-pack"));

    // Simulate leftover folder without barline-pack.json: must not appear installed.
    std::filesystem::create_directories (lib.dir / "crashed-pack");
    {
        Installer inst2 (lib.dir, fastSettings());
        CHECK (inst2.installed().empty());
        mode.store (1);
        srv.clearRequests();
        inst2.start (pack);
        REQUIRE (waitForPack (inst2, "slow-pack").state == Transfer::State::Done);
        CHECK (inst2.installed().size() == 1);
        bool sawRange = false;
        for (const auto& r : srv.requests())
            if (! r.header ("range").empty())
                sawRange = true;
        CHECK (sawRange);
    }
}

TEST_CASE ("refuses malicious catalog paths and malicious zip archives")
{
    LocalHttpServer srv;
    const std::string sf2 = makeValidSf2Bytes (512);
    srv.route ("/ok.sf2", [&] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
    {
        sendResponse (sock, 200, "OK", {}, sf2);
    });

    const std::vector<std::string> badPaths {
        "../x.sf2",
        "..\\x.sf2",
        "C:\\x.sf2",
        "/x.sf2",
        "\\\\server\\x.sf2",
        "CON",
        "CON.sf2",
        "a/../../x.sf2",
        std::string (250, 'a') + ".sf2",
        "trailing ",
        "trailing.",
    };

    TempLib lib ("evil");
    Installer inst (lib.dir, fastSettings());

    // Malicious catalog paths.
    for (std::size_t i = 0; i < badPaths.size(); ++i)
    {
        const std::string id = "bad-cat-" + std::to_string (i);
        const auto p = makeSimplePack (id, badPaths[i], srv.url ("/ok.sf2"), sf2, false, false);
        inst.start (p);
        CHECK (waitForPack (inst, id).state == Transfer::State::Failed);
        CHECK_FALSE (std::filesystem::exists (lib.dir / id));
    }

    // Helper to test a raw zip payload served from the local server.
    auto testZip = [&] (const std::string& id, const std::string& zipBytes) -> Transfer
    {
        const std::string route = "/" + id + ".zip";
        srv.route (route, [zipBytes] (const HttpRequest&, juce::StreamingSocket& sock, const std::atomic<bool>&)
        {
            sendResponse (sock, 200, "OK", {}, zipBytes);
        });
        SoundPack p;
        p.id = id;
        p.name = id;
        p.files = { { "pkg.zip", srv.url (route), static_cast<std::int64_t> (zipBytes.size()), "", hashHex (zipBytes, BCRYPT_SHA256_ALGORITHM, false) } };
        p.totalSize = static_cast<std::int64_t> (zipBytes.size());
        inst.start (p);
        return waitForPack (inst, id);
    };

    // Malicious paths inside zip.
    for (std::size_t i = 0; i < badPaths.size(); ++i)
    {
        const std::string id = "bad-zip-" + std::to_string (i);
        const std::string z = buildTestZip ({ { badPaths[i], sf2 } });
        CHECK (testZip (id, z).state == Transfer::State::Failed);
        CHECK_FALSE (std::filesystem::exists (lib.dir / id));
    }

    // Encrypted zip.
    {
        TestZipEntry e { "a.sf2", sf2 };
        e.flags = 0x0001;
        CHECK (testZip ("zip-enc", buildTestZip ({ e })).state == Transfer::State::Failed);
    }

    // Zip bomb (ratio > 200).
    {
        TestZipEntry e { "bomb.sf2", std::string (200 * 1024, '\0') };
        e.deflateCompress = true;
        CHECK (testZip ("zip-bomb", buildTestZip ({ e })).state == Transfer::State::Failed);
    }

    // Zip bomb with spoofed small uncompressed size.
    {
        TestZipEntry e { "spoof.sf2", makeValidSf2Bytes (8192) };
        e.deflateCompress = true;
        e.spoofUncompressedSize = true;
        e.spoofedSize = 100;
        CHECK (testZip ("zip-spoof", buildTestZip ({ e })).state == Transfer::State::Failed);
    }

    // Zip containing exe/bat/js/lnk alongside valid sf2: executables must never be extracted.
    {
        const std::string z = buildTestZip ({
            { "good.sf2", sf2 },
            { "readme.txt", "hello" },
            { "evil.exe", "MZbad" },
            { "run.bat", "echo hi" },
            { "bad.js", "alert(1)" },
            { "jump.lnk", "lnk" },
            { "barline-pack.json", "{\"id\":\"forged\"}" },
        });
        REQUIRE (testZip ("zip-mixed", z).state == Transfer::State::Done);
        const auto folder = lib.dir / "zip-mixed";
        CHECK (std::filesystem::exists (folder / "good.sf2"));
        CHECK (std::filesystem::exists (folder / "readme.txt"));
        CHECK_FALSE (std::filesystem::exists (folder / "evil.exe"));
        CHECK_FALSE (std::filesystem::exists (folder / "run.bat"));
        CHECK_FALSE (std::filesystem::exists (folder / "bad.js"));
        CHECK_FALSE (std::filesystem::exists (folder / "jump.lnk"));
    }

    // Zip containing only executables fails.
    {
        const std::string z = buildTestZip ({ { "evil.exe", "MZbad" } });
        CHECK (testZip ("zip-only-exe", z).state == Transfer::State::Failed);
        CHECK_FALSE (std::filesystem::exists (lib.dir / "zip-only-exe"));
    }

    // Symlink entry inside zip fails.
    {
        TestZipEntry e { "link.sf2", "../../etc/passwd" };
        e.versionMadeBy = (3u << 8) | 20u;
        e.extAttr = 0xA1FF0000u;
        CHECK (testZip ("zip-symlink", buildTestZip ({ e })).state == Transfer::State::Failed);
    }
}
