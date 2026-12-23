// Compact text form of notes for agents and the command line. One note or chord per line:
//
//   17:2.5 E5 0.5 v96            bar:beat  pitch  length-in-beats  velocity
//   17:3 A3+C4+E4 1 v80 @轮指     chord; @articulation name (or index)
//   18:1 G5 1/3                  fractions are fine; velocity defaults to 96
//   # comment, blank lines are ignored
//
// Beats are the time signature's denominator units, counted from 1, exactly as BarBeat.
#pragma once

#include "Model.h"
#include "TimeMap.h"

namespace bl
{

struct NoteTextOptions
{
    bool withIds = false; // appends "#id" to each line; chords are then not merged
    bool mergeChords = true;
    std::size_t maxLines = 2000; // further notes are replaced by a final "# ... N more" line
};

std::string formatNotes (const Project&, const Track&, Tick from, Tick to, const NoteTextOptions& = {});

// Throws EditError naming the line number and the problem. Positions snap to the nearest tick. Ids stay 0.
std::vector<Note> parseNotes (const Project&, const Track&, const std::string& text);

} // namespace bl
