#include "SilentPlayback.h"

#include <juce_events/juce_events.h>

#include <algorithm>
#include <cmath>

namespace bl
{

SilentPlayback::SilentPlayback()
{
    setProject (std::make_shared<Project>());
}

double SilentPlayback::nowSeconds() const
{
    using Clock = std::chrono::steady_clock;
    return std::chrono::duration<double> (Clock::now().time_since_epoch()).count();
}

void SilentPlayback::setProject (ProjectPtr next)
{
    const double curTick = positionTicks();
    const bool wasPlaying = playing_;
    project_ = next ? std::move (next) : std::make_shared<Project>();
    timeMap_ = std::make_unique<TimeMap> (*project_);
    endTick_ = project_->endTick();
    anySolo_ = false;
    indices_.clear();
    indices_.reserve (project_->tracks.size());
    for (const auto& t : project_->tracks)
    {
        if (t->mix.solo)
            anySolo_ = true;
        TrackNoteIndex idx;
        idx.rebuild (*project_, t);
        indices_.emplace (t->id, std::move (idx));
    }

    positionTicks_ = std::max (0.0, curTick);
    if (wasPlaying)
    {
        playStartSec_ = timeMap_->tickToSeconds (positionTicks_);
        playStartClockSec_ = nowSeconds();
    }
}

void SilentPlayback::play()
{
    if (playing_)
        return;
    if (endTick_ > 0 && positionTicks_ >= static_cast<double> (endTick_))
        positionTicks_ = 0.0;
    playStartSec_ = timeMap_ ? timeMap_->tickToSeconds (positionTicks_) : 0.0;
    playStartClockSec_ = nowSeconds();
    playing_ = true;
}

void SilentPlayback::stop()
{
    if (! playing_)
        return;
    positionTicks_ = computePositionTicks();
    playing_ = false;
}

void SilentPlayback::seek (Tick tick)
{
    positionTicks_ = static_cast<double> (std::max<Tick> (0, tick));
    if (playing_ && timeMap_)
    {
        playStartSec_ = timeMap_->tickToSeconds (positionTicks_);
        playStartClockSec_ = nowSeconds();
    }
}

double SilentPlayback::computePositionTicks (bool* outReachedEnd) const
{
    if (outReachedEnd != nullptr)
        *outReachedEnd = false;
    if (! playing_ || ! timeMap_)
        return positionTicks_;

    const double elapsed = std::max (0.0, nowSeconds() - playStartClockSec_);
    double sec = playStartSec_ + elapsed;
    double tick = timeMap_->secondsToTick (sec);

    if (loop_.has_value() && loop_->second > loop_->first)
    {
        const double loopStartSec = timeMap_->tickToSeconds (static_cast<double> (loop_->first));
        const double loopEndSec = timeMap_->tickToSeconds (static_cast<double> (loop_->second));
        const double loopDurSec = loopEndSec - loopStartSec;
        if (loopDurSec > 1e-6 && sec >= loopEndSec)
        {
            const double wrapped = std::fmod (sec - loopStartSec, loopDurSec);
            sec = loopStartSec + wrapped;
            tick = timeMap_->secondsToTick (sec);
        }
    }
    else if (endTick_ > 0 && tick >= static_cast<double> (endTick_))
    {
        tick = static_cast<double> (endTick_);
        if (outReachedEnd != nullptr)
            *outReachedEnd = true;
    }

    return std::max (0.0, tick);
}

double SilentPlayback::positionTicks() const
{
    bool reachedEnd = false;
    const double tick = computePositionTicks (&reachedEnd);
    if (reachedEnd)
    {
        positionTicks_ = tick;
        playing_ = false;
        if (onStopped)
        {
            auto cb = onStopped;
            juce::MessageManager::callAsync ([cb] { cb(); });
        }
    }
    return tick;
}

void SilentPlayback::update()
{
    (void) positionTicks();
}

void SilentPlayback::setLoop (std::optional<std::pair<Tick, Tick>> range)
{
    if (range.has_value() && range->second <= range->first)
        loop_.reset();
    else
        loop_ = range;
    if (playing_ && timeMap_)
    {
        positionTicks_ = computePositionTicks();
        playStartSec_ = timeMap_->tickToSeconds (positionTicks_);
        playStartClockSec_ = nowSeconds();
    }
}

void SilentPlayback::previewNote (Id track, int, int, int velocity, double seconds)
{
    const float lvl = std::clamp (static_cast<float> (velocity) / 127.0f, 0.05f, 1.0f);
    previews_[track] = { nowSeconds() + std::max (0.05, seconds), lvl };
}

void SilentPlayback::previewSound (const SoundRef&, int, int, double)
{
}

float SilentPlayback::trackGainLinear (const Track& t, bool anySolo) const
{
    if (t.mix.mute)
        return 0.0f;
    if (anySolo && ! t.mix.solo)
        return 0.0f;
    if (t.mix.gainDb <= -59.5f)
        return 0.0f;
    return std::pow (10.0f, t.mix.gainDb / 20.0f);
}

Playback::Levels SilentPlayback::estimateTrackLevels (const Track& t, const TrackNoteIndex& idx,
                                                      Tick posTick, bool anySolo, double now) const
{
    Levels out;
    const float gain = trackGainLinear (t, anySolo);
    float level = 0.0f;
    if (playing_ && gain > 0.0f)
    {
        if (idx.isSoundingAt (posTick, &level))
        {
            level = std::clamp (level * gain, 0.0f, 1.25f);
            out.sounding = level > 0.01f;
        }
    }

    if (auto it = previews_.find (t.id); it != previews_.end() && now < it->second.endClock)
    {
        const float p = it->second.level * gain;
        level = std::max (level, p);
        out.sounding = out.sounding || p > 0.01f;
    }

    if (level > 0.0f)
    {
        const float pan = std::clamp (t.mix.pan, -1.0f, 1.0f);
        const float leftGain = std::clamp (1.0f - pan * 0.5f, 0.0f, 1.0f);
        const float rightGain = std::clamp (1.0f + pan * 0.5f, 0.0f, 1.0f);
        out.left = std::clamp (level * leftGain, 0.0f, 1.3f);
        out.right = std::clamp (level * rightGain, 0.0f, 1.3f);
    }
    return out;
}

Playback::Levels SilentPlayback::readLevels (Id trackId)
{
    if (! project_)
        return {};
    const auto track = project_->findTrack (trackId);
    if (! track)
        return {};
    const auto it = indices_.find (trackId);
    if (it == indices_.end())
        return {};
    return estimateTrackLevels (*track, it->second, static_cast<Tick> (positionTicks()), anySolo_, nowSeconds());
}

Playback::Levels SilentPlayback::readMaster()
{
    if (! project_)
        return {};
    const Tick posTick = static_cast<Tick> (positionTicks());
    const double now = nowSeconds();
    double sumL = 0.0;
    double sumR = 0.0;
    bool anySounding = false;
    for (const auto& t : project_->tracks)
    {
        const auto it = indices_.find (t->id);
        if (it == indices_.end())
            continue;
        const auto lv = estimateTrackLevels (*t, it->second, posTick, anySolo_, now);
        sumL += static_cast<double> (lv.left) * lv.left;
        sumR += static_cast<double> (lv.right) * lv.right;
        anySounding = anySounding || lv.sounding;
    }
    const float masterGain = project_->masterGainDb <= -59.5f
        ? 0.0f
        : std::pow (10.0f, project_->masterGainDb / 20.0f);
    Levels out;
    out.left = static_cast<float> (std::min (1.25, std::sqrt (sumL) * 0.25 * masterGain));
    out.right = static_cast<float> (std::min (1.25, std::sqrt (sumR) * 0.25 * masterGain));
    out.sounding = anySounding && masterGain > 0.0f;
    return out;
}

} // namespace bl
