#include "SoundSource.h"

#include "core/Model.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace bl
{
namespace
{

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr int kMaxVoices = 64;
constexpr int kTailSlots = 8; // extra slots solely for click-free fade-out of stolen voices
constexpr int kTotalSlots = kMaxVoices + kTailSlots;
constexpr int kSubBlock = 32;
constexpr int kMaxMipLevels = 5;
constexpr float kVibratoHz = 5.5f;
constexpr float kVibratoMaxCents = 35.0f;

float dbToLinear (float db)
{
    return std::pow (10.0f, db * 0.05f);
}

double deterministicRand01 (int pitch, std::uint32_t ordinal)
{
    std::uint32_t h = (static_cast<std::uint32_t> (pitch) * 2654435761u) ^ (ordinal * 2246822519u);
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    h ^= h >> 16;
    return static_cast<double> (h) / 4294967296.0;
}

float hermite (float y0, float y1, float y2, float y3, float t)
{
    const float c0 = y1;
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * t + c2) * t + c1) * t + c0;
}

std::vector<float> buildLowpassKernel()
{
    // 31-tap Blackman-windowed sinc with cutoff at 0.21 * fs so 2:1 decimation suppresses content near/above fs/4.
    constexpr int kTaps = 31;
    constexpr int kHalf = kTaps / 2;
    constexpr double kFc = 0.21;
    std::vector<float> h (kTaps);
    double sum = 0.0;
    for (int i = 0; i < kTaps; ++i)
    {
        const double x = static_cast<double> (i - kHalf);
        const double sinc = (i == kHalf) ? (2.0 * kFc) : (std::sin (kTwoPi * kFc * x) / (kPi * x));
        const double w = 0.42 - 0.5 * std::cos (kTwoPi * i / (kTaps - 1))
                         + 0.08 * std::cos (2.0 * kTwoPi * i / (kTaps - 1));
        const double v = sinc * w;
        h[static_cast<std::size_t> (i)] = static_cast<float> (v);
        sum += v;
    }
    const float inv = static_cast<float> (1.0 / sum);
    for (float& v : h)
        v *= inv;
    return h;
}

std::vector<float> decimate2x (const std::vector<float>& src, const std::vector<float>& kernel)
{
    const int n = static_cast<int> (src.size());
    const int outN = n / 2;
    const int half = static_cast<int> (kernel.size()) / 2;
    std::vector<float> dst (static_cast<std::size_t> (outN));
    for (int i = 0; i < outN; ++i)
    {
        const int center = i * 2;
        float acc = 0.0f;
        for (int k = -half; k <= half; ++k)
        {
            int idx = center + k;
            if (idx < 0) idx = 0;
            else if (idx >= n) idx = n - 1;
            acc += src[static_cast<std::size_t> (idx)] * kernel[static_cast<std::size_t> (k + half)];
        }
        dst[static_cast<std::size_t> (i)] = acc;
    }
    return dst;
}

struct MipLevel
{
    std::vector<float> left;
    std::vector<float> right; // empty = mono
};

struct MipPyramid
{
    SamplePtr base; // kept alive so level 0 points straight at the cached audio
    std::vector<MipLevel> extra; // level 1 = 2x, level 2 = 4x, ...

    int levelCount() const { return 1 + static_cast<int> (extra.size()); }

    const float* leftData (int level) const
    {
        return level == 0 ? base->left.data() : extra[static_cast<std::size_t> (level - 1)].left.data();
    }

    const float* rightData (int level) const
    {
        if (level == 0)
            return base->right.empty() ? nullptr : base->right.data();
        const auto& r = extra[static_cast<std::size_t> (level - 1)].right;
        return r.empty() ? nullptr : r.data();
    }

    int frameCount (int level) const
    {
        return static_cast<int> (level == 0 ? base->left.size() : extra[static_cast<std::size_t> (level - 1)].left.size());
    }
};

std::shared_ptr<const MipPyramid> makePyramid (SamplePtr sample, int levelsNeeded)
{
    static const std::vector<float> kKernel = buildLowpassKernel();
    auto pyr = std::make_shared<MipPyramid>();
    pyr->base = std::move (sample);

    const int targetExtra = std::clamp (levelsNeeded, 0, kMaxMipLevels);
    const std::vector<float>* prevL = &pyr->base->left;
    const std::vector<float>* prevR = pyr->base->right.empty() ? nullptr : &pyr->base->right;
    for (int l = 0; l < targetExtra && prevL->size() >= 64; ++l)
    {
        MipLevel lvl;
        lvl.left = decimate2x (*prevL, kKernel);
        if (prevR)
            lvl.right = decimate2x (*prevR, kKernel);
        pyr->extra.push_back (std::move (lvl));
        prevL = &pyr->extra.back().left;
        prevR = pyr->extra.back().right.empty() ? nullptr : &pyr->extra.back().right;
    }
    return pyr;
}

