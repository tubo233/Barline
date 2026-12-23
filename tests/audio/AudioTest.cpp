#include "audio/KongLibrary.h"
#include "audio/SoundSource.h"
#include "core/Model.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>

using namespace bl;
using Catch::Approx;

namespace
{

constexpr double kPi = 3.14159265358979323846;

struct TempDir
{
    std::filesystem::path path;

    explicit TempDir (const std::string& tag)
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() / ("barline_audio_test_" + tag + "_" + std::to_string (stamp));
        std::filesystem::create_directories (path);
    }

    ~TempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all (path, ec);
    }
};

void writeU16 (std::vector<std::uint8_t>& buf, std::uint16_t v)
{
    buf.push_back (static_cast<std::uint8_t> (v & 0xFF));
    buf.push_back (static_cast<std::uint8_t> ((v >> 8) & 0xFF));
}

void writeU32 (std::vector<std::uint8_t>& buf, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i)
        buf.push_back (static_cast<std::uint8_t> ((v >> (8 * i)) & 0xFF));
}

void writeI32 (std::vector<std::uint8_t>& buf, std::int32_t v)
{
    writeU32 (buf, static_cast<std::uint32_t> (v));
}

void writeI16 (std::vector<std::uint8_t>& buf, std::int16_t v)
{
    writeU16 (buf, static_cast<std::uint16_t> (v));
}

void writeWav (const std::filesystem::path& path, const std::vector<float>& left,
               const std::vector<float>& right = {}, std::uint32_t rate = 48000,
               int rootKey = -1, std::int64_t loopStart = -1, std::int64_t loopEnd = -1)
{
    std::filesystem::create_directories (path.parent_path());
    const std::uint16_t ch = right.empty() ? 1 : 2;
    const std::uint32_t frames = static_cast<std::uint32_t> (left.size());
    const std::uint32_t dataSize = frames * ch * 2;
    const bool hasSmpl = rootKey >= 0 || (loopStart >= 0 && loopEnd >= loopStart);
    const std::uint32_t smplSize = hasSmpl ? (loopStart >= 0 && loopEnd >= loopStart ? 60u : 36u) : 0u;
    const std::uint32_t riffSize = 4 + (8 + 16) + (8 + dataSize) + (hasSmpl ? (8 + smplSize) : 0);

    std::vector<std::uint8_t> buf;
    buf.reserve (riffSize + 8);
    buf.insert (buf.end(), { 'R', 'I', 'F', 'F' });
    writeU32 (buf, riffSize);
    buf.insert (buf.end(), { 'W', 'A', 'V', 'E' });

    buf.insert (buf.end(), { 'f', 'm', 't', ' ' });
    writeU32 (buf, 16);
    writeU16 (buf, 1); // PCM
    writeU16 (buf, ch);
    writeU32 (buf, rate);
    writeU32 (buf, rate * ch * 2);
    writeU16 (buf, static_cast<std::uint16_t> (ch * 2));
    writeU16 (buf, 16);

    buf.insert (buf.end(), { 'd', 'a', 't', 'a' });
    writeU32 (buf, dataSize);
    for (std::uint32_t i = 0; i < frames; ++i)
    {
        auto toI16 = [] (float x) -> std::int16_t
        {
            const float c = std::clamp (x, -1.0f, 1.0f);
            return static_cast<std::int16_t> (std::lround (c * 32767.0f));
        };
        writeI16 (buf, toI16 (left[i]));
        if (ch == 2)
            writeI16 (buf, toI16 (right[i]));
    }

    if (hasSmpl)
    {
        buf.insert (buf.end(), { 's', 'm', 'p', 'l' });
        writeU32 (buf, smplSize);
        writeU32 (buf, 0); // manufacturer
        writeU32 (buf, 0); // product
        writeU32 (buf, 1000000000u / rate); // sample period
        writeU32 (buf, static_cast<std::uint32_t> (std::max (0, rootKey)));
        writeU32 (buf, 0); // pitch fraction
        writeU32 (buf, 0); // smpte format
        writeU32 (buf, 0); // smpte offset
        const bool hasLoop = loopStart >= 0 && loopEnd >= loopStart;
        writeU32 (buf, hasLoop ? 1u : 0u);
        writeU32 (buf, 0); // sampler data
        if (hasLoop)
        {
            writeU32 (buf, 0); // id
            writeU32 (buf, 0); // type: forward
            writeU32 (buf, static_cast<std::uint32_t> (loopStart));
            writeU32 (buf, static_cast<std::uint32_t> (loopEnd));
            writeU32 (buf, 0); // fraction
            writeU32 (buf, 0); // play count
        }
    }

    std::ofstream out (path, std::ios::binary);
    out.write (reinterpret_cast<const char*> (buf.data()), static_cast<std::streamsize> (buf.size()));
}

std::vector<float> makeSine (double freqHz, double seconds, double rate = 48000.0, float amp = 0.5f)
{
    const std::size_t n = static_cast<std::size_t> (std::round (seconds * rate));
    std::vector<float> out (n);
    for (std::size_t i = 0; i < n; ++i)
        out[i] = amp * static_cast<float> (std::sin (2.0 * kPi * freqHz * static_cast<double> (i) / rate));
    return out;
}

