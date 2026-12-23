// Reads instruments from a locally installed Kong Audio "ChineeKONG" folder (Kontakt edition: .nki patches next to
// "<patch> Samples" folders with .ncw files). Nothing is copied; samples are read in place.
//
// File naming, on which the mapping relies: "<take>-NN.ncw" with NN = 01, 02, ... is a chromatic run upwards, and
// "<take>.ncw" without a number is one semitone below -01. A folder contains several takes ("01VibLeg1-2011M1",
// "01VibLeg2-2011M1", ...): dynamics, alternates or legato transitions. The root pitch of a take is therefore found by
// fitting the detected pitches of all its files to that line, which also corrects single misdetections.
#pragma once

#include "InstrumentDef.h"

#include "core/ProjectFile.h"

namespace bl
{

struct KongTake
{
    std::string name; // file name stem without the number
    std::vector<std::string> files; // index 0 = unnumbered file if present
    std::vector<int> steps; // semitone offsets of `files` (the NN; 0 for the unnumbered one)
    double root = 0.0; // MIDI pitch of step 0 (integer value after the fit)
    std::vector<float> cents; // measured deviation per file, 0 where the detection disagreed with the fit
    double agreement = 0.0; // share of files whose detected pitch matches the fit within 50 cents
    // Medians over the take, used to choose takes and to align them:
    double seconds = 0.0; // length
    double peakDb = 0.0;
    double rmsDb = 0.0; // of the first 0.5 s after the attack
    double attackMs = 0.0; // file start -> 20 % of the peak
    double slideCents = 0.0; // pitch at 0.35 s minus pitch at 0.06 s; large for legato transitions and glides
};

struct KongPatch
{
    std::string id; // "PiPa/11BrightSus", "kong/gu/da gu": folder path without the "Chinee " prefix and " Samples" suffix
    std::vector<KongTake> takes;
};

class KongLibrary
{
public:
    explicit KongLibrary (std::filesystem::path root); // the folder that contains "Chinee PiPa", ...

    static bool looksValid (const std::filesystem::path& root);
    std::vector<std::string> patchIds() const; // all folders with .ncw files
    KongPatch analyse (const std::string& patchId) const; // reads the beginnings of all files; seconds on a hard disk

    // Builds a playable instrument from chosen takes. `takes` empty = automatic: takes with agreement >= 0.6 and
    // |slideCents| < 60, similar in length to the longest one; louder and softer takes become velocity layers, equally
    // loud ones round robins (at most 4). Levels are normalised per file so that the keyboard is even.
    // For percussion (no usable pitch) every file gets its own key from C2 (36) upwards.
    InstrumentPtr build (const KongPatch&, const Json& preset) const;

private:
    std::filesystem::path root_;
};

Json kongPatchToJson (const KongPatch&);
KongPatch kongPatchFromJson (const Json&);

} // namespace bl
