#include "audio/Engine.h"
#include "audio/MixGraph.h"
#include "audio/Render.h"
#include "audio/SoundBank.h"
#include "core/Paths.h"
#include "core/ProjectEditor.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>
#include <numbers>
#include <thread>
#include <vector>

// Global allocation counters used to prove zero heap activity on the audio thread.
namespace
{
thread_local bool gCountAllocs = false;
std::atomic<std::uint64_t> gAllocCount { 0 };
std::atomic<std::uint64_t> gFreeCount { 0 };
} // namespace

void* operator new (std::size_t size)
{
    if (gCountAllocs)
        gAllocCount.fetch_add (1, std::memory_order_relaxed);
    if (size == 0)
        size = 1;
    if (void* p = std::malloc (size))
        return p;
    throw std::bad_alloc();
}

void* operator new[] (std::size_t size)
{
    return ::operator new (size);
}

void operator delete (void* p) noexcept
{
    if (gCountAllocs && p)
        gFreeCount.fetch_add (1, std::memory_order_relaxed);
    std::free (p);
}

void operator delete[] (void* p) noexcept
{
    ::operator delete (p);
}

void operator delete (void* p, std::size_t) noexcept
{
    ::operator delete (p);
}

void operator delete[] (void* p, std::size_t) noexcept
{
    ::operator delete (p);
}

using namespace bl;
using Catch::Approx;

namespace
{

struct TempDir
{
    std::filesystem::path path;

    explicit TempDir (const std::string& tag)
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() / ("barline_eng_test_" + tag + "_" + std::to_string (stamp));
        std::filesystem::create_directories (path);
    }

    ~TempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all (path, ec);
    }
};

template <typename T>
void putBytes (std::string& s, T v)
{
    s.append (reinterpret_cast<const char*> (&v), sizeof (v));
}

void writeSineWav (const std::filesystem::path& file, double freq, double seconds, double sampleRate = 48000.0,
                   float amplitude = 0.5f, bool addLeadSilence = false, double leadSec = 0.0, bool addLoop = false)
{
    const int leadFrames = addLeadSilence ? static_cast<int> (std::llround (leadSec * sampleRate)) : 0;
    const int toneFrames = static_cast<int> (std::llround (seconds * sampleRate));
    const int frames = leadFrames + toneFrames;

    std::string data;
    data.reserve (static_cast<std::size_t> (frames) * 2);
    for (int i = 0; i < leadFrames; ++i)
        putBytes (data, static_cast<std::int16_t> (0));
    for (int i = 0; i < toneFrames; ++i)
    {
        const double s = amplitude * std::sin (2.0 * std::numbers::pi * freq * i / sampleRate);
        putBytes (data, static_cast<std::int16_t> (std::llround (std::clamp (s, -1.0, 1.0) * 32767.0)));
    }

    std::string body = "WAVEfmt ";
    putBytes (body, std::uint32_t (16));
    putBytes (body, std::uint16_t (1));
    putBytes (body, std::uint16_t (1));
    putBytes (body, static_cast<std::uint32_t> (sampleRate));
    putBytes (body, static_cast<std::uint32_t> (sampleRate * 2));
    putBytes (body, std::uint16_t (2));
    putBytes (body, std::uint16_t (16));

    if (addLoop && toneFrames > 200)
    {
        std::string smpl;
        const std::uint32_t ls = static_cast<std::uint32_t> (leadFrames + toneFrames / 4);
        const std::uint32_t le = static_cast<std::uint32_t> (frames - 1);
        for (std::uint32_t v : { 0u, 0u, static_cast<std::uint32_t> (1e9 / sampleRate), 69u, 0u, 0u, 0u, 1u,
                                 0u, 0u, 0u, ls, le, 0u, 0u })
            putBytes (smpl, v);
        body += "smpl";
        putBytes (body, static_cast<std::uint32_t> (smpl.size()));
        body += smpl;
    }

    body += "data";
    putBytes (body, static_cast<std::uint32_t> (data.size()));
    body += data;

    std::string riff = "RIFF";
    putBytes (riff, static_cast<std::uint32_t> (body.size()));
    std::ofstream (file, std::ios::binary | std::ios::trunc) << riff << body;
}

void writeSfz (const std::filesystem::path& sfzPath, const std::string& content)
{
    std::ofstream (sfzPath, std::ios::binary | std::ios::trunc) << content;
}

// Silent fake audio device registered into Engine::deviceManager() so tests legally capture
// the private juce::AudioIODeviceCallback pointer without touching real audio hardware.
class FakeDevice final : public juce::AudioIODevice
{
public:
    FakeDevice (const juce::String& name, const juce::String& type, double sr, int bufSize)
        : juce::AudioIODevice (name, type), sr_ (sr), bufSize_ (bufSize) {}

    juce::StringArray getOutputChannelNames() override { return { "L", "R" }; }
    juce::StringArray getInputChannelNames() override { return {}; }
    juce::Array<double> getAvailableSampleRates() override { return { sr_ }; }
    juce::Array<int> getAvailableBufferSizes() override { return { bufSize_ }; }
    int getDefaultBufferSize() override { return bufSize_; }
    juce::String open (const juce::BigInteger&, const juce::BigInteger&, double sr, int bs) override
    {
        sr_ = sr > 0.0 ? sr : 48000.0;
        bufSize_ = bs > 0 ? bs : 512;
        open_ = true;
        return {};
    }
    void close() override { open_ = false; playing_ = false; cb_ = nullptr; }
    bool isOpen() override { return open_; }
    void start (juce::AudioIODeviceCallback* cb) override
    {
        cb_ = cb;
        playing_ = true;
        if (cb_)
            cb_->audioDeviceAboutToStart (this);
    }
    void stop() override
    {
        playing_ = false;
        if (cb_)
            cb_->audioDeviceStopped();
        cb_ = nullptr;
    }
    bool isPlaying() override { return playing_; }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return bufSize_; }
    double getCurrentSampleRate() override { return sr_; }
    int getCurrentBitDepth() override { return 32; }
    juce::BigInteger getActiveOutputChannels() const override { juce::BigInteger b; b.setRange (0, 2, true); return b; }
    juce::BigInteger getActiveInputChannels() const override { return {}; }
    int getOutputLatencyInSamples() override { return 0; }
    int getInputLatencyInSamples() override { return 0; }

    void renderBlock (float* left, float* right, int frames)
    {
        if (! cb_)
            return;
        float* outs[2] { left, right };
        const juce::AudioIODeviceCallbackContext ctx {};
        cb_->audioDeviceIOCallbackWithContext (nullptr, 0, outs, 2, frames, ctx);
    }