std::vector<float> makeHarmonicTone (double freqHz, double seconds, double rate = 48000.0, float amp = 0.4f)
{
    const std::size_t n = static_cast<std::size_t> (std::round (seconds * rate));
    std::vector<float> out (n);
    for (std::size_t i = 0; i < n; ++i)
    {
        const double t = static_cast<double> (i) / rate;
        double s = 0.0;
        for (int h = 1; h <= 6 && h * freqHz < rate * 0.45; ++h)
            s += std::sin (2.0 * kPi * h * freqHz * t) / static_cast<double> (h);
        out[i] = amp * static_cast<float> (s * 0.6);
    }
    return out;
}

void writeText (const std::filesystem::path& path, const std::string& text)
{
    std::filesystem::create_directories (path.parent_path());
    std::ofstream out (path, std::ios::binary);
    out.write (text.data(), static_cast<std::streamsize> (text.size()));
}

void packSigned (std::vector<std::uint8_t>& dst, const std::vector<std::int32_t>& vals, int width)
{
    const std::size_t start = dst.size();
    const std::size_t payload = static_cast<std::size_t> (width) * 64;
    dst.resize (start + payload, 0);
    if (width == 32)
    {
        for (std::size_t i = 0; i < 512; ++i)
        {
            const std::uint32_t u = static_cast<std::uint32_t> (vals[i]);
            std::memcpy (dst.data() + start + i * 4, &u, 4);
        }
        return;
    }
    const std::uint32_t mask = (1u << width) - 1u;
    for (std::size_t i = 0; i < 512; ++i)
    {
        const std::uint32_t u = static_cast<std::uint32_t> (vals[i]) & mask;
        const std::size_t bitPos = i * static_cast<std::size_t> (width);
        const std::size_t bytePos = start + (bitPos >> 3);
        const unsigned shift = static_cast<unsigned> (bitPos & 7);
        std::uint64_t acc = static_cast<std::uint64_t> (u) << shift;
        for (int k = 0; k < 5 && bytePos + k < dst.size(); ++k)
            dst[bytePos + k] |= static_cast<std::uint8_t> ((acc >> (k * 8)) & 0xFF);
    }
}

std::vector<std::uint8_t> encodeNcwBlock (std::uint16_t ch, std::uint16_t bits, std::uint32_t rate,
                                          const std::vector<std::int32_t>& s0, const std::vector<std::int32_t>& s1,
                                          std::int16_t b, std::int16_t flags)
{
    const std::uint32_t tableOffset = 120;
    const std::uint32_t dataOffset = 128; // 2 entries -> 1 block
    std::vector<std::uint8_t> blockData;

    auto appendSub = [&] (const std::vector<std::int32_t>& chData)
    {
        const int width = (b == 0) ? static_cast<int> (bits) : std::abs (static_cast<int> (b));
        writeU32 (blockData, 0x3E9A0C16u);
        writeI32 (blockData, chData[0]);
        writeI16 (blockData, b);
        writeI16 (blockData, flags);
        writeU32 (blockData, 0);
        if (b > 0)
        {
            std::vector<std::int32_t> deltas (512, 0);
            for (std::size_t i = 0; i < 511; ++i)
                deltas[i] = chData[i + 1] - chData[i];
            packSigned (blockData, deltas, width);
        }
        else
        {
            packSigned (blockData, chData, width);
        }
    };

    appendSub (s0);
    if (ch == 2)
        appendSub (s1);

    std::vector<std::uint8_t> out;
    out.reserve (dataOffset + blockData.size());
    out.insert (out.end(), { 0x01, 0xA8, 0x9E, 0xD6, 0x31, 0x01, 0x00, 0x00 });
    writeU16 (out, ch);
    writeU16 (out, bits);
    writeU32 (out, rate);
    writeU32 (out, 512);
    writeU32 (out, tableOffset);
    writeU32 (out, dataOffset);
    writeU32 (out, static_cast<std::uint32_t> (blockData.size()));
    out.resize (tableOffset, 0);
    writeU32 (out, 0);
    writeU32 (out, static_cast<std::uint32_t> (blockData.size()));
    out.insert (out.end(), blockData.begin(), blockData.end());
    return out;
}

float maxStep (const std::vector<float>& x)
{
    float m = 0.0f;
    for (std::size_t i = 1; i < x.size(); ++i)
        m = std::max (m, std::abs (x[i] - x[i - 1]));
    return m;
}

float rmsRange (const std::vector<float>& x, std::size_t a, std::size_t b)
{
    double s = 0.0;
    const std::size_t hi = std::min (b, x.size());
    if (hi <= a)
        return 0.0f;
    for (std::size_t i = a; i < hi; ++i)
        s += static_cast<double> (x[i]) * x[i];
    return static_cast<float> (std::sqrt (s / static_cast<double> (hi - a)));
}

