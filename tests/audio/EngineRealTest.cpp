#include "audio/Engine.h"
#include "audio/MixGraph.h"
#include "audio/Render.h"
#include "audio/SoundBank.h"
#include "core/Midi.h"
#include "core/Paths.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <thread>
#include <vector>

using namespace bl;
using Catch::Approx;

namespace
{

std::filesystem::path envPath (const char* name)
{
    const char* v = std::getenv (name);
    if (! v || *v == '\0')
        return {};
    return fromUtf8 (v);
}

std::filesystem::path taskOutputDir()
{
    const auto self = fromUtf8 (__FILE__);
    // <wt>/tests/audio/EngineRealTest.cpp -> climb out if run in task workspace, else use temp/output.
    return self.parent_path().parent_path().parent_path() / "build" / "selfcheck_output";
}

double rmsOf (const std::vector<float>& buf)
{
    if (buf.empty())
        return 0.0;
    double sum = 0.0;
    for (float v : buf)
        sum += static_cast<double> (v) * v;
    return std::sqrt (sum / static_cast<double> (buf.size()));
}

double peakOf (const std::vector<float>& buf)
{
    double p = 0.0;
    for (float v : buf)
        p = std::max (p, static_cast<double> (std::abs (v)));
    return p;
}

double meanOf (const std::vector<float>& buf)
{
    if (buf.empty())
        return 0.0;
    double sum = 0.0;
    for (float v : buf)
        sum += static_cast<double> (v);
    return sum / static_cast<double> (buf.size());
}

double maxJump (const std::vector<float>& buf)
{
    double m = 0.0;
    for (std::size_t i = 1; i < buf.size(); ++i)
        m = std::max (m, static_cast<double> (std::abs (buf[i] - buf[i - 1])));
    return m;
}

double toDb (double lin)
{
    return lin <= 1e-6 ? -120.0 : 20.0 * std::log10 (lin);
}

} // namespace

TEST_CASE ("FluidSource handles 18 simultaneous instances with shared sample cache", "[real]")
{
    const auto sfPath = envPath ("BARLINE_TEST_SF");
    if (sfPath.empty() || ! std::filesystem::is_regular_file (sfPath))
        SKIP ("BARLINE_TEST_SF not set");

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<std::unique_ptr<FluidSource>> sources;
    sources.push_back (std::make_unique<FluidSource> (sfPath, 0, 0));
    sources.back()->prepare (48000.0, 512);
    const auto t1 = std::chrono::steady_clock::now();

    for (int i = 1; i < 18; ++i)
    {
        auto src = std::make_unique<FluidSource> (sfPath, 0, i * 4);
        src->prepare (48000.0, 512);
        sources.push_back (std::move (src));
    }
    const auto t2 = std::chrono::steady_clock::now();

    const double firstMs = std::chrono::duration<double, std::milli> (t1 - t0).count();
    const double restEachMs = std::chrono::duration<double, std::milli> (t2 - t1).count() / 17.0;
    std::cout << "[FluidCache] first=" << firstMs << " ms, avg(2..18)=" << restEachMs << " ms\n";

    // Trigger notes on all 18 instances and verify independent non-silent audio (slow-attack patches need ~0.2 s).
    std::vector<float> l (512, 0.0f), r (512, 0.0f);
    for (std::size_t i = 0; i < sources.size(); ++i)
    {
        sources[i]->noteOn (static_cast<std::uint32_t> (i + 1), 60 + static_cast<int> (i % 12), 100, 0);
        double maxP = 0.0;
        for (int blk = 0; blk < 20; ++blk)
        {
            std::fill (l.begin(), l.end(), 0.0f);
            std::fill (r.begin(), r.end(), 0.0f);
            sources[i]->render (l.data(), r.data(), 512);
            maxP = std::max (maxP, peakOf (l));
        }
        INFO ("instance=" << i << " program=" << (i * 4));
        CHECK (maxP > 1e-3);
        CHECK (sources[i]->active());
    }

    // Internal reverb/chorus should be disabled: after noteOff + 1.5s, voices settle cleanly.
    sources[0]->noteOff (1);
    for (int b = 0; b < 200; ++b)
    {
        std::fill (l.begin(), l.end(), 0.0f);
        std::fill (r.begin(), r.end(), 0.0f);
        sources[0]->render (l.data(), r.data(), 512);
    }
    CHECK (peakOf (l) < 0.05);

    // Invalid preset throws EditError.
    CHECK_THROWS_AS (FluidSource (sfPath, 99, 127), EditError);
}