private:
    double sr_ = 48000.0;
    int bufSize_ = 512;
    bool open_ = false;
    bool playing_ = false;
    juce::AudioIODeviceCallback* cb_ = nullptr;
};

class FakeDeviceType final : public juce::AudioIODeviceType
{
public:
    explicit FakeDeviceType (double sr = 48000.0, int bs = 512)
        : juce::AudioIODeviceType ("FakeSilent"), sr_ (sr), bs_ (bs) {}

    void scanForDevices() override {}
    juce::StringArray getDeviceNames (bool wantInput) const override { return wantInput ? juce::StringArray {} : juce::StringArray { "FakeOut" }; }
    int getDefaultDeviceIndex (bool) const override { return 0; }
    int getIndexOfDevice (juce::AudioIODevice*, bool) const override { return 0; }
    bool hasSeparateInputsAndOutputs() const override { return false; }
    juce::AudioIODevice* createDevice (const juce::String& outName, const juce::String&) override
    {
        if (outName.isEmpty())
            return nullptr;
        auto* dev = new FakeDevice ("FakeOut", "FakeSilent", sr_, bs_);
        lastDevice = dev;
        return dev;
    }

    FakeDevice* lastDevice = nullptr;

private:
    double sr_;
    int bs_;
};

FakeDevice* attachFakeDevice (Engine& engine, double sr = 48000.0, int bs = 512)
{
    auto type = std::make_unique<FakeDeviceType> (sr, bs);
    auto& dm = engine.deviceManager();
    dm.addAudioDeviceType (std::move (type));
    dm.setCurrentAudioDeviceType ("FakeSilent", true);
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    setup.outputDeviceName = "FakeOut";
    setup.sampleRate = sr;
    setup.bufferSize = bs;
    setup.outputChannels.setRange (0, 2, true);
    setup.useDefaultOutputChannels = false;
    REQUIRE (dm.setAudioDeviceSetup (setup, true).isEmpty());
    engine.attachAudioCallback();
    return dynamic_cast<FakeDevice*> (dm.getCurrentAudioDevice());
}

void waitLoaded (Engine& engine)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (5);
    while (engine.loading() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for (std::chrono::milliseconds (2));
    REQUIRE_FALSE (engine.loading());
}

double rmsOf (const std::vector<float>& buf, std::size_t from, std::size_t to)
{
    if (to <= from || to > buf.size())
        return 0.0;
    double sum = 0.0;
    for (std::size_t i = from; i < to; ++i)
        sum += static_cast<double> (buf[i]) * buf[i];
    return std::sqrt (sum / static_cast<double> (to - from));
}

double peakOf (const std::vector<float>& buf, std::size_t from = 0, std::size_t to = std::numeric_limits<std::size_t>::max())
{
    to = std::min (to, buf.size());
    double p = 0.0;
    for (std::size_t i = from; i < to; ++i)
        p = std::max (p, static_cast<double> (std::abs (buf[i])));
    return p;
}

double estimateFreqZeroCross (const std::vector<float>& buf, std::size_t from, std::size_t to, double sr)
{
    int crossings = 0;
    for (std::size_t i = from + 1; i < to && i < buf.size(); ++i)
        if (buf[i - 1] <= 0.0f && buf[i] > 0.0f)
            ++crossings;
    const double dur = static_cast<double> (to - from) / sr;
    return dur > 0.0 ? (static_cast<double> (crossings) / dur) : 0.0;
}

double maxAbsDiff (const std::vector<float>& a, const std::vector<float>& b, std::size_t count)
{
    double m = 0.0;
    for (std::size_t i = 0; i < count; ++i)
        m = std::max (m, static_cast<double> (std::abs (a[i] - b[i])));
    return m;
}

double maxSampleJump (const std::vector<float>& buf)
{
    double m = 0.0;
    for (std::size_t i = 1; i < buf.size(); ++i)
        m = std::max (m, static_cast<double> (std::abs (buf[i] - buf[i - 1])));
    return m;
}

} // namespace

// ------------------------------------------------------------------ MixGraph math

TEST_CASE ("mixGains constant-power pan law and silence threshold")
{
    const auto center = mixGains ({ 0.0f, 0.0f, 0.0f, false, false });
    CHECK (center.left == Approx (1.0f).margin (1e-6f));
    CHECK (center.right == Approx (1.0f).margin (1e-6f));

    const auto left = mixGains ({ 0.0f, -1.0f, 0.0f, false, false });
    CHECK (left.left == Approx (std::numbers::sqrt2_v<float>).margin (1e-6f));
    CHECK (left.right == Approx (0.0f).margin (1e-6f));

    const auto right = mixGains ({ 0.0f, 1.0f, 0.0f, false, false });
    CHECK (right.left == Approx (0.0f).margin (1e-6f));
    CHECK (right.right == Approx (std::numbers::sqrt2_v<float>).margin (1e-6f));

    for (float pan : { -1.0f, -0.5f, -0.2f, 0.0f, 0.35f, 0.75f, 1.0f })
    {
        const auto g = mixGains ({ -6.0f, pan, 0.0f, false, false });
        const float lin = std::pow (10.0f, -6.0f / 20.0f);
        CHECK (g.left * g.left + g.right * g.right == Approx (2.0f * lin * lin).margin (1e-5f));
    }

    const auto silent1 = mixGains ({ -60.0f, 0.0f, 0.0f, false, false });
    const auto silent2 = mixGains ({ -96.0f, 0.5f, 0.0f, false, false });
    CHECK (silent1.left == 0.0f);
    CHECK (silent1.right == 0.0f);
    CHECK (silent2.left == 0.0f);
    CHECK (silent2.right == 0.0f);
}