double dftMagnitude (const std::vector<float>& x, std::size_t start, std::size_t len, double freqHz, double rate)
{
    double re = 0.0, im = 0.0;
    for (std::size_t i = 0; i < len && start + i < x.size(); ++i)
    {
        const double w = 0.5 - 0.5 * std::cos (2.0 * kPi * i / (len - 1));
        const double ang = 2.0 * kPi * freqHz * static_cast<double> (i) / rate;
        re += x[start + i] * w * std::cos (ang);
        im -= x[start + i] * w * std::sin (ang);
    }
    return std::hypot (re, im) * (4.0 / static_cast<double> (len));
}

} // namespace

TEST_CASE ("Sample loads WAV with smpl chunk and respects maxSeconds")
{
    TempDir dir ("wav");
    const auto p = dir.path / "loop_test.wav";
    const auto tone = makeSine (440.0, 0.5, 48000.0, 0.5f);
    writeWav (p, tone, {}, 48000, 69, 1000, 10000);

    const auto full = loadSample (p);
    REQUIRE (full->rate == 48000.0);
    REQUIRE (full->frames() == 24000);
    REQUIRE (full->right.empty());
    CHECK (full->rootKey == 69);
    CHECK (full->loopStart == 1000);
    CHECK (full->loopEnd == 10000);

    const auto partial = loadSample (p, 0.1);
    REQUIRE (partial->frames() == 4800);
    CHECK (partial->rootKey == 69);
    CHECK (partial->loopStart == -1); // loop end exceeds truncated length

    CHECK_THROWS_AS (loadSample (dir.path / "nope.wav"), EditError);
}

TEST_CASE ("Sample loads FLAC via JUCE")
{
    TempDir dir ("flac");
    const auto p = dir.path / "tone.flac";
    juce::FlacAudioFormat flac;
    const juce::File file (juce::String::fromUTF8 (p.u8string().c_str()));
    std::unique_ptr<juce::OutputStream> fos (file.createOutputStream());
    REQUIRE (fos != nullptr);
    const auto options = juce::AudioFormatWriterOptions {}.withSampleRate (48000.0).withNumChannels (2).withBitsPerSample (16);
    auto writer = flac.createWriterFor (fos, options);
    REQUIRE (writer != nullptr);

    const auto l = makeSine (440.0, 0.2, 48000.0, 0.4f);
    const auto r = makeSine (660.0, 0.2, 48000.0, 0.3f);
    const float* chans[2] { l.data(), r.data() };
    REQUIRE (writer->writeFromFloatArrays (chans, 2, static_cast<int> (l.size())));
    writer.reset();

    const auto s = loadSample (p);
    REQUIRE (s->frames() == static_cast<std::int64_t> (l.size()));
    REQUIRE (s->right.size() == l.size());
    CHECK (s->left[100] == Approx (l[100]).margin (1e-3f));
    CHECK (s->right[100] == Approx (r[100]).margin (1e-3f));
}

TEST_CASE ("NCW decoder handles delta, plain, mid/side, and 32-bit float")
{
    // 16-bit delta stereo with mid/side (flags = 1)
    std::vector<std::int32_t> mid (512), side (512);
    for (int i = 0; i < 512; ++i)
    {
        mid[static_cast<std::size_t> (i)] = static_cast<std::int32_t> (std::lround (4000.0 * std::sin (i * 0.1)));
        side[static_cast<std::size_t> (i)] = static_cast<std::int32_t> (std::lround (1000.0 * std::cos (i * 0.07)));
    }
    const auto msBytes = encodeNcwBlock (2, 16, 44100, mid, side, 12, 1);
    const auto ms = decodeNcw (msBytes);
    REQUIRE (ms->rate == 44100.0);
    REQUIRE (ms->frames() == 512);
    REQUIRE (ms->right.size() == 512);
    for (std::size_t i = 0; i < 512; ++i)
    {
        const float expL = static_cast<float> ((mid[i] + side[i]) / 32768.0);
        const float expR = static_cast<float> ((mid[i] - side[i]) / 32768.0);
        CHECK (ms->left[i] == Approx (expL).margin (1e-6f));
        CHECK (ms->right[i] == Approx (expR).margin (1e-6f));
    }

    // 24-bit plain mono (b = -16, flags = 0)
    std::vector<std::int32_t> mono (512);
    for (int i = 0; i < 512; ++i)
        mono[static_cast<std::size_t> (i)] = (i - 256) * 100;
    const auto plainBytes = encodeNcwBlock (1, 24, 48000, mono, {}, -16, 0);
    const auto plain = decodeNcw (plainBytes);
    REQUIRE (plain->right.empty());
    CHECK (plain->left[300] == Approx (mono[300] / 8388608.0).margin (1e-7f));

    // 32-bit float stereo mid/side (b = 0, flags = 3)
    std::vector<std::int32_t> fm (512), fs (512);
    for (int i = 0; i < 512; ++i)
    {
        const float m = 0.25f * std::sin (i * 0.08f);
        const float s = 0.1f * std::cos (i * 0.05f);
        fm[static_cast<std::size_t> (i)] = std::bit_cast<std::int32_t> (m);
        fs[static_cast<std::size_t> (i)] = std::bit_cast<std::int32_t> (s);
    }
    const auto fltBytes = encodeNcwBlock (2, 32, 48000, fm, fs, 0, 3);
    const auto flt = decodeNcw (fltBytes);
    CHECK (flt->left[17] == Approx (std::bit_cast<float> (fm[17]) + std::bit_cast<float> (fs[17])).margin (1e-6f));
    CHECK (flt->right[17] == Approx (std::bit_cast<float> (fm[17]) - std::bit_cast<float> (fs[17])).margin (1e-6f));

    // Corrupt header throws EditError
    std::vector<std::uint8_t> bad (64, 0);
    CHECK_THROWS_AS (decodeNcw (bad), EditError);
}