struct PreparedRegion
{
    Region def;
    std::shared_ptr<const MipPyramid> pyramid;
    std::int64_t start = 0;
    std::int64_t end = 0; // inclusive
    std::int64_t loopStart = -1;
    std::int64_t loopEnd = -1; // inclusive
    bool hasLoop = false;
    float baseGain = 1.0f;
};

struct SvfCoeffs
{
    float a1 = 0.0f;
    float a2 = 0.0f;
    float a3 = 0.0f;
    float k = 0.0f;
    bool enabled = false;
    bool highpass = false;

    void prepare (float cutoffHz, float resonanceDb, bool hp, double sampleRate)
    {
        if (cutoffHz <= 0.0f || sampleRate <= 0.0)
        {
            enabled = false;
            return;
        }
        enabled = true;
        highpass = hp;
        const float fc = std::clamp (cutoffHz, 20.0f, static_cast<float> (0.45 * sampleRate));
        const float g = static_cast<float> (std::tan (kPi * fc / sampleRate));
        const float q = 0.70710678f * std::pow (10.0f, std::clamp (resonanceDb, 0.0f, 30.0f) / 20.0f);
        k = 1.0f / std::max (0.5f, q);
        a1 = 1.0f / (1.0f + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }
};

struct SvfState
{
    float ic1eq = 0.0f;
    float ic2eq = 0.0f;

    void reset() { ic1eq = 0.0f; ic2eq = 0.0f; }

    float process (float v0, const SvfCoeffs& c)
    {
        const float v3 = v0 - ic2eq;
        const float v1 = c.a1 * ic1eq + c.a2 * v3;
        const float v2 = ic2eq + c.a2 * ic1eq + c.a3 * v3;
        ic1eq = 2.0f * v1 - ic1eq;
        ic2eq = 2.0f * v2 - ic2eq;
        const float out = c.highpass ? (v0 - c.k * v1 - v2) : v2;
        return std::abs (out) < 1e-20f ? 0.0f : out;
    }
};

enum class EnvStage : std::uint8_t { Idle, Delay, Attack, Hold, Decay, Sustain, Release, Stealing };

struct Voice
{
    bool active = false;
    bool pedalHeld = false;
    bool hasReleased = false;
    std::uint32_t handle = 0;
    std::uint32_t ordinal = 0;
    int pitch = 60;
    int velocity = 100;
    std::uint64_t age = 0;

    const PreparedRegion* region = nullptr;
    double pos = 0.0; // frame position at mip level 0
    double baseStep = 1.0; // ratio at zero bend/vibrato
    float voiceGain = 1.0f;
    float regionPan = 0.0f;

    EnvStage stage = EnvStage::Idle;
    double stageFrames = 0.0;
    double stageLength = 0.0;
    float envLevel = 0.0f;
    float releaseStart = 0.0f;

    SvfCoeffs filterCoeffs;
    SvfState filterL;
    SvfState filterR;

    void beginRelease (double releaseSeconds, double sampleRate)
    {
        if (! active || stage == EnvStage::Stealing || stage == EnvStage::Release)
            return;
        pedalHeld = false;
        hasReleased = true;
        releaseStart = envLevel;
        stage = EnvStage::Release;
        stageFrames = 0.0;
        stageLength = std::max (1.0, releaseSeconds * sampleRate);
    }

    void beginSteal (double sampleRate)
    {
        if (! active || stage == EnvStage::Stealing)
            return;
        pedalHeld = false;
        releaseStart = envLevel;
        stage = EnvStage::Stealing;
        stageFrames = 0.0;
        stageLength = std::max (16.0, 0.004 * sampleRate);
    }
};

} // namespace

struct SamplerSource::Impl
{
    InstrumentPtr instrument;
    std::vector<PreparedRegion> regions;
    std::vector<std::string> warnings;
    std::array<Voice, kTotalSlots> voices {};
    std::uint64_t ageCounter = 0;

    double sampleRate = 48000.0;
    float smoothCoeff = 0.005f;
    double vibratoInc = 0.0;
    double vibratoPhase = 0.0;

    int ccVolume = 127;
    int ccExpression = 127;
    int ccPan = 64;
    int ccMod = 0;
    bool sustainDown = false;
    int pitchBendRaw = 0; // -8192..8191
    int rpnMsb = 127;
    int rpnLsb = 127;
    int bendRangeSemi = 2;
    int bendRangeCents = 0;

    float targetGain = 1.0f;
    float currentGain = 1.0f;
    float targetPan = 0.0f;
    float currentPan = 0.0f;
    float targetBendSemi = 0.0f;
    float currentBendSemi = 0.0f;
    float targetMod = 0.0f;
    float currentMod = 0.0f;

    // Cached 32-sample modulation sub-block so output is bit-identical regardless of caller block sizes.
    int subOffset = kSubBlock;
    std::array<float, kSubBlock> subGain {};
    std::array<float, kSubBlock> subPan {};
    double subPitchStart = 1.0;
    double subPitchDelta = 0.0;
    double subPitchMid = 1.0;
    float subAvgPan = 0.0f;
    bool subPanStatic = true;
    bool subGainStatic = true;

