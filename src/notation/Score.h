// From performed notes to written music. The Score is notation-neutral: MusicXML (staff) and jianpu are both made of it.
#pragma once

#include "core/Analysis.h"
#include "core/Model.h"
#include "core/TimeMap.h"

namespace bl
{

inline constexpr int kDiv = 1680; // score units per quarter note: divisible by 64th notes, triplets, quintuplets, septuplets

struct ScoreOptions
{
    std::vector<Id> tracks; // empty = all tracks with notation.include, in project order
    int fromBar = 1;
    int toBar = -1; // -1 = last bar with notes
    int finestDivision = 32; // shortest written note value: 8, 16, 32 or 64
    bool tuplets = true; // triplets, quintuplets, sextuplets, septuplets
    bool chordSymbols = false;
    // Overrides; empty = from the project
    std::string title, subtitle, composer;
};

struct Spelled // written pitch
{
    int step = 0; // 0 = C .. 6 = B
    int alter = 0; // -2..2
    int octave = 4; // scientific, C4 = middle C
    int midi = 60; // sounding pitch (before transposition)
};

struct ScorePitch
{
    Spelled spelled;
    bool tieStart = false, tieStop = false;
    std::vector<Id> notes; // project notes written by this head (more than one after unison merging)
};

struct Tuplet { int actual = 1, normal = 1; bool start = false, stop = false; int unit = 0; }; // actual notes in the time of normal; unit = log2 denominator of the written value

struct ScoreEvent
{
    int pos = 0; // kDiv units from the start of the measure
    int dur = 0; // sounding length in kDiv units (after tuplet scaling)
    int log2den = 2; // written value: 0 whole, 1 half, 2 quarter, 3 eighth, ... 6 = 64th
    int dots = 0;
    std::vector<ScorePitch> pitches; // empty = rest, sorted low to high
    std::optional<Tuplet> tuplet;
    bool measureRest = false;
    bool staccato = false; // sounded much shorter than written
    std::string text; // articulation name, printed where it changes
    int velocity = 0; // loudest note, for dynamics
};

struct ScoreVoice { std::vector<ScoreEvent> events; }; // fill the measure completely, rests included

struct ScoreStaffMeasure
{
    Clef clef = Clef::Treble;
    std::vector<ScoreVoice> voices; // 1 or 2; [0] = stems up when there are two
};

struct ScorePart
{
    Id track = 0;
    std::string name, shortName;
    Family family = Family::Other;
    int program = 0;
    bool drum = false;
    int staves = 1;
    int transpose = 0; // semitones, written = sounding + transpose; spelling already includes it
    std::vector<std::vector<ScoreStaffMeasure>> measures; // [measure][staff]
};

struct ScoreMeasure
{
    int number = 1; // bar number in the project
    Tick start = 0;
    int length = 4 * kDiv; // kDiv units
    int num = 4, den = 4;
    bool timeChange = false; // also true for the first measure
    int fifths = 0;
    bool minor = false;
    bool keyChange = false;
    std::optional<double> tempo; // printed at this measure
    std::vector<std::string> markers;
    std::vector<std::pair<int, std::string>> chords; // position in kDiv units, symbol
};

struct Score
{
    std::string title, subtitle, composer, arranger;
    std::vector<ScoreMeasure> measures;
    std::vector<ScorePart> parts;
};

// Quantisation and notation rules
// * Per beat and staff, chooses between the binary grid and tuplets by the total onset error, with a penalty for
//   complexity; a note is never dropped or moved by more than half a grid step.
// * A note that ends shortly before the next onset of its voice is written up to that onset (threshold: 1/16 note or 25 %
//   of the gap to the next onset, whichever is larger), so that performed gaps do not become rests. Lengthening stays
//   inside the beat in which the note ends and stops at a single value without ties; the remainder is written as rests.
//   Notes that need a tie anyway are only closed up to the next onset, never with an additional symbol.
// * Staccato marks a lengthened single note whose written value is at least 1.5 times its sounding length.
// * Simultaneous notes form chords. When lengths or onsets overlap irreconcilably, two voices are used; more than two
//   voices are reduced by shortening the inner notes (onsets always stay). An overlap of a 32nd or less is legato: the
//   earlier note is cut at the next onset. Winds, brass, voices and bowed instruments always have one voice.
// * Two staves (piano): hands are split by a moving split point that follows pitch gaps and continuity, not at a fixed C4.
//   A figure within the reach of one hand (an octave and two notes) and in one register stays on one staff.
//   A track that is already one of a left/right pair stays on one staff.
// * Written values follow the metre and use as few symbols as it allows. Within a beat, 16th-8th-16th and dotted 8th +
//   16th stay whole; from a beat on, long values are written as one (3 beats = dotted half, 3.5 = dotted half + 8th).
//   Nothing crosses the middle of a 4/4 bar except those values and the syncopation quarter-half-quarter; other notes
//   are tied at the middle or at beats. Rests: a half rest on beats 1 and 3 of 4/4, whole beats in compound time.
// * Key: the project's key signatures, otherwise estimateKey over the whole range (no invented modulations).
//   Spelling follows the key and, for accidentals, the direction of motion and the prevailing harmony (G# in A minor).
// * Pitches are kept exactly: the multiset of (onset, pitch) of the score equals that of the quantised notes. Drums map
//   keys to staff positions and heads in the renderers.
Score buildScore (const Project&, const ScoreOptions&);

// One entry per written attack (ties merged), for checking and for playback highlighting.
struct ScoreAttack { int part; int measure; int pos; int midi; int length; std::vector<Id> notes; };
std::vector<ScoreAttack> scoreAttacks (const Score&);

// MusicXML 4.0 partwise, readable by MuseScore, Finale, Sibelius, Dorico. Note elements carry id="n<part>-<index>".
std::string toMusicXml (const Score&);

} // namespace bl
