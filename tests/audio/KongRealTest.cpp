#include "audio/KongLibrary.h"
#include "audio/SoundSource.h"

#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <string_view>
#include <vector>

using namespace bl;

namespace
{

std::filesystem::path kongRootFromEnv()
{
    const char* env = std::getenv ("BARLINE_KONG_DIR");
    if (! env || *env == '\0')
        return {};
    return std::filesystem::path (std::u8string (reinterpret_cast<const char8_t*> (env), std::strlen (env)));
}

std::filesystem::path worktreeRoot()
{
    // __FILE__ is UTF-8 under /utf-8; construct via u8string to avoid ANSI codepage conversion on Windows.
    const std::string_view self (__FILE__);
    return std::filesystem::path (std::u8string (reinterpret_cast<const char8_t*> (self.data()), self.size()))
        .parent_path().parent_path().parent_path();
}

std::string pathToUtf8 (const std::filesystem::path& path)
{
    const auto u8 = path.u8string();
    return std::string (reinterpret_cast<const char*> (u8.data()), u8.size());
}

std::string sha256Hex (const void* raw, std::size_t size)
{
    static constexpr std::array<std::uint32_t, 64> k { {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    } };
    std::array<std::uint32_t, 8> h {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };

    const auto* src = static_cast<const std::uint8_t*> (raw);
    std::vector<std::uint8_t> msg (src, src + size);
    const std::uint64_t bitLen = static_cast<std::uint64_t> (size) * 8u;
    msg.push_back (0x80u);
    while ((msg.size() % 64u) != 56u)
        msg.push_back (0u);
    for (int i = 7; i >= 0; --i)
        msg.push_back (static_cast<std::uint8_t> ((bitLen >> (i * 8)) & 0xFFu));

    std::array<std::uint32_t, 64> w {};
    for (std::size_t off = 0; off < msg.size(); off += 64)
    {
        for (std::size_t i = 0; i < 16; ++i)
        {
            const std::size_t p = off + i * 4;
            w[i] = (static_cast<std::uint32_t> (msg[p]) << 24)
                   | (static_cast<std::uint32_t> (msg[p + 1]) << 16)
                   | (static_cast<std::uint32_t> (msg[p + 2]) << 8)
                   | static_cast<std::uint32_t> (msg[p + 3]);
        }
        for (std::size_t i = 16; i < 64; ++i)
        {
            const std::uint32_t s0 = std::rotr (w[i - 15], 7) ^ std::rotr (w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = std::rotr (w[i - 2], 17) ^ std::rotr (w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        auto a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (std::size_t i = 0; i < 64; ++i)
        {
            const std::uint32_t s1 = std::rotr (e, 6) ^ std::rotr (e, 11) ^ std::rotr (e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t t1 = hh + s1 + ch + k[i] + w[i];
            const std::uint32_t s0 = std::rotr (a, 2) ^ std::rotr (a, 13) ^ std::rotr (a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = s0 + maj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    std::ostringstream oss;
    oss << std::hex << std::setfill ('0');
    for (auto v : h)
        oss << std::setw (8) << v;
    return oss.str();
}

// Reads stream 0 and per-block mid/side flag directly from raw NCW bytes so we can verify SHA-256 bit-for-bit against ncw_reference.json.
SampleData decodeFirstStreamRef (const std::filesystem::path& path, std::vector<std::uint8_t>& blockFlags)
{
    std::ifstream in (path, std::ios::binary | std::ios::ate);
    const auto sz = static_cast<std::size_t> (in.tellg());
    in.seekg (0);
    std::vector<std::uint8_t> b (sz);
    in.read (reinterpret_cast<char*> (b.data()), static_cast<std::streamsize> (sz));

    auto u16 = [&] (std::size_t o) -> std::uint16_t { return static_cast<std::uint16_t> (b[o] | (b[o + 1] << 8)); };
    auto i16 = [&] (std::size_t o) -> std::int16_t { return static_cast<std::int16_t> (u16 (o)); };
    auto u32 = [&] (std::size_t o) -> std::uint32_t {
        return static_cast<std::uint32_t> (b[o]) | (static_cast<std::uint32_t> (b[o + 1]) << 8)
               | (static_cast<std::uint32_t> (b[o + 2]) << 16) | (static_cast<std::uint32_t> (b[o + 3]) << 24);
    };
    auto i32 = [&] (std::size_t o) -> std::int32_t { return static_cast<std::int32_t> (u32 (o)); };

    const std::uint16_t bits = u16 (10);
    const std::uint32_t rate = u32 (12);
    const std::uint32_t frames = u32 (16);
    const std::uint32_t tbl = u32 (20);
    const std::uint32_t b0 = u32 (24);
    const std::size_t nblk = (b0 - tbl) / 4 - 1;
    blockFlags.assign (nblk, 0);

    SampleData out;
    out.rate = static_cast<double> (rate);
    out.left.resize (frames);
    const float invScale = 1.0f / static_cast<float> (std::ldexp (1.0, bits - 1));

    for (std::size_t bi = 0; bi < nblk; ++bi)
    {
        const std::size_t pos = b0 + u32 (tbl + bi * 4);
        const std::int32_t base = i32 (pos + 4);
        const std::int16_t bw = i16 (pos + 8);
        blockFlags[bi] = static_cast<std::uint8_t> (i16 (pos + 10));
        const int width = bw != 0 ? std::abs (static_cast<int> (bw)) : static_cast<int> (bits);
        std::int32_t nums[512] {};
        const std::uint32_t mask = width == 32 ? 0xFFFFFFFFu : ((1u << width) - 1u);
        const std::uint32_t sign = 1u << (width - 1);
        for (std::size_t i = 0; i < 512; ++i)
        {
            const std::size_t bitPos = i * static_cast<std::size_t> (width);
            const std::size_t by = pos + 16 + (bitPos >> 3);
            const unsigned bt = static_cast<unsigned> (bitPos & 7);
            std::uint64_t w = 0;
            for (int k = 0; k < 5 && by + k < b.size(); ++k)
                w |= static_cast<std::uint64_t> (b[by + k]) << (k * 8);
            const std::uint32_t raw = static_cast<std::uint32_t> (w >> bt) & mask;
            nums[i] = width == 32 ? static_cast<std::int32_t> (raw)
                                  : (static_cast<std::int32_t> (raw ^ sign) - static_cast<std::int32_t> (sign));
        }
        std::int32_t vals[512] {};
        if (bw > 0)
        {
            vals[0] = base;
            std::uint32_t acc = static_cast<std::uint32_t> (base);
            for (std::size_t i = 1; i < 512; ++i)
            {
                acc += static_cast<std::uint32_t> (nums[i - 1]);
                vals[i] = static_cast<std::int32_t> (acc);
            }
        }
        else
        {
            std::memcpy (vals, nums, sizeof (vals));
        }
        const std::size_t fb = bi * 512;
        const std::size_t cnt = std::min<std::size_t> (512, frames - fb);
        for (std::size_t i = 0; i < cnt; ++i)
            out.left[fb + i] = static_cast<float> (vals[i]) * invScale;
    }
    return out;
}

std::vector<std::string> scanPatchList()
{
    // Covers palette4.py plus additional instruments requested for resources/kong/presets.json.
    return {
        // Bamboo flute (Qu Di & Bang Di)
        "DiZi/01CMedLeg", "DiZi/13C-Med", "DiZi/14CSoftLeg", "DiZi/16D-HStac",
        "DiZi/20MedFlutterLeg", "DiZi/Chinee Bang Di",
        // Xiao, Sheng, SuoNa, GuanZi, BaWu, HuLuSi, Xun
        "Xiao/01SusVibLeg", "Xiao/02VibSoft", "Xiao/08StacLeg",
        "Sheng/01vibSoftLeg", "Sheng/02SusHardLeg", "Sheng/04susLegMw", "Sheng/06Flutter",
        "Sheng/09Stac", "Sheng/11SusFPFSlw",
        "SuoNa/01DSusLeg", "SuoNa/04GSusLeg", "SuoNa/06Ensamble", "SuoNa/07DStac",
        "SuoNa/08Flutter", "SuoNa/14DMedVibLeg", "SuoNa/19GVibGraceUp", "SuoNa/20GMedVib",
        "GuanZi/GuanZi-a", "GuanZi/GuanZi-b", "GuanZi/GuanZi-c",
        "BaWu/01Vibsoft1+Re", "BaWu/06Vibloud+Re", "BaWu/10Stac+Re",
        "HuLuSi/01CSusLeg", "HuLuSi/02CVibLeg", "HuLuSi/06CStacLeg",
        "Xun/01Vib-Soft", "Xun/04SusVibLeg", "Xun/10VibStillLeg",
        // Bowed strings
        "ErHu I/01SusMpLeg", "ErHu I/02SusMfLeg", "ErHu I/04VibVelLeg", "ErHu I/07SusEnsemble", "ErHu I/12Bow+Stac",
        "ErHu II/01VibLeg", "ErHu II/06VibLeg", "ErHu II/07Grace1", "ErHu II/09TremoloPf+TrillVel", "ErHu II/10PiZZ", "ErHu II/12VibGrace",
        "ZhongHu/01VibLeg", "ZhongHu/08MedSusLeg", "ZhongHu/11Stac", "ZhongHu/12TremoloVel",
        "GaoHu/02MedVibLeg1", "GaoHu/05VibVelFstLeg", "GaoHu/09Stac",
        "Ban Hu/01VibBasic+Re", "Ban Hu/02SusBasic+Re", "Ban Hu/03VibLeg+Re", "Ban Hu/11TremoloVelRe",
        "Jing Hu/Jing Hu-a", "Jing Hu/Jing Hu-b",
        "MaTouQin/01SoftLeg", "MaTouQin/02Mellow", "MaTouQin/10Stac",
        // Plucked strings
        "PiPa/01SusRoll", "PiPa/04VibLeg", "PiPa/10Soft", "PiPa/11BrightSus",
        "PiPa/12RollVel", "PiPa/13SoftRollPenv", "PiPa/14MedRollPenv",
        "PiPa/PiPa CY SUS", "PiPa/PiPa ZY SUS", "PiPa/PiPa FY", "PiPa/PiPa XY 1P",
        "SanXian/04SusLegRollMW", "SanXian/11Stac", "SanXian/12Harmonics", "SanXian/13Roll", "SanXian/SanXian-a",
        "YangQin/01Sus", "YangQin/02susRoll", "YangQin/04SusVel+Roll", "YangQin/06Fanzhu", "YangQin/YangQin-a",
        "GuZheng/01SusLeg", "GuZheng/18SusFstPenv", "GuZheng/19Harmonics",
        "Gu Qin/02GouLeg2", "Gu Qin/12Harmonics",
        "Liu Qin/01SusVelARe", "Liu Qin/11Roll9+Re",
        // Percussion & bells
        "kong/gu/gu bian", "kong/gu/tang gu", "kong/gu/pai gu", "kong/gu/da gu",
        "kong/Luo/di yin da luo", "kong/Luo/gao bian da luo", "kong/Luo/gao yin luo",
        "kong/nao bo/di yin da bo", "kong/nao bo/zhong yin bo",
        "kong/zhong ling/bian zhong", "kong/ban gu"
    };
}

void writeCompactMap (const std::filesystem::path& outPath, const std::vector<KongPatch>& patches)
{
    std::filesystem::create_directories (outPath.parent_path());
    std::ofstream out (outPath, std::ios::binary);
    out << "[\n";
    for (std::size_t pi = 0; pi < patches.size(); ++pi)
    {
        const Json pj = kongPatchToJson (patches[pi]);
        out << "  {\"id\":" << pj["id"].dump() << ",\"takes\":[\n";
        const auto& takes = pj["takes"];
        for (std::size_t ti = 0; ti < takes.size(); ++ti)
        {
            out << "    " << takes[ti].dump();
            if (ti + 1 < takes.size())
                out << ",";
            out << "\n";
        }
        out << "  ]}";
        if (pi + 1 < patches.size())
            out << ",";
        out << "\n";
    }
    out << "]\n";
}

} // namespace

TEST_CASE ("NCW matches 24 reference files and decodes stereo smoothly", "[kong]")
{
    const auto root = kongRootFromEnv();
    if (root.empty() || ! KongLibrary::looksValid (root))
        SKIP ("BARLINE_KONG_DIR not set or invalid");

    std::filesystem::path refPath;
    if (const char* envRef = std::getenv ("BARLINE_NCW_REF"))
    {
        const std::string_view sv (envRef);
        refPath = std::filesystem::path (std::u8string (reinterpret_cast<const char8_t*> (sv.data()), sv.size()));
    }
    else
    {
        refPath = worktreeRoot().parent_path().parent_path() / u8"2026-12-23_采样器" / u8"输入" / "ncw_reference.json";
    }

    REQUIRE (std::filesystem::exists (refPath));
    std::ifstream in (refPath, std::ios::binary);
    const Json ref = Json::parse (in);

    int verified = 0;
    for (auto it = ref.begin(); it != ref.end(); ++it)
    {
        const std::string rel = it.key();
        const Json& exp = it.value();
        const auto file = root / std::filesystem::path (std::u8string (reinterpret_cast<const char8_t*> (rel.data()), rel.size()));
        INFO ("file=" << rel);
        REQUIRE (std::filesystem::exists (file));

        // 1. Exact stream-0 verification against four_reader.py reference
        std::vector<std::uint8_t> blockFlags;
        const auto s0 = decodeFirstStreamRef (file, blockFlags);
        CHECK (static_cast<int> (s0.rate) == exp["rate"].get<int>());
        CHECK (s0.frames() == exp["frames"].get<std::int64_t>());
        const auto sha = sha256Hex (s0.left.data(), s0.left.size() * sizeof (float));
        CHECK (sha == exp["sha256"].get<std::string>());

        float peak0 = 0.0f;
        for (float v : s0.left)
            peak0 = std::max (peak0, std::abs (v));
        CHECK (std::abs (peak0 - exp["peak"].get<float>()) < 1e-6f);

        const auto& firstExp = exp["first"];
        for (std::size_t k = 0; k < 4; ++k)
            CHECK (std::abs (s0.left[2000 + k] - firstExp[k].get<float>()) < 1e-6f);

        // 2. Full stereo decode via loadSample()
        const auto full = loadSample (file);
        CHECK (static_cast<int> (full->rate) == exp["rate"].get<int>());
        CHECK (full->frames() == exp["frames"].get<std::int64_t>());
        REQUIRE (full->right.size() == full->left.size());

        float peakStereo = 0.0f;
        double maxStream0Diff = 0.0;
        for (std::size_t i = 0; i < full->left.size(); ++i)
        {
            const float l = full->left[i];
            const float r = full->right[i];
            CHECK (std::isfinite (l));
            CHECK (std::isfinite (r));
            peakStereo = std::max (peakStereo, std::max (std::abs (l), std::abs (r)));
            const bool isMs = (blockFlags[i / 512] & 1u) != 0;
            const double rec0 = isMs ? (0.5 * (static_cast<double> (l) + static_cast<double> (r))) : static_cast<double> (l);
            maxStream0Diff = std::max (maxStream0Diff, std::abs (rec0 - static_cast<double> (s0.left[i])));
        }
        CHECK (peakStereo <= 1.2f);
        CHECK (maxStream0Diff < 1e-6);

        // 3. Partial load prefix matches full load
        const auto part = loadSample (file, 0.25);
        REQUIRE (part->frames() <= full->frames());
        CHECK (part->left[1000] == full->left[1000]);
        CHECK (part->right[1000] == full->right[1000]);
        ++verified;
    }
    std::cout << "[ncw] verified " << verified << " reference files (exact SHA-256 on stream 0 + stereo continuity)\n";

    // True stereo mid/side transition continuity check on GuZheng
    const auto gzFile = root / "Chinee GuZheng" / "01SusLeg Samples" / "01SusLeg1-1001m1-01.ncw";
    if (std::filesystem::exists (gzFile))
    {
        const auto gz = loadSample (gzFile);
        double interiorSum = 0.0;
        std::size_t interiorCnt = 0;
        double boundarySum = 0.0;
        std::size_t boundaryCnt = 0;
        for (std::size_t i = 1; i < gz->left.size(); ++i)
        {
            const double d = std::abs (gz->left[i] - gz->left[i - 1]) + std::abs (gz->right[i] - gz->right[i - 1]);
            if ((i & 511u) == 0)
            {
                boundarySum += d;
                ++boundaryCnt;
            }
            else
            {
                interiorSum += d;
                ++interiorCnt;
            }
        }
        const double ratio = (boundarySum / boundaryCnt) / (interiorSum / interiorCnt + 1e-12);
        std::cout << "[ncw] GuZheng 512-frame boundary/interior jump ratio = " << ratio << "\n";
        CHECK (ratio < 1.5);
    }
}

TEST_CASE ("KongLibrary analyses real patches and validates presets", "[kong]")
{
    const auto root = kongRootFromEnv();
    if (root.empty() || ! KongLibrary::looksValid (root))
        SKIP ("BARLINE_KONG_DIR not set or invalid");

    KongLibrary lib (root);
    const auto ids = lib.patchIds();
    CHECK (ids.size() > 100);

    const auto t0 = std::chrono::steady_clock::now();
    const auto pipa = lib.analyse ("PiPa/11BrightSus");
    const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
    REQUIRE (pipa.takes.size() >= 1);
    std::cout << "[kong] PiPa/11BrightSus analysed in " << ms << " ms, takes=" << pipa.takes.size()
              << " take0 root=" << pipa.takes[0].root << " agree=" << pipa.takes[0].agreement << "\n";
    CHECK (pipa.takes[0].agreement > 0.85);

    const auto mapPath = worktreeRoot() / "resources" / "kong" / "map.json";
    const auto presetsPath = worktreeRoot() / "resources" / "kong" / "presets.json";
    if (! std::filesystem::exists (mapPath) || ! std::filesystem::exists (presetsPath))
        SKIP ("map.json or presets.json not generated yet");

    std::ifstream mapIn (mapPath, std::ios::binary);
    const Json mapJson = Json::parse (mapIn);
    std::map<std::string, KongPatch> patchMap;
    for (const auto& entry : mapJson)
    {
        auto kp = kongPatchFromJson (entry);
        patchMap.emplace (kp.id, std::move (kp));
    }

    std::ifstream presetIn (presetsPath, std::ios::binary);
    const Json presets = Json::parse (presetIn);

    int checkedPresets = 0;
    int failedNotes = 0;
    for (const auto& p : presets)
    {
        const std::string id = p.at ("id").get<std::string>();
        const std::string name = p.at ("name").get<std::string>();
        const std::string family = p.at ("family").get<std::string>();
        if (family == "drums" || p.value ("percussive", false))
        {
            if (p.contains ("kit") && p["kit"].is_array())
            {
                for (const auto& kp : p["kit"])
                {
                    const std::string kpatch = kp.at ("patch").get<std::string>();
                    const std::string kfile = kp.at ("file").get<std::string>();
                    const int kkey = kp.at ("key").get<int>();
                    auto kitIt = patchMap.find (kpatch);
                    INFO ("kit key=" << kkey << " patch=" << kpatch << " file=" << kfile);
                    REQUIRE (kitIt != patchMap.end());
                    bool foundFile = false;
                    for (const auto& t : kitIt->second.takes)
                        if (std::find (t.files.begin(), t.files.end(), kfile) != t.files.end())
                            foundFile = true;
                    CHECK (foundFile);
                }
            }
            continue;
        }

        const std::string patchId = p.at ("patch").get<std::string>();
        auto it = patchMap.find (patchId);
        INFO ("preset=" << id << " patch=" << patchId);
        REQUIRE (it != patchMap.end());

        const auto inst = lib.build (it->second, p);
        SamplerSource src (inst);
        src.prepare (48000.0, 512);

        const int lo = p.value ("low", inst->lowKey);
        const int hi = p.value ("high", inst->highKey);
        std::vector<int> notes;
        if (hi - lo <= 12)
        {
            for (int k = lo; k <= hi; k += std::max (1, (hi - lo) / 3))
                notes.push_back (k);
            if (notes.back() != hi)
                notes.push_back (hi);
        }
        else
        {
            for (int i = 0; i <= 6; ++i)
                notes.push_back (lo + (hi - lo) * i / 6);
        }
        std::sort (notes.begin(), notes.end());
        notes.erase (std::unique (notes.begin(), notes.end()), notes.end());

        double maxErr = 0.0;
        std::ostringstream detail;
        for (int note : notes)
        {
            src.reset();
            src.noteOn (1, note, 110, 0);
            std::vector<float> L (24000, 0.0f), R (24000, 0.0f);
            src.render (L.data(), R.data(), 24000);
            SampleData sd;
            sd.rate = 48000.0;
            sd.left = std::move (L);
            const auto est = estimatePitch (sd, 0.26);
            const double errCents = (est.midi - static_cast<double> (note)) * 100.0;
            maxErr = std::max (maxErr, std::abs (errCents));
            detail << " " << note << ":" << std::fixed << std::setprecision (1) << errCents << "c(conf="
                   << std::setprecision (2) << est.confidence << ")";
            if (est.confidence < 0.5 || std::abs (errCents) > 35.0)
                ++failedNotes;
            CHECK (est.confidence >= 0.5);
            CHECK (std::abs (errCents) <= 35.0);
        }
        std::cout << "[preset] " << id << " (" << name << ") [" << lo << ".." << hi << "] maxErr="
                  << std::fixed << std::setprecision (1) << maxErr << "c |" << detail.str() << "\n";
        ++checkedPresets;
    }
    std::cout << "[preset] checked " << checkedPresets << " pitched presets, failedNotes=" << failedNotes << "\n";
}

TEST_CASE ("Scan Kong patches and write resources/kong/map.json", "[.kongscan]")
{
    const auto root = kongRootFromEnv();
    REQUIRE (! root.empty());
    REQUIRE (KongLibrary::looksValid (root));

    KongLibrary lib (root);
    const auto targets = scanPatchList();
    std::vector<KongPatch> patches;
    patches.reserve (targets.size());

    const auto t0 = std::chrono::steady_clock::now();
    for (const auto& id : targets)
    {
        try
        {
            auto p = lib.analyse (id);
            std::cout << "[scan] " << id << " -> " << p.takes.size() << " takes\n";
            for (const auto& t : p.takes)
            {
                std::cout << "  " << t.name << " n=" << t.files.size()
                          << " root=" << t.root << " agree=" << std::fixed << std::setprecision (2) << t.agreement
                          << " sec=" << t.seconds << " rms=" << std::setprecision (1) << t.rmsDb
                          << " pk=" << t.peakDb << " atk=" << t.attackMs << "ms slide=" << t.slideCents << "c\n";
            }
            patches.push_back (std::move (p));
        }
        catch (const EditError& e)
        {
            std::cout << "[scan] SKIP " << id << ": " << e.what() << "\n";
        }
    }

    const auto outPath = worktreeRoot() / "resources" / "kong" / "map.json";
    writeCompactMap (outPath, patches);
    const double secs = std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count();
    std::cout << "[scan] wrote " << patches.size() << " patches to " << pathToUtf8 (outPath)
              << " in " << std::fixed << std::setprecision (1) << secs << " s\n";
}
