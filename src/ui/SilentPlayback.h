// Clock-driven silent Playback implementation used until the real audio engine lands, and by UI tests.
#pragma once

#include "NoteIndex.h"
#include "audio/Playback.h"
#include "core/TimeMap.h"

#include <chrono>
#include <unordered_map>

namespace bl
{

class SilentPlayback final : public Playback
{
public:
    SilentPlayback();

    void setProject (ProjectPtr) override;
    bool loading() const override { return false; }
    std::vector<std::pair<Id, std::string>> warnings() const override { return {}; }

    void play() override;
    void stop() override;
    bool playing() const override { return playing_; }
    void seek (Tick) override;
    double positionTicks() const override;
    void setLoop (std::optional<std::pair<Tick, Tick>>) override;
    std::optional<std::pair<Tick, Tick>> loop() const override { return loop_; }
    void setMetronome (bool on) override { metronome_ = on; }
    bool metronome() const override { return metronome_; }

    void previewNote (Id track, int art, int pitch, int velocity, double seconds) override;
    void previewSound (const SoundRef&, int pitch, int velocity, double seconds) override;

    Levels readLevels (Id track) override;
    Levels readMaster() override;
    double cpuLoad() const override { return playing_ ? 0.012 : 0.002; }

    // Forces an immediate position/stop evaluation (also called inside positionTicks()).
    void update();

private:
    double nowSeconds() const;
    double computePositionTicks (bool* outReachedEnd = nullptr) const;
    float trackGainLinear (const Track& t, bool anySolo) const;
    Levels estimateTrackLevels (const Track& t, const TrackNoteIndex& idx, Tick posTick, bool anySolo, double now) const;

    ProjectPtr project_;
    std::unique_ptr<TimeMap> timeMap_;
    std::unordered_map<Id, TrackNoteIndex> indices_;
    Tick endTick_ = 0;
    bool anySolo_ = false;

    mutable bool playing_ = false;
    mutable double positionTicks_ = 0.0;
    mutable double playStartSec_ = 0.0;
    mutable double playStartClockSec_ = 0.0;

    std::optional<std::pair<Tick, Tick>> loop_;
    bool metronome_ = false;

    struct PreviewPulse { double endClock = 0.0; float level = 0.0f; };
    std::unordered_map<Id, PreviewPulse> previews_;
};

} // namespace bl
