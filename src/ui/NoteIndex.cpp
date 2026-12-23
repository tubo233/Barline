#include "NoteIndex.h"
#include "core/TimeMap.h"

#include <algorithm>
#include <cmath>

namespace bl
{

void TrackNoteIndex::rebuild (const Project& project, const TrackPtr& t)
{
    track = t;
    prefixMaxEnd.clear();
    clipSpans.clear();
    minPitch = 60;
    maxPitch = 60;

    if (! t || t->notes.empty())
        return;

    const auto& notes = t->notes;
    prefixMaxEnd.resize (notes.size());
    Tick runningMax = 0;
    int lo = 127;
    int hi = 0;
    for (std::size_t i = 0; i < notes.size(); ++i)
    {
        runningMax = std::max (runningMax, notes[i].end());
        prefixMaxEnd[i] = runningMax;
        lo = std::min (lo, static_cast<int> (notes[i].pitch));
        hi = std::max (hi, static_cast<int> (notes[i].pitch));
    }
    minPitch = lo;
    maxPitch = hi;

    // Cluster notes by bar into visual clips, merging contiguous active bars.
    TimeMap tm (project);
    int curStartBar = -1;
    int curEndBar = -1;
    for (const auto& n : notes)
    {
        const int b0 = tm.barAt (n.start);
        const int b1 = tm.barAt (std::max (n.start, n.end() - 1));
        if (curStartBar < 0)
        {
            curStartBar = b0;
            curEndBar = b1;
        }
        else if (b0 <= curEndBar + 1)
        {
            curEndBar = std::max (curEndBar, b1);
        }
        else
        {
            clipSpans.emplace_back (tm.barStart (curStartBar), tm.barStart (curEndBar + 1));
            curStartBar = b0;
            curEndBar = b1;
        }
    }
    if (curStartBar >= 0)
        clipSpans.emplace_back (tm.barStart (curStartBar), tm.barStart (curEndBar + 1));
}

std::pair<std::size_t, std::size_t> TrackNoteIndex::candidateRange (Tick fromTick, Tick toTick) const
{
    if (! track || track->notes.empty() || toTick <= fromTick)
        return { 0, 0 };

    const auto& notes = track->notes;
    const auto firstIt = std::upper_bound (prefixMaxEnd.begin(), prefixMaxEnd.end(), fromTick);
    const std::size_t first = static_cast<std::size_t> (firstIt - prefixMaxEnd.begin());
    if (first >= notes.size())
        return { 0, 0 };

    const auto lastIt = std::lower_bound (notes.begin() + static_cast<std::ptrdiff_t> (first), notes.end(), toTick,
                                          [] (const Note& n, Tick t) { return n.start < t; });
    const std::size_t last = static_cast<std::size_t> (lastIt - notes.begin());
    return { first, last };
}

std::size_t TrackNoteIndex::playedCount (Tick tick) const
{
    if (! track || track->notes.empty())
        return 0;
    const auto it = std::upper_bound (track->notes.begin(), track->notes.end(), tick,
                                      [] (Tick t, const Note& n) { return t < n.start; });
    return static_cast<std::size_t> (it - track->notes.begin());
}

bool TrackNoteIndex::isSoundingAt (Tick tick, float* outLevel) const
{
    const auto [first, last] = candidateRange (tick, tick + 1);
    bool sounding = false;
    float best = 0.0f;
    for (std::size_t i = first; i < last; ++i)
    {
        const auto& n = track->notes[i];
        if (n.start <= tick && n.end() > tick)
        {
            sounding = true;
            if (outLevel != nullptr)
            {
                const double progress = static_cast<double> (tick - n.start)
                                        / static_cast<double> (std::max<Tick> (1, n.dur));
                const float env = track->drum
                    ? static_cast<float> (std::exp (-progress * 4.5))
                    : static_cast<float> (0.45 + 0.55 * std::exp (-progress * 1.8));
                const float amp = (static_cast<float> (n.vel) / 127.0f) * env;
                best = std::max (best, amp);
            }
            else
            {
                return true;
            }
        }
    }
    if (outLevel != nullptr)
        *outLevel = best;
    return sounding;
}

} // namespace bl
