#include "MixGraph.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <unordered_map>

namespace bl
{
namespace
{

// Fixed scheduling grid aligned to song frame so SamplerSource (32-frame sub-blocks)
// and FluidSynth (64-frame internal buffer) yield bit-identical output for any block size.
constexpr std::int64_t kRenderGrid = 64;
constexpr std::size_t kMaxActiveNotes = 256;
constexpr std::size_t kMaxPendingLeads = 64;

enum class EventKind : std::uint8_t { NoteOff = 0, Control = 1, NoteOn = 2 };

struct ScheduledEvent
{
    std::int64_t frame = 0; // trigger frame (musicalFrame - leadFrames; may be < 0 for lead at tick 0)
    std::int64_t musicalFrame = 0; // beat-aligned start/end frame
    EventKind kind = EventKind::NoteOn;
    std::uint8_t art = 0;
    std::uint8_t pitch = 0;
    std::uint8_t vel = 0;
    std::int16_t ctrlKind = 0;
    std::int16_t ctrlValue = 0;
    Id noteId = 0;
    std::uint32_t ordinal = 0;
};

struct ActiveNoteEntry
{
    Id noteId = 0;
    std::uint32_t handle = 0;
    std::uint8_t art = 0;
    std::uint8_t pitch = 0;
    bool fromLoopLead = false;
    bool used = false;
};

struct ChasedState
{
    std::array<int, 128> cc {};
    std::array<bool, 128> ccSet {};
    int rpnMsb = 127;
    int rpnLsb = 127;
    bool hasRpn0Msb = false;
    int rpn0Msb = 2;
    bool hasRpn0Lsb = false;
    int rpn0Lsb = 0;
    bool hasPitchBend = false;
    int pitchBend = 0;
    bool hasPressure = false;
    int pressure = 0;

    void apply (int kind, int value)
    {
        if (kind == ControlEvent::kPitchBend)
        {
            hasPitchBend = true;
            pitchBend = value;
            return;
        }
        if (kind == ControlEvent::kPressure)
        {
            hasPressure = true;
            pressure = value;
            return;
        }
        if (kind < 0 || kind > 127)
            return;

        if (kind == 101)
        {
            rpnMsb = value;
            return;
        }
        if (kind == 100)
        {
            rpnLsb = value;
            return;
        }
        if (kind == 6)
        {
            if (rpnMsb == 0 && rpnLsb == 0)
            {
                hasRpn0Msb = true;
                rpn0Msb = value;
            }
            return;
        }
        if (kind == 38)
        {
            if (rpnMsb == 0 && rpnLsb == 0)
            {
                hasRpn0Lsb = true;
                rpn0Lsb = value;
            }
            return;
        }
        if (kind == 121)
        {
            for (int k = 0; k < 128; ++k)
                if (k != 7 && k != 10 && k != 0 && k != 32)
                    ccSet[static_cast<std::size_t> (k)] = false;
            hasPitchBend = false;
            pitchBend = 0;
            hasPressure = false;
            pressure = 0;
            return;
        }
        if (kind == 0 || kind == 32 || kind == 120 || kind == 123)
            return;

        cc[static_cast<std::size_t> (kind)] = value;
        ccSet[static_cast<std::size_t> (kind)] = true;
    }

