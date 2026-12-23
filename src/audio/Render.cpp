#include "Render.h"

#include "core/Paths.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <numbers>
#include <span>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>

#pragma comment (lib, "mfplat.lib")
#pragma comment (lib, "mfreadwrite.lib")
#pragma comment (lib, "mfuuid.lib")
#pragma comment (lib, "ole32.lib")
#endif

namespace bl
{
namespace
{

constexpr int kRenderBlock = 512;
constexpr std::int64_t kSegmentFrames = 48000 * 16;

float masterDbToLinear (float db) noexcept
{
    return db <= -60.0f ? 0.0f : static_cast<float> (std::pow (10.0, static_cast<double> (db) / 20.0));
}

// ------------------------------------------------------------------ BS.1770-4 helpers

struct Biquad
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;

    double process (double x) noexcept
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

void makeKWeighting (double sr, Biquad& stage1, Biquad& stage2)
{
    if (std::abs (sr - 48000.0) < 1e-3)
    {
        // Exact ITU-R BS.1770-4 Table 1 and Table 2 coefficients for 48 kHz.
        stage1 = { 1.53512485958697, -2.69169618940638, 1.19839281085285,
                   -1.69065929318241, 0.73248077421585, 0.0, 0.0 };
        stage2 = { 1.0, -2.0, 1.0,
                   -1.99004745483398, 0.99007225036621, 0.0, 0.0 };
        return;
    }

    // Bilinear transform of the ITU-R BS.1770-4 analog prototypes for arbitrary sample rates.
    {
        constexpr double f0 = 1681.974450955533;
        constexpr double G = 3.999843853973347;
        constexpr double Q = 0.7071752369554196;
        const double K = std::tan (std::numbers::pi * f0 / sr);
        const double Vh = std::pow (10.0, G / 20.0);
        const double Vb = std::pow (Vh, 0.4996667741545416);
        const double a0 = 1.0 + K / Q + K * K;
        stage1 = {
            (Vh + Vb * K / Q + K * K) / a0,
            2.0 * (K * K - Vh) / a0,
            (Vh - Vb * K / Q + K * K) / a0,
            2.0 * (K * K - 1.0) / a0,
            (1.0 - K / Q + K * K) / a0,
            0.0, 0.0
        };
    }
    {
        constexpr double f0 = 38.13547087602444;
        constexpr double Q = 0.5003270373238773;
        const double K = std::tan (std::numbers::pi * f0 / sr);
        const double a0 = 1.0 + K / Q + K * K;
        stage2 = {
            1.0 / a0,
            -2.0 / a0,
            1.0 / a0,
            2.0 * (K * K - 1.0) / a0,
            (1.0 - K / Q + K * K) / a0,
            0.0, 0.0
        };
    }
}

// 4x oversampling polyphase FIR filter (4 phases x 12 taps) normalised to unit DC gain.
double measureChannelTruePeak (const std::vector<float>& ch)
{
    static const auto kInterp = []
    {
        std::array<std::array<double, 12>, 4> taps {};
        taps[0][5] = 1.0;
        for (int p = 1; p < 4; ++p)
        {
            const double frac = static_cast<double> (p) / 4.0;
            double sum = 0.0;
            for (int k = 0; k < 12; ++k)
            {
                const double x = static_cast<double> (k - 5) - frac;
                const double sinc = (std::abs (x) < 1e-12) ? 1.0 : (std::sin (std::numbers::pi * x) / (std::numbers::pi * x));
                const double w = 0.54 + 0.46 * std::cos (std::numbers::pi * x / 6.0);
                const double v = (std::abs (x) <= 6.0) ? (sinc * w) : 0.0;
                taps[static_cast<std::size_t> (p)][static_cast<std::size_t> (k)] = v;
                sum += v;
            }
            for (double& v : taps[static_cast<std::size_t> (p)])
                v /= sum;
        }
        return taps;
    }();

    const std::size_t n = ch.size();
    double peak = 0.0;
    for (std::size_t i = 0; i < n; ++i)
    {
        peak = std::max (peak, static_cast<double> (std::abs (ch[i])));
        for (std::size_t p = 1; p < 4; ++p)
        {
            double acc = 0.0;
            const auto& coeffs = kInterp[p];
            for (std::size_t k = 0; k < 12; ++k)
            {
                const std::ptrdiff_t idx = static_cast<std::ptrdiff_t> (i) + static_cast<std::ptrdiff_t> (k) - 5;
                if (idx >= 0 && static_cast<std::size_t> (idx) < n)
                    acc += static_cast<double> (ch[static_cast<std::size_t> (idx)]) * coeffs[k];
            }
            peak = std::max (peak, std::abs (acc));
        }
    }
    return peak;
}

double linearToDb (double linear, double floorDb = -120.0)
{
    if (linear <= 0.0)
        return floorDb;
    return std::max (floorDb, 20.0 * std::log10 (linear));
}

// ------------------------------------------------------------------ Self-contained SHA-256 for PeakStore keys

std::array<std::uint8_t, 32> sha256 (std::span<const std::uint8_t> data)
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

    auto rotr = [] (std::uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); };
    std::array<std::uint32_t, 8> h { {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    } };

