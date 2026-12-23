// Musical analysis used by agents, by the notation code and by the UI's status texts.
#pragma once

#include "Model.h"
#include "TimeMap.h"

namespace bl
{

struct KeyEstimate
{
    int fifths = 0;
    bool minor = false;
    double confidence = 0.0; // 0..1, margin over the second best key
};
// Krumhansl-Schmuckler on duration-weighted pitch classes; drums are ignored.
KeyEstimate estimateKey (const Project&, Tick from, Tick to);
std::string keyName (int fifths, bool minor); // "A minor"
std::string keyNameZh (int fifths, bool minor); // "a小调 (1=C)"

struct ChordSpan
{
    Tick start = 0;
    Tick end = 0;
    std::string name; // "Am", "E7", "Fmaj7", "N.C."
};
// One chord per half bar (merged when equal), template matching weighted by duration, bass gets extra weight.
std::vector<ChordSpan> estimateChords (const Project&, Tick from, Tick to);

struct TrackStats
{
    Id track = 0;
    int notes = 0;
    int low = 0, high = 0; // pitches, 0/0 if empty
    int maxPolyphony = 0;
    double notesPerBar = 0.0; // over bars that contain notes
    std::vector<std::pair<int, int>> activeBars; // inclusive ranges
};
TrackStats trackStats (const Project&, const Track&, Tick from, Tick to);

} // namespace bl