    void replayTo (SoundSource& source, bool applyDefaults) const
    {
        if (applyDefaults)
        {
            source.control (1, 0);
            source.control (7, 127);
            source.control (10, 64);
            source.control (11, 127);
            source.control (64, 0);
            source.control (101, 0);
            source.control (100, 0);
            source.control (6, 2);
            source.control (38, 0);
            source.control (101, 127);
            source.control (100, 127);
            source.control (ControlEvent::kPitchBend, 0);
            source.control (ControlEvent::kPressure, 0);
        }
        if (hasRpn0Msb || hasRpn0Lsb)
        {
            source.control (101, 0);
            source.control (100, 0);
            if (hasRpn0Msb)
                source.control (6, rpn0Msb);
            if (hasRpn0Lsb)
                source.control (38, rpn0Lsb);
            source.control (101, rpnMsb);
            source.control (100, rpnLsb);
        }
        for (int k = 0; k < 128; ++k)
            if (ccSet[static_cast<std::size_t> (k)])
                source.control (k, cc[static_cast<std::size_t> (k)]);
        if (hasPitchBend)
            source.control (ControlEvent::kPitchBend, pitchBend);
        if (hasPressure)
            source.control (ControlEvent::kPressure, pressure);
    }
};

std::int64_t nextGridBoundary (std::int64_t frame)
{
    if (frame < 0)
        return 0;
    return ((frame / kRenderGrid) + 1) * kRenderGrid;
}

void buildEvents (const Track& track, const TimeMap& timeMap,
                  const std::vector<std::shared_ptr<SoundSource>>& sources,
                  double sampleRate,
                  std::vector<ScheduledEvent>& outEvents,
                  std::int64_t& outMaxLeadFrames)
{
    outEvents.clear();
    outEvents.reserve (track.notes.size() * 2 + track.controls.size());
    outMaxLeadFrames = 0;

    std::array<std::uint32_t, 128> ordinals {};

    for (const auto& n : track.notes)
    {
        if (n.art >= sources.size())
            continue;
        const std::uint32_t ord = ordinals[static_cast<std::size_t> (n.pitch & 0x7F)]++;
        const double onSec = timeMap.tickToSeconds (static_cast<double> (n.start));
        const double offSec = timeMap.tickToSeconds (static_cast<double> (n.end()));
        double leadSec = 0.0;
        if (sources[n.art])
            leadSec = std::max (0.0, sources[n.art]->leadSeconds (n.pitch, n.vel, ord));

        const std::int64_t musicalOn = std::llround (onSec * sampleRate);
        const std::int64_t leadFrames = std::llround (leadSec * sampleRate);
        const std::int64_t trigOn = musicalOn - leadFrames;
        const std::int64_t offFrame = std::max (musicalOn + 1, std::llround (offSec * sampleRate));
        outMaxLeadFrames = std::max (outMaxLeadFrames, leadFrames);

        ScheduledEvent on;
        on.frame = trigOn;
        on.musicalFrame = musicalOn;
        on.kind = EventKind::NoteOn;
        on.art = n.art;
        on.pitch = n.pitch;
        on.vel = n.vel;
        on.noteId = n.id;
        on.ordinal = ord;
        outEvents.push_back (on);

        ScheduledEvent off;
        off.frame = offFrame;
        off.musicalFrame = offFrame;
        off.kind = EventKind::NoteOff;
        off.art = n.art;
        off.pitch = n.pitch;
        off.noteId = n.id;
        off.ordinal = ord;
        outEvents.push_back (off);
    }

    for (const auto& c : track.controls)
    {
        if (c.art >= sources.size())
            continue;
        const std::int64_t f = std::max<std::int64_t> (0, std::llround (timeMap.tickToSeconds (static_cast<double> (c.tick)) * sampleRate));
        ScheduledEvent ev;
        ev.frame = f;
        ev.musicalFrame = f;
        ev.kind = EventKind::Control;
        ev.art = c.art;
        ev.ctrlKind = c.kind;
        ev.ctrlValue = c.value;
        outEvents.push_back (ev);
    }

    std::stable_sort (outEvents.begin(), outEvents.end(),
                      [] (const ScheduledEvent& a, const ScheduledEvent& b)
                      {
                          if (a.frame != b.frame) return a.frame < b.frame;
                          return static_cast<int> (a.kind) < static_cast<int> (b.kind);
                      });
}

} // namespace

Gains mixGains (const Mix& mix)
{
    if (mix.gainDb <= -60.0f)
        return { 0.0f, 0.0f };
    const double linear = std::pow (10.0, static_cast<double> (mix.gainDb) / 20.0);
    const double pan = std::clamp (static_cast<double> (mix.pan), -1.0, 1.0);
    const double x = (pan + 1.0) * (std::numbers::pi * 0.25);
    return {
        static_cast<float> (linear * std::cos (x) * std::numbers::sqrt2),
        static_cast<float> (linear * std::sin (x) * std::numbers::sqrt2),
    };
}

bool isAudible (const Project& project, const Track& track)
{
    bool anySolo = false;
    for (const auto& t : project.tracks)
    {
        if (t && t->mix.solo)
        {
            anySolo = true;
            break;
        }
    }
    if (anySolo)
        return track.mix.solo && ! track.mix.mute;
    return ! track.mix.mute;
}

// ------------------------------------------------------------------ HallReverb

void HallReverb::prepare (double sampleRate)
{
    if (sampleRate <= 0.0 || ! std::isfinite (sampleRate))
        sampleRate = 48000.0;

    // Pre-delay of 18 ms.
    const int preLen = std::max (1, static_cast<int> (std::lround (0.018 * sampleRate)));
    pre_[0].assign (static_cast<std::size_t> (preLen), 0.0f);
    pre_[1].assign (static_cast<std::size_t> (preLen), 0.0f);
    prePos_ = 0;

    // Mutually prime hall delay lengths (29 ms .. 74 ms at 48 kHz).
    static constexpr std::array<int, 8> kBaseDelays48k { {
        1423, 1699, 1993, 2281, 2591, 2897, 3209, 3541
    } };
    constexpr double kRt60Seconds = 2.1;
    const double ratio = sampleRate / 48000.0;

    for (std::size_t i = 0; i < 8; ++i)
    {
        const int len = std::max (16, static_cast<int> (std::lround (static_cast<double> (kBaseDelays48k[i]) * ratio)));
        lines_[i].buffer.assign (static_cast<std::size_t> (len), 0.0f);
        lines_[i].pos = 0;
        lines_[i].damp = 0.0f;
        const double delaySec = static_cast<double> (len) / sampleRate;
        gain_[i] = static_cast<float> (std::pow (10.0, -3.0 * delaySec / kRt60Seconds));
    }

    // One-pole high-pass at 150 Hz before entering the FDN.
    const double wcHp = 2.0 * std::numbers::pi * 150.0 / sampleRate;
    hpCoeff_ = static_cast<float> (1.0 / (1.0 + wcHp));

    // One-pole low-pass damping around 4.5 kHz inside each delay line.
    dampCoeff_ = static_cast<float> (std::exp (-2.0 * std::numbers::pi * 4500.0 / sampleRate));
    reset();
}

void HallReverb::reset()
{
    for (auto& p : pre_)
        std::fill (p.begin(), p.end(), 0.0f);
    prePos_ = 0;
    hp_[0] = hp_[1] = 0.0f;
    hpIn_[0] = hpIn_[1] = 0.0f;
    for (auto& line : lines_)
    {
        std::fill (line.buffer.begin(), line.buffer.end(), 0.0f);
        line.pos = 0;
        line.damp = 0.0f;
    }
}

void HallReverb::render (const float* inLeft, const float* inRight, float* outLeft, float* outRight, int frames)
{
    if (! outLeft || ! outRight || frames <= 0 || pre_[0].empty())
        return;

    juce::ScopedNoDenormals noDenormals;
    const int preLen = static_cast<int> (pre_[0].size());
    const float hpA = hpCoeff_;
    const float dampC = dampCoeff_;
    const float dampOneMinusC = 1.0f - dampC;
    constexpr float kHadamardScale = 0.35355339059327373f; // 1 / sqrt(8)
    constexpr float kInputTrim = 0.25f;
    constexpr float kOutputTrim = 0.55f;
    constexpr float kDiag = 0.70710678118654757f;

    for (int i = 0; i < frames; ++i)
    {
        const float xL = inLeft ? inLeft[i] : 0.0f;
        const float xR = inRight ? inRight[i] : 0.0f;

        // High-pass cut below 150 Hz before pre-delay so bass does not muddy the hall.
        const float yHpL = hpA * (hp_[0] + xL - hpIn_[0]);
        hpIn_[0] = xL;
        hp_[0] = yHpL;
        const float yHpR = hpA * (hp_[1] + xR - hpIn_[1]);
        hpIn_[1] = xR;
        hp_[1] = yHpR;

        const float pL = pre_[0][static_cast<std::size_t> (prePos_)];
        const float pR = pre_[1][static_cast<std::size_t> (prePos_)];
        pre_[0][static_cast<std::size_t> (prePos_)] = yHpL;
        pre_[1][static_cast<std::size_t> (prePos_)] = yHpR;
        if (++prePos_ >= preLen)
            prePos_ = 0;

        std::array<float, 8> y {};
        for (std::size_t k = 0; k < 8; ++k)
        {
            auto& line = lines_[k];
            const float raw = line.buffer[static_cast<std::size_t> (line.pos)];
            line.damp = dampOneMinusC * raw + dampC * line.damp;
            y[k] = line.damp;
        }

        // Fast 8-point Walsh-Hadamard transform for orthogonal diffusion.
        std::array<float, 8> m = y;
        for (std::size_t step = 1; step < 8; step <<= 1)
        {
            for (std::size_t base = 0; base < 8; base += step * 2)
            {
                for (std::size_t j = 0; j < step; ++j)
                {
                    const float a = m[base + j];
                    const float b = m[base + j + step];
                    m[base + j] = a + b;
                    m[base + j + step] = a - b;
                }
            }
        }

        const float inL = pL * kInputTrim;
        const float inR = pR * kInputTrim;
        const float inSum = (inL + inR) * kDiag;
        const float inDiff = (inL - inR) * kDiag;
        const std::array<float, 8> inj { { inL, inR, -inL, -inR, inSum, inDiff, -inSum, -inDiff } };

        for (std::size_t k = 0; k < 8; ++k)
        {
            auto& line = lines_[k];
            line.buffer[static_cast<std::size_t> (line.pos)] = m[k] * kHadamardScale * gain_[k] + inj[k];
            if (++line.pos >= static_cast<int> (line.buffer.size()))
                line.pos = 0;
        }

        outLeft[i] += (y[0] - y[2] + y[4] - y[6]) * kOutputTrim;
        outRight[i] += (y[1] - y[3] + y[5] - y[7]) * kOutputTrim;
    }
}

// ------------------------------------------------------------------ TrackPlayer

struct TrackPlayer::Impl
{
    TrackPtr track;
    std::vector<std::shared_ptr<SoundSource>> sources;
    std::vector<std::string> warnings;
    std::vector<ScheduledEvent> events;
    double sampleRate = 48000.0;
    std::int64_t maxLeadFrames = 0;