    explicit Impl (InstrumentPtr def) : instrument (std::move (def))
    {
        if (! instrument)
            return;

        warnings = instrument->warnings;
        std::unordered_map<const SampleData*, int> neededLevels;
        std::vector<std::pair<std::size_t, SamplePtr>> loaded;
        loaded.reserve (instrument->regions.size());

        for (std::size_t i = 0; i < instrument->regions.size(); ++i)
        {
            const auto& r = instrument->regions[i];
            try
            {
                auto sample = SampleCache::instance().get (r.file);
                const double maxSemi = (static_cast<double> (r.hiKey) - r.rootKey) * (r.keyTrack / 100.0) + 12.0;
                const double maxRatio = (sample->rate / 44100.0) * std::pow (2.0, std::max (0.0, maxSemi) / 12.0);
                int levels = 2; // covers at least +12 semitones of pitch bend / rate mismatch
                double rCheck = maxRatio;
                while (rCheck > 2.0 && levels < kMaxMipLevels)
                {
                    rCheck *= 0.5;
                    ++levels;
                }
                auto& entry = neededLevels[sample.get()];
                entry = std::max (entry, levels);
                loaded.emplace_back (i, std::move (sample));
            }
            catch (const EditError& e)
            {
                warnings.push_back (e.what());
            }
        }

        std::unordered_map<const SampleData*, std::shared_ptr<const MipPyramid>> pyramids;
        regions.reserve (loaded.size());
        for (auto& [idx, sample] : loaded)
        {
            const SampleData* rawKey = sample.get();
            auto& pyr = pyramids[rawKey];
            if (! pyr)
                pyr = makePyramid (sample, neededLevels[rawKey]);

            const auto& r = instrument->regions[idx];
            const std::int64_t frames = sample->frames();
            if (frames <= 1)
                continue;

            PreparedRegion pr;
            pr.def = r;
            pr.pyramid = pyr;
            pr.start = std::clamp<std::int64_t> (r.start, 0, frames - 1);
            pr.end = (r.end > pr.start && r.end < frames) ? r.end : (frames - 1);
            pr.baseGain = dbToLinear (r.gainDb);

            if (r.loop == LoopMode::FromFile)
                pr.def.loop = r.loopStart >= 0 || sample->loopStart >= 0 ? LoopMode::Continuous : LoopMode::None;

            if (pr.def.loop == LoopMode::Continuous || pr.def.loop == LoopMode::Sustain)
            {
                const std::int64_t ls = r.loopStart >= 0 ? r.loopStart : sample->loopStart;
                // Some editors store the end one frame past the last one.
                const std::int64_t le = std::min (r.loopEnd >= 0 ? r.loopEnd : sample->loopEnd, pr.end);
                if (ls >= pr.start && le > ls)
                {
                    pr.loopStart = ls;
                    pr.loopEnd = le;
                    pr.hasLoop = true;
                }
            }

            regions.push_back (std::move (pr));
        }

        updateSmoothingParams();
        updateTargets();
        snapSmoothers();
    }

    void updateSmoothingParams()
    {
        if (sampleRate <= 0.0)
            sampleRate = 48000.0;
        smoothCoeff = static_cast<float> (1.0 - std::exp (-1.0 / (0.005 * sampleRate)));
        vibratoInc = static_cast<double> (kVibratoHz) / sampleRate;
    }

    void updateTargets()
    {
        const float vol = static_cast<float> (ccVolume) / 127.0f;
        const float expr = static_cast<float> (ccExpression) / 127.0f;
        targetGain = (vol * vol) * (expr * expr);
        targetPan = std::clamp (static_cast<float> (ccPan - 64) / 63.0f, -1.0f, 1.0f);
        const double bendRange = static_cast<double> (bendRangeSemi) + static_cast<double> (bendRangeCents) / 100.0;
        targetBendSemi = static_cast<float> ((static_cast<double> (pitchBendRaw) / 8192.0) * bendRange);
        targetMod = static_cast<float> (ccMod) / 127.0f;
    }

    void snapSmoothers()
    {
        currentGain = targetGain;
        currentPan = targetPan;
        currentBendSemi = targetBendSemi;
        currentMod = targetMod;
    }

    void collectMatching (int pitch, int velocity, std::uint32_t ordinal, bool releaseTrigger,
                          const PreparedRegion** out, int maxOut, int& outCount) const
    {
        outCount = 0;
        const double randVal = deterministicRand01 (pitch, ordinal);
        for (const auto& pr : regions)
        {
            const auto& r = pr.def;
            if (r.releaseTrigger != releaseTrigger)
                continue;
            if (pitch < r.loKey || pitch > r.hiKey)
                continue;
            if (velocity < r.loVel || velocity > r.hiVel)
                continue;
            if (randVal < r.loRand || (r.hiRand < 1.0 ? randVal >= r.hiRand : randVal > 1.0))
                continue;
            if (r.rrCount > 1 && r.rrIndex != static_cast<int> (ordinal % static_cast<std::uint32_t> (r.rrCount)))
                continue;
            if (outCount < maxOut)
                out[outCount++] = &pr;
        }
    }

