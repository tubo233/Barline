// Offline rendering: export, agent previews, waveform overviews.
#pragma once

#include "MixGraph.h"

namespace bl
{

struct RenderOptions
{
    Tick from = 0;
    Tick to = -1; // -1 = end of the song
    std::vector<Id> tracks; // empty = every audible track; listed tracks ignore mute/solo
    double sampleRate = 48000.0;
    double tailSeconds = 2.5; // after `to`; notes still sounding at `to` are released there
    bool reverb = true;
    bool stems = false; // also return each track separately (post fader, dry + own reverb), sum of stems == mix
};

struct AudioBufferData
{
    std::vector<float> left, right;
    double sampleRate = 48000.0;
};

struct RenderResult
{
    AudioBufferData mix;
    std::vector<std::pair<Id, AudioBufferData>> stems;
    std::vector<std::string> warnings;
};

// Runs tracks in parallel. progress(0..1) may be called from any worker; return false from it to cancel (EditError).
RenderResult renderProject (const Project&, const SoundBank&, const RenderOptions&,
                            const std::function<bool (double)>& progress = {});

struct LoudnessReport
{
    double integratedLufs = -70.0; // ITU-R BS.1770-4 with gating
    double truePeakDb = -120.0; // 4x oversampled
    double samplePeakDb = -120.0;
    double rmsDb = -120.0;
};
LoudnessReport measureLoudness (const AudioBufferData&);

enum class AudioFormat : std::uint8_t { Wav24, Wav32Float, Flac24, Mp3_320 };
// MP3 uses the encoder built into Windows (Media Foundation). normalizeTo: peak in dBTP, NaN = leave as is.
void writeAudio (const AudioBufferData&, const std::filesystem::path&, AudioFormat, double normalizeTo);

// Waveform overview of one track (post fader, no reverb): peak amplitude per column, 100 columns per second.
struct TrackPeaks
{
    static constexpr double kColumnsPerSecond = 100.0;
    std::vector<float> peaks; // 0..1+
    float reference = 1.0f; // 99.5 percentile, for scaling the drawing
};
using PeaksPtr = std::shared_ptr<const TrackPeaks>;

// Computes overviews in the background, one track at a time, most recently requested project first.
// Results are keyed by (notes, controllers, articulations, tempo map), so mix changes and undo do not re-render.
class PeakStore
{
public:
    explicit PeakStore (const SoundBank&);
    ~PeakStore();
    void request (ProjectPtr); // any thread
    PeaksPtr find (const Project&, const TrackPtr&) const; // nullptr while not ready
    void setCallback (std::function<void (Id track)>); // called on a worker thread when a track is ready
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace bl
