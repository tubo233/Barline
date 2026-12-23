// A sampled instrument as plain data: regions that map keys and velocities to audio files. SFZ files, folders of WAV
// files and Kong Audio folders are all converted to this form; one playback engine (SamplerSource) renders it.
#pragma once

#include "Sample.h"

namespace bl
{

// SFZ semantics. FromFile is what SFZ prescribes when loop_mode is not given: continuous if the audio file contains loop
// points, otherwise no loop.
enum class LoopMode : std::uint8_t { None, OneShot, Continuous, Sustain, FromFile };

struct Region
{
    std::filesystem::path file;
    int loKey = 0, hiKey = 127;
    int loVel = 1, hiVel = 127;
    double rootKey = 60.0; // pitch of the recording, fractional: includes its deviation from equal temperament
    double keyTrack = 100.0; // cents per key; 0 for drums that ignore the key
    int rrIndex = 0, rrCount = 1; // round robin position inside the group of alternatives
    double loRand = 0.0, hiRand = 1.0;

    float gainDb = 0.0f;
    float pan = 0.0f; // -1..1
    float velTrack = 1.0f; // 0 = velocity does not change the level, 1 = full (amplitude = (vel/127)^2)

    std::int64_t start = 0; // first frame to play
    std::int64_t end = -1; // last frame, -1 = whole file
    // Frames between `start` and the perceived attack (breath, bow noise). The player starts the region this much
    // earlier so that the attack lands on the beat.
    std::int64_t lead = 0;

    float delay = 0.0f, attack = 0.0f, hold = 0.0f, decay = 0.0f, sustain = 1.0f, release = 0.05f; // seconds, sustain 0..1

    LoopMode loop = LoopMode::None;
    std::int64_t loopStart = -1, loopEnd = -1; // -1 = take the file's own loop points

    int group = 0; // for choking
    int offBy = 0; // stops when a region of this group starts; 0 = never

    // SFZ filter (lowpass/highpass), 0 = off
    float cutoff = 0.0f;
    float resonanceDb = 0.0f;
    bool highpass = false;
    bool releaseTrigger = false; // plays on note-off
};

struct InstrumentDef
{
    std::string name;
    int lowKey = 0, highKey = 127; // playable range
    bool percussive = false; // keys are drums; the piano roll shows names instead of pitches
    std::vector<std::pair<int, std::string>> keyNames; // for percussion
    std::vector<Region> regions;
    std::vector<std::string> warnings; // unsupported opcodes, missing files: shown to the user, not fatal
};

using InstrumentPtr = std::shared_ptr<const InstrumentDef>;

// SFZ v1 plus the common v2/ARIA opcodes: <control> default_path/note_offset/octave_offset/#define/#include, <global>,
// <master>, <group>, <region>; sample (incl. *silence, backslashes, spaces), key/lokey/hikey as numbers or names,
// pitch_keycenter (incl. "sample"), lovel/hivel, seq_length/seq_position, lorand/hirand, tune/pitch, transpose,
// pitch_keytrack, volume, amplitude, pan, amp_veltrack, offset, end, loop_mode/loop_start/loop_end,
// ampeg_*, group/off_by, trigger (attack, release, first), cutoff/resonance/fil_type,
// sw_* keyswitches (only the default articulation is imported), lo/hi CC conditions (evaluated at default CC values).
// Unknown opcodes are collected in warnings once each. Throws EditError only if nothing playable remains.
InstrumentPtr parseSfz (const std::filesystem::path&);

// One or more audio files, or a folder (recursive). Pitch comes from the smpl chunk, else from a note name or MIDI
// number in the file name ("Violin_C#4_ff.wav", "060.wav"), else from estimatePitch. Files that share a pitch become
// velocity layers when their names contain dynamics (pp p mp mf f ff, v1..vN), otherwise round robins. The keyboard is
// filled between neighbours. With percussive = true (or when no pitch can be determined for most files) files are laid
// out chromatically from C2 (36) and named after their files.
InstrumentPtr instrumentFromFiles (const std::vector<std::filesystem::path>&, std::optional<bool> percussive = {});

} // namespace bl