TEST_CASE ("FluidSource gain calibration against Kong preset", "[real]")
{
    const auto sfPath = envPath ("BARLINE_TEST_SF");
    const auto kongDir = envPath ("BARLINE_KONG_DIR");
    if (sfPath.empty() || kongDir.empty() || ! std::filesystem::is_regular_file (sfPath))
        SKIP ("BARLINE_TEST_SF or BARLINE_KONG_DIR not set");

    SoundBankConfig cfg;
    cfg.resources = resourceDir();
    cfg.defaultSoundFont = sfPath;
    cfg.kongRoot = kongDir;
    SoundBank bank (cfg);

    REQUIRE (bank.info ({ "sf2:default", "0:73" }).has_value());
    REQUIRE (bank.info ({ "kong", "qudi_sus" }).has_value());

    auto measureSourceRms = [&] (const SoundRef& ref)
    {
        auto src = bank.create (ref, 48000.0, 512);
        src->noteOn (1, 72, 100, 0);
        constexpr int total = 48000;
        std::vector<float> l (total, 0.0f), r (total, 0.0f);
        for (int off = 0; off < total; off += 512)
            src->render (l.data() + off, r.data() + off, std::min (512, total - off));
        return toDb (rmsOf (l));
    };

    const double sfDb = measureSourceRms ({ "sf2:default", "0:73" });
    const double kongDb = measureSourceRms ({ "kong", "qudi_sus" });
    std::cout << "[Calibration] SF2 Flute 0:73 = " << sfDb << " dBFS, Kong qudi_sus = " << kongDb << " dBFS\n";
    CHECK (std::abs (sfDb - kongDb) < 4.0);

    // Verify SoundBank lookup, suggestionsFor, and bilingual search with real libraries.
    CHECK (bank.search ("erhu").size() >= 1);
    CHECK (bank.search ("二胡").size() >= 1);
    Track fluteTrack;
    fluteTrack.name = "Flute";
    fluteTrack.family = Family::Winds;
    fluteTrack.arts.push_back ({ "", { "sf2:default", "0:73" }, 73, 0, -1 });
    const auto suggestions = bank.suggestionsFor (fluteTrack);
    CHECK_FALSE (suggestions.empty());
    CHECK (suggestions.front().ref.library == "kong");

    // Verify Kong preset with pre-attack lead triggers cleanly during loop wrap.
    auto leadSrc = bank.create ({ "kong", "qudi_sus" }, 48000.0, 512);
    const double leadSec = leadSrc->leadSeconds (74, 110, 0);
    std::cout << "[KongLead] qudi_sus leadSeconds(D5) = " << (leadSec * 1000.0) << " ms\n";
    if (leadSec > 0.002)
    {
        auto proj = std::make_shared<Project>();
        auto tr = std::make_shared<Track>();
        tr->id = 1;
        tr->name = "QuDi";
        tr->arts.push_back ({ "", { "kong", "qudi_sus" }, 73, 0, -1 });
        tr->notes.push_back ({ 10, 1920, 480, 74, 110, 64, 0 }); // beat 1 of loop [1.0s, 2.0s)
        proj->tracks.push_back (tr);
        const TimeMap tm (*proj);
        TrackPlayer player (tr, tm, bank, 48000.0, 512);
        const std::int64_t ls = 48000;
        const std::int64_t le = 96000;
        player.setLoop (ls, le);
        player.seek (ls);
        std::vector<float> p1L (le - ls, 0.0f), p1R (le - ls, 0.0f);
        for (std::int64_t off = 0; off < le - ls; off += 512)
            player.render (ls + off, p1L.data() + off, p1R.data() + off,
                           static_cast<int> (std::min<std::int64_t> (512, (le - ls) - off)));
        // The pre-attack breath of beat 1 (iteration 2) should already be audible right before loop end.
        const std::size_t preRollStart = static_cast<std::size_t> (std::max<std::int64_t> (0, (le - ls) - std::llround (leadSec * 48000.0)));
        CHECK (peakOf (std::vector<float> (p1L.begin() + preRollStart, p1L.end())) > 1e-4);
        player.wrapToLoop (ls);
        std::vector<float> p2L (8000, 0.0f), p2R (8000, 0.0f);
        for (int off = 0; off < 8000; off += 512)
            player.render (ls + off, p2L.data() + off, p2R.data() + off, std::min (512, 8000 - off));
        CHECK (rmsOf (p2L) > 0.01);
    }
}