TEST_CASE ("SampleCache deduplicates, evicts unreferenced oldest, and is thread-safe")
{
    TempDir dir ("cache");
    const auto a = dir.path / "a.wav";
    const auto b = dir.path / "b.wav";
    writeWav (a, makeSine (440.0, 0.2, 48000.0));
    writeWav (b, makeSine (550.0, 0.2, 48000.0));

    auto& cache = SampleCache::instance();
    const std::size_t oneBytes = 9600 * sizeof (float);
    cache.setLimitBytes (oneBytes);

    auto pa = cache.get (a);
    CHECK (cache.get (a).get() == pa.get());

    // While pa is held, loading b keeps pa alive even above the byte limit.
    auto pb = cache.get (b);
    CHECK (pa.use_count() >= 2);
    CHECK (cache.usedBytes() >= 2 * oneBytes);

    // Releasing pa allows eviction to drop the oldest unreferenced entry.
    pa.reset();
    cache.setLimitBytes (oneBytes);
    CHECK (cache.usedBytes() == oneBytes);

    // Concurrent reads of b share the same pointer.
    std::atomic<bool> ok { true };
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
    {
        threads.emplace_back ([&]
        {
            for (int k = 0; k < 20; ++k)
                if (cache.get (b).get() != pb.get())
                    ok.store (false);
        });
    }
    for (auto& th : threads)
        th.join();
    CHECK (ok.load());

    cache.setLimitBytes (512ull * 1024ull * 1024ull);
}

TEST_CASE ("estimatePitch and findOnset cover 25 Hz to 5 kHz")
{
    SampleData onsetTest;
    onsetTest.rate = 48000.0;
    onsetTest.left.assign (24000, 0.0f);
    for (std::size_t i = 2400; i < 24000; ++i)
        onsetTest.left[i] = 0.8f * static_cast<float> (std::sin (2.0 * kPi * 440.0 * (i - 2400) / 48000.0));
    const auto onset = findOnset (onsetTest, 0.2);
    CHECK (onset > 2200);
    CHECK (onset < 2600);

    for (double freq : { 28.0, 55.0, 110.0, 261.63, 440.0, 1046.5, 2093.0, 4800.0 })
    {
        SampleData s;
        s.rate = 48000.0;
        s.left = freq < 100.0 ? makeSine (freq, 0.4, 48000.0) : makeHarmonicTone (freq, 0.35, 48000.0);
        const auto est = estimatePitch (s);
        const double expectedMidi = 69.0 + 12.0 * std::log2 (freq / 440.0);
        INFO ("freq=" << freq << " est=" << est.midi << " conf=" << est.confidence);
        CHECK (est.confidence > 0.8);
        CHECK (std::abs (est.midi - expectedMidi) * 100.0 < 5.0);
    }

    // Pseudo-random noise has low pitch confidence.
    SampleData noise;
    noise.rate = 48000.0;
    noise.left.resize (16000);
    std::uint32_t rng = 1234567u;
    for (float& x : noise.left)
    {
        rng = rng * 1664525u + 1013904223u;
        x = (static_cast<float> (rng) / 2147483648.0f) - 1.0f;
    }
    CHECK (estimatePitch (noise).confidence < 0.5);
}