    std::vector<std::uint8_t> msg (data.begin(), data.end());
    const std::uint64_t bitLen = static_cast<std::uint64_t> (msg.size()) * 8u;
    msg.push_back (0x80u);
    while ((msg.size() % 64u) != 56u)
        msg.push_back (0u);
    for (int i = 7; i >= 0; --i)
        msg.push_back (static_cast<std::uint8_t> ((bitLen >> (i * 8)) & 0xFFu));

    std::array<std::uint32_t, 64> w {};
    for (std::size_t off = 0; off < msg.size(); off += 64)
    {
        for (std::size_t i = 0; i < 16; ++i)
            w[i] = (static_cast<std::uint32_t> (msg[off + i * 4]) << 24)
                   | (static_cast<std::uint32_t> (msg[off + i * 4 + 1]) << 16)
                   | (static_cast<std::uint32_t> (msg[off + i * 4 + 2]) << 8)
                   | static_cast<std::uint32_t> (msg[off + i * 4 + 3]);
        for (std::size_t i = 16; i < 64; ++i)
        {
            const auto s0 = rotr (w[i - 15], 7) ^ rotr (w[i - 15], 18) ^ (w[i - 15] >> 3);
            const auto s1 = rotr (w[i - 2], 17) ^ rotr (w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        auto a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (std::size_t i = 0; i < 64; ++i)
        {
            const auto S1 = rotr (e, 6) ^ rotr (e, 11) ^ rotr (e, 25);
            const auto ch = (e & f) ^ ((~e) & g);
            const auto t1 = hh + S1 + ch + k[i] + w[i];
            const auto S0 = rotr (a, 2) ^ rotr (a, 13) ^ rotr (a, 22);
            const auto maj = (a & b) ^ (a & c) ^ (b & c);
            const auto t2 = S0 + maj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    std::array<std::uint8_t, 32> out {};
    for (std::size_t i = 0; i < 8; ++i)
    {
        out[i * 4]     = static_cast<std::uint8_t> ((h[i] >> 24) & 0xFFu);
        out[i * 4 + 1] = static_cast<std::uint8_t> ((h[i] >> 16) & 0xFFu);
        out[i * 4 + 2] = static_cast<std::uint8_t> ((h[i] >> 8) & 0xFFu);
        out[i * 4 + 3] = static_cast<std::uint8_t> (h[i] & 0xFFu);
    }
    return out;
}

template <typename T>
void appendPod (std::vector<std::uint8_t>& buf, const T& value)
{
    const auto* p = reinterpret_cast<const std::uint8_t*> (&value);
    buf.insert (buf.end(), p, p + sizeof (T));
}

void appendString (std::vector<std::uint8_t>& buf, const std::string& s)
{
    const std::uint64_t len = s.size();
    appendPod (buf, len);
    buf.insert (buf.end(), s.begin(), s.end());
}

std::string peakCacheKey (const Project& project, const Track& track)
{
    std::vector<std::uint8_t> raw;
    raw.reserve (256 + track.notes.size() * 24 + track.controls.size() * 16);
    appendPod (raw, project.ppq);
    const std::uint64_t tempoCount = project.tempos.size();
    appendPod (raw, tempoCount);
    for (const auto& t : project.tempos)
    {
        appendPod (raw, t.tick);
        appendPod (raw, t.bpm);
    }
    const std::uint64_t artCount = track.arts.size();
    appendPod (raw, artCount);
    for (const auto& a : track.arts)
    {
        appendString (raw, a.sound.library);
        appendString (raw, a.sound.preset);
    }
    const std::uint64_t noteCount = track.notes.size();
    appendPod (raw, noteCount);
    for (const auto& n : track.notes)
    {
        appendPod (raw, n.id);
        appendPod (raw, n.start);
        appendPod (raw, n.dur);
        appendPod (raw, n.pitch);
        appendPod (raw, n.vel);
        appendPod (raw, n.offVel);
        appendPod (raw, n.art);
    }
    const std::uint64_t ctrlCount = track.controls.size();
    appendPod (raw, ctrlCount);
    for (const auto& c : track.controls)
    {
        appendPod (raw, c.tick);
        appendPod (raw, c.kind);
        appendPod (raw, c.value);
        appendPod (raw, c.art);
    }
    const auto digest = sha256 (raw);
    return std::string (reinterpret_cast<const char*> (digest.data()), digest.size());
}

// ------------------------------------------------------------------ Audio writers

#ifdef _WIN32
void writeMp3MediaFoundation (const float* left, const float* right, std::size_t frames,
                              double sampleRate, const std::filesystem::path& path)
{
    using Microsoft::WRL::ComPtr;

    const UINT32 sr = static_cast<UINT32> (std::llround (sampleRate));
    if (sr != 44100 && sr != 48000 && sr != 32000)
        throw EditError ("Windows MP3 编码器仅支持 32000/44100/48000 Hz 采样率，当前为 " + std::to_string (sr) + " Hz");

    const HRESULT coHr = CoInitializeEx (nullptr, COINIT_MULTITHREADED);
    const bool needCoUninit = SUCCEEDED (coHr);
    struct CoGuard
    {
        bool uninit;
        ~CoGuard() { if (uninit) CoUninitialize(); }
    } coGuard { needCoUninit };

    const HRESULT mfHr = MFStartup (MF_VERSION, MFSTARTUP_LITE);
    if (FAILED (mfHr))
        throw EditError ("无法初始化 Windows Media Foundation");
    struct MfGuard
    {
        ~MfGuard() { MFShutdown(); }
    } mfGuard;

    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED (MFCreateAttributes (&attrs, 1)))
        attrs->SetGUID (MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MP3);

    ComPtr<IMFSinkWriter> writer;
    HRESULT hr = MFCreateSinkWriterFromURL (path.wstring().c_str(), nullptr, attrs.Get(), &writer);
    if (FAILED (hr) || ! writer)
        throw EditError ("无法创建 MP3 输出文件：" + toUtf8 (path));

    ComPtr<IMFMediaType> outType;
    hr = MFCreateMediaType (&outType);
    if (FAILED (hr))
        throw EditError ("无法创建 MP3 输出格式");
    outType->SetGUID (MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    outType->SetGUID (MF_MT_SUBTYPE, MFAudioFormat_MP3);
    outType->SetUINT32 (MF_MT_AUDIO_NUM_CHANNELS, 2);
    outType->SetUINT32 (MF_MT_AUDIO_SAMPLES_PER_SECOND, sr);
    outType->SetUINT32 (MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 320000 / 8);

    DWORD streamIndex = 0;
    hr = writer->AddStream (outType.Get(), &streamIndex);
    if (FAILED (hr))
        throw EditError ("当前系统没有可用的 MP3 编码器（Media Foundation 无法添加 320 kbps 音频流）");

    ComPtr<IMFMediaType> inType;
    hr = MFCreateMediaType (&inType);
    if (FAILED (hr))
        throw EditError ("无法创建 MP3 输入格式");
    inType->SetGUID (MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    inType->SetGUID (MF_MT_SUBTYPE, MFAudioFormat_PCM);
    inType->SetUINT32 (MF_MT_AUDIO_NUM_CHANNELS, 2);
    inType->SetUINT32 (MF_MT_AUDIO_SAMPLES_PER_SECOND, sr);
    inType->SetUINT32 (MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    inType->SetUINT32 (MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
    inType->SetUINT32 (MF_MT_AUDIO_AVG_BYTES_PER_SECOND, sr * 4);

    hr = writer->SetInputMediaType (streamIndex, inType.Get(), nullptr);
    if (FAILED (hr))
        throw EditError ("系统 MP3 编码器拒绝 16-bit PCM 输入格式");

    hr = writer->BeginWriting();
    if (FAILED (hr))
        throw EditError ("MP3 编码器启动失败");

    constexpr std::size_t kChunkFrames = 4608;
    std::vector<std::int16_t> pcm (kChunkFrames * 2);
    std::size_t done = 0;
    while (done < frames)
    {
        const std::size_t n = std::min (kChunkFrames, frames - done);
        for (std::size_t i = 0; i < n; ++i)
        {
            const float l = std::clamp (left[done + i], -1.0f, 1.0f);
            const float r = std::clamp (right[done + i], -1.0f, 1.0f);
            pcm[i * 2]     = static_cast<std::int16_t> (std::llround (static_cast<double> (l) * 32767.0));
            pcm[i * 2 + 1] = static_cast<std::int16_t> (std::llround (static_cast<double> (r) * 32767.0));
        }

        const DWORD byteCount = static_cast<DWORD> (n * 4);
        ComPtr<IMFMediaBuffer> buffer;
        hr = MFCreateMemoryBuffer (byteCount, &buffer);
        if (FAILED (hr))
            throw EditError ("无法分配 MP3 编码缓冲");

        BYTE* dest = nullptr;
        hr = buffer->Lock (&dest, nullptr, nullptr);
        if (FAILED (hr))
            throw EditError ("无法锁定 MP3 编码缓冲");
        std::memcpy (dest, pcm.data(), byteCount);
        buffer->Unlock();
        buffer->SetCurrentLength (byteCount);

        ComPtr<IMFSample> sample;
        hr = MFCreateSample (&sample);
        if (FAILED (hr))
            throw EditError ("无法创建 MP3 音频样本");
        sample->AddBuffer (buffer.Get());

        const LONGLONG startHns = static_cast<LONGLONG> (done) * 10000000LL / static_cast<LONGLONG> (sr);
        const LONGLONG endHns = static_cast<LONGLONG> (done + n) * 10000000LL / static_cast<LONGLONG> (sr);
        sample->SetSampleTime (startHns);
        sample->SetSampleDuration (endHns - startHns);

        hr = writer->WriteSample (streamIndex, sample.Get());
        if (FAILED (hr))
            throw EditError ("写入 MP3 编码样本失败");
        done += n;
    }

    hr = writer->Finalize();
    if (FAILED (hr))
        throw EditError ("完成 MP3 文件写入失败");
}
#endif

} // namespace

// ------------------------------------------------------------------ renderProject

RenderResult renderProject (const Project& project, const SoundBank& bank, const RenderOptions& options,
                            const std::function<bool (double)>& progress)
{
    if (options.sampleRate <= 0.0 || ! std::isfinite (options.sampleRate))
        throw EditError ("采样率无效：" + std::to_string (options.sampleRate));

    auto report = [&] (double p)
    {
        if (progress && ! progress (std::clamp (p, 0.0, 1.0)))
            throw EditError ("已取消渲染");
    };

    const double sr = options.sampleRate;
    const TimeMap timeMap (project);
    const Tick fromTick = std::max<Tick> (0, options.from);
    const Tick toTick = std::max (fromTick, options.to >= 0 ? options.to : project.endTick());

    const std::int64_t startFrame = std::llround (timeMap.tickToSeconds (static_cast<double> (fromTick)) * sr);
    const std::int64_t endFrame = std::llround (timeMap.tickToSeconds (static_cast<double> (toTick)) * sr);
    const std::int64_t tailFrames = std::llround (std::max (0.0, options.tailSeconds) * sr);
    const std::int64_t contentFrames = std::max<std::int64_t> (0, endFrame - startFrame);
    const std::int64_t totalFrames = contentFrames + tailFrames;

    std::vector<TrackPtr> tracks;
    if (options.tracks.empty())
    {
        for (const auto& t : project.tracks)
            if (t && isAudible (project, *t))
                tracks.push_back (t);
    }
    else
    {
        for (Id id : options.tracks)
            if (auto t = project.findTrack (id))
                tracks.push_back (std::move (t));
    }

    RenderResult result;
    result.mix.sampleRate = sr;
    result.mix.left.assign (static_cast<std::size_t> (totalFrames), 0.0f);
    result.mix.right.assign (static_cast<std::size_t> (totalFrames), 0.0f);

    if (options.stems)
    {
        result.stems.reserve (tracks.size());
        for (const auto& t : tracks)
        {
            AudioBufferData stem;
            stem.sampleRate = sr;
            stem.left.assign (static_cast<std::size_t> (totalFrames), 0.0f);
            stem.right.assign (static_cast<std::size_t> (totalFrames), 0.0f);
            result.stems.emplace_back (t->id, std::move (stem));
        }
    }

    if (tracks.empty() || totalFrames == 0)
    {
        report (1.0);
        return result;
    }

    const std::size_t numTracks = tracks.size();
    const unsigned hw = std::max (1u, std::thread::hardware_concurrency());
    const std::size_t workerCount = std::min (numTracks, static_cast<std::size_t> (std::min (hw, 16u)));

    // Persistent worker pool reused across player creation and every render segment to avoid thread-churn overhead.
    std::mutex poolMutex;
    std::condition_variable poolCv;
    std::condition_variable poolDoneCv;
    std::function<void()> poolTask;
    std::size_t poolEpoch = 0;
    std::size_t poolRemaining = 0;
    bool poolStop = false;
    std::exception_ptr firstErr;
    std::atomic<bool> cancelled { false };

    std::vector<std::thread> workers;
    workers.reserve (workerCount);
    for (std::size_t w = 0; w < workerCount; ++w)
    {
        workers.emplace_back ([&]
        {
            std::size_t seenEpoch = 0;
            for (;;)
            {
                std::function<void()> task;
                {
                    std::unique_lock lock (poolMutex);
                    poolCv.wait (lock, [&] { return poolStop || poolEpoch != seenEpoch; });
                    if (poolStop)
                        return;
                    seenEpoch = poolEpoch;
                    task = poolTask;
                }
                try
                {
                    if (task)
                        task();
                }
                catch (...)
                {
                    std::lock_guard lock (poolMutex);
                    if (! firstErr)
                        firstErr = std::current_exception();
                    cancelled.store (true, std::memory_order_release);
                }
                {
                    std::lock_guard lock (poolMutex);
                    if (--poolRemaining == 0)
                        poolDoneCv.notify_one();
                }
            }
        });
    }

    struct PoolGuard
    {
        std::mutex& m;
        std::condition_variable& cv;
        bool& stop;
        std::vector<std::thread>& threads;
        ~PoolGuard()
        {
            {
                std::lock_guard lock (m);
                stop = true;
            }
            cv.notify_all();
            for (auto& th : threads)
                if (th.joinable())
                    th.join();
        }
    } poolGuard { poolMutex, poolCv, poolStop, workers };

    auto runParallel = [&] (std::function<void()> fn)
    {
        {
            std::lock_guard lock (poolMutex);
            poolTask = std::move (fn);
            poolRemaining = workerCount;
            ++poolEpoch;
        }
        poolCv.notify_all();
        {
            std::unique_lock lock (poolMutex);
            poolDoneCv.wait (lock, [&] { return poolRemaining == 0; });
            if (firstErr)
                std::rethrow_exception (firstErr);
        }
    };

    // 1. Prepare TrackPlayers in parallel.
    std::vector<std::shared_ptr<TrackPlayer>> players (numTracks);
    std::vector<Gains> gains (numTracks);
    std::vector<float> revSends (numTracks, 0.0f);
    std::atomic<std::size_t> nextBuild { 0 };
    std::atomic<std::size_t> builtCount { 0 };

    runParallel ([&]
    {
        for (;;)
        {
            if (cancelled.load (std::memory_order_acquire))
                break;
            const auto i = nextBuild.fetch_add (1, std::memory_order_relaxed);
            if (i >= numTracks)
                break;
            players[i] = std::make_shared<TrackPlayer> (tracks[i], timeMap, bank, sr, kRenderBlock);
            players[i]->seek (startFrame);
            gains[i] = mixGains (tracks[i]->mix);
            revSends[i] = options.reverb ? std::clamp (tracks[i]->mix.reverb, 0.0f, 1.0f) : 0.0f;
            const auto done = builtCount.fetch_add (1, std::memory_order_relaxed) + 1;
            if (progress && ! progress (0.15 * static_cast<double> (done) / static_cast<double> (numTracks)))
            {
                cancelled.store (true, std::memory_order_release);
                throw EditError ("已取消渲染");
            }
        }
    });

    for (const auto& p : players)
        if (p)
            for (const auto& w : p->warnings())
                result.warnings.push_back (w);

    // 2. Render in segments so memory stays bounded while keeping tracks parallel and sum order deterministic.
    const float masterGain = masterDbToLinear (project.masterGainDb);
    HallReverb mixReverb;
    std::vector<HallReverb> stemReverbs;
    if (options.reverb)
    {
        if (options.stems)
        {
            stemReverbs.resize (numTracks);
            for (std::size_t i = 0; i < numTracks; ++i)
                if (revSends[i] > 0.0f)
                    stemReverbs[i].prepare (sr);
        }
        else
        {
            mixReverb.prepare (sr);
        }
    }

    const std::int64_t segCap = std::min (kSegmentFrames, totalFrames);
    std::vector<std::vector<float>> segL (numTracks, std::vector<float> (static_cast<std::size_t> (segCap)));
    std::vector<std::vector<float>> segR (numTracks, std::vector<float> (static_cast<std::size_t> (segCap)));
    std::vector<float> revInL (static_cast<std::size_t> (segCap), 0.0f);
    std::vector<float> revInR (static_cast<std::size_t> (segCap), 0.0f);
    std::vector<float> wetL (static_cast<std::size_t> (segCap), 0.0f);
    std::vector<float> wetR (static_cast<std::size_t> (segCap), 0.0f);

    bool stoppedAtEnd = false;
    for (std::int64_t segOff = 0; segOff < totalFrames; segOff += segCap)
    {
        const std::int64_t segLen = std::min (segCap, totalFrames - segOff);
        const std::int64_t absSegStart = startFrame + segOff;
        const std::int64_t absSegEnd = absSegStart + segLen;

        std::atomic<std::size_t> nextRender { 0 };
        const bool crossEnd = (! stoppedAtEnd && absSegStart <= endFrame && absSegEnd > endFrame);
        const bool inTail = stoppedAtEnd;

        runParallel ([&]
        {
            for (;;)
            {
                if (cancelled.load (std::memory_order_acquire))
                    break;
                const auto i = nextRender.fetch_add (1, std::memory_order_relaxed);
                if (i >= numTracks)
                    break;

                auto& lBuf = segL[i];
                auto& rBuf = segR[i];
                std::fill_n (lBuf.data(), static_cast<std::size_t> (segLen), 0.0f);
                std::fill_n (rBuf.data(), static_cast<std::size_t> (segLen), 0.0f);

                if (inTail)
                {
                    players[i]->renderTail (lBuf.data(), rBuf.data(), static_cast<int> (segLen));
                }
                else if (crossEnd)
                {
                    const int pre = static_cast<int> (endFrame - absSegStart);
                    const int post = static_cast<int> (absSegEnd - endFrame);
                    if (pre > 0)
                        players[i]->render (absSegStart, lBuf.data(), rBuf.data(), pre);
                    players[i]->stopNotes();
                    if (post > 0)
                        players[i]->renderTail (lBuf.data() + pre, rBuf.data() + pre, post);
                }
                else
                {
                    players[i]->render (absSegStart, lBuf.data(), rBuf.data(), static_cast<int> (segLen));
                }

                const auto g = gains[i];
                for (std::size_t s = 0; s < static_cast<std::size_t> (segLen); ++s)
                {
                    lBuf[s] *= g.left;
                    rBuf[s] *= g.right;
                }
            }
        });

        if (crossEnd)
            stoppedAtEnd = true;

        const std::size_t n = static_cast<std::size_t> (segLen);
        const std::size_t base = static_cast<std::size_t> (segOff);

        if (options.stems)
        {
            for (std::size_t i = 0; i < numTracks; ++i)
            {
                auto& sL = result.stems[i].second.left;
                auto& sR = result.stems[i].second.right;
                if (options.reverb && revSends[i] > 0.0f)
                {
                    const float rv = revSends[i];
                    for (std::size_t s = 0; s < n; ++s)
                    {
                        revInL[s] = segL[i][s] * rv;
                        revInR[s] = segR[i][s] * rv;
                        wetL[s] = 0.0f;
                        wetR[s] = 0.0f;
                    }
                    stemReverbs[i].render (revInL.data(), revInR.data(), wetL.data(), wetR.data(), static_cast<int> (n));
                    for (std::size_t s = 0; s < n; ++s)
                    {
                        const float l = (segL[i][s] + wetL[s]) * masterGain;
                        const float r = (segR[i][s] + wetR[s]) * masterGain;
                        sL[base + s] = l;
                        sR[base + s] = r;
                        result.mix.left[base + s] += l;
                        result.mix.right[base + s] += r;
                    }
                }
                else
                {
                    for (std::size_t s = 0; s < n; ++s)
                    {
                        const float l = segL[i][s] * masterGain;
                        const float r = segR[i][s] * masterGain;
                        sL[base + s] = l;
                        sR[base + s] = r;
                        result.mix.left[base + s] += l;
                        result.mix.right[base + s] += r;
                    }
                }
            }
        }
        else
        {
            if (options.reverb)
            {
                std::fill_n (revInL.data(), n, 0.0f);
                std::fill_n (revInR.data(), n, 0.0f);
                std::fill_n (wetL.data(), n, 0.0f);
                std::fill_n (wetR.data(), n, 0.0f);
            }
            for (std::size_t i = 0; i < numTracks; ++i)
            {
                const float rv = revSends[i];
                for (std::size_t s = 0; s < n; ++s)
                {
                    result.mix.left[base + s] += segL[i][s];
                    result.mix.right[base + s] += segR[i][s];
                    if (options.reverb && rv > 0.0f)
                    {
                        revInL[s] += segL[i][s] * rv;
                        revInR[s] += segR[i][s] * rv;
                    }
                }
            }
            if (options.reverb)
                mixReverb.render (revInL.data(), revInR.data(), wetL.data(), wetR.data(), static_cast<int> (n));
            for (std::size_t s = 0; s < n; ++s)
            {
                result.mix.left[base + s] = (result.mix.left[base + s] + (options.reverb ? wetL[s] : 0.0f)) * masterGain;
                result.mix.right[base + s] = (result.mix.right[base + s] + (options.reverb ? wetR[s] : 0.0f)) * masterGain;
            }
        }

        report (0.15 + 0.85 * static_cast<double> (segOff + segLen) / static_cast<double> (totalFrames));
    }

    report (1.0);
    return result;
}

// ------------------------------------------------------------------ measureLoudness

LoudnessReport measureLoudness (const AudioBufferData& buffer)
{
    LoudnessReport report;
    const std::size_t n = std::min (buffer.left.size(), buffer.right.size());
    if (n == 0 || buffer.sampleRate <= 0.0)
        return report;

    double samplePeak = 0.0;
    double sumSq = 0.0;
    for (std::size_t i = 0; i < n; ++i)
    {
        const double l = buffer.left[i];
        const double r = buffer.right[i];
        samplePeak = std::max (samplePeak, std::max (std::abs (l), std::abs (r)));
        sumSq += 0.5 * (l * l + r * r);
    }
    report.samplePeakDb = linearToDb (samplePeak);
    report.rmsDb = linearToDb (std::sqrt (sumSq / static_cast<double> (n)));

    const double tp = std::max (measureChannelTruePeak (buffer.left), measureChannelTruePeak (buffer.right));
    report.truePeakDb = linearToDb (tp);

    // K-weighting filters (ITU-R BS.1770-4).
    Biquad l1, l2, r1, r2;
    makeKWeighting (buffer.sampleRate, l1, l2);
    r1 = l1;
    r2 = l2;

    std::vector<double> prefix (n + 1, 0.0);
    for (std::size_t i = 0; i < n; ++i)
    {
        const double yl = l2.process (l1.process (static_cast<double> (buffer.left[i])));
        const double yr = r2.process (r1.process (static_cast<double> (buffer.right[i])));
        prefix[i + 1] = prefix[i] + (yl * yl + yr * yr);
    }

    const std::size_t blockLen = static_cast<std::size_t> (std::max<std::int64_t> (1, std::llround (0.400 * buffer.sampleRate)));
    const std::size_t hopLen = static_cast<std::size_t> (std::max<std::int64_t> (1, std::llround (0.100 * buffer.sampleRate)));

    std::vector<double> blockPowers;
    if (n < blockLen)
    {
        blockPowers.push_back (prefix[n] / static_cast<double> (n));
    }
    else
    {
        for (std::size_t start = 0; start + blockLen <= n; start += hopLen)
            blockPowers.push_back ((prefix[start + blockLen] - prefix[start]) / static_cast<double> (blockLen));
    }

    // Absolute gate at -70 LUFS.
    double absSum = 0.0;
    std::size_t absCount = 0;
    for (double z : blockPowers)
    {
        const double l = (z > 0.0) ? (-0.691 + 10.0 * std::log10 (z)) : -200.0;
        if (l > -70.0)
        {
            absSum += z;
            ++absCount;
        }
    }
    if (absCount == 0)
    {
        report.integratedLufs = -70.0;
        return report;
    }

    const double relThreshold = -0.691 + 10.0 * std::log10 (absSum / static_cast<double> (absCount)) - 10.0;
    double relSum = 0.0;
    std::size_t relCount = 0;
    for (double z : blockPowers)
    {
        const double l = (z > 0.0) ? (-0.691 + 10.0 * std::log10 (z)) : -200.0;
        if (l > -70.0 && l > relThreshold)
        {
            relSum += z;
            ++relCount;
        }
    }
    if (relCount == 0)
    {
        report.integratedLufs = -70.0;
        return report;
    }

    report.integratedLufs = std::max (-70.0, -0.691 + 10.0 * std::log10 (relSum / static_cast<double> (relCount)));
    return report;
}

// ------------------------------------------------------------------ writeAudio

void writeAudio (const AudioBufferData& buffer, const std::filesystem::path& path,
                 AudioFormat format, double normalizeTo)
{
    if (buffer.left.size() != buffer.right.size())
        throw EditError ("左右声道采样数不一致");
    if (buffer.sampleRate <= 0.0 || ! std::isfinite (buffer.sampleRate))
        throw EditError ("采样率无效：" + std::to_string (buffer.sampleRate));

    std::error_code ec;
    if (! path.parent_path().empty())
        std::filesystem::create_directories (path.parent_path(), ec);
    if (ec)
        throw EditError ("无法创建输出目录：" + toUtf8 (path.parent_path()));

    float scale = 1.0f;
    if (std::isfinite (normalizeTo))
    {
        const auto loud = measureLoudness (buffer);
        if (loud.truePeakDb > -100.0)
            scale = static_cast<float> (std::pow (10.0, (normalizeTo - loud.truePeakDb) / 20.0));
    }

    const std::size_t n = buffer.left.size();
    const float* srcL = buffer.left.data();
    const float* srcR = buffer.right.data();
    std::vector<float> scaledL, scaledR;
    if (scale != 1.0f)
    {
        scaledL.resize (n);
        scaledR.resize (n);
        for (std::size_t i = 0; i < n; ++i)
        {
            scaledL[i] = buffer.left[i] * scale;
            scaledR[i] = buffer.right[i] * scale;
        }
        srcL = scaledL.data();
        srcR = scaledR.data();
    }

    if (format == AudioFormat::Mp3_320)
    {
#ifdef _WIN32
        writeMp3MediaFoundation (srcL, srcR, n, buffer.sampleRate, path);
        return;
#else
        throw EditError ("当前平台不支持 Media Foundation MP3 导出");
#endif
    }

    std::unique_ptr<juce::AudioFormat> af;
    int bitDepth = 24;
    bool isFloat = false;
    switch (format)
    {
        case AudioFormat::Wav24:      af = std::make_unique<juce::WavAudioFormat>();  bitDepth = 24; break;
        case AudioFormat::Wav32Float: af = std::make_unique<juce::WavAudioFormat>();  bitDepth = 32; isFloat = true; break;
        case AudioFormat::Flac24:     af = std::make_unique<juce::FlacAudioFormat>(); bitDepth = 24; break;
        case AudioFormat::Mp3_320:    break;
    }

    const auto utf8 = toUtf8 (path);
    const juce::File file (juce::String::fromUTF8 (utf8.c_str(), static_cast<int> (utf8.size())));
    file.deleteFile();
    auto fileStream = std::unique_ptr<juce::FileOutputStream> (file.createOutputStream());
    if (! fileStream || ! fileStream->openedOk())
        throw EditError ("无法创建音频文件：" + utf8);
    std::unique_ptr<juce::OutputStream> stream (std::move (fileStream));

    juce::AudioFormatWriterOptions opts;
    opts = opts.withSampleRate (buffer.sampleRate)
               .withNumChannels (2)
               .withBitsPerSample (bitDepth);
    if (isFloat)
        opts = opts.withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);

    auto writer = af->createWriterFor (stream, opts);
    if (! writer)
        throw EditError ("无法初始化音频写入器：" + utf8);

    constexpr std::size_t kChunk = 65536;
    std::vector<float> tmpL (kChunk), tmpR (kChunk);
    std::size_t done = 0;
    while (done < n)
    {
        const std::size_t count = std::min (kChunk, n - done);
        const float* ptrs[2];
        if (isFloat)
        {
            ptrs[0] = srcL + done;
            ptrs[1] = srcR + done;
        }
        else
        {
            for (std::size_t i = 0; i < count; ++i)
            {
                tmpL[i] = std::clamp (srcL[done + i], -1.0f, 1.0f);
                tmpR[i] = std::clamp (srcR[done + i], -1.0f, 1.0f);
            }
            ptrs[0] = tmpL.data();
            ptrs[1] = tmpR.data();
        }
        if (! writer->writeFromFloatArrays (ptrs, 2, static_cast<int> (count)))
            throw EditError ("写入音频数据失败：" + utf8);
        done += count;
    }

    // FlacWriter finalizes and flushes inside its destructor and inherits AudioFormatWriter::flush() returning false.
    writer->flush();
    writer.reset();
    if (n > 0 && (! file.existsAsFile() || file.getSize() <= 0))
        throw EditError ("完成音频文件写入失败：" + utf8);
}

// ------------------------------------------------------------------ PeakStore

struct PeakStore::Impl
{
    const SoundBank& bank;
    mutable std::mutex mutex;
    std::condition_variable cv;
    ProjectPtr latestProject;
    std::uint64_t latestGen = 0;
    std::uint64_t doneGen = 0;
    bool stop = false;
    std::unordered_map<std::string, PeaksPtr> cache;
    std::function<void (Id)> callback;
    std::thread worker;

    explicit Impl (const SoundBank& b) : bank (b)
    {
        worker = std::thread ([this] { run(); });
    }

    ~Impl()
    {
        {
            std::lock_guard lock (mutex);
            stop = true;
        }
        cv.notify_all();
        if (worker.joinable())
            worker.join();
    }

    bool superseded (std::uint64_t gen) const
    {
        std::lock_guard lock (mutex);
        return stop || latestGen != gen;
    }

    void run()
    {
#ifdef _WIN32
        SetThreadPriority (GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
        constexpr double kPeakSr = 48000.0;
        constexpr int kFramesPerCol = static_cast<int> (kPeakSr / TrackPeaks::kColumnsPerSecond); // 480
        constexpr int kColsPerChunk = 10; // check cancellation every 0.1 s

        std::vector<float> bufL (static_cast<std::size_t> (kFramesPerCol * kColsPerChunk));
        std::vector<float> bufR (static_cast<std::size_t> (kFramesPerCol * kColsPerChunk));

        for (;;)
        {
            ProjectPtr proj;
            std::uint64_t gen = 0;
            {
                std::unique_lock lock (mutex);
                cv.wait (lock, [this] { return stop || latestGen != doneGen; });
                if (stop)
                    break;
                proj = latestProject;
                gen = latestGen;
            }

            if (! proj)
            {
                std::lock_guard lock (mutex);
                if (latestGen == gen)
                    doneGen = gen;
                continue;
            }

            const TimeMap tm (*proj);
            bool aborted = false;

            for (const auto& track : proj->tracks)
            {
                if (superseded (gen))
                {
                    aborted = true;
                    break;
                }
                if (! track)
                    continue;

                const auto key = peakCacheKey (*proj, *track);
                {
                    std::lock_guard lock (mutex);
                    if (cache.contains (key))
                        continue;
                }

                auto peaks = std::make_shared<TrackPeaks>();
                Tick endTick = 0;
                for (const auto& n : track->notes)
                    endTick = std::max (endTick, n.end());

                if (endTick > 0)
                {
                    const std::int64_t totalFrames = std::llround (tm.tickToSeconds (static_cast<double> (endTick)) * kPeakSr);
                    const std::size_t totalCols = static_cast<std::size_t> ((totalFrames + kFramesPerCol - 1) / kFramesPerCol);
                    peaks->peaks.reserve (totalCols);

                    TrackPlayer player (track, tm, bank, kPeakSr, kFramesPerCol);
                    player.seek (0);

                    std::int64_t curFrame = 0;
                    while (static_cast<std::size_t> (peaks->peaks.size()) < totalCols)
                    {
                        if (superseded (gen))
                        {
                            aborted = true;
                            break;
                        }
                        const std::size_t remCols = totalCols - peaks->peaks.size();
                        const std::size_t chunkCols = std::min<std::size_t> (kColsPerChunk, remCols);
                        const int chunkFrames = static_cast<int> (chunkCols * static_cast<std::size_t> (kFramesPerCol));
                        std::fill_n (bufL.data(), static_cast<std::size_t> (chunkFrames), 0.0f);
                        std::fill_n (bufR.data(), static_cast<std::size_t> (chunkFrames), 0.0f);
                        player.render (curFrame, bufL.data(), bufR.data(), chunkFrames);
                        curFrame += chunkFrames;

                        for (std::size_t c = 0; c < chunkCols; ++c)
                        {
                            float colPeak = 0.0f;
                            const std::size_t off = c * static_cast<std::size_t> (kFramesPerCol);
                            for (int s = 0; s < kFramesPerCol; ++s)
                                colPeak = std::max (colPeak, std::max (std::abs (bufL[off + static_cast<std::size_t> (s)]),
                                                                       std::abs (bufR[off + static_cast<std::size_t> (s)])));
                            peaks->peaks.push_back (colPeak);
                        }
                    }

                    if (aborted)
                        break;

                    if (! peaks->peaks.empty())
                    {
                        std::vector<float> sorted = peaks->peaks;
                        const std::size_t idx = std::min (sorted.size() - 1,
                                                          static_cast<std::size_t> (std::floor (0.995 * static_cast<double> (sorted.size()))));
                        std::nth_element (sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t> (idx), sorted.end());
                        peaks->reference = sorted[idx] >= 1e-4f ? sorted[idx] : 1.0f;
                    }
                }

                std::function<void (Id)> cb;
                {
                    std::lock_guard lock (mutex);
                    cache[key] = peaks;
                    cb = callback;
                }
                if (cb)
                    cb (track->id);
            }

            if (! aborted)
            {
                std::lock_guard lock (mutex);
                if (latestGen == gen)
                    doneGen = gen;
            }
        }
    }
};

PeakStore::PeakStore (const SoundBank& bank)
    : impl_ (std::make_unique<Impl> (bank))
{
}

PeakStore::~PeakStore() = default;

void PeakStore::request (ProjectPtr project)
{
    {
        std::lock_guard lock (impl_->mutex);
        impl_->latestProject = std::move (project);
        ++impl_->latestGen;
    }
    impl_->cv.notify_one();
}

PeaksPtr PeakStore::find (const Project& project, const TrackPtr& track) const
{
    if (! track)
        return nullptr;
    const auto key = peakCacheKey (project, *track);
    std::lock_guard lock (impl_->mutex);
    if (auto it = impl_->cache.find (key); it != impl_->cache.end())
        return it->second;
    return nullptr;
}

void PeakStore::setCallback (std::function<void (Id track)> cb)
{
    std::lock_guard lock (impl_->mutex);
    impl_->callback = std::move (cb);
}

} // namespace bl
