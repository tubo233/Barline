// The signal path, used unchanged by live playback, export and waveform rendering:
//
//   track: sources (one per articulation) -> gain -> pan ----------+--> sum -> master gain -> output
//                                              \-> reverb send -> hall reverb -/
//
// Rendering the same project from the same position gives bit-identical output for any block sizes.
#pragma once

#include "SoundBank.h"

#include "core/TimeMap.h"

#include <array>
#include <atomic>

namespace bl
{

struct Gains { float left = 1.0f, right = 1.0f; };
// Constant-power pan law that is 0 dB in the centre: left = cos(x) * sqrt2, right = sin(x) * sqrt2, x = (pan+1)*pi/4.
// gainDb <= -60 is silence.
Gains mixGains (const Mix&);

// Whether a track is heard, given mute and solo of all tracks (solo wins over mute of others; a muted solo is silent).
bool isAudible (const Project&, const Track&);

// Deterministic stereo hall reverb: 8-line feedback delay network with pre-delay 18 ms, RT60 about 2.1 s, damped highs,
// lows below 150 Hz cut before the network. render() writes the wet signal only.
class HallReverb
{
public:
    void prepare (double sampleRate);
    void reset();
    void render (const float* inLeft, const float* inRight, float* outLeft, float* outRight, int frames); // adds
private:
    struct Line { std::vector<float> buffer; int pos = 0; float damp = 0.0f; };
    std::array<Line, 8> lines_;
    std::vector<float> pre_[2];
    int prePos_ = 0;
    float hp_[2] { 0, 0 }, hpIn_[2] { 0, 0 };
    float hpCoeff_ = 0.0f, dampCoeff_ = 0.0f;
    std::array<float, 8> gain_ {};
};

// Everything needed to play one track, prepared off the audio thread.
class TrackPlayer
{
public:
    // Creates the sources; a sound that fails to load is replaced by silence and reported in warnings().
    TrackPlayer (TrackPtr, const TimeMap&, const SoundBank&, double sampleRate, int maxBlock);
    ~TrackPlayer();

    // Same sounds, new notes/controllers/mix: reuses the running sources of `previous`. Used while playing, so that
    // editing a note neither reloads samples nor interrupts what is sounding.
    static std::shared_ptr<TrackPlayer> update (const std::shared_ptr<TrackPlayer>& previous, TrackPtr, const TimeMap&);
    bool sameSounds (const Track&) const;

    // ---- audio thread
    void seek (std::int64_t frame); // absolute song frame; restores controller state as of that position (chasing).
                                    // Notes that started earlier are not re-triggered.
    // Adds dry signal to left/right for [frame, frame+frames); events are placed sample-accurately, with lead time.
    void render (std::int64_t frame, float* left, float* right, int frames);
    void renderTail (float* left, float* right, int frames); // continues active voices without firing new events
    void stopNotes(); // releases sounding notes (transport stop)
    bool active() const;

    // Live-playback helpers (audio thread, allocation-free).
    void adoptStateFrom (TrackPlayer& previous, std::int64_t frame); // hands over active notes after update()
    void setLoop (std::int64_t startFrame, std::int64_t endFrame);
    void clearLoop();
    void wrapToLoop (std::int64_t loopStartFrame); // releases non-lead notes and chases controllers without reset
    void previewNoteOn (int art, std::uint32_t handle, int pitch, int velocity);
    void previewNoteOff (int art, std::uint32_t handle);

    const TrackPtr& track() const;
    const std::vector<std::string>& warnings() const;

private:
    TrackPlayer (const std::shared_ptr<TrackPlayer>& previous, TrackPtr, const TimeMap&);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct Meter
{
    std::atomic<float> peakLeft { 0.0f }, peakRight { 0.0f }; // since the last read; the reader exchanges with 0
    std::atomic<bool> sounding { false };
};

} // namespace bl