    Voice* allocateVoice()
    {
        int activeCount = 0;
        int freeIdx = -1;
        for (int i = 0; i < kTotalSlots; ++i)
        {
            if (! voices[static_cast<std::size_t> (i)].active)
            {
                if (freeIdx < 0)
                    freeIdx = i;
            }
            else if (voices[static_cast<std::size_t> (i)].stage != EnvStage::Stealing)
            {
                ++activeCount;
            }
        }

        if (activeCount >= kMaxVoices || freeIdx < 0)
        {
            // Steal quietest releasing voice first, otherwise oldest active non-stealing voice.
            int victim = -1;
            float quietest = 1e9f;
            std::uint64_t oldest = std::numeric_limits<std::uint64_t>::max();
            bool foundReleasing = false;

            for (int i = 0; i < kTotalSlots; ++i)
            {
                const auto& v = voices[static_cast<std::size_t> (i)];
                if (! v.active || v.stage == EnvStage::Stealing)
                    continue;
                if (v.stage == EnvStage::Release)
                {
                    const float level = v.envLevel * v.voiceGain;
                    if (! foundReleasing || level < quietest)
                    {
                        foundReleasing = true;
                        quietest = level;
                        victim = i;
                    }
                }
                else if (! foundReleasing && v.age < oldest)
                {
                    oldest = v.age;
                    victim = i;
                }
            }

            if (victim >= 0)
                voices[static_cast<std::size_t> (victim)].beginSteal (sampleRate);

            if (freeIdx < 0)
            {
                int tailVictim = 0;
                float minTail = 1e9f;
                for (int i = 0; i < kTotalSlots; ++i)
                {
                    const auto& v = voices[static_cast<std::size_t> (i)];
                    const float level = v.envLevel * v.voiceGain;
                    if (level < minTail)
                    {
                        minTail = level;
                        tailVictim = i;
                    }
                }
                freeIdx = tailVictim;
            }
        }

        return &voices[static_cast<std::size_t> (freeIdx)];
    }

    void triggerRegion (const PreparedRegion& pr, std::uint32_t handle, int pitch, int velocity, std::uint32_t ordinal)
    {
        if (pr.def.group > 0)
        {
            for (auto& v : voices)
            {
                if (v.active && v.stage != EnvStage::Stealing && v.region && v.region->def.offBy == pr.def.group)
                    v.beginRelease (std::min (static_cast<double> (v.region->def.release), 0.015), sampleRate);
            }
        }

        Voice* v = allocateVoice();
        const auto& r = pr.def;

        v->active = true;
        v->pedalHeld = false;
        v->hasReleased = false;
        v->handle = handle;
        v->ordinal = ordinal;
        v->pitch = pitch;
        v->velocity = velocity;
        v->age = ++ageCounter;
        v->region = &pr;
        v->pos = static_cast<double> (pr.start);

        const double semitones = (static_cast<double> (pitch) - r.rootKey) * (r.keyTrack / 100.0);
        v->baseStep = (pr.pyramid->base->rate / sampleRate) * std::pow (2.0, semitones / 12.0);

        const float velNorm = static_cast<float> (std::clamp (velocity, 0, 127)) / 127.0f;
        const float velAmp = (1.0f - r.velTrack) + r.velTrack * (velNorm * velNorm);
        v->voiceGain = pr.baseGain * velAmp;
        v->regionPan = r.pan;

        v->stageFrames = 0.0;
        if (r.delay > 0.0f)
        {
            v->stage = EnvStage::Delay;
            v->stageLength = r.delay * sampleRate;
            v->envLevel = 0.0f;
        }
        else if (r.attack > 0.0f)
        {
            v->stage = EnvStage::Attack;
            v->stageLength = std::max (8.0, r.attack * sampleRate);
            v->envLevel = 0.0f;
        }
        else
        {
            // Tiny 10-sample ramp prevents DC step clicks on files that start away from zero.
            v->stage = EnvStage::Attack;
            v->stageLength = 10.0;
            v->envLevel = 0.0f;
        }
        v->releaseStart = 0.0f;

        v->filterL.reset();
        v->filterR.reset();
        v->filterCoeffs.prepare (r.cutoff, r.resonanceDb, r.highpass, sampleRate);
    }

    static float readSampleAt (const float* data, int n, std::int64_t idx, bool loopActive, std::int64_t ls, std::int64_t le)
    {
        if (loopActive)
        {
            const std::int64_t len = le - ls + 1;
            if (idx > le)
                idx = ls + ((idx - ls) % len);
            else if (idx < ls)
                idx = le - ((ls - 1 - idx) % len);
        }
        if (idx < 0) idx = 0;
        else if (idx >= n) idx = n - 1;
        return data[idx];
    }

