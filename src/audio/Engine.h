// Live playback through the sound card.
#pragma once

#include "MixGraph.h"
#include "Playback.h"

#include <juce_audio_devices/juce_audio_devices.h>

namespace bl
{

// * setProject: players are built on worker threads. Tracks whose pointer did not change are kept as they are; mix-only
//   changes apply within one block; note edits keep the running sources (TrackPlayer::update).
// * Stops by itself 2 s after the last note unless looping, then calls onStopped.
// * previewNote uses the track's own sound; it works while stopped and while playing.
class Engine : public Playback, private juce::AudioIODeviceCallback
{
public:
    explicit Engine (const SoundBank&);
    ~Engine() override;

    // Opens the default output (WASAPI shared, low latency if possible). Returns an error text or empty.
    juce::String openDefaultDevice();
    juce::AudioDeviceManager& deviceManager() { return devices_; }
    // Attaches the engine callback to the current device on deviceManager() (used by tests with a fake device).
    void attachAudioCallback() { devices_.addAudioCallback (this); }

    void setProject (ProjectPtr) override;
    bool loading() const override;
    std::vector<std::pair<Id, std::string>> warnings() const override;
    void play() override;
    void stop() override;
    bool playing() const override;
    void seek (Tick) override;
    double positionTicks() const override;
    void setLoop (std::optional<std::pair<Tick, Tick>>) override;
    std::optional<std::pair<Tick, Tick>> loop() const override;
    void setMetronome (bool) override;
    bool metronome() const override;
    void previewNote (Id track, int art, int pitch, int velocity, double seconds) override;
    void previewSound (const SoundRef&, int pitch, int velocity, double seconds) override;
    Levels readLevels (Id track) override;
    Levels readMaster() override;
    double cpuLoad() const override;

private:
    void audioDeviceIOCallbackWithContext (const float* const*, int, float* const*, int, int,
                                           const juce::AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart (juce::AudioIODevice*) override;
    void audioDeviceStopped() override;

    struct Impl;
    std::unique_ptr<Impl> impl_;
    juce::AudioDeviceManager devices_;
};

} // namespace bl