TEST_CASE ("parseSfz supports v1/v2 opcodes, #define, #include, backslashes, spaces, and keyswitches")
{
    TempDir dir ("sfz");
    const auto sub = dir.path / "My Samples";
    writeWav (sub / "Piano C4.wav", makeSine (261.63, 0.3, 48000.0), {}, 48000, 60);
    writeWav (sub / "Piano E4.wav", makeSine (329.63, 0.3, 48000.0));
    writeWav (sub / "Release Key.wav", makeSine (261.63, 0.1, 48000.0));
    writeWav (sub / "Alt Artic.wav", makeSine (523.25, 0.2, 48000.0));

    writeText (dir.path / "common.sfz",
               "<global> sw_lokey=C1 sw_hikey=D1 sw_default=C1\n"
               "ampeg_attack=0.01 ampeg_hold=0.02 ampeg_decay=0.1 ampeg_sustain=75 ampeg_release=0.25\n"
               "cutoff=4000 resonance=3 fil_type=lpf_2p\n");

    const std::string sfz =
        "#define $SAMPLE_DIR My Samples\\\n"
        "#define $LO C4\n"
        "#define $LO C4\n" // re-define should not corrupt symbol name
        "<control> default_path=$SAMPLE_DIR set_cc20=64\n"
        "#include \"common.sfz\"\n"
        "<group> sw_last=C1 group=1 off_by=2 pan=-25 amp_veltrack=50\n"
        "<region> sample=Piano C4.wav lokey=$LO hikey=D#4 pitch_keycenter=sample lovel=1 hivel=100 seq_length=2 seq_position=1 lorand=0.0 hirand=1.0 volume=-3 tune=25 transpose=0 offset=100 end=10000 loop_mode=loop_sustain loop_start=500 loop_end=5000 locc20=0 hicc20=80 bogus_op=1 bogus_op=2\n"
        "<region> sample=My Samples\\Piano E4.wav key=E4 pitch_keytrack=100 amplitude=50 trigger=attack\n"
        "<region> sample=*silence key=F4\n"
        "<region> sample=Release Key.wav key=C4 trigger=release\n"
        "<region> sample=Missing File.wav key=G4\n"
        "<region> sample=Piano E4.wav key=A4 locc64=64 hicc64=127\n" // filtered out by default CC64 = 0
        "<group> sw_last=D1\n"
        "<region> sample=Alt Artic.wav key=C5\n";

    writeText (dir.path / "test.sfz", sfz);

    // Fix absolute/relative path for the second region that repeated My Samples\.
    writeWav (sub / "My Samples" / "Piano E4.wav", makeSine (329.63, 0.3, 48000.0));

    const auto inst = parseSfz (dir.path / "test.sfz");
    REQUIRE (inst->regions.size() == 3); // C4 attack, E4 attack, C4 release; *silence/missing/CC64/sw D1 skipped
    CHECK (inst->lowKey == 60);
    CHECK (inst->highKey == 64);

    const auto& r0 = inst->regions[0];
    CHECK (r0.loKey == 60);
    CHECK (r0.hiKey == 63);
    CHECK (r0.rootKey == Approx (59.75).margin (0.01)); // 60 - 25 cents
    CHECK (r0.loVel == 1);
    CHECK (r0.hiVel == 100);
    CHECK (r0.rrCount == 2);
    CHECK (r0.rrIndex == 0);
    CHECK (r0.gainDb == Approx (-3.0f).margin (0.01f));
    CHECK (r0.pan == Approx (-0.25f).margin (0.01f));
    CHECK (r0.velTrack == Approx (0.5f).margin (0.01f));
    CHECK (r0.start == 100);
    CHECK (r0.end == 10000);
    CHECK (r0.loop == LoopMode::Sustain);
    CHECK (r0.loopStart == 500);
    CHECK (r0.loopEnd == 5000);
    CHECK (r0.attack == Approx (0.01f).margin (1e-4f));
    CHECK (r0.hold == Approx (0.02f).margin (1e-4f));
    CHECK (r0.decay == Approx (0.1f).margin (1e-4f));
    CHECK (r0.sustain == Approx (0.75f).margin (1e-4f));
    CHECK (r0.release == Approx (0.25f).margin (1e-4f));
    CHECK (r0.cutoff == Approx (4000.0f));
    CHECK (r0.resonanceDb == Approx (3.0f));
    CHECK (! r0.highpass);
    CHECK (r0.group == 1);
    CHECK (r0.offBy == 2);

    const auto& r1 = inst->regions[1];
    CHECK (r1.loKey == 64);
    CHECK (r1.hiKey == 64);
    CHECK (r1.gainDb == Approx (-6.0206f).margin (0.02f));

    CHECK (inst->regions[2].releaseTrigger);

    // Unknown opcode reported once even though it appeared twice.
    int bogusCount = 0;
    for (const auto& w : inst->warnings)
        if (w.find ("bogus_op") != std::string::npos)
            ++bogusCount;
    CHECK (bogusCount == 1);

    writeText (dir.path / "empty.sfz", "<region> sample=*silence key=60\n");
    CHECK_THROWS_AS (parseSfz (dir.path / "empty.sfz"), EditError);
}