    static float advanceEnvelope (Voice& v, const Region& r, double sr)
    {
        for (;;)
        {
            switch (v.stage)
            {
                case EnvStage::Idle:
                    v.active = false;
                    return 0.0f;

                case EnvStage::Delay:
                    if (v.stageFrames < v.stageLength)
                    {
                        v.stageFrames += 1.0;
                        return 0.0f;
                    }
                    v.stageFrames = 0.0;
                    v.stage = EnvStage::Attack;
                    v.stageLength = r.attack > 0.0f ? std::max (8.0, r.attack * sr) : 10.0;
                    continue;

                case EnvStage::Attack:
                    if (v.stageFrames < v.stageLength)
                    {
                        v.envLevel = static_cast<float> (v.stageFrames / v.stageLength);
                        v.stageFrames += 1.0;
                        return v.envLevel;
                    }
                    v.envLevel = 1.0f;
                    v.stageFrames = 0.0;
                    if (r.hold > 0.0f)
                    {
                        v.stage = EnvStage::Hold;
                        v.stageLength = r.hold * sr;
                    }
                    else if (r.decay > 0.0f && r.sustain < 1.0f)
                    {
                        v.stage = EnvStage::Decay;
                        v.stageLength = std::max (8.0, r.decay * sr);
                    }
                    else
                    {
                        v.stage = EnvStage::Sustain;
                        v.envLevel = r.sustain;
                    }
                    return v.envLevel;

                case EnvStage::Hold:
                    if (v.stageFrames < v.stageLength)
                    {
                        v.stageFrames += 1.0;
                        return 1.0f;
                    }
                    v.stageFrames = 0.0;
                    if (r.decay > 0.0f && r.sustain < 1.0f)
                    {
                        v.stage = EnvStage::Decay;
                        v.stageLength = std::max (8.0, r.decay * sr);
                    }
                    else
                    {
                        v.stage = EnvStage::Sustain;
                        v.envLevel = r.sustain;
                    }
                    continue;

                case EnvStage::Decay:
                    if (v.stageFrames < v.stageLength)
                    {
                        const float u = static_cast<float> (1.0 - v.stageFrames / v.stageLength);
                        v.envLevel = r.sustain + (1.0f - r.sustain) * (u * u);
                        v.stageFrames += 1.0;
                        return v.envLevel;
                    }
                    v.envLevel = r.sustain;
                    v.stage = EnvStage::Sustain;
                    return v.envLevel;

                case EnvStage::Sustain:
                    return v.envLevel;

                case EnvStage::Release:
                    if (v.stageFrames < v.stageLength)
                    {
                        const float u = static_cast<float> (1.0 - v.stageFrames / v.stageLength);
                        v.envLevel = v.releaseStart * (u * u);
                        v.stageFrames += 1.0;
                        return v.envLevel;
                    }
                    v.envLevel = 0.0f;
                    v.stage = EnvStage::Idle;
                    v.active = false;
                    return 0.0f;

                case EnvStage::Stealing:
                    if (v.stageFrames < v.stageLength)
                    {
                        const float u = static_cast<float> (1.0 - v.stageFrames / v.stageLength);
                        v.envLevel = v.releaseStart * u;
                        v.stageFrames += 1.0;
                        return v.envLevel;
                    }
                    v.envLevel = 0.0f;
                    v.stage = EnvStage::Idle;
                    v.active = false;
                    return 0.0f;
            }
        }
    }
};

SamplerSource::SamplerSource (InstrumentPtr instrument)
    : impl_ (std::make_unique<Impl> (std::move (instrument)))
{
}

SamplerSource::~SamplerSource() = default;

void SamplerSource::prepare (double sampleRate, int /*maxBlock*/)
{
    impl_->sampleRate = sampleRate > 0.0 ? sampleRate : 48000.0;
    impl_->updateSmoothingParams();
    impl_->snapSmoothers();
}

void SamplerSource::noteOn (std::uint32_t handle, int pitch, int velocity, std::uint32_t ordinal)
{
    if (velocity <= 0)
    {
        noteOff (handle);
        return;
    }

    const PreparedRegion* matched[32];
    int count = 0;
    impl_->collectMatching (pitch, velocity, ordinal, false, matched, 32, count);
    for (int i = 0; i < count; ++i)
        impl_->triggerRegion (*matched[i], handle, pitch, velocity, ordinal);
}

void SamplerSource::noteOff (std::uint32_t handle)
{
    int relPitch = -1;
    int relVel = 0;
    std::uint32_t relOrd = 0;
    bool found = false;

    for (auto& v : impl_->voices)
    {
        if (! v.active || v.handle != handle || v.stage == EnvStage::Stealing || ! v.region)
            continue;
        if (v.region->def.releaseTrigger)
            continue;
        if (! found)
        {
            found = true;
            relPitch = v.pitch;
            relVel = v.velocity;
            relOrd = v.ordinal;
        }
        if (v.region->def.loop == LoopMode::OneShot)
            continue;
        if (impl_->sustainDown)
            v.pedalHeld = true;
        else
            v.beginRelease (v.region->def.release, impl_->sampleRate);
    }

    if (found)
    {
        const PreparedRegion* relMatched[16];
        int relCount = 0;
        impl_->collectMatching (relPitch, relVel, relOrd, true, relMatched, 16, relCount);
        for (int i = 0; i < relCount; ++i)
            impl_->triggerRegion (*relMatched[i], handle, relPitch, relVel, relOrd);
    }
}