    // Audio-thread playback state.
    std::size_t eventIndex = 0;
    std::int64_t expectedFrame = -1;
    std::int64_t tailFrame = 0;
    std::uint32_t nextHandle = 1;
    std::array<ActiveNoteEntry, kMaxActiveNotes> activeNotes {};
    std::size_t activeWriteCursor = 0;

    std::array<std::size_t, kMaxPendingLeads> pendingLeads {};
    std::size_t pendingLeadCount = 0;

    bool loopEnabled = false;
    std::int64_t loopStart = 0;
    std::int64_t loopEnd = 0;
    std::size_t leadScanBegin = 0;
    std::size_t leadScanEnd = 0;
    std::array<std::size_t, kMaxPendingLeads> firedLeads {};
    std::size_t firedLeadCount = 0;

    std::uint32_t allocHandle()
    {
        std::uint32_t h = nextHandle++;
        if (nextHandle == 0)
            nextHandle = 1;
        return h;
    }

    void recordActiveNote (Id noteId, std::uint32_t handle, std::uint8_t art, std::uint8_t pitch, bool fromLead)
    {
        std::size_t slot = activeNotes.size();
        for (std::size_t i = 0; i < activeNotes.size(); ++i)
        {
            if (! activeNotes[i].used)
            {
                slot = i;
                break;
            }
        }
        if (slot == activeNotes.size())
        {
            slot = activeWriteCursor % activeNotes.size();
            ++activeWriteCursor;
        }
        activeNotes[slot] = { noteId, handle, art, pitch, fromLead, true };
    }

