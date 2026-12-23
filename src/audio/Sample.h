// Audio files in memory.
#pragma once

#include "core/ProjectEditor.h" // EditError

#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace bl
{

struct SampleData
{
    std::vector<float> left;
    std::vector<float> right; // empty = mono
    double rate = 44100.0;
    std::int64_t loopStart = -1; // frames, -1 = none; from the WAV smpl chunk if present
    std::int64_t loopEnd = -1; // inclusive
    int rootKey = -1; // MIDI unity note from the smpl chunk, -1 = unknown

    std::int64_t frames() const { return static_cast<std::int64_t> (left.size()); }
    std::size_t bytes() const { return (left.size() + right.size()) * sizeof (float); }
};

using SamplePtr = std::shared_ptr<const SampleData>;

// WAV, AIFF, FLAC, Ogg Vorbis, MP3 and NCW (Kontakt's compressed wave). Throws EditError naming the file.
// maxSeconds > 0 decodes only the beginning (used while scanning folders).
SamplePtr loadSample (const std::filesystem::path&, double maxSeconds = 0.0);

// NCW decoder: 512-frame blocks, delta or plain, 1..32 bits, integer or float, mono or stereo (incl. mid/side blocks).
SamplePtr decodeNcw (std::span<const std::uint8_t> bytes, double maxSeconds = 0.0);

// Thread-safe cache of fully decoded files, shared by all instruments. Entries stay alive while someone holds them;
// unreferenced ones are dropped, oldest first, once the total exceeds the limit.
class SampleCache
{
public:
    static SampleCache& instance();
    SamplePtr get (const std::filesystem::path&);
    void setLimitBytes (std::size_t);
    std::size_t usedBytes() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
    SampleCache();
};

struct PitchEstimate
{
    double midi = 0.0; // fractional MIDI pitch, 69 = 440 Hz
    double confidence = 0.0; // 0..1; below 0.5 the value is not trustworthy
};
// Analyses up to `window` seconds after the attack. Works from about 25 Hz to 5 kHz.
PitchEstimate estimatePitch (const SampleData&, double window = 0.26);

// First frame where the short-time level reaches `fraction` of the peak of the first 0.3 s.
std::int64_t findOnset (const SampleData&, double fraction = 0.2);

} // namespace bl
