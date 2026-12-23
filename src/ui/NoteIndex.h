// Fast read-only index over a track's sorted note list, supporting range queries that catch long sustained notes.
#pragma once

#include "core/Model.h"

#include <cstddef>
#include <utility>
#include <vector>

namespace bl
{

struct TrackNoteIndex
{
    TrackPtr track;
    std::vector<Tick> prefixMaxEnd; // prefixMaxEnd[i] = max(notes[0..i].end())
    int minPitch = 60;
    int maxPitch = 60;
    std::vector<std::pair<Tick, Tick>> clipSpans; // merged active bar spans [startTick, endTick)

    void rebuild (const Project& project, const TrackPtr& t);

    // Returns [first, last) indices whose time interval [start, end) overlaps [fromTick, toTick).
    // Note: some entries inside [first, last) may end before fromTick if a longer earlier note exists;
    // callers filter by n.end() > fromTick.
    std::pair<std::size_t, std::size_t> candidateRange (Tick fromTick, Tick toTick) const;

    // Exact count of notes with start <= tick.
    std::size_t playedCount (Tick tick) const;

    // Returns true if any note overlaps [tick, tick + 1), and outputs strongest velocity (0 if silent).
    bool isSoundingAt (Tick tick, float* outLevel = nullptr) const;
};

} // namespace bl