    void fireEvent (const ScheduledEvent& ev, bool fromLead)
    {
        if (ev.art >= sources.size() || ! sources[ev.art])
            return;
        auto& src = *sources[ev.art];

        if (ev.kind == EventKind::NoteOn)
        {
            const std::uint32_t handle = allocHandle();
            recordActiveNote (ev.noteId, handle, ev.art, ev.pitch, fromLead);
            src.noteOn (handle, ev.pitch, ev.vel, ev.ordinal);
            return;
        }

        if (ev.kind == EventKind::NoteOff)
        {
            for (auto& entry : activeNotes)
            {
                if (entry.used && ! entry.fromLoopLead && entry.noteId == ev.noteId
                    && entry.art == ev.art && entry.pitch == ev.pitch)
                {
                    const std::uint32_t handle = entry.handle;
                    entry = {};
                    src.noteOff (handle);
                    return;
                }
            }
            return;
        }

        src.control (ev.ctrlKind, ev.ctrlValue);
    }

    bool leadAlreadyFired (std::size_t idx) const
    {
        for (std::size_t i = 0; i < firedLeadCount; ++i)
            if (firedLeads[i] == idx)
                return true;
        return false;
    }

    void markLeadFired (std::size_t idx)
    {
        if (firedLeadCount < firedLeads.size())
            firedLeads[firedLeadCount++] = idx;
    }