TEST_CASE ("instrumentFromFiles handles note names, dynamics, round robins, MIDI numbers, and percussion")
{
    TempDir dir ("files");

    // Melodic with note names + dynamics + round robins
    const auto melodic = dir.path / "melodic";
    writeWav (melodic / "Violin_C#4_pp.wav", makeSine (277.18, 0.2));
    writeWav (melodic / "Violin_C#4_ff.wav", makeSine (277.18, 0.2));
    writeWav (melodic / "Violin_G4_rr1.wav", makeSine (392.00, 0.2));
    writeWav (melodic / "Violin_G4_rr2.wav", makeSine (392.00, 0.2));

    const auto mInst = instrumentFromFiles ({ melodic });
    REQUIRE (! mInst->percussive);
    REQUIRE (mInst->regions.size() == 4);
    CHECK (mInst->regions[0].loVel == 1);
    CHECK (mInst->regions[0].hiVel < 127);
    CHECK (mInst->regions[1].hiVel == 127);
    CHECK (mInst->regions[2].rrCount == 2);
    CHECK (mInst->regions[3].rrCount == 2);
    CHECK (mInst->regions[0].hiKey + 1 == mInst->regions[2].loKey); // gapless split

    // MIDI numbers only when majority of unresolved files have 21..108
    const auto midiDir = dir.path / "midi";
    writeWav (midiDir / "060.wav", makeSine (261.63, 0.2));
    writeWav (midiDir / "064.wav", makeSine (329.63, 0.2));
    writeWav (midiDir / "067.wav", makeSine (392.00, 0.2));
    const auto midInst = instrumentFromFiles ({ midiDir });
    CHECK (! midInst->percussive);
    REQUIRE (midInst->regions.size() == 3);
    CHECK (midInst->regions[0].rootKey == Approx (60.0));
    CHECK (midInst->regions[1].rootKey == Approx (64.0));
    CHECK (midInst->regions[2].rootKey == Approx (67.0));

    // "Take 2.wav" and unpitched noises become percussive starting at C2 (36)
    const auto drumDir = dir.path / "drums";
    std::vector<float> burst (8000, 0.0f);
    std::uint32_t rng = 99u;
    for (float& x : burst)
    {
        rng = rng * 1664525u + 1013904223u;
        x = ((static_cast<float> (rng) / 2147483648.0f) - 1.0f) * 0.4f;
    }
    writeWav (drumDir / "Kick_01.wav", burst);
    writeWav (drumDir / "Take 2.wav", burst);
    writeWav (drumDir / "Snare_03.wav", burst);
    const auto dInst = instrumentFromFiles ({ drumDir });
    CHECK (dInst->percussive);
    REQUIRE (dInst->regions.size() == 3);
    CHECK (dInst->regions[0].loKey == 36);
    CHECK (dInst->regions[1].loKey == 37);
    CHECK (dInst->regions[2].loKey == 38);
    CHECK (dInst->keyNames[0].second == "Kick_01");
    CHECK (dInst->keyNames[1].second == "Snare_03");
    CHECK (dInst->keyNames[2].second == "Take 2");
}