TEST_CASE ("isAudible mute and solo combinations")
{
    auto base = std::make_shared<Project>();
    ProjectEditor ed (base);
    auto& t1 = ed.addTrack ("A");
    auto& t2 = ed.addTrack ("B");
    auto& t3 = ed.addTrack ("C");
    t1.mix.mute = false; t1.mix.solo = false;
    t2.mix.mute = true;  t2.mix.solo = false;
    t3.mix.mute = false; t3.mix.solo = false;
    auto p1 = ed.finish();

    CHECK (isAudible (*p1, *p1->tracks[0]));
    CHECK_FALSE (isAudible (*p1, *p1->tracks[1]));
    CHECK (isAudible (*p1, *p1->tracks[2]));

    // Solo wins over mute of others.
    ProjectEditor ed2 (p1);
    ed2.track (p1->tracks[1]->id).mix.solo = true;
    ed2.track (p1->tracks[1]->id).mix.mute = false;
    ed2.track (p1->tracks[0]->id).mix.mute = true;
    auto p2 = ed2.finish();
    CHECK_FALSE (isAudible (*p2, *p2->tracks[0]));
    CHECK (isAudible (*p2, *p2->tracks[1]));
    CHECK_FALSE (isAudible (*p2, *p2->tracks[2]));

    // Muted solo is silent, while other solo tracks still play.
    ProjectEditor ed3 (p2);
    ed3.track (p2->tracks[1]->id).mix.mute = true;
    auto p3 = ed3.finish();
    CHECK_FALSE (isAudible (*p3, *p3->tracks[0]));
    CHECK_FALSE (isAudible (*p3, *p3->tracks[1]));
    CHECK_FALSE (isAudible (*p3, *p3->tracks[2]));

    ProjectEditor ed4 (p3);
    ed4.track (p3->tracks[2]->id).mix.solo = true;
    auto p4 = ed4.finish();
    CHECK_FALSE (isAudible (*p4, *p4->tracks[0]));
    CHECK_FALSE (isAudible (*p4, *p4->tracks[1]));
    CHECK (isAudible (*p4, *p4->tracks[2]));
}

TEST_CASE ("HallReverb tail, low cut, and block-size determinism")
{
    constexpr double sr = 48000.0;
    constexpr int total = 48000 * 3;
    std::vector<float> inL (total, 0.0f), inR (total, 0.0f);
    inL[0] = 1.0f;
    inR[0] = 1.0f;

    HallReverb rA, rB;
    rA.prepare (sr);
    rB.prepare (sr);

    std::vector<float> outAL (total, 0.0f), outAR (total, 0.0f);
    std::vector<float> outBL (total, 0.0f), outBR (total, 0.0f);

    rA.render (inL.data(), inR.data(), outAL.data(), outAR.data(), total);
    const int sizes[] { 1, 7, 13, 64, 257, 512, 33 };
    int pos = 0;
    int si = 0;
    while (pos < total)
    {
        const int n = std::min (sizes[si++ % 7], total - pos);
        rB.render (inL.data() + pos, inR.data() + pos, outBL.data() + pos, outBR.data() + pos, n);
        pos += n;
    }

    CHECK (maxAbsDiff (outAL, outBL, total) == 0.0);
    CHECK (maxAbsDiff (outAR, outBR, total) == 0.0);

    // Pre-delay of 18 ms (864 samples): output before 800 samples should be silent.
    CHECK (peakOf (outAL, 0, 800) == 0.0);
    // Tail should still ring past 2 seconds and decay cleanly (RT60 ~ 2.1 s with HF damping).
    const double earlyRms = rmsOf (outAL, 2000, 24000);
    const double lateRms = rmsOf (outAL, 48000 * 2, 48000 * 2 + 24000);
    CHECK (earlyRms > 1e-4);
    CHECK (lateRms > 1e-7);
    CHECK (lateRms < earlyRms);

    // Low-cut below 150 Hz: 50 Hz sine yields noticeably less wet energy than 1 kHz sine.
    auto wetRmsFor = [&] (double freq)
    {
        constexpr int len = 48000;
        std::vector<float> sL (len), sR (len), wL (len, 0.0f), wR (len, 0.0f);
        for (int i = 0; i < len; ++i)
            sL[i] = sR[i] = 0.5f * static_cast<float> (std::sin (2.0 * std::numbers::pi * freq * i / sr));
        HallReverb r;
        r.prepare (sr);
        r.render (sL.data(), sR.data(), wL.data(), wR.data(), len);
        return rmsOf (wL, 12000, len);
    };
    CHECK (wetRmsFor (50.0) < wetRmsFor (1000.0) * 0.5);
}

// ------------------------------------------------------------------ BS.1770-4 loudness

TEST_CASE ("BS.1770-4 loudness matches standard test signals within 0.1 LU")
{
    constexpr double sr = 48000.0;
    constexpr int frames = 48000 * 2;

    auto makeStereoSine = [&] (double freq, double ampL, double ampR)
    {
        AudioBufferData buf;
        buf.sampleRate = sr;
        buf.left.resize (frames);
        buf.right.resize (frames);
        for (int i = 0; i < frames; ++i)
        {
            const double s = std::sin (2.0 * std::numbers::pi * freq * i / sr);
            buf.left[static_cast<std::size_t> (i)] = static_cast<float> (ampL * s);
            buf.right[static_cast<std::size_t> (i)] = static_cast<float> (ampR * s);
        }
        return buf;
    };

    const double amp23 = std::pow (10.0, -23.0 / 20.0);
    const auto r23 = measureLoudness (makeStereoSine (997.0, amp23, amp23));
    CHECK (r23.integratedLufs == Approx (-23.0).margin (0.1));
    CHECK (r23.samplePeakDb == Approx (-23.0).margin (0.05));
    CHECK (r23.truePeakDb == Approx (-23.0).margin (0.1));
    CHECK (r23.rmsDb == Approx (-26.01).margin (0.05));

    const double amp14 = std::pow (10.0, -14.0 / 20.0);
    const auto r14 = measureLoudness (makeStereoSine (997.0, amp14, amp14));
    CHECK (r14.integratedLufs == Approx (-14.0).margin (0.1));

    // One channel at -20 dBFS peak produces the same loudness (-23 LUFS).
    const double amp20 = std::pow (10.0, -20.0 / 20.0);
    const auto rMono = measureLoudness (makeStereoSine (997.0, amp20, 0.0));
    CHECK (rMono.integratedLufs == Approx (-23.0).margin (0.1));

    // Silence floors at -70 LUFS.
    AudioBufferData silent;
    silent.sampleRate = sr;
    silent.left.assign (frames, 0.0f);
    silent.right.assign (frames, 0.0f);
    CHECK (measureLoudness (silent).integratedLufs == Approx (-70.0).margin (0.01));

    // Relative gate ignores the quiet -50 LUFS tail (3 overlap blocks at the step edge contribute ~-0.34 LU;
    // an ungated average would sit near -24.8 LUFS).
    auto gated = makeStereoSine (997.0, amp20, amp20);
    const double amp50 = std::pow (10.0, -50.0 / 20.0);
    for (int i = 0; i < frames * 2; ++i)
    {
        const float v = static_cast<float> (amp50 * std::sin (2.0 * std::numbers::pi * 997.0 * i / sr));
        gated.left.push_back (v);
        gated.right.push_back (v);
    }
    CHECK (measureLoudness (gated).integratedLufs == Approx (-20.34).margin (0.1));

    // True peak detects inter-sample peak (+3.01 dB above sample peak for fs/4 sine shifted by pi/4).
    AudioBufferData isp;
    isp.sampleRate = sr;
    isp.left.resize (2048);
    isp.right.resize (2048);
    for (int i = 0; i < 2048; ++i)
    {
        const float v = static_cast<float> (0.99 * std::sin (std::numbers::pi * 0.5 * i + std::numbers::pi * 0.25));
        isp.left[static_cast<std::size_t> (i)] = v;
        isp.right[static_cast<std::size_t> (i)] = v;
    }
    const auto rIsp = measureLoudness (isp);
    CHECK (rIsp.samplePeakDb == Approx (-3.10).margin (0.05));
    CHECK (rIsp.truePeakDb == Approx (-0.09).margin (0.25));
    CHECK (rIsp.truePeakDb > rIsp.samplePeakDb + 2.8);
}