    void flushPendingLeads()
    {
        for (std::size_t i = 0; i < pendingLeadCount; ++i)
            fireEvent (events[pendingLeads[i]], false);
        pendingLeadCount = 0;
    }

    void chaseControllers (std::int64_t beforeFrame, bool applyDefaults)
    {
        for (std::size_t a = 0; a < sources.size(); ++a)
        {
            if (! sources[a])
                continue;
            ChasedState state;
            for (const auto& ev : events)
            {
                if (ev.frame >= beforeFrame)
                    break;
                if (ev.kind == EventKind::Control && ev.art == a)
                    state.apply (ev.ctrlKind, ev.ctrlValue);
            }
            state.replayTo (*sources[a], applyDefaults);
        }
    }

    std::size_t lowerBoundFrame (std::int64_t frame) const
    {
        const auto it = std::lower_bound (events.begin(), events.end(), frame,
                                          [] (const ScheduledEvent& ev, std::int64_t f) { return ev.frame < f; });
        return static_cast<std::size_t> (it - events.begin());
    }

    void updateLeadScanBounds()
    {
        if (! loopEnabled || loopEnd <= loopStart || maxLeadFrames <= 0)
        {
            leadScanBegin = leadScanEnd = 0;
            return;
        }
        leadScanBegin = lowerBoundFrame (loopStart - maxLeadFrames);
        leadScanEnd = lowerBoundFrame (loopStart);
    }

    std::int64_t leadTriggerFrame (const ScheduledEvent& ev) const
    {
        const std::int64_t raw = loopEnd + (ev.frame - loopStart);
        return std::max (loopStart, raw);
    }