TEST_CASE ("FluidSource matches renderProject bit-for-bit across variable block sizes", "[real]")
{
    const auto sfPath = envPath ("BARLINE_TEST_SF");
    if (sfPath.empty() || ! std::filesystem::is_regular_file (sfPath))
        SKIP ("BARLINE_TEST_SF not set");

    SoundBankConfig cfg;
    cfg.resources = resourceDir();
    cfg.defaultSoundFont = sfPath;
    SoundBank bank (cfg);

    auto proj = std::make_shared<Project>();
    auto tr = std::make_shared<Track>();
    tr->id = 1;
    tr->name = "Piano";
    tr->arts.push_back ({ "", { "sf2:default", "0:0" }, 0, 0, -1 });
    tr->notes.push_back ({ 1, 0, 960, 60, 100, 64, 0 });
    tr->notes.push_back ({ 2, 480, 960, 64, 95, 64, 0 });
    tr->notes.push_back ({ 3, 960, 960, 67, 105, 64, 0 });
    tr->controls.push_back ({ 300, 64, 127, 0 });
    tr->controls.push_back ({ 1200, 64, 0, 0 });
    tr->mix.reverb = 0.2f;
    proj->tracks.push_back (tr);

    RenderOptions ro;
    ro.reverb = true;
    ro.tailSeconds = 0.0;
    const auto offline = renderProject (*proj, bank, ro);
    const std::size_t total = offline.mix.left.size();

    const TimeMap tm (*proj);
    TrackPlayer player (tr, tm, bank, 48000.0, 512);
    HallReverb rev;
    rev.prepare (48000.0);
    const Gains g = mixGains (tr->mix);
    player.seek (0);

    std::vector<float> outL (total, 0.0f), outR (total, 0.0f);
    std::vector<float> dL (512), dR (512), rL (512), rR (512), wL (512), wR (512);
    const int sizes[] { 19, 137, 1, 64, 512, 7, 253, 33 };
    std::size_t pos = 0;
    std::size_t si = 0;
    while (pos < total)
    {
        const int n = static_cast<int> (std::min<std::size_t> (static_cast<std::size_t> (sizes[si++ % 8]), total - pos));
        std::fill_n (dL.data(), n, 0.0f);
        std::fill_n (dR.data(), n, 0.0f);
        std::fill_n (wL.data(), n, 0.0f);
        std::fill_n (wR.data(), n, 0.0f);
        player.render (static_cast<std::int64_t> (pos), dL.data(), dR.data(), n);
        for (int i = 0; i < n; ++i)
        {
            dL[static_cast<std::size_t> (i)] *= g.left;
            dR[static_cast<std::size_t> (i)] *= g.right;
            rL[static_cast<std::size_t> (i)] = dL[static_cast<std::size_t> (i)] * tr->mix.reverb;
            rR[static_cast<std::size_t> (i)] = dR[static_cast<std::size_t> (i)] * tr->mix.reverb;
        }
        rev.render (rL.data(), rR.data(), wL.data(), wR.data(), n);
        for (int i = 0; i < n; ++i)
        {
            outL[pos + static_cast<std::size_t> (i)] = dL[static_cast<std::size_t> (i)] + wL[static_cast<std::size_t> (i)];
            outR[pos + static_cast<std::size_t> (i)] = dR[static_cast<std::size_t> (i)] + wR[static_cast<std::size_t> (i)];
        }
        pos += static_cast<std::size_t> (n);
    }

    double maxDiff = 0.0;
    for (std::size_t i = 0; i < total; ++i)
        maxDiff = std::max ({ maxDiff, static_cast<double> (std::abs (offline.mix.left[i] - outL[i])),
                              static_cast<double> (std::abs (offline.mix.right[i] - outR[i])) });
    std::cout << "[Parity] FluidSource variable-block maxDiff = " << maxDiff << "\n";
    CHECK (maxDiff < 1e-6);
}