void SamplerSource::control (int kind, int value)
{
    auto& d = *impl_;
    switch (kind)
    {
        case 1:   d.ccMod = std::clamp (value, 0, 127); break;
        case 6:
            if (d.rpnMsb == 0 && d.rpnLsb == 0)
                d.bendRangeSemi = std::clamp (value, 0, 48);
            break;
        case 7:   d.ccVolume = std::clamp (value, 0, 127); break;
        case 10:  d.ccPan = std::clamp (value, 0, 127); break;
        case 11:  d.ccExpression = std::clamp (value, 0, 127); break;
        case 38:
            if (d.rpnMsb == 0 && d.rpnLsb == 0)
                d.bendRangeCents = std::clamp (value, 0, 127);
            break;
        case 64:
        {
            const bool down = value >= 64;
            if (d.sustainDown && ! down)
            {
                for (auto& v : d.voices)
                    if (v.active && v.pedalHeld && v.region)
                        v.beginRelease (v.region->def.release, d.sampleRate);
            }
            d.sustainDown = down;
            break;
        }
        case 100: d.rpnLsb = std::clamp (value, 0, 127); break;
        case 101: d.rpnMsb = std::clamp (value, 0, 127); break;
        case 120: // All Sound Off: ultra-short fade to prevent a click
            for (auto& v : d.voices)
                if (v.active)
                    v.beginSteal (d.sampleRate);
            break;
        case 123:
            allNotesOff();
            break;
        case ControlEvent::kPitchBend:
            d.pitchBendRaw = std::clamp (value, -8192, 8191);
            break;
        default:
            break;
    }
    d.updateTargets();
    if (! active())
        d.snapSmoothers();
    d.subOffset = kSubBlock;
}

void SamplerSource::allNotesOff()
{
    impl_->sustainDown = false;
    for (auto& v : impl_->voices)
    {
        if (v.active && v.stage != EnvStage::Stealing && v.region && v.region->def.loop != LoopMode::OneShot)
            v.beginRelease (v.region->def.release, impl_->sampleRate);
    }
}

void SamplerSource::reset()
{
    auto& d = *impl_;
    for (auto& v : d.voices)
        v = Voice {};
    d.ageCounter = 0;
    d.vibratoPhase = 0.0;
    d.ccVolume = 127;
    d.ccExpression = 127;
    d.ccPan = 64;
    d.ccMod = 0;
    d.sustainDown = false;
    d.pitchBendRaw = 0;
    d.rpnMsb = 127;
    d.rpnLsb = 127;
    d.bendRangeSemi = 2;
    d.bendRangeCents = 0;
    d.updateTargets();
    d.snapSmoothers();
    d.subOffset = kSubBlock;
}