    void renderSources (float* left, float* right, int frames)
    {
        for (const auto& src : sources)
            if (src)
                src->render (left, right, frames);
    }
};

TrackPlayer::TrackPlayer (TrackPtr track, const TimeMap& timeMap, const SoundBank& bank,
                          double sampleRate, int maxBlock)
    : impl_ (std::make_unique<Impl>())
{
    impl_->track = std::move (track);
    impl_->sampleRate = sampleRate > 0.0 ? sampleRate : 48000.0;
    if (! impl_->track)
        return;

    impl_->sources.resize (impl_->track->arts.size());
    for (std::size_t i = 0; i < impl_->track->arts.size(); ++i)
    {
        const auto& art = impl_->track->arts[i];
        if (art.sound.empty())
            continue;
        try
        {
            std::unique_ptr<SoundSource> src = bank.create (art.sound, impl_->sampleRate, maxBlock);
            impl_->sources[i] = std::shared_ptr<SoundSource> (std::move (src));
        }
        catch (const std::exception& e) // a broken sound file must not take the other tracks down
        {
            const std::string label = art.name.empty() ? bank.displayName (art.sound) : art.name;
            impl_->warnings.push_back (impl_->track->name + "（" + label + "）：" + e.what());
        }
    }

    buildEvents (*impl_->track, timeMap, impl_->sources, impl_->sampleRate, impl_->events, impl_->maxLeadFrames);
}

TrackPlayer::TrackPlayer (const std::shared_ptr<TrackPlayer>& previous, TrackPtr track, const TimeMap& timeMap)
    : impl_ (std::make_unique<Impl>())
{
    impl_->track = std::move (track);
    impl_->sampleRate = previous ? previous->impl_->sampleRate : 48000.0;
    if (previous)
    {
        impl_->sources = previous->impl_->sources;
        impl_->warnings = previous->impl_->warnings;
    }
    if (impl_->track)
        buildEvents (*impl_->track, timeMap, impl_->sources, impl_->sampleRate, impl_->events, impl_->maxLeadFrames);
}

TrackPlayer::~TrackPlayer() = default;

std::shared_ptr<TrackPlayer> TrackPlayer::update (const std::shared_ptr<TrackPlayer>& previous,
                                                  TrackPtr track, const TimeMap& timeMap)
{
    return std::shared_ptr<TrackPlayer> (new TrackPlayer (previous, std::move (track), timeMap));
}

bool TrackPlayer::sameSounds (const Track& other) const
{
    if (! impl_->track)
        return other.arts.empty();
    if (impl_->track->arts.size() != other.arts.size())
        return false;
    for (std::size_t i = 0; i < other.arts.size(); ++i)
        if (impl_->track->arts[i].sound != other.arts[i].sound)
            return false;
    return true;
}

void TrackPlayer::seek (std::int64_t frame)
{
    frame = std::max<std::int64_t> (0, frame);
    impl_->activeNotes.fill (ActiveNoteEntry {});
    impl_->activeWriteCursor = 0;
    impl_->pendingLeadCount = 0;
    impl_->firedLeadCount = 0;

    for (const auto& src : impl_->sources)
        if (src)
            src->reset();

    impl_->chaseControllers (frame, false);
    impl_->eventIndex = impl_->lowerBoundFrame (frame);
    impl_->expectedFrame = frame;
    impl_->tailFrame = frame;

    // Catch notes whose lead started before `frame` while their musical attack is at or after `frame`.
    if (impl_->maxLeadFrames > 0)
    {
        const std::size_t start = impl_->lowerBoundFrame (frame - impl_->maxLeadFrames);
        const std::size_t end = impl_->eventIndex;
        for (std::size_t i = start; i < end; ++i)
        {
            const auto& ev = impl_->events[i];
            if (ev.kind == EventKind::NoteOn && ev.musicalFrame >= frame)
            {
                if (impl_->pendingLeadCount < impl_->pendingLeads.size())
                    impl_->pendingLeads[impl_->pendingLeadCount++] = i;
            }
        }
    }
}

void TrackPlayer::render (std::int64_t frame, float* left, float* right, int frames)
{
    if (! left || frames <= 0)
        return;

    if (frame != impl_->expectedFrame)
        seek (frame);

    const std::int64_t endFrame = frame + frames;
    std::int64_t cur = frame;
    int offset = 0;

    while (cur < endFrame)
    {
        if (impl_->pendingLeadCount > 0)
            impl_->flushPendingLeads();

        while (impl_->eventIndex < impl_->events.size() && impl_->events[impl_->eventIndex].frame <= cur)
        {
            const auto& ev = impl_->events[impl_->eventIndex++];
            if (ev.frame == cur || ev.kind != EventKind::NoteOn)
                impl_->fireEvent (ev, false);
        }

        // Fire pre-roll lead notes for the upcoming loop iteration.
        std::int64_t nextLeadFrame = endFrame;
        if (impl_->loopEnabled && impl_->loopEnd > impl_->loopStart && impl_->leadScanEnd > impl_->leadScanBegin)
        {
            for (std::size_t i = impl_->leadScanBegin; i < impl_->leadScanEnd; ++i)
            {
                const auto& ev = impl_->events[i];
                if (ev.kind != EventKind::NoteOn || ev.musicalFrame < impl_->loopStart)
                    continue;
                if (impl_->leadAlreadyFired (i))
                    continue;
                const std::int64_t trig = impl_->leadTriggerFrame (ev);
                if (trig <= cur && cur < impl_->loopEnd)
                {
                    impl_->markLeadFired (i);
                    impl_->fireEvent (ev, true);
                }
                else if (trig > cur && trig < nextLeadFrame)
                {
                    nextLeadFrame = trig;
                }
            }
        }

        std::int64_t nextEventFrame = endFrame;
        if (impl_->eventIndex < impl_->events.size())
            nextEventFrame = std::min (nextEventFrame, impl_->events[impl_->eventIndex].frame);

        const std::int64_t sliceEnd = std::min ({ endFrame, nextEventFrame, nextLeadFrame, nextGridBoundary (cur) });
        const int n = static_cast<int> (sliceEnd - cur);
        if (n <= 0)
            break;

        impl_->renderSources (left + offset, right ? right + offset : nullptr, n);
        cur += n;
        offset += n;
    }

    impl_->expectedFrame = endFrame;
    impl_->tailFrame = endFrame;
}

void TrackPlayer::renderTail (float* left, float* right, int frames)
{
    if (! left || frames <= 0)
        return;

    std::int64_t cur = impl_->tailFrame;
    const std::int64_t endFrame = cur + frames;
    int offset = 0;

    while (cur < endFrame)
    {
        const std::int64_t sliceEnd = std::min (endFrame, nextGridBoundary (cur));
        const int n = static_cast<int> (sliceEnd - cur);
        if (n <= 0)
            break;
        impl_->renderSources (left + offset, right ? right + offset : nullptr, n);
        cur += n;
        offset += n;
    }

    impl_->tailFrame = endFrame;
}

void TrackPlayer::stopNotes()
{
    for (const auto& src : impl_->sources)
        if (src)
            src->allNotesOff();
    impl_->activeNotes.fill (ActiveNoteEntry {});
    impl_->pendingLeadCount = 0;
}

bool TrackPlayer::active() const
{
    for (const auto& src : impl_->sources)
        if (src && src->active())
            return true;
    return false;
}

void TrackPlayer::adoptStateFrom (TrackPlayer& previous, std::int64_t frame)
{
    // Share the running handle sequence so subsequent noteOffs never collide with surviving voices.
    impl_->nextHandle = std::max (impl_->nextHandle, previous.impl_->nextHandle);
    impl_->activeNotes.fill (ActiveNoteEntry {});
    impl_->activeWriteCursor = 0;
    impl_->pendingLeadCount = 0;
    impl_->firedLeadCount = 0;
    impl_->expectedFrame = frame;
    impl_->tailFrame = frame;
    impl_->eventIndex = impl_->lowerBoundFrame (frame);

    for (auto& old : previous.impl_->activeNotes)
    {
        if (! old.used)
            continue;
        bool stillPresent = false;
        if (impl_->track)
        {
            for (const auto& n : impl_->track->notes)
            {
                if (n.id == old.noteId && n.art == old.art && n.pitch == old.pitch)
                {
                    stillPresent = true;
                    break;
                }
            }
        }
        if (stillPresent)
        {
            impl_->recordActiveNote (old.noteId, old.handle, old.art, old.pitch, old.fromLoopLead);
        }
        else if (old.art < impl_->sources.size() && impl_->sources[old.art])
        {
            impl_->sources[old.art]->noteOff (old.handle);
        }
        old = {};
    }

    // Apply updated controller state cleanly without resetting sounding voices.
    impl_->chaseControllers (frame, false);
}

void TrackPlayer::setLoop (std::int64_t startFrame, std::int64_t endFrame)
{
    const std::int64_t s = std::max<std::int64_t> (0, startFrame);
    const std::int64_t e = std::max<std::int64_t> (s, endFrame);
    if (! impl_->loopEnabled || impl_->loopStart != s || impl_->loopEnd != e)
    {
        impl_->loopEnabled = (e > s);
        impl_->loopStart = s;
        impl_->loopEnd = e;
        impl_->firedLeadCount = 0;
        impl_->updateLeadScanBounds();
    }
}

void TrackPlayer::clearLoop()
{
    impl_->loopEnabled = false;
    impl_->leadScanBegin = impl_->leadScanEnd = 0;
    impl_->firedLeadCount = 0;
}

void TrackPlayer::wrapToLoop (std::int64_t loopStartFrame)
{
    const std::int64_t s = std::max<std::int64_t> (0, loopStartFrame);

    // Lift sustain pedal momentarily before releasing notes from the ending iteration so held notes release.
    for (const auto& src : impl_->sources)
        if (src)
            src->control (64, 0);

    // Release active notes from the ending iteration while letting pre-triggered loop-lead notes continue.
    for (auto& entry : impl_->activeNotes)
    {
        if (! entry.used)
            continue;
        if (entry.fromLoopLead)
        {
            entry.fromLoopLead = false;
        }
        else
        {
            if (entry.art < impl_->sources.size() && impl_->sources[entry.art])
                impl_->sources[entry.art]->noteOff (entry.handle);
            entry = {};
        }
    }

    impl_->chaseControllers (s, true);
    impl_->pendingLeadCount = 0;

    // Catch any lead-time note at loop start that was not pre-triggered (e.g. loop turned on late).
    for (std::size_t i = impl_->leadScanBegin; i < impl_->leadScanEnd; ++i)
    {
        const auto& ev = impl_->events[i];
        if (ev.kind == EventKind::NoteOn && ev.musicalFrame >= s && ! impl_->leadAlreadyFired (i))
        {
            if (impl_->pendingLeadCount < impl_->pendingLeads.size())
                impl_->pendingLeads[impl_->pendingLeadCount++] = i;
        }
    }

    impl_->firedLeadCount = 0;
    impl_->eventIndex = impl_->lowerBoundFrame (s);
    impl_->expectedFrame = s;
    impl_->tailFrame = s;
}

void TrackPlayer::previewNoteOn (int art, std::uint32_t handle, int pitch, int velocity)
{
    if (impl_->sources.empty())
        return;
    const std::size_t idx = (art >= 0 && static_cast<std::size_t> (art) < impl_->sources.size())
                                ? static_cast<std::size_t> (art) : 0;
    if (impl_->sources[idx])
        impl_->sources[idx]->noteOn (handle, pitch, velocity, 0);
}

void TrackPlayer::previewNoteOff (int art, std::uint32_t handle)
{
    if (impl_->sources.empty())
        return;
    const std::size_t idx = (art >= 0 && static_cast<std::size_t> (art) < impl_->sources.size())
                                ? static_cast<std::size_t> (art) : 0;
    if (impl_->sources[idx])
        impl_->sources[idx]->noteOff (handle);
}

const TrackPtr& TrackPlayer::track() const
{
    return impl_->track;
}

const std::vector<std::string>& TrackPlayer::warnings() const
{
    return impl_->warnings;
}

} // namespace bl