TEST_CASE ("score18 real-time CPU load and full offline render performance", "[real]")
{
    const auto sfPath = envPath ("BARLINE_TEST_SF");
    const auto dataDir = envPath ("BARLINE_TEST_DATA");
    if (sfPath.empty() || dataDir.empty())
        SKIP ("BARLINE_TEST_SF or BARLINE_TEST_DATA not set");

    const auto midPath = dataDir / "score18.mid";
    if (! std::filesystem::is_regular_file (midPath))
        SKIP ("score18.mid not found");

    SoundBankConfig cfg;
    cfg.resources = resourceDir();
    cfg.defaultSoundFont = sfPath;
    SoundBank bank (cfg);

    auto project = importMidiFile (midPath, nullptr,
                                   [&] (const std::string& name, int bankNum, int prog, bool drum)
                                   {
                                       return bank.chooseForImport (name, bankNum, prog, drum);
                                   });
    REQUIRE (project->tracks.size() == 18);

    // Print standalone GM Flute (0:73, vel 100) RMS for calibration documentation.
    {
        auto src = bank.create ({ "sf2:default", "0:73" }, 48000.0, 512);
        src->noteOn (1, 72, 100, 0);
        std::vector<float> fl (48000, 0.0f), fr (48000, 0.0f);
        for (int off = 0; off < 48000; off += 512)
            src->render (fl.data() + off, fr.data() + off, std::min (512, 48000 - off));
        std::cout << "[Calibration] SF2 Flute 0:73 (vel=100) RMS = " << toDb (rmsOf (fl))
                  << " dBFS, Peak = " << toDb (peakOf (fl)) << " dBFS\n";
    }

    // 1. Offline full-song render (< 20 s).
    const auto rStart = std::chrono::steady_clock::now();
    RenderOptions opts;
    opts.reverb = true;
    opts.tailSeconds = 2.0;
    const auto res = renderProject (*project, bank, opts);
    const auto rEnd = std::chrono::steady_clock::now();
    const double renderSec = std::chrono::duration<double> (rEnd - rStart).count();
    const double songSec = static_cast<double> (res.mix.left.size()) / res.mix.sampleRate;
    const auto loud = measureLoudness (res.mix);
    std::cout << "[Perf] score18 full render: " << renderSec << " s for " << songSec << " s audio"
              << " (" << (songSec / renderSec) << "x realtime), LUFS=" << loud.integratedLufs
              << ", TP=" << loud.truePeakDb << " dBTP\n";
    CHECK (res.warnings.empty());
    CHECK (renderSec < 20.0);

    // 2. Real-time callback simulation (512-frame blocks at 48 kHz) over 10 seconds of busy section.
    const TimeMap tm (*project);
    const std::int64_t startFrame = std::llround (tm.tickToSeconds (static_cast<double> (tm.barStart (17))) * 48000.0);
    constexpr int block = 512;
    constexpr int numBlocks = (48000 * 10) / block;

    std::vector<std::shared_ptr<TrackPlayer>> players;
    std::vector<Gains> gains;
    std::vector<float> revSends;
    for (const auto& t : project->tracks)
    {
        auto p = std::make_shared<TrackPlayer> (t, tm, bank, 48000.0, block);
        p->seek (startFrame);
        players.push_back (std::move (p));
        gains.push_back (mixGains (t->mix));
        revSends.push_back (std::clamp (t->mix.reverb, 0.0f, 1.0f));
    }
    HallReverb reverb;
    reverb.prepare (48000.0);

    std::vector<float> dryL (block), dryR (block), mixL (block), mixR (block), revL (block), revR (block), wetL (block), wetR (block);
    const auto cbStart = std::chrono::steady_clock::now();
    for (int b = 0; b < numBlocks; ++b)
    {
        const std::int64_t frame = startFrame + static_cast<std::int64_t> (b) * block;
        std::fill (mixL.begin(), mixL.end(), 0.0f);
        std::fill (mixR.begin(), mixR.end(), 0.0f);
        std::fill (revL.begin(), revL.end(), 0.0f);
        std::fill (revR.begin(), revR.end(), 0.0f);
        std::fill (wetL.begin(), wetL.end(), 0.0f);
        std::fill (wetR.begin(), wetR.end(), 0.0f);

        for (std::size_t ti = 0; ti < players.size(); ++ti)
        {
            std::fill (dryL.begin(), dryL.end(), 0.0f);
            std::fill (dryR.begin(), dryR.end(), 0.0f);
            players[ti]->render (frame, dryL.data(), dryR.data(), block);
            for (int i = 0; i < block; ++i)
            {
                const float l = dryL[static_cast<std::size_t> (i)] * gains[ti].left;
                const float r = dryR[static_cast<std::size_t> (i)] * gains[ti].right;
                mixL[static_cast<std::size_t> (i)] += l;
                mixR[static_cast<std::size_t> (i)] += r;
                revL[static_cast<std::size_t> (i)] += l * revSends[ti];
                revR[static_cast<std::size_t> (i)] += r * revSends[ti];
            }
        }
        reverb.render (revL.data(), revR.data(), wetL.data(), wetR.data(), block);
        for (int i = 0; i < block; ++i)
        {
            mixL[static_cast<std::size_t> (i)] += wetL[static_cast<std::size_t> (i)];
            mixR[static_cast<std::size_t> (i)] += wetR[static_cast<std::size_t> (i)];
        }
    }
    const auto cbEnd = std::chrono::steady_clock::now();
    const double wallSec = std::chrono::duration<double> (cbEnd - cbStart).count();
    const double audioSec = static_cast<double> (numBlocks * block) / 48000.0;
    const double cpuPct = 100.0 * wallSec / audioSec;
    std::cout << "[Perf] score18 18-track RT callback (512 @ 48 kHz): avg CPU = " << cpuPct << "%\n";
    CHECK (cpuPct < 25.0);
}

