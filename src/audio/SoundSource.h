// Things that make sound. One SoundSource plays one articulation of one track; it is driven from the audio thread.
#pragma once

#include "InstrumentDef.h"

namespace bl
{

class SoundSource
{
public:
    virtual ~SoundSource() = default;

    virtual void prepare (double sampleRate, int maxBlock) = 0; // not on the audio thread; may allocate

    // ---- audio thread: no allocation, no locks, no file access
    // `handle` identifies the note for the matching noteOff; `ordinal` counts earlier notes of the same pitch in the
    // track, so that round robins and random variation are the same in playback and export, wherever playback starts.
    virtual void noteOn (std::uint32_t handle, int pitch, int velocity, std::uint32_t ordinal) = 0;
    virtual void noteOff (std::uint32_t handle) = 0;
    virtual void control (int kind, int value) = 0; // ControlEvent kinds
    virtual void allNotesOff() = 0; // lets releases ring
    virtual void reset() = 0; // silence now, controllers back to defaults
    virtual void render (float* left, float* right, int frames) = 0; // ADDS to the buffers
    virtual bool active() const = 0; // still sounding

    // How many seconds before the beat this note has to be started (see Region::lead). 0 for most sounds.
    virtual double leadSeconds (int pitch, int velocity, std::uint32_t ordinal) const { return 0.0; }
};

// Plays an InstrumentDef. All samples are loaded when it is constructed (call it from a worker thread); files that fail
// to load are skipped and reported in warnings().
//
// * 64 voices; when full, steals the quietest releasing voice, then the oldest.
// * Pitch: 4-point Hermite interpolation, or band-limited 2:1 halves for ratios above 2 to avoid aliasing.
// * Controllers: volume 7 and expression 11 (squared), pan 10, sustain 64, modulation 1 (gentle vibrato, 5.5 Hz, up to
//   35 cents), pitch bend (range from RPN 0, default 2 semitones), all sound off 120, all notes off 123.
// * Everything is smoothed: no clicks on note-off, voice stealing, volume or bend changes.
class SamplerSource : public SoundSource
{
public:
    explicit SamplerSource (InstrumentPtr);
    ~SamplerSource() override;

    void prepare (double sampleRate, int maxBlock) override;
    void noteOn (std::uint32_t handle, int pitch, int velocity, std::uint32_t ordinal) override;
    void noteOff (std::uint32_t handle) override;
    void control (int kind, int value) override;
    void allNotesOff() override;
    void reset() override;
    void render (float* left, float* right, int frames) override;
    bool active() const override;
    double leadSeconds (int pitch, int velocity, std::uint32_t ordinal) const override;

    const std::vector<std::string>& warnings() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace bl