void SamplerSource::render (float* left, float* right, int frames)
{
    if (! left || frames <= 0)
        return;

    juce::ScopedNoDenormals noDenormals;
    auto& d = *impl_;
    const float sc = d.smoothCoeff;

    int offset = 0;
    while (offset < frames)
    {
        if (d.subOffset >= kSubBlock)
        {
            d.subOffset = 0;
            const float bendStart = d.currentBendSemi + static_cast<float> (std::sin (d.vibratoPhase * kTwoPi)) * d.currentMod * (kVibratoMaxCents / 100.0f);
            for (int i = 0; i < kSubBlock; ++i)
            {
                d.currentGain += (d.targetGain - d.currentGain) * sc;
                d.currentPan += (d.targetPan - d.currentPan) * sc;
                d.currentBendSemi += (d.targetBendSemi - d.currentBendSemi) * sc;
                d.currentMod += (d.targetMod - d.currentMod) * sc;
                d.subGain[static_cast<std::size_t> (i)] = d.currentGain;
                d.subPan[static_cast<std::size_t> (i)] = d.currentPan;
                d.vibratoPhase += d.vibratoInc;
                if (d.vibratoPhase >= 1.0)
                    d.vibratoPhase -= 1.0;
            }
            const float bendEnd = d.currentBendSemi + static_cast<float> (std::sin (d.vibratoPhase * kTwoPi)) * d.currentMod * (kVibratoMaxCents / 100.0f);
            const double pitchMulStart = std::pow (2.0, static_cast<double> (bendStart) / 12.0);
            const double pitchMulEnd = std::pow (2.0, static_cast<double> (bendEnd) / 12.0);
            d.subPitchStart = pitchMulStart;
            d.subPitchDelta = (pitchMulEnd - pitchMulStart) / static_cast<double> (kSubBlock);
            d.subPitchMid = 0.5 * (pitchMulStart + pitchMulEnd);

            // Snap global smoothers only when close enough to prevent lingering sub-epsilon drift.
            if (std::abs (d.targetGain - d.currentGain) < 1e-6f) d.currentGain = d.targetGain;
            if (std::abs (d.targetPan - d.currentPan) < 1e-6f) d.currentPan = d.targetPan;
            if (std::abs (d.targetBendSemi - d.currentBendSemi) < 1e-6f) d.currentBendSemi = d.targetBendSemi;
            if (std::abs (d.targetMod - d.currentMod) < 1e-6f) d.currentMod = d.targetMod;

            d.subAvgPan = d.subPan[kSubBlock - 1];
            d.subPanStatic = std::abs (d.subPan[0] - d.subAvgPan) < 1e-4f;
            d.subGainStatic = std::abs (d.subGain[0] - d.subGain[kSubBlock - 1]) < 1e-5f;
        }

        const int subPos = d.subOffset;
        const int n = std::min (kSubBlock - subPos, frames - offset);
        const float* gainBuf = d.subGain.data() + subPos;
        const float* panBuf = d.subPan.data() + subPos;
        const double pitchMulStart = d.subPitchStart + d.subPitchDelta * static_cast<double> (subPos);
        const double pitchMulEnd = d.subPitchStart + d.subPitchDelta * static_cast<double> (subPos + n);
        const double pitchMulDelta = d.subPitchDelta;
        const double pitchMid = d.subPitchMid;
        const float avgPan = d.subAvgPan;
        const bool panStatic = d.subPanStatic;
        const bool gainStatic = d.subGainStatic;
        d.subOffset += n;

        float* outL = left + offset;
        float* outR = right ? (right + offset) : nullptr;

        for (auto& v : d.voices)
        {
            if (! v.active || ! v.region)
                continue;

            const auto& pr = *v.region;
            const auto& r = pr.def;
            const auto& pyr = *pr.pyramid;

            const double stepMid = v.baseStep * pitchMid;
            int level = 0;
            double levelStep = stepMid;
            const int numLevels = pyr.levelCount();
            while (level + 1 < numLevels && levelStep > 1.95)
            {
                levelStep *= 0.5;
                ++level;
            }
            const double invStride = 1.0 / static_cast<double> (1 << level);

            const float* srcL = pyr.leftData (level);
            const float* srcR = pyr.rightData (level);
            const int srcN = pyr.frameCount (level);
            const bool stereoSrc = srcR != nullptr;
            const bool useFilter = v.filterCoeffs.enabled;

            const bool loopAllowed = pr.hasLoop && (r.loop == LoopMode::Continuous || (r.loop == LoopMode::Sustain && ! v.hasReleased));
            const std::int64_t ls = pr.loopStart >> level;
            const std::int64_t le = std::min<std::int64_t> (srcN - 1, pr.loopEnd >> level);
            const bool loopActive = loopAllowed && le > ls;
            const double loopStartD = static_cast<double> (pr.loopStart);
            const double loopLenD = static_cast<double> (pr.loopEnd - pr.loopStart + 1);
            const double endD = static_cast<double> (pr.end);

            float panL = 1.0f;
            float panR = 1.0f;
            if (panStatic)
            {
                const float totalPan = std::clamp (v.regionPan + avgPan, -1.0f, 1.0f);
                panL = totalPan <= 0.0f ? 1.0f : std::cos (totalPan * static_cast<float> (0.5 * kPi));
                panR = totalPan >= 0.0f ? 1.0f : std::cos (-totalPan * static_cast<float> (0.5 * kPi));
            }

            double pitchMul = pitchMulStart;
            const bool steadyEnv = (v.stage == EnvStage::Sustain);
            const float steadyEnvVal = v.envLevel;

            const double maxStepSub = v.baseStep * std::max (pitchMulStart, pitchMulEnd);
            const double endLvlPos = (v.pos + static_cast<double> (n) * maxStepSub) * invStride;
            const bool blockInBounds = (v.pos * invStride >= 1.0) && (endLvlPos + 2.5 < static_cast<double> (srcN))
                                       && (v.pos + static_cast<double> (n) * maxStepSub <= endD);

            if (steadyEnv && ! useFilter && ! loopActive && panStatic && gainStatic && blockInBounds)
            {
                const float ampL = steadyEnvVal * v.voiceGain * gainBuf[0] * panL;
                const float ampR = steadyEnvVal * v.voiceGain * gainBuf[0] * panR;
                const double baseStep = v.baseStep;
                double pos = v.pos;
                if (! stereoSrc)
                {
                    for (int i = 0; i < n; ++i)
                    {
                        const double lvlPos = pos * invStride;
                        const std::size_t idx = static_cast<std::size_t> (lvlPos);
                        const float frac = static_cast<float> (lvlPos - static_cast<double> (static_cast<std::int64_t> (idx)));
                        const float s = hermite (srcL[idx - 1], srcL[idx], srcL[idx + 1], srcL[idx + 2], frac);
                        outL[i] += s * ampL;
                        if (outR)
                            outR[i] += s * ampR;
                        pos += baseStep * pitchMul;
                        pitchMul += pitchMulDelta;
                    }
                }
                else
                {
                    for (int i = 0; i < n; ++i)
                    {
                        const double lvlPos = pos * invStride;
                        const std::size_t idx = static_cast<std::size_t> (lvlPos);
                        const float frac = static_cast<float> (lvlPos - static_cast<double> (static_cast<std::int64_t> (idx)));
                        outL[i] += hermite (srcL[idx - 1], srcL[idx], srcL[idx + 1], srcL[idx + 2], frac) * ampL;
                        if (outR)
                            outR[i] += hermite (srcR[idx - 1], srcR[idx], srcR[idx + 1], srcR[idx + 2], frac) * ampR;
                        pos += baseStep * pitchMul;
                        pitchMul += pitchMulDelta;
                    }
                }
                v.pos = pos;
                continue;
            }

            for (int i = 0; i < n; ++i)
            {
                const float env = steadyEnv ? steadyEnvVal : Impl::advanceEnvelope (v, r, d.sampleRate);
                if (! v.active)
                    break;

                if (v.stage != EnvStage::Delay)
                {
                    if (v.pos > endD)
                    {
                        if (loopActive)
                            v.pos = loopStartD + std::fmod (v.pos - loopStartD, loopLenD);
                        else
                        {
                            v.active = false;
                            v.stage = EnvStage::Idle;
                            break;
                        }
                    }

                    const double lvlPos = v.pos * invStride;
                    const std::int64_t idx = static_cast<std::int64_t> (lvlPos);
                    const float frac = static_cast<float> (lvlPos - static_cast<double> (idx));

                    float sL = 0.0f;
                    float sR = 0.0f;
                    if (idx >= 1 && idx + 2 < srcN && ! loopActive)
                    {
                        sL = hermite (srcL[idx - 1], srcL[idx], srcL[idx + 1], srcL[idx + 2], frac);
                        sR = stereoSrc ? hermite (srcR[idx - 1], srcR[idx], srcR[idx + 1], srcR[idx + 2], frac) : sL;
                    }
                    else
                    {
                        const float l0 = Impl::readSampleAt (srcL, srcN, idx - 1, loopActive, ls, le);
                        const float l1 = Impl::readSampleAt (srcL, srcN, idx, loopActive, ls, le);
                        const float l2 = Impl::readSampleAt (srcL, srcN, idx + 1, loopActive, ls, le);
                        const float l3 = Impl::readSampleAt (srcL, srcN, idx + 2, loopActive, ls, le);
                        sL = hermite (l0, l1, l2, l3, frac);
                        if (stereoSrc)
                        {
                            const float r0 = Impl::readSampleAt (srcR, srcN, idx - 1, loopActive, ls, le);
                            const float r1 = Impl::readSampleAt (srcR, srcN, idx, loopActive, ls, le);
                            const float r2 = Impl::readSampleAt (srcR, srcN, idx + 1, loopActive, ls, le);
                            const float r3 = Impl::readSampleAt (srcR, srcN, idx + 2, loopActive, ls, le);
                            sR = hermite (r0, r1, r2, r3, frac);
                        }
                        else
                        {
                            sR = sL;
                        }
                    }

                    if (useFilter)
                    {
                        sL = v.filterL.process (sL, v.filterCoeffs);
                        sR = stereoSrc ? v.filterR.process (sR, v.filterCoeffs) : sL;
                    }

                    const float amp = env * v.voiceGain * gainBuf[static_cast<std::size_t> (i)];
                    if (! panStatic)
                    {
                        const float totalPan = std::clamp (v.regionPan + panBuf[static_cast<std::size_t> (i)], -1.0f, 1.0f);
                        panL = totalPan <= 0.0f ? 1.0f : std::cos (totalPan * static_cast<float> (0.5 * kPi));
                        panR = totalPan >= 0.0f ? 1.0f : std::cos (-totalPan * static_cast<float> (0.5 * kPi));
                    }

                    outL[i] += sL * (amp * panL);
                    if (outR)
                        outR[i] += sR * (amp * panR);

                    const double stepNow = v.baseStep * pitchMul;
                    v.pos += stepNow;
                    if (loopActive && v.pos >= loopStartD + loopLenD)
                        v.pos = loopStartD + std::fmod (v.pos - loopStartD, loopLenD);
                }

                pitchMul += pitchMulDelta;
            }
        }

        offset += n;
    }
}

bool SamplerSource::active() const
{
    for (const auto& v : impl_->voices)
        if (v.active)
            return true;
    return false;
}

double SamplerSource::leadSeconds (int pitch, int velocity, std::uint32_t ordinal) const
{
    const PreparedRegion* matched[32];
    int count = 0;
    impl_->collectMatching (pitch, velocity, ordinal, false, matched, 32, count);
    double maxLead = 0.0;
    for (int i = 0; i < count; ++i)
    {
        const auto& pr = *matched[i];
        const double rate = pr.pyramid->base->rate;
        if (rate > 0.0)
            maxLead = std::max (maxLead, static_cast<double> (pr.def.lead) / rate);
    }
    return maxLead;
}

const std::vector<std::string>& SamplerSource::warnings() const
{
    return impl_->warnings;
}

} // namespace bl