TEST_CASE ("Render score18 self-check excerpts", "[.selfcheck]")
{
    const auto sfPath = envPath ("BARLINE_TEST_SF");
    const auto dataDir = envPath ("BARLINE_TEST_DATA");
    REQUIRE (! sfPath.empty());
    REQUIRE (! dataDir.empty());

    const auto outDir = envPath ("BARLINE_SELFCHECK_DIR").empty()
                            ? taskOutputDir()
                            : envPath ("BARLINE_SELFCHECK_DIR");
    std::filesystem::create_directories (outDir);

    SoundBankConfig cfg;
    cfg.resources = resourceDir();
    cfg.defaultSoundFont = sfPath;
    SoundBank bank (cfg);

    auto project = importMidiFile (dataDir / "score18.mid", nullptr,
                                   [&] (const std::string& name, int bankNum, int prog, bool drum)
                                   {
                                       return bank.chooseForImport (name, bankNum, prog, drum);
                                   });
    const TimeMap tm (*project);

    for (auto [startBar, endBar, label] : {
             std::tuple { 17, 25, "score18_bars17_25" },
             std::tuple { 77, 85, "score18_bars77_85" } })
    {
        RenderOptions opts;
        opts.from = tm.barStart (startBar);
        opts.to = tm.barStart (endBar);
        opts.reverb = true;
        opts.stems = true;
        opts.tailSeconds = 2.0;
        const auto res = renderProject (*project, bank, opts);

        const auto wavPath = outDir / (std::string (label) + ".wav");
        writeAudio (res.mix, wavPath, AudioFormat::Wav24, std::numeric_limits<double>::quiet_NaN());

        const auto loud = measureLoudness (res.mix);
        std::cout << "=== " << label << " ===\n"
                  << std::fixed << std::setprecision (2)
                  << "  Mix: LUFS=" << loud.integratedLufs
                  << " TP=" << loud.truePeakDb << " dBTP"
                  << " Peak=" << loud.samplePeakDb << " dBFS"
                  << " RMS=" << loud.rmsDb << " dBFS"
                  << " DC_L=" << meanOf (res.mix.left)
                  << " DC_R=" << meanOf (res.mix.right)
                  << " maxJump=" << std::max (maxJump (res.mix.left), maxJump (res.mix.right)) << "\n";

        for (const auto& [tid, stem] : res.stems)
        {
            const auto track = project->findTrack (tid);
            const double pk = std::max (peakOf (stem.left), peakOf (stem.right));
            const double rms = std::max (rmsOf (stem.left), rmsOf (stem.right));
            const double dc = std::max (std::abs (meanOf (stem.left)), std::abs (meanOf (stem.right)));
            const double jmp = std::max (maxJump (stem.left), maxJump (stem.right));
            std::cout << "  Track " << tid << " (" << (track ? track->name : "?") << "):"
                      << " Peak=" << toDb (pk) << " dBFS"
                      << " RMS=" << toDb (rms) << " dBFS"
                      << " DC=" << dc
                      << " maxJump=" << jmp << "\n";
        }
    }
}