TEST_CASE ("SamplerSource renders cleanly without clicks, aliases, or excessive CPU")
{
    TempDir dir ("sampler");
    const auto sineFile = dir.path / "a4.wav";
    const auto highFile = dir.path / "hi.wav";
    const auto loopFile = dir.path / "loop.wav";
    writeWav (sineFile, makeSine (440.0, 2.0, 48000.0, 0.6f), {}, 48000, 69);
    writeWav (highFile, makeSine (12000.0, 0.5, 48000.0, 0.6f), {}, 48000, 60);
    writeWav (loopFile, makeSine (440.0, 0.25, 48000.0, 0.5f), {}, 48000, 69, 0, 4800 - 1);

    // 1. Pitch accuracy & additive rendering
    auto inst = std::make_shared<InstrumentDef>();
    Region r;
    r.file = sineFile;
    r.loKey = 0;
    r.hiKey = 127;
    r.rootKey = 69.0;
    r.release = 0.08f;
    r.lead = 480;
    inst->regions.push_back (r);

    SamplerSource src (inst);
    src.prepare (48000.0, 512);
    CHECK (src.leadSeconds (69, 100, 0) == Approx (0.01).margin (1e-5));

    for (int pitch : { 57, 69, 76, 81, 88 })
    {
        src.reset();
        src.noteOn (1, pitch, 127, 0);
        std::vector<float> L (24000, 0.0f), R (24000, 0.0f);
        src.render (L.data(), R.data(), 24000);
        SampleData check;
        check.rate = 48000.0;
        check.left = L;
        const auto est = estimatePitch (check);
        CHECK (std::abs (est.midi - pitch) * 100.0 < 5.0);
    }

    // 2. Additive buffer semantics
    {
        src.reset();
        std::vector<float> L (256, 0.25f), R (256, -0.25f);
        src.render (L.data(), R.data(), 256);
        CHECK (L[10] == Approx (0.25f));
        CHECK (R[10] == Approx (-0.25f));
    }

    // 3. Smooth release, volume jump, pitch bend, and voice stealing (no pops)
    {
        src.reset();
        std::vector<float> L (24000, 0.0f), R (24000, 0.0f);
        src.noteOn (1, 69, 127, 0);
        src.render (L.data(), R.data(), 2048);
        src.control (7, 10);
        src.render (L.data() + 2048, R.data() + 2048, 2048);
        src.control (7, 127);
        src.control (ControlEvent::kPitchBend, 8191);
        src.render (L.data() + 4096, R.data() + 4096, 2048);
        src.noteOff (1);
        src.render (L.data() + 6144, R.data() + 6144, 6000);
        // For a 440..494 Hz wave at 48 kHz and amp <= 0.6, true max slope is ~0.04; any pop would jump > 0.2.
        CHECK (maxStep (L) < 0.12f);
    }

    // Voice stealing 80 overlapping notes across 64-voice limit
    {
        src.reset();
        std::vector<float> L (12000, 0.0f), R (12000, 0.0f);
        for (std::uint32_t i = 0; i < 80; ++i)
        {
            src.noteOn (i + 1, 69, 40, i);
            src.render (L.data() + i * 128, R.data() + i * 128, 128);
        }
        CHECK (src.active());
        CHECK (maxStep (L) < 0.45f);
    }

    // 4. Band-limited anti-aliasing above one octave (12 kHz * 2.245x -> 26.9 kHz would alias to 21.1 kHz,
    //    and 12 kHz * 2.997x -> 36 kHz would alias to 12 kHz without the 2:1 half-band mipmap).
    {
        auto hiInst = std::make_shared<InstrumentDef>();
        Region hr;
        hr.file = highFile;
        hr.loKey = 0;
        hr.hiKey = 127;
        hr.rootKey = 60.0;
        hiInst->regions.push_back (hr);
        SamplerSource hiSrc (hiInst);
        hiSrc.prepare (48000.0, 512);
        hiSrc.noteOn (1, 79, 127, 0); // +19 semitones (ratio ~2.997)
        std::vector<float> L (8192, 0.0f), R (8192, 0.0f);
        hiSrc.render (L.data(), R.data(), 8192);
        const double aliasMag = dftMagnitude (L, 2048, 4096, 12000.0, 48000.0);
        CHECK (aliasMag < 0.01); // > 35 dB below the 0.6 source amplitude
    }

    // 5. Controllers: CC7 squared, CC10 pan, CC64 sustain, RPN 0 pitch bend range, CC120 all sound off
    {
        src.reset();
        src.control (10, 0); // hard left
        src.control (7, 64); // ~(0.504)^2 = 0.254
        src.noteOn (1, 69, 127, 0);
        std::vector<float> L (8192, 0.0f), R (8192, 0.0f);
        src.render (L.data(), R.data(), 8192);
        CHECK (rmsRange (L, 2048, 6144) > 0.05f);
        CHECK (rmsRange (R, 2048, 6144) < 0.005f);

        src.control (64, 127);
        src.noteOff (1);
        std::vector<float> holdL (4096, 0.0f), holdR (4096, 0.0f);
        src.render (holdL.data(), holdR.data(), 4096);
        CHECK (src.active());
        src.control (64, 0);
        std::vector<float> relL (8192, 0.0f), relR (8192, 0.0f);
        src.render (relL.data(), relR.data(), 8192);
        CHECK (! src.active());

        // RPN 0 = 12 semitones
        src.reset();
        src.control (101, 0);
        src.control (100, 0);
        src.control (6, 12);
        src.control (ControlEvent::kPitchBend, 4096); // +6 semitones
        src.noteOn (2, 69, 127, 0);
        std::vector<float> bL (16384, 0.0f), bR (16384, 0.0f);
        src.render (bL.data(), bR.data(), 16384);
        SampleData check;
        check.rate = 48000.0;
        check.left = bL;
        CHECK (std::abs (estimatePitch (check).midi - 75.0) * 100.0 < 10.0);

        src.control (120, 0);
        std::vector<float> offL (2048, 0.0f), offR (2048, 0.0f);
        src.render (offL.data(), offR.data(), 2048);
        CHECK (! src.active());
    }

    // 6. LoopMode::Sustain loops while held and stops after release
    {
        auto loopInst = std::make_shared<InstrumentDef>();
        Region lr;
        lr.file = loopFile;
        lr.rootKey = 69.0;
        lr.loop = LoopMode::Sustain;
        lr.release = 0.02f;
        loopInst->regions.push_back (lr);
        SamplerSource loopSrc (loopInst);
        loopSrc.prepare (48000.0, 512);
        loopSrc.noteOn (1, 69, 127, 0);
        std::vector<float> L (24000, 0.0f), R (24000, 0.0f); // 0.5 s > 0.25 s file
        loopSrc.render (L.data(), R.data(), 24000);
        CHECK (loopSrc.active());
        CHECK (rmsRange (L, 18000, 22000) > 0.2f);
        loopSrc.noteOff (1);
        std::vector<float> tailL (24000, 0.0f), tailR (24000, 0.0f);
        loopSrc.render (tailL.data(), tailR.data(), 24000);
        CHECK (! loopSrc.active());
    }

    // 7. Performance: 64 simultaneous voices @ 48 kHz, 512-frame blocks, 1 s rendered in < 60 ms
    {
        src.reset();
        for (std::uint32_t i = 0; i < 64; ++i)
            src.noteOn (i + 1, 57 + static_cast<int> (i % 24), 100, i);

        std::vector<float> L (512), R (512);
        const auto t0 = std::chrono::steady_clock::now();
        int done = 0;
        while (done < 48000)
        {
            const int n = std::min (512, 48000 - done);
            std::fill (L.begin(), L.end(), 0.0f);
            std::fill (R.begin(), R.end(), 0.0f);
            src.render (L.data(), R.data(), n);
            done += n;
        }
        const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
        std::cout << "[perf] 64-voice 48 kHz 512-frame 1s render time = " << ms << " ms\n";
        INFO ("64-voice 1s render time = " << ms << " ms");
        CHECK (ms < 60.0);
    }
}