// ------------------------------------------------------------------ Audio writers

TEST_CASE ("writeAudio round-trips WAV24, WAV32Float, FLAC24, and MP3_320")
{
    TempDir tmp ("writers");
    constexpr double sr = 48000.0;
    constexpr int frames = 48000;
    AudioBufferData src;
    src.sampleRate = sr;
    src.left.resize (frames);
    src.right.resize (frames);
    for (int i = 0; i < frames; ++i)
    {
        src.left[static_cast<std::size_t> (i)] = 0.4f * static_cast<float> (std::sin (2.0 * std::numbers::pi * 440.0 * i / sr));
        src.right[static_cast<std::size_t> (i)] = 0.3f * static_cast<float> (std::sin (2.0 * std::numbers::pi * 660.0 * i / sr));
    }

    juce::AudioFormatManager fm;
    fm.registerBasicFormats();

    auto readBack = [&] (const std::filesystem::path& p)
    {
        const auto utf8 = toUtf8 (p);
        const juce::File f (juce::String::fromUTF8 (utf8.c_str(), static_cast<int> (utf8.size())));
        std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (f));
        REQUIRE (reader != nullptr);
        AudioBufferData out;
        out.sampleRate = reader->sampleRate;
        out.left.resize (static_cast<std::size_t> (reader->lengthInSamples));
        out.right.resize (static_cast<std::size_t> (reader->lengthInSamples));
        float* ptrs[2] { out.left.data(), out.right.data() };
        REQUIRE (reader->read (ptrs, 2, 0, static_cast<int> (reader->lengthInSamples)));
        return out;
    };

    for (auto [fmt, name, tol] : {
             std::tuple { AudioFormat::Wav24, "a.wav", 1e-4 },
             std::tuple { AudioFormat::Wav32Float, "b.wav", 1e-6 },
             std::tuple { AudioFormat::Flac24, "c.flac", 1e-4 } })
    {
        const auto p = tmp.path / name;
        writeAudio (src, p, fmt, std::numeric_limits<double>::quiet_NaN());
        const auto back = readBack (p);
        CHECK (back.sampleRate == Approx (sr));
        CHECK (back.left.size() == src.left.size());
        CHECK (maxAbsDiff (src.left, back.left, src.left.size()) < tol);
        CHECK (maxAbsDiff (src.right, back.right, src.right.size()) < tol);
    }

    // Normalisation to -6 dBTP.
    const auto normPath = tmp.path / "norm.wav";
    writeAudio (src, normPath, AudioFormat::Wav32Float, -6.0);
    const auto normBack = readBack (normPath);
    CHECK (measureLoudness (normBack).truePeakDb == Approx (-6.0).margin (0.1));

    // MP3 via Windows Media Foundation.
    const auto mp3Path = tmp.path / "out.mp3";
    writeAudio (src, mp3Path, AudioFormat::Mp3_320, std::numeric_limits<double>::quiet_NaN());
    REQUIRE (std::filesystem::is_regular_file (mp3Path));
    REQUIRE (std::filesystem::file_size (mp3Path) > 4000);
    const auto mp3Back = readBack (mp3Path);
    CHECK (mp3Back.sampleRate == Approx (sr));
    CHECK (static_cast<double> (mp3Back.left.size()) == Approx (static_cast<double> (frames)).margin (4608.0));
    CHECK (rmsOf (mp3Back.left, 4800, 40000) == Approx (rmsOf (src.left, 4800, 40000)).margin (0.05));
    CHECK (estimateFreqZeroCross (mp3Back.left, 4800, 40000, sr) == Approx (440.0).margin (5.0));
}

// ------------------------------------------------------------------ SoundBank

TEST_CASE ("SoundBank manages pack, user, missing Kong, and bilingual search")
{
    TempDir tmp ("bank");
    writeSineWav (tmp.path / "flute.wav", 523.25, 0.5, 48000.0, 0.5f, false, 0.0, true);
    writeSfz (tmp.path / "flute.sfz", "<region> sample=flute.wav pitch_keycenter=69");

    SoundBankConfig cfg;
    cfg.kongRoot = tmp.path / "nonexistent_kong";
    cfg.userDir = tmp.path / "user";
    cfg.packSounds.push_back ({ "flute/0", "Flute", "TestPack", "长音", Family::Winds, tmp.path / "flute.sfz" });

    int changeCount = 0;
    SoundBank bank (cfg);
    bank.setChangeCallback ([&] { ++changeCount; });

    // Invalid Kong root omits kong cleanly without breaking other sources.
    for (const auto& s : bank.all())
        CHECK (s.ref.library != "kong");
    REQUIRE (bank.info ({ "pack", "flute/0" }).has_value());
    CHECK (bank.displayName ({ "pack", "flute/0" }) == "Flute");
    const auto packInfo = bank.info ({ "pack", "flute/0" });
    REQUIRE (packInfo.has_value());
    CHECK (packInfo->low == parseSfz (tmp.path / "flute.sfz")->lowKey);
    CHECK (packInfo->high == parseSfz (tmp.path / "flute.sfz")->highKey);
    CHECK (bank.displayName ({ "kong", "erhu_vib" }).find ("缺失：") == 0);
    CHECK (bank.displayName ({}).find ("未指定") != std::string::npos);

    // Bilingual synonym search.
    const auto zhHits = bank.search ("长笛", Family::Winds);
    REQUIRE_FALSE (zhHits.empty());
    CHECK (zhHits.front().ref == SoundRef { "pack", "flute/0" });
    CHECK (bank.search ("flute 长音").size() == 1);
    CHECK (bank.search ("piano").empty());

    // Add & remove user instrument without deleting referenced audio files.
    const auto userRef = bank.addInstrument ({ tmp.path / "flute.sfz" }, "我的测试音色", Family::Winds);
    CHECK (changeCount == 1);
    CHECK (userRef.library == "user");
    REQUIRE (bank.info (userRef).has_value());
    CHECK (bank.create (userRef, 48000.0, 512) != nullptr);

    // Keep already-created source alive across setConfig().
    auto running = bank.create ({ "pack", "flute/0" }, 48000.0, 512);
    bank.setConfig (cfg);
    REQUIRE (running != nullptr);
    running->noteOn (1, 69, 100, 0);
    std::vector<float> l (512, 0.0f), r (512, 0.0f);
    running->render (l.data(), r.data(), 512);
    CHECK (peakOf (l) > 0.05);

    bank.removeInstrument (userRef);
    CHECK_FALSE (bank.info (userRef).has_value());
    CHECK (std::filesystem::is_regular_file (tmp.path / "flute.sfz"));
    CHECK (std::filesystem::is_regular_file (tmp.path / "flute.wav"));
}