TEST_CASE ("SoundFont sources can be created and released on many threads", "[real]")
{
    const auto sf = envPath ("BARLINE_TEST_SF");
    if (sf.empty())
        SKIP ("BARLINE_TEST_SF not set");

    const auto render = [&] (int program)
    {
        FluidSource source (sf, 0, program);
        source.prepare (48000.0, 512);
        source.noteOn (1, 60, 100, 0);
        std::vector<float> l (4800), r (4800);
        for (int at = 0; at < 4800; at += 480)
            source.render (l.data() + at, r.data() + at, 480);
        return l;
    };
    const std::array programs { 0, 24, 40, 73, 0, 24 }; // shared samples on purpose
    std::vector<std::vector<float>> expected;
    for (int p : programs)
        expected.push_back (render (p));

    std::atomic<int> wrong { 0 };
    std::vector<std::thread> threads;
    for (int n = 0; n < 8; ++n)
        threads.emplace_back ([&, n]
        {
            for (int i = 0; i < 12; ++i)
            {
                const auto which = static_cast<std::size_t> (n + i) % programs.size();
                if (render (programs[which]) != expected[which])
                    ++wrong;
            }
        });
    for (auto& t : threads)
        t.join();
    CHECK (wrong == 0);
}

TEST_CASE ("the General MIDI SoundFont has Chinese and English names", "[real]")
{
    SoundBankConfig config;
    config.defaultSoundFont = envPath ("BARLINE_TEST_SF");
    if (config.defaultSoundFont.empty())
        SKIP ("BARLINE_TEST_SF not set");
    const SoundBank bank (config);
    CHECK (bank.displayName ({ "sf2:default", "0:105" }) == "班卓琴 Banjo");
    CHECK (bank.displayName ({ "sf2:default", "128:0" }).starts_with ("标准鼓组"));
    CHECK (bank.search ("长笛").front().ref.preset == "0:73");
    CHECK (bank.search ("Banjo").front().ref.preset == "0:105");
    CHECK (bank.info ({ "sf2:default", "0:40" })->family == Family::Strings);
}