TEST_CASE ("KongLibrary analyses chromatic takes, fits through outliers, serializes JSON, and builds")
{
    TempDir dir ("kong");
    const auto patchDir = dir.path / "Chinee Mock" / "01Test Samples";
    std::filesystem::create_directories (patchDir);

    auto writeMockNcw = [&] (const std::string& name, double freqHz)
    {
        std::vector<std::int32_t> s (512);
        for (int i = 0; i < 512; ++i)
            s[static_cast<std::size_t> (i)] = static_cast<std::int32_t> (std::lround (12000.0 * std::sin (2.0 * kPi * freqHz * i / 48000.0)));
        const auto bytes = encodeNcwBlock (1, 16, 48000, s, {}, 12, 0);
        // Repeat block 64 times (~0.68 s) so pitch estimator has plenty of cycles.
        std::vector<std::uint8_t> full;
        const std::uint32_t tableOff = 120;
        const std::uint32_t nBlocks = 64;
        const std::uint32_t dataOff = tableOff + (nBlocks + 1) * 4;
        std::vector<std::uint8_t> payload;
        std::vector<std::uint32_t> offs;
        for (std::uint32_t b = 0; b < nBlocks; ++b)
        {
            offs.push_back (static_cast<std::uint32_t> (payload.size()));
            std::vector<std::int32_t> blk (512);
            for (int i = 0; i < 512; ++i)
            {
                const int frame = static_cast<int> (b * 512) + i;
                blk[static_cast<std::size_t> (i)] = static_cast<std::int32_t> (std::lround (12000.0 * std::sin (2.0 * kPi * freqHz * frame / 48000.0)));
            }
            writeU32 (payload, 0x3E9A0C16u);
            writeI32 (payload, blk[0]);
            writeI16 (payload, 12);
            writeI16 (payload, 0);
            writeU32 (payload, 0);
            std::vector<std::int32_t> deltas (512, 0);
            for (int i = 0; i < 511; ++i)
                deltas[static_cast<std::size_t> (i)] = blk[static_cast<std::size_t> (i + 1)] - blk[static_cast<std::size_t> (i)];
            packSigned (payload, deltas, 12);
        }
        offs.push_back (static_cast<std::uint32_t> (payload.size()));

        full.insert (full.end(), { 0x01, 0xA8, 0x9E, 0xD6, 0x31, 0x01, 0x00, 0x00 });
        writeU16 (full, 1);
        writeU16 (full, 16);
        writeU32 (full, 48000);
        writeU32 (full, nBlocks * 512);
        writeU32 (full, tableOff);
        writeU32 (full, dataOff);
        writeU32 (full, static_cast<std::uint32_t> (payload.size()));
        full.resize (tableOff, 0);
        for (auto o : offs)
            writeU32 (full, o);
        full.insert (full.end(), payload.begin(), payload.end());
        std::ofstream out (patchDir / name, std::ios::binary);
        out.write (reinterpret_cast<const char*> (full.data()), static_cast<std::streamsize> (full.size()));
    };

    // Unnumbered = MIDI 60, -01 = 61, -02 = 62, -03 = 51 (deliberate octave-down outlier!), -04 = 64
    writeMockNcw ("TakeA.ncw", 440.0 * std::pow (2.0, (60 - 69) / 12.0));
    writeMockNcw ("TakeA-01.ncw", 440.0 * std::pow (2.0, (61 - 69) / 12.0));
    writeMockNcw ("TakeA-02.ncw", 440.0 * std::pow (2.0, (62 - 69) / 12.0));
    writeMockNcw ("TakeA-03.ncw", 440.0 * std::pow (2.0, (51 - 69) / 12.0));
    writeMockNcw ("TakeA-04.ncw", 440.0 * std::pow (2.0, (64 - 69) / 12.0));

    KongLibrary lib (dir.path);
    REQUIRE (KongLibrary::looksValid (dir.path));
    const auto ids = lib.patchIds();
    REQUIRE (ids == std::vector<std::string> { "Mock/01Test" });

    const auto patch = lib.analyse ("Mock/01Test");
    REQUIRE (patch.takes.size() == 1);
    const auto& take = patch.takes[0];
    CHECK (take.name == "TakeA");
    CHECK (take.steps == std::vector<int> { 0, 1, 2, 3, 4 });
    CHECK (take.root == Approx (60.0));
    CHECK (take.agreement == Approx (0.8).margin (0.01));
    CHECK (take.cents[3] == 0.0f); // outlier zeroed

    const auto json = kongPatchToJson (patch);
    const auto back = kongPatchFromJson (json);
    CHECK (back.id == patch.id);
    CHECK (back.takes[0].root == Approx (60.0));

    const auto inst = lib.build (back, Json { { "name", "Mock" }, { "release", 0.2 } });
    REQUIRE (inst->regions.size() == 5);
    CHECK (! inst->percussive);
}