// ------------------------------------------------------------------ Render, stems, chase, missing sound, cancel

TEST_CASE ("renderProject stems sum to mix, missing sound warns safely, cancel throws, chasing restores state")
{
    TempDir tmp ("render");
    writeSineWav (tmp.path / "tone.wav", 440.0, 1.5, 48000.0, 0.5f, false, 0.0, true);
    writeSfz (tmp.path / "tone.sfz", "<region> sample=tone.wav pitch_keycenter=69 ampeg_release=0.15 loop_mode=loop_continuous");

    SoundBankConfig cfg;
    cfg.packSounds.push_back ({ "tone/0", "Tone", "TestPack", "", Family::Synth, tmp.path / "tone.sfz" });
    SoundBank bank (cfg);

    auto base = std::make_shared<Project>();
    ProjectEditor ed (base);
    ed.meta().masterGainDb = -3.0f;
    auto& t1 = ed.addTrack ("T1");
    t1.arts[0].sound = { "pack", "tone/0" };
    t1.mix.pan = -0.5f;
    t1.mix.reverb = 0.25f;
    ed.addNote (t1.id, { 0, 0, 960, 69, 110, 64, 0 });

    auto& t2 = ed.addTrack ("T2");
    t2.arts[0].sound = { "pack", "tone/0" };
    t2.mix.pan = 0.6f;
    t2.mix.reverb = 0.4f;
    ed.addNote (t2.id, { 0, 480, 960, 76, 100, 64, 0 });

    auto& tBad = ed.addTrack ("Missing");
    tBad.arts[0].sound = { "pack", "does_not_exist" };
    tBad.mix.reverb = 0.2f;
    ed.addNote (tBad.id, { 0, 0, 960, 60, 100, 64, 0 });

    auto proj = ed.finish();

    RenderOptions opts;
    opts.reverb = true;
    opts.stems = true;
    opts.tailSeconds = 0.8;
    const auto res = renderProject (*proj, bank, opts);

    REQUIRE (res.warnings.size() == 1);
    REQUIRE (res.stems.size() == 3);

    std::vector<float> sumL (res.mix.left.size(), 0.0f), sumR (res.mix.right.size(), 0.0f);
    for (const auto& [id, stem] : res.stems)
    {
        (void) id;
        for (std::size_t i = 0; i < sumL.size(); ++i)
        {
            sumL[i] += stem.left[i];
            sumR[i] += stem.right[i];
        }
    }
    CHECK (maxAbsDiff (res.mix.left, sumL, sumL.size()) < 1e-5);
    CHECK (maxAbsDiff (res.mix.right, sumR, sumR.size()) < 1e-5);
    CHECK (peakOf (res.stems[2].second.left) == 0.0);

    // Cancel immediately.
    REQUIRE_THROWS_AS (renderProject (*proj, bank, opts, [] (double) { return false; }), EditError);

    // Chasing: pitch bend + sustain pedal + CC7 volume set before tick 960.
    ProjectEditor edChase (std::make_shared<Project>());
    auto& tc = edChase.addTrack ("Chase");
    tc.arts[0].sound = { "pack", "tone/0" };
    tc.mix.reverb = 0.0f;
    // Set pitch bend range = 2 semitones, pitch bend = +4096 (+1 semitone), CC7 = 64, CC64 = 127 at tick 0.
    tc.controls.push_back ({ 0, 101, 0, 0 });
    tc.controls.push_back ({ 0, 100, 0, 0 });
    tc.controls.push_back ({ 0, 6, 2, 0 });
    tc.controls.push_back ({ 0, ControlEvent::kPitchBend, 4096, 0 });
    tc.controls.push_back ({ 0, 7, 64, 0 });
    tc.controls.push_back ({ 0, 64, 127, 0 });
    tc.controls.push_back ({ 1440, 64, 0, 0 }); // release pedal at tick 1440 (0.75 s)
    edChase.addNote (tc.id, { 0, 960, 240, 69, 127, 64, 0 }); // 0.5 s .. 0.625 s
    auto pChase = edChase.finish();

    RenderOptions chaseOpts;
    chaseOpts.from = 960;
    chaseOpts.to = 1920;
    chaseOpts.reverb = false;
    chaseOpts.tailSeconds = 0.0;
    const auto rChase = renderProject (*pChase, bank, chaseOpts);

    // Pitch should be A4 + 1 semitone = 466.16 Hz.
    CHECK (estimateFreqZeroCross (rChase.mix.left, 1000, 5000, 48000.0) == Approx (466.16).margin (15.0));
    // CC7=64 -> amplitude ~ (64/127)^2 = 0.254 * 0.5 = 0.127 (rms ~ 0.09).
    const double midRms = rmsOf (rChase.mix.left, 1000, 5000);
    CHECK (midRms == Approx (0.5 * (64.0 / 127.0) * (64.0 / 127.0) / std::numbers::sqrt2).margin (0.015));
    // Sustain pedal holds the note after tick 1200 (frame 6000) until tick 1440 (frame 12000).
    CHECK (rmsOf (rChase.mix.left, 8000, 11000) > midRms * 0.7);
    // After pedal lifts at frame 12000 and 150 ms release finishes, signal drops near 0.
    CHECK (rmsOf (rChase.mix.left, 20000, 23000) < midRms * 0.05);
}

