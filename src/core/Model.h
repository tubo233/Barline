// The project model. Plain value types without any UI or audio dependency.
//
// Snapshots are immutable: the application passes ProjectPtr around, and an edit builds a new Project that shares
// every untouched Track with the old one. Undo is therefore a pointer swap, and "did this track change?" is a pointer
// comparison. Never const_cast a snapshot.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bl
{

using Tick = std::int64_t;
using Id = std::uint32_t; // unique inside one project, never reused, 0 = invalid

inline constexpr int kDefaultPpq = 960;

struct Note
{
    Id id = 0;
    Tick start = 0;
    Tick dur = 0; // > 0
    std::uint8_t pitch = 60; // MIDI pitch, 60 = C4
    std::uint8_t vel = 96; // 1..127
    std::uint8_t offVel = 64;
    std::uint8_t art = 0; // index into Track::arts

    Tick end() const { return start + dur; }
    bool operator== (const Note&) const = default;
};

// kind: 0..127 = MIDI controller number, kPitchBend (value -8192..8191), kPressure (0..127)
struct ControlEvent
{
    static constexpr int kPitchBend = 128;
    static constexpr int kPressure = 129;

    Tick tick = 0;
    std::int16_t kind = 0;
    std::int16_t value = 0;
    std::uint8_t art = 0;

    bool operator== (const ControlEvent&) const = default;
};

// Which sound plays. `library` names a provider, `preset` a sound inside it. Examples:
//   {"sf2:default", "0:73"}          bank:program inside the bundled SoundFont
//   {"sf2:C:/x/My.sf2", "128:0"}     another SoundFont file (bank 128 = drums)
//   {"kong", "pipa-bright"}          Kong Audio folder library, id from resources/kong/presets.json
//   {"pack", "violins/0"}            downloaded sound pack: pack id / index of the articulation
//   {"user", "<instrument id>"}      WAV/SFZ instrument added by the user
// An empty library means "no sound assigned"; the track then renders silence.
struct SoundRef
{
    std::string library;
    std::string preset;

    bool empty() const { return library.empty(); }
    bool operator== (const SoundRef&) const = default;
};

// One way of playing the track's instrument (sustain, pizzicato, tremolo...). Every track has at least one; notes
// refer to it by index. A MIDI track that switches programs or channels is imported with one entry per combination.
struct Articulation
{
    std::string name;
    SoundRef sound;
    int midiProgram = 0; // 0..127, kept for MIDI export
    int midiBank = 0; // CC0 * 128 + CC32
    int midiChannel = -1; // 0..15 as imported, -1 = assign on export

    bool operator== (const Articulation&) const = default;
};

struct Mix
{
    float gainDb = 0.0f; // -60 (silent) .. +12
    float pan = 0.0f; // -1 left .. +1 right
    float reverb = 0.12f; // 0..1 send level
    bool mute = false;
    bool solo = false;

    bool operator== (const Mix&) const = default;
};

enum class Clef : std::uint8_t { Auto, Treble, Bass, Alto, Tenor, Treble8va, Treble8vb, Bass8vb, Percussion };

// How the track is written down. None of this affects sound.
struct NotationHints
{
    Clef clef = Clef::Auto;
    int staves = 0; // 0 = auto, 1, or 2 (piano)
    int transpose = 0; // written pitch = sounding pitch + transpose (horn in F: 7)
    bool include = true;
    std::string shortName;

    bool operator== (const NotationHints&) const = default;
};

// Families used for colouring and ordering lanes. Stored as strings in files: winds plucked bowed keys drums
// brass strings guitar bass synth voice other
enum class Family : std::uint8_t { Winds, Bowed, Keys, Plucked, Drums, Brass, Strings, Guitar, Bass, Synth, Voice, Other };

struct Track
{
    Id id = 0;
    std::string name; // UTF-8
    Family family = Family::Other;
    std::uint32_t color = 0; // 0xRRGGBB, 0 = derive from family
    bool drum = false; // pitches are percussion keys, not tones
    std::vector<Articulation> arts; // size >= 1
    std::vector<Note> notes; // sorted by (start, pitch, id)
    std::vector<ControlEvent> controls; // sorted by tick, stable
    Mix mix;
    NotationHints notation;
    int laneHeight = 0; // px, 0 = automatic

    bool operator== (const Track&) const = default;
};

using TrackPtr = std::shared_ptr<const Track>;

struct TempoEvent
{
    Tick tick = 0;
    double bpm = 120.0; // quarter notes per minute
    bool operator== (const TempoEvent&) const = default;
};

struct TimeSigEvent
{
    Tick tick = 0;
    int num = 4;
    int den = 4;
    bool operator== (const TimeSigEvent&) const = default;
};

struct KeySigEvent
{
    Tick tick = 0;
    int fifths = 0; // -7..7
    bool minor = false;
    bool operator== (const KeySigEvent&) const = default;
};

struct Marker
{
    Id id = 0;
    Tick tick = 0;
    std::string text;
    bool operator== (const Marker&) const = default;
};

struct Project
{
    std::string title;
    std::string subtitle;
    std::string composer;
    std::string arranger;
    int ppq = kDefaultPpq; // taken from the first imported MIDI file so that import/export is lossless
    std::vector<TempoEvent> tempos { TempoEvent {} }; // sorted, first at tick 0
    std::vector<TimeSigEvent> timeSigs { TimeSigEvent {} }; // sorted, first at tick 0, each on a bar line
    std::vector<KeySigEvent> keySigs; // sorted; empty = unknown, notation then estimates it
    std::vector<Marker> markers; // sorted by tick
    std::vector<TrackPtr> tracks; // display order
    float masterGainDb = 0.0f;
    Id nextId = 1;

    Tick endTick() const; // last note end over all tracks, 0 if empty
    int trackIndex (Id) const; // -1 if missing
    TrackPtr findTrack (Id) const; // nullptr if missing
    std::size_t noteCount() const;
};

using ProjectPtr = std::shared_ptr<const Project>;

// Deep comparison (tracks compared by value). Used by tests and by draft merging.
bool sameContent (const Project&, const Project&);

const char* familyName (Family);
Family familyFromName (const std::string&); // unknown -> Other
std::uint32_t familyColor (Family); // 0xRRGGBB
std::uint32_t trackColor (const Project&, int trackIndex); // explicit colour, or a family shade that varies inside the family

// "C4", "F#3", "Bb5" (60 = C4). parsePitch accepts # b, unicode accidentals, any case; nullopt if malformed or out of 0..127.
std::string pitchName (int pitch, bool preferFlats = false);
std::optional<int> parsePitch (const std::string&);

} // namespace bl