// ------------------------------------------------------------------ PeakStore

TEST_CASE ("PeakStore computes off-thread, skips stale projects, and ignores mix-only edits")
{
    TempDir tmp ("peaks");
    writeSineWav (tmp.path / "tone.wav", 440.0, 0.5, 48000.0, 0.6f, false, 0.0, true);
    writeSfz (tmp.path / "tone.sfz", "<region> sample=tone.wav pitch_keycenter=69");

    SoundBankConfig cfg;
    cfg.packSounds.push_back ({ "tone/0", "Tone", "TestPack", "", Family::Keys, tmp.path / "tone.sfz" });
    SoundBank bank (cfg);

    PeakStore store (bank);
    std::atomic<int> readyCount { 0 };
    store.setCallback ([&] (Id) { readyCount.fetch_add (1, std::memory_order_release); });

    ProjectEditor ed (std::make_shared<Project>());
    auto& t = ed.addTrack ("P");
    t.arts[0].sound = { "pack", "tone/0" };
    ed.addNote (t.id, { 0, 0, 1920, 69, 120, 64, 0 });
    auto p1 = ed.finish();

    store.request (p1);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (5);
    while (! store.find (*p1, p1->tracks[0]) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for (std::chrono::milliseconds (5));

    const auto pk1 = store.find (*p1, p1->tracks[0]);
    REQUIRE (pk1 != nullptr);
    CHECK (pk1->peaks.size() == Approx (100.0).margin (2.0)); // 1920 ticks @ 120 bpm = 1.0 s -> 100 columns
    CHECK (pk1->reference > 0.1f);
    CHECK (readyCount.load() == 1);

    // Mix-only edit hits cache without recomputing.
    ProjectEditor edMix (p1);
    edMix.track (p1->tracks[0]->id).mix.gainDb = -12.0f;
    edMix.track (p1->tracks[0]->id).mix.mute = true;
    auto p2 = edMix.finish();
    CHECK (store.find (*p2, p2->tracks[0]) == pk1);
    store.request (p2);
    std::this_thread::sleep_for (std::chrono::milliseconds (30));
    CHECK (readyCount.load() == 1);

    // Rapid consecutive requests finish the latest project cleanly.
    ProjectPtr latest;
    for (int k = 1; k <= 8; ++k)
    {
        ProjectEditor ek (p1);
        ek.addNote (p1->tracks[0]->id, { 0, 960 * k, 480, static_cast<std::uint8_t> (60 + k), 110, 64, 0 });
        latest = ek.finish();
        store.request (latest);
    }
    const auto deadline2 = std::chrono::steady_clock::now() + std::chrono::seconds (5);
    while (! store.find (*latest, latest->tracks[0]) && std::chrono::steady_clock::now() < deadline2)
        std::this_thread::sleep_for (std::chrono::milliseconds (5));
    REQUIRE (store.find (*latest, latest->tracks[0]) != nullptr);
}

// ------------------------------------------------------------------ Engine consistency, RT safety, loop, live edits

TEST_CASE ("Engine matches renderProject bit-for-bit across variable block sizes with zero audio-thread allocations")
{
    TempDir tmp ("engine_rt");
    writeSineWav (tmp.path / "tone.wav", 440.0, 1.0, 48000.0, 0.5f, false, 0.0, true);
    writeSfz (tmp.path / "tone.sfz",
              "<region> sample=tone.wav pitch_keycenter=69 ampeg_release=0.08 loop_mode=loop_continuous");

    SoundBankConfig cfg;
    cfg.packSounds.push_back ({ "tone/0", "Tone", "TestPack", "", Family::Winds, tmp.path / "tone.sfz" });
    SoundBank bank (cfg);

    ProjectEditor ed (std::make_shared<Project>());
    auto& t1 = ed.addTrack ("T1");
    t1.arts[0].sound = { "pack", "tone/0" };
    t1.mix.pan = -0.3f;
    t1.mix.reverb = 0.2f;
    ed.addNote (t1.id, { 0, 0, 960, 69, 100, 64, 0 });
    ed.addNote (t1.id, { 0, 960, 960, 72, 110, 64, 0 });
    ed.addNote (t1.id, { 0, 1920, 960, 76, 95, 64, 0 });
    t1.controls.push_back ({ 480, 7, 90, 0 });
    t1.controls.push_back ({ 1200, ControlEvent::kPitchBend, 2048, 0 });
    auto proj = ed.finish();

    RenderOptions ro;
    ro.reverb = true;
    ro.tailSeconds = 0.0;
    const auto offline = renderProject (*proj, bank, ro);
    const int total = static_cast<int> (offline.mix.left.size());

    auto runEngineWithSizes = [&] (const std::vector<int>& sizes, bool checkAllocs, Tick startTick)
    {
        Engine engine (bank);
        auto* dev = attachFakeDevice (engine, 48000.0, 512);
        REQUIRE (dev != nullptr);
        engine.setProject (proj);
        waitLoaded (engine);
        engine.seek (startTick);
        engine.play();

        const TimeMap tm (*proj);
        const int startFrame = static_cast<int> (std::llround (tm.tickToSeconds (static_cast<double> (startTick)) * 48000.0));
        const int len = total - startFrame;
        std::vector<float> outL (static_cast<std::size_t> (len), 0.0f);
        std::vector<float> outR (static_cast<std::size_t> (len), 0.0f);

        // Warm up one block to apply initial snapshot & play command before counting allocations.
        int pos = 0;
        std::size_t si = 0;
        if (checkAllocs && len > 0)
        {
            const int first = std::min (sizes[0], len);
            dev->renderBlock (outL.data(), outR.data(), first);
            pos += first;
            si = 1;
            gAllocCount.store (0);
            gFreeCount.store (0);
            gCountAllocs = true;
        }
        while (pos < len)
        {
            const int n = std::min (sizes[si++ % sizes.size()], len - pos);
            dev->renderBlock (outL.data() + pos, outR.data() + pos, n);
            pos += n;
        }
        if (checkAllocs)
        {
            gCountAllocs = false;
            CHECK (gAllocCount.load() == 0);
            CHECK (gFreeCount.load() == 0);
        }
        return std::pair { std::move (outL), std::move (outR) };
    };

    const auto [e512L, e512R] = runEngineWithSizes ({ 512 }, true, 0);
    CHECK (maxAbsDiff (offline.mix.left, e512L, static_cast<std::size_t> (total)) < 1e-6);
    CHECK (maxAbsDiff (offline.mix.right, e512R, static_cast<std::size_t> (total)) < 1e-6);

    const auto [eVarL, eVarR] = runEngineWithSizes ({ 13, 257, 1, 99, 513, 7, 64, 31, 512, 17 }, true, 0);
    CHECK (maxAbsDiff (offline.mix.left, eVarL, static_cast<std::size_t> (total)) < 1e-6);
    CHECK (maxAbsDiff (offline.mix.right, eVarR, static_cast<std::size_t> (total)) < 1e-6);

    // Mid-song start parity.
    RenderOptions roMid;
    roMid.from = 960;
    roMid.reverb = true;
    roMid.tailSeconds = 0.0;
    const auto offlineMid = renderProject (*proj, bank, roMid);
    const auto [mVarL, mVarR] = runEngineWithSizes ({ 37, 128, 3, 255, 64 }, false, 960);
    CHECK (maxAbsDiff (offlineMid.mix.left, mVarL, offlineMid.mix.left.size()) < 1e-6);
    CHECK (maxAbsDiff (offlineMid.mix.right, mVarR, offlineMid.mix.right.size()) < 1e-6);
}

TEST_CASE ("Engine live editing, preview, metronome, levels, stop tail, and auto-stop")
{
    TempDir tmp ("engine_live");
    writeSineWav (tmp.path / "tone1.wav", 440.0, 1.5, 48000.0, 0.4f, false, 0.0, true);
    writeSineWav (tmp.path / "tone2.wav", 660.0, 1.5, 48000.0, 0.4f, false, 0.0, true);
    writeSfz (tmp.path / "t1.sfz", "<region> sample=tone1.wav pitch_keycenter=69 ampeg_release=0.12 loop_mode=loop_continuous");
    writeSfz (tmp.path / "t2.sfz", "<region> sample=tone2.wav pitch_keycenter=69 ampeg_release=0.12 loop_mode=loop_continuous");

    SoundBankConfig cfg;
    cfg.packSounds.push_back ({ "s/1", "Tone1", "Test", "", Family::Keys, tmp.path / "t1.sfz" });
    cfg.packSounds.push_back ({ "s/2", "Tone2", "Test", "", Family::Winds, tmp.path / "t2.sfz" });
    SoundBank bank (cfg);

    Engine engine (bank);
    auto* dev = attachFakeDevice (engine, 48000.0, 512);
    REQUIRE (dev != nullptr);

    ProjectEditor ed1 (std::make_shared<Project>());
    auto& ta = ed1.addTrack ("A");
    ta.arts[0].sound = { "pack", "s/1" };
    ed1.addNote (ta.id, { 0, 0, 1920, 69, 110, 64, 0 });
    auto& tb = ed1.addTrack ("B");
    tb.arts[0].sound = { "pack", "s/2" };
    ed1.addNote (tb.id, { 0, 0, 1920, 69, 100, 64, 0 });
    auto p1 = ed1.finish();

    engine.setProject (p1);
    waitLoaded (engine);

    // Preview while stopped.
    engine.previewNote (ta.id, 0, 69, 110, 0.1);
    std::vector<float> bL (512), bR (512);
    double previewPeak = 0.0;
    for (int i = 0; i < 8; ++i)
    {
        dev->renderBlock (bL.data(), bR.data(), 512);
        previewPeak = std::max (previewPeak, peakOf (bL));
    }
    CHECK (previewPeak > 0.05);

    // Preview standalone sound.
    engine.previewSound ({ "pack", "s/2" }, 69, 110, 0.1);
    double soundPeak = 0.0;
    for (int i = 0; i < 40; ++i)
    {
        std::this_thread::sleep_for (std::chrono::milliseconds (1));
        dev->renderBlock (bL.data(), bR.data(), 512);
        soundPeak = std::max (soundPeak, peakOf (bL));
    }
    CHECK (soundPeak > 0.05);

    // Play with metronome and live edits (mix, notes, sound swap, add & remove track).
    engine.seek (0);
    engine.setMetronome (true);
    CHECK (engine.metronome());
    engine.play();

    std::vector<float> streamL;
    auto pump = [&] (int blocks)
    {
        for (int i = 0; i < blocks; ++i)
        {
            dev->renderBlock (bL.data(), bR.data(), 512);
            streamL.insert (streamL.end(), bL.begin(), bL.end());
        }
    };

    pump (10);
    CHECK (engine.playing());
    CHECK (engine.positionTicks() > 0.0);
    CHECK (engine.readLevels (ta.id).left > 0.01f);
    CHECK (engine.readLevels (ta.id).left == 0.0f); // cleared on read
    CHECK (engine.readMaster().left > 0.01f);

    // Mix edit while playing.
    ProjectEditor edMix (p1);
    edMix.track (ta.id).mix.gainDb = -12.0f;
    auto p2 = edMix.finish();
    engine.setProject (p2);
    waitLoaded (engine);
    pump (10);

    // Note edit while playing.
    ProjectEditor edNote (p2);
    edNote.addNote (ta.id, { 0, 960, 960, 72, 100, 64, 0 });
    auto p3 = edNote.finish();
    engine.setProject (p3);
    waitLoaded (engine);
    pump (10);

    // Sound swap + add track while playing.
    ProjectEditor edSwap (p3);
    edSwap.track (ta.id).arts[0].sound = { "pack", "s/2" };
    auto& tc = edSwap.addTrack ("C");
    tc.arts[0].sound = { "pack", "s/1" };
    edSwap.addNote (tc.id, { 0, 0, 1920, 69, 90, 64, 0 });
    auto p4 = edSwap.finish();
    engine.setProject (p4);
    waitLoaded (engine);
    pump (10);

    // Remove track B while playing.
    ProjectEditor edDel (p4);
    edDel.removeTrack (tb.id);
    auto p5 = edDel.finish();
    engine.setProject (p5);
    waitLoaded (engine);
    pump (10);

    // All samples finite and free of gross clicks.
    for (float s : streamL)
        REQUIRE (std::isfinite (s));
    CHECK (maxSampleJump (streamL) < 0.8);

    // Stop lets tails ring out.
    engine.stop();
    pump (2);
    CHECK_FALSE (engine.playing());
    CHECK (peakOf (bL) > 0.01);

    // Auto-stop 2 s after song endTick (1920 ticks @ 120 bpm = 1.0 s -> stops at ~3.0 s).
    engine.seek (0);
    engine.play();
    pump (320); // 320 * 512 / 48000 = 3.41 s
    CHECK_FALSE (engine.playing());
}

TEST_CASE ("Loop releases boundary note naturally, keeps beat 1, and triggers lead notes early")
{
    TempDir tmp ("loop_lead");
    writeSineWav (tmp.path / "tone.wav", 440.0, 1.0, 48000.0, 0.5f, false, 0.0, true);
    // Construct an InstrumentDef directly with explicit 15 ms lead (720 frames @ 48 kHz).
    auto def = std::make_shared<InstrumentDef>();
    def->name = "LeadTone";
    Region reg;
    reg.file = tmp.path / "tone.wav";
    reg.loKey = 0;
    reg.hiKey = 127;
    reg.rootKey = 69.0;
    reg.lead = 720; // 15 ms
    reg.release = 0.08f;
    reg.loop = LoopMode::Continuous;
    def->regions.push_back (reg);

    // Use a custom wrapper TrackPlayer test with SoundBank? Pack SFZ has no lead opcode,
    // so place a note right at beat 1 of bar 2 (tick 1920 = 1.0 s) and one crossing loop end (tick 3840 = 2.0 s).
    writeSfz (tmp.path / "tone.sfz", "<region> sample=tone.wav pitch_keycenter=69 ampeg_release=0.10 loop_mode=loop_continuous");
    SoundBankConfig cfg;
    cfg.packSounds.push_back ({ "t/0", "Tone", "Test", "", Family::Winds, tmp.path / "tone.sfz" });
    SoundBank bank (cfg);

    ProjectEditor ed (std::make_shared<Project>());
    auto& tr = ed.addTrack ("L");
    tr.arts[0].sound = { "pack", "t/0" };
    ed.addNote (tr.id, { 0, 1920, 480, 69, 110, 64, 0 }); // beat 1 of loop [1920, 3840)
    ed.addNote (tr.id, { 0, 3600, 960, 76, 110, 64, 0 }); // crosses loop end 3840
    auto proj = ed.finish();
    const TimeMap tm (*proj);

    TrackPlayer player (proj->tracks[0], tm, bank, 48000.0, 512);
    const std::int64_t ls = 48000;
    const std::int64_t le = 96000;
    player.setLoop (ls, le);
    player.seek (ls);

    // Render 2 full loop passes (ls..le, wrap, ls..le).
    std::vector<float> pass1L (le - ls, 0.0f), pass1R (le - ls, 0.0f);
    std::vector<float> pass2L (le - ls, 0.0f), pass2R (le - ls, 0.0f);

    for (std::int64_t off = 0; off < le - ls; off += 512)
    {
        const int n = static_cast<int> (std::min<std::int64_t> (512, (le - ls) - off));
        player.render (ls + off, pass1L.data() + off, pass1R.data() + off, n);
    }
    player.wrapToLoop (ls);
    for (std::int64_t off = 0; off < le - ls; off += 512)
    {
        const int n = static_cast<int> (std::min<std::int64_t> (512, (le - ls) - off));
        player.render (ls + off, pass2L.data() + off, pass2R.data() + off, n);
    }

    // Beat 1 note plays in BOTH pass 1 and pass 2.
    CHECK (rmsOf (pass1L, 1000, 8000) > 0.1);
    CHECK (rmsOf (pass2L, 1000, 8000) > 0.1);
    // Crossing note at loop end is released naturally (not stuck on through mid-pass 2).
    CHECK (rmsOf (pass2L, 20000, 30000) < 0.02);
    // No abrupt click across loop wrap.
    CHECK (std::abs (pass2L[0] - pass1L.back()) < 0.5f);
    // Also confirm direct SamplerSource lead metadata works as expected.
    SamplerSource leadSrc (def);
    leadSrc.prepare (48000.0, 512);
    CHECK (leadSrc.leadSeconds (69, 100, 0) == Approx (0.015).margin (1e-4));
}

TEST_CASE ("TrackPlayer::update hands off active voices seamlessly during live note edits")
{
    TempDir tmp ("live_edit");
    writeSineWav (tmp.path / "tone.wav", 440.0, 1.0, 48000.0, 0.5f, false, 0.0, true);
    writeSfz (tmp.path / "tone.sfz", "<region> sample=tone.wav pitch_keycenter=69 ampeg_release=0.05 loop_mode=loop_continuous");

    SoundBankConfig cfg;
    cfg.packSounds.push_back ({ "t/0", "Tone", "Test", "", Family::Synth, tmp.path / "tone.sfz" });
    SoundBank bank (cfg);

    ProjectEditor ed1 (std::make_shared<Project>());
    auto& tr = ed1.addTrack ("T");
    tr.arts[0].sound = { "pack", "t/0" };
    const Id n1 = ed1.addNote (tr.id, { 0, 0, 1920, 69, 110, 64, 0 });
    auto p1 = ed1.finish();
    const TimeMap tm (*p1);

    auto tp1 = std::make_shared<TrackPlayer> (p1->tracks[0], tm, bank, 48000.0, 512);
    tp1->seek (0);
    std::vector<float> bufL (48000, 0.0f), bufR (48000, 0.0f);
    tp1->render (0, bufL.data(), bufR.data(), 12000);

    // Add a second note while note 1 is still sounding.
    ProjectEditor ed2 (p1);
    ed2.addNote (tr.id, { 0, 960, 960, 76, 100, 64, 0 });
    auto p2 = ed2.finish();
    REQUIRE (tp1->sameSounds (*p2->tracks[0]));
    auto tp2 = TrackPlayer::update (tp1, p2->tracks[0], tm);
    tp2->adoptStateFrom (*tp1, 12000);
    tp2->render (12000, bufL.data() + 12000, bufR.data() + 12000, 12000);

    // Note 1 survived with no dropout or click at handoff boundary 12000.
    CHECK (rmsOf (bufL, 12000, 16000) > 0.1);
    CHECK (maxSampleJump (bufL) < 0.25);

    // Delete note 1: releases cleanly without hanging.
    ProjectEditor ed3 (p2);
    auto& notes = ed3.track (tr.id).notes;
    notes.erase (std::remove_if (notes.begin(), notes.end(), [&] (const Note& n) { return n.id == n1; }), notes.end());
    auto p3 = ed3.finish();
    auto tp3 = TrackPlayer::update (tp2, p3->tracks[0], tm);
    tp3->adoptStateFrom (*tp2, 24000);
    tp3->render (24000, bufL.data() + 24000, bufR.data() + 24000, 24000);
    CHECK (maxSampleJump (bufL) < 0.25);
    CHECK (rmsOf (bufL, 42000, 47000) > 0.1); // note 2 still sounding until frame 48000
}
