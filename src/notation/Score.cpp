#include "Score.h"
#include "NotationCommon.h"
#include "NoteValues.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bl
{

using notation_internal::describeKey;
using notation_internal::drumInfoForKey;
using notation_internal::makeMetre;
using notation_internal::Metre;
using notation_internal::spellMidi;
using notation_internal::splitIntoValues;
using notation_internal::transposeFifths;

namespace
{

int normalizeFinestDivision (int div)
{
    if (div <= 8) return 8;
    if (div <= 16) return 16;
    if (div <= 32) return 32;
    return 64;
}

int log2DenForStep (int step)
{
    switch (step)
    {
        case 4 * kDiv: return 0;
        case 2 * kDiv: return 1;
        case kDiv:     return 2;
        case kDiv / 2: return 3;
        case kDiv / 4: return 4;
        case kDiv / 8: return 5;
        case kDiv / 16: return 6;
        default:       return 4;
    }
}

bool isLeftOrRightPairName (const std::string& name)
{
    std::string lower;
    lower.reserve (name.size());
    for (unsigned char c : name)
        lower.push_back (static_cast<char> (std::tolower (c)));

    auto contains = [&] (const char* s) { return lower.find (s) != std::string::npos; };
    auto endsWith = [&] (const char* s)
    {
        const std::size_t n = std::char_traits<char>::length (s);
        return lower.size() >= n && lower.compare (lower.size() - n, n, s) == 0;
    };

    if (contains ("left") || contains ("right") || contains ("左手") || contains ("右手"))
        return true;
    if (endsWith (" lh") || endsWith (" rh") || endsWith ("_lh") || endsWith ("_rh")
        || endsWith ("_l") || endsWith ("_r") || endsWith (" l") || endsWith (" r")
        || endsWith ("-l") || endsWith ("-r") || endsWith ("(l)") || endsWith ("(r)"))
        return true;
    return false;
}

int resolveTrackStaves (const Track& track)
{
    if (track.drum)
        return 1;
    if (track.notation.staves == 1 || track.notation.staves == 2)
        return track.notation.staves;
    if (isLeftOrRightPairName (track.name) || track.notes.empty())
        return 1;

    int low = 127;
    int high = 0;
    for (const auto& n : track.notes)
    {
        low = std::min<int> (low, n.pitch);
        high = std::max<int> (high, n.pitch);
    }
    if (track.family == Family::Keys && low < 55 && high > 64)
        return 2;
    if (track.family == Family::Keys && (high - low >= 20) && low < 57 && high > 62)
        return 2;
    return 1;
}

Clef resolveClef (const Track& track, const std::vector<int>& pitches, int staffIdx, int staves)
{
    if (track.drum)
        return Clef::Percussion;
    if (staves == 2)
        return staffIdx == 0 ? Clef::Treble : Clef::Bass;
    if (track.notation.clef != Clef::Auto)
        return track.notation.clef;
    if (pitches.empty())
        return track.family == Family::Bass ? Clef::Bass : Clef::Treble;

    std::vector<int> sorted = pitches;
    std::sort (sorted.begin(), sorted.end());
    const int median = sorted[sorted.size() / 2];
    if (track.family == Family::Bass && track.notation.transpose == 12)
        return Clef::Bass8vb;
    if (track.family == Family::Guitar && track.notation.transpose == 12)
        return Clef::Treble8vb;
    if (median < 55)
        return Clef::Bass;
    return Clef::Treble;
}

struct MeasureSpan : Metre
{
    int number = 1;
    Tick tickStart = 0;
    Tick tickEnd = 0;
    int globalStart = 0; // kDiv units from score start
    bool timeChange = false;
    int fifths = 0;
    bool minor = false;
    bool keyChange = false;
};

struct RawNoteItem
{
    Id id = 0;
    double start = 0.0; // global kDiv units from score start
    double end = 0.0;
    int midi = 60;
    int vel = 64;
    int art = 0;
    std::string artText;
    int staff = 0;
    bool drum = false;
};

struct QuantNote
{
    int qStart = 0;
    int qEnd = 0;
    int midi = 60;
    int vel = 64;
    std::vector<Id> ids;
    std::string artText;
    double performed = 0.0; // sounding length before quantisation
};

struct BeatGrid
{
    int start = 0; // global kDiv
    int end = 0;   // global kDiv
    int actual = 1;
    int normal = 1;
    int step = kDiv / 4;
    int unitLog2Den = 4;
    bool isTuplet = false;
};

int tickToGlobalKDiv (Tick tick, const std::vector<MeasureSpan>& meas)
{
    if (meas.empty())
        return 0;
    if (tick <= meas.front().tickStart)
        return 0;
    if (tick >= meas.back().tickEnd)
        return meas.back().globalStart + meas.back().length;

    auto it = std::upper_bound (meas.begin(), meas.end(), tick,
                                [] (Tick t, const MeasureSpan& m) { return t < m.tickStart; });
    if (it != meas.begin())
        --it;
    const Tick tLen = std::max<Tick> (1, it->tickEnd - it->tickStart);
    const double frac = std::clamp (static_cast<double> (tick - it->tickStart) / static_cast<double> (tLen), 0.0, 1.0);
    return static_cast<int> (std::llround (it->globalStart + frac * it->length));
}

double tickToGlobalKDivFloat (Tick tick, const std::vector<MeasureSpan>& meas)
{
    if (meas.empty())
        return 0.0;
    if (tick <= meas.front().tickStart)
        return 0.0;
    if (tick >= meas.back().tickEnd)
        return static_cast<double> (meas.back().globalStart + meas.back().length);

    auto it = std::upper_bound (meas.begin(), meas.end(), tick,
                                [] (Tick t, const MeasureSpan& m) { return t < m.tickStart; });
    if (it != meas.begin())
        --it;
    const Tick tLen = std::max<Tick> (1, it->tickEnd - it->tickStart);
    const double frac = std::clamp (static_cast<double> (tick - it->tickStart) / static_cast<double> (tLen), 0.0, 1.0);
    return static_cast<double> (it->globalStart) + frac * static_cast<double> (it->length);
}

std::vector<BeatGrid> buildBaseBeats (const std::vector<MeasureSpan>& meas, int gridStep)
{
    std::vector<BeatGrid> out;
    for (const auto& m : meas)
    {
        for (const auto& [b0, b1] : m.beats)
            out.push_back ({ m.globalStart + b0, m.globalStart + b1, 1, 1, gridStep, log2DenForStep (gridStep), false });
    }
    return out;
}

int findBeatIndex (const std::vector<BeatGrid>& beats, double pos, double gridStep, bool snapNearEnd)
{
    if (beats.empty())
        return 0;
    if (pos <= beats.front().start)
        return 0;
    if (pos >= beats.back().end)
        return static_cast<int> (beats.size()) - 1;

    auto it = std::upper_bound (beats.begin(), beats.end(), pos,
                                [] (double p, const BeatGrid& b) { return p < static_cast<double> (b.start); });
    int idx = static_cast<int> (std::distance (beats.begin(), it)) - 1;
    idx = std::clamp (idx, 0, static_cast<int> (beats.size()) - 1);

    if (snapNearEnd && idx + 1 < static_cast<int> (beats.size()))
    {
        if (static_cast<double> (beats[static_cast<std::size_t> (idx)].end) - pos < gridStep * 0.5)
            ++idx;
    }
    return idx;
}

struct TupletCandidate
{
    int actual = 1;
    int normal = 1;
    int step = 0;
    int unitLog2Den = 3;
    double penalty = 0.0;
    int minDistinctSlots = 2;
    int minNonBinarySlots = 1;
};

struct GridEval
{
    double totalErr = 0.0;
    double meanErr = 0.0;
    double maxErr = 0.0;
    int distinctSlots = 0;
    int nonBinarySlots = 0;
};

GridEval evaluateGrid (const std::vector<double>& onsets, int b0, int b1, int step, int binStep)
{
    GridEval ev;
    if (onsets.empty() || step <= 0)
        return ev;

    std::set<int> slots;
    std::set<int> nonBinSlots;
    const int numSlots = std::max (1, (b1 - b0) / step);
    for (double r : onsets)
    {
        const int s = std::clamp (static_cast<int> (std::llround ((r - b0) / step)), 0, numSlots - 1);
        const int q = b0 + s * step;
        const double err = std::abs (q - r);
        ev.totalErr += err;
        ev.maxErr = std::max (ev.maxErr, err);
        slots.insert (s);
        if ((q - b0) % binStep != 0)
            nonBinSlots.insert (s);
    }
    ev.meanErr = ev.totalErr / static_cast<double> (onsets.size());
    ev.distinctSlots = static_cast<int> (slots.size());
    ev.nonBinarySlots = static_cast<int> (nonBinSlots.size());
    return ev;
}

// Evaluates candidate tuplet grids (and half-note triplets across aligned 2-beat spans) for one staff.
std::vector<BeatGrid> chooseStaffBeatGrids (const std::vector<MeasureSpan>& meas,
                                            const std::vector<RawNoteItem>& notes,
                                            int gridStep, bool allowTuplets, bool isDrum)
{
    auto beats = buildBaseBeats (meas, gridStep);
    if (! allowTuplets || isDrum || notes.empty())
        return beats;

    // Assign note onsets to base beats.
    std::vector<std::vector<double>> beatOnsets (beats.size());
    for (const auto& n : notes)
    {
        const int bi = findBeatIndex (beats, n.start, gridStep, true);
        beatOnsets[static_cast<std::size_t> (bi)].push_back (n.start);
    }

    // Deduplicate near-identical onsets (chord voices) when scoring grids so a chord doesn't multiply error artificially.
    auto uniqueOnsets = [] (const std::vector<double>& raw) -> std::vector<double>
    {
        if (raw.empty())
            return {};
        std::vector<double> s = raw;
        std::sort (s.begin(), s.end());
        std::vector<double> out;
        for (double v : s)
        {
            if (out.empty() || v - out.back() > 12.0)
                out.push_back (v);
        }
        return out;
    };

    const double tripPenalty = (gridStep <= 105) ? 45.0 : 58.0;

    // Pass 1: check 2-beat half-note triplets (3 quarter-triplets in 2 quarter beats = 3360 kDiv) inside a measure.
    std::vector<BeatGrid> result;
    std::vector<bool> merged (beats.size(), false);

    // Map beat index -> measure index for preventing cross-bar tuplets.
    std::vector<int> beatMeas (beats.size(), 0);
    std::vector<int> beatInMeas (beats.size(), 0);
    {
        std::size_t idx = 0;
        for (std::size_t m = 0; m < meas.size(); ++m)
        {
            for (std::size_t k = 0; k < meas[m].beats.size(); ++k)
            {
                beatMeas[idx] = static_cast<int> (m);
                beatInMeas[idx] = static_cast<int> (k);
                ++idx;
            }
        }
    }

    for (std::size_t i = 0; i + 1 < beats.size(); ++i)
    {
        if (beatMeas[i] != beatMeas[i + 1])
            continue;
        if (beatInMeas[i] % 2 != 0)
            continue;
        const int b0 = beats[i].start;
        const int b1 = beats[i + 1].end;
        if (b1 - b0 != 2 * kDiv)
            continue;

        std::vector<double> combined = beatOnsets[i];
        combined.insert (combined.end(), beatOnsets[i + 1].begin(), beatOnsets[i + 1].end());
        const auto uniq = uniqueOnsets (combined);
        if (uniq.size() < 2)
            continue;

        const auto binEval = evaluateGrid (uniq, b0, b1, gridStep, gridStep);
        const int step = (2 * kDiv) / 3; // 1120
        const auto tupEval = evaluateGrid (uniq, b0, b1, step, gridStep);
        if (tupEval.distinctSlots >= 2 && tupEval.nonBinarySlots >= 1
            && tupEval.meanErr <= 38.0 && tupEval.maxErr <= 95.0
            && (binEval.totalErr - tupEval.totalErr) > 85.0)
        {
            result.push_back ({ b0, b1, 3, 2, step, 2, true });
            merged[i] = true;
            merged[i + 1] = true;
            ++i;
            continue;
        }
    }

    // Rebuild per-beat result in order (replacing merged pairs).
    std::vector<BeatGrid> finalBeats;
    std::size_t mergedIdx = 0;
    for (std::size_t i = 0; i < beats.size(); ++i)
    {
        if (merged[i])
        {
            if (mergedIdx < result.size() && result[mergedIdx].start == beats[i].start)
            {
                finalBeats.push_back (result[mergedIdx]);
                ++mergedIdx;
            }
            continue;
        }

        BeatGrid g = beats[i];
        const int len = g.end - g.start;
        const auto uniq = uniqueOnsets (beatOnsets[i]);
        if (uniq.size() >= 2)
        {
            std::vector<TupletCandidate> cands;
            if (len == kDiv)
            {
                cands.push_back ({ 3, 2, kDiv / 3, 3, tripPenalty, 2, 1 });       // 560
                cands.push_back ({ 5, 4, kDiv / 5, 4, 108.0, 3, 2 });             // 336
                cands.push_back ({ 6, 4, kDiv / 6, 4, 122.0, 4, 2 });             // 280
                cands.push_back ({ 7, 4, kDiv / 7, 4, 140.0, 4, 2 });             // 240
            }
            else if (len == (3 * kDiv) / 2)
            {
                cands.push_back ({ 2, 3, len / 2, 3, tripPenalty, 2, 1 });        // 1260
                cands.push_back ({ 4, 3, len / 4, 3, 92.0, 3, 2 });               // 630 (four eighths in three eighths)
            }

            if (! cands.empty())
            {
                const auto binEval = evaluateGrid (uniq, g.start, g.end, gridStep, gridStep);
                double bestScore = binEval.totalErr;
                for (const auto& c : cands)
                {
                    if (len % c.actual != 0)
                        continue;
                    const auto ev = evaluateGrid (uniq, g.start, g.end, c.step, gridStep);
                    if (ev.distinctSlots < c.minDistinctSlots || ev.nonBinarySlots < c.minNonBinarySlots)
                        continue;
                    if (ev.meanErr > std::min (48.0, c.step * 0.20) || ev.maxErr > c.step * 0.35)
                        continue;
                    const double score = ev.totalErr + c.penalty;
                    if (score < bestScore)
                    {
                        bestScore = score;
                        g.actual = c.actual;
                        g.normal = c.normal;
                        g.step = c.step;
                        g.unitLog2Den = c.unitLog2Den;
                        g.isTuplet = true;
                    }
                }
            }
        }
        finalBeats.push_back (g);
    }

    return finalBeats;
}

int snapToBeatGrid (double rawPos, const BeatGrid& b, bool isEnd, bool allowBeatEnd)
{
    const int numSlots = std::max (1, (b.end - b.start) / b.step);
    const int maxSlot = (isEnd && allowBeatEnd) ? numSlots : (numSlots - 1);
    const int slot = std::clamp (static_cast<int> (std::llround ((rawPos - b.start) / b.step)), 0, maxSlot);
    return b.start + slot * b.step;
}

// Quantizes raw notes of one staff onto its beat grids, never dropping a note.
std::vector<QuantNote> quantizeStaffNotes (const std::vector<RawNoteItem>& rawNotes,
                                           const std::vector<BeatGrid>& beats,
                                           int gridStep, int totalLen, bool isDrum)
{
    if (rawNotes.empty() || beats.empty())
        return {};

    // Key by (qStart, midi) to merge unisons that land on the exact same quantized onset.
    std::map<std::pair<int, int>, QuantNote> merged;
    for (const auto& n : rawNotes)
    {
        const int biStart = findBeatIndex (beats, n.start, gridStep, true);
        const auto& bStart = beats[static_cast<std::size_t> (biStart)];
        int qStart = snapToBeatGrid (n.start, bStart, false, false);
        qStart = std::clamp (qStart, 0, std::max (0, totalLen - gridStep));

        int qEnd = 0;
        if (isDrum)
        {
            qEnd = std::min (bStart.end, qStart + bStart.step);
            if (qEnd <= qStart)
                qEnd = std::min (totalLen, qStart + gridStep);
        }
        else
        {
            const double clampedEnd = std::min (static_cast<double> (totalLen), std::max (n.end, static_cast<double> (qStart + 1)));
            const int biEnd = findBeatIndex (beats, clampedEnd, gridStep, false);
            const auto& bEnd = beats[static_cast<std::size_t> (biEnd)];
            qEnd = snapToBeatGrid (clampedEnd, bEnd, true, true);
            if (qEnd <= qStart)
                qEnd = std::min (totalLen, qStart + bStart.step);
            if (qEnd <= qStart)
                qEnd = qStart + gridStep;
        }

        const auto key = std::make_pair (qStart, n.midi);
        auto it = merged.find (key);
        if (it == merged.end())
        {
            QuantNote qn;
            qn.qStart = qStart;
            qn.qEnd = qEnd;
            qn.midi = n.midi;
            qn.vel = n.vel;
            qn.ids.push_back (n.id);
            qn.artText = n.artText;
            qn.performed = n.end - n.start;
            merged.emplace (key, std::move (qn));
        }
        else
        {
            it->second.qEnd = std::max (it->second.qEnd, qEnd);
            it->second.vel = std::max (it->second.vel, n.vel);
            it->second.performed = std::max (it->second.performed, n.end - n.start);
            it->second.ids.push_back (n.id);
            if (it->second.artText.empty())
                it->second.artText = n.artText;
        }
    }

    std::vector<QuantNote> out;
    out.reserve (merged.size());
    for (auto& [k, qn] : merged)
        out.push_back (std::move (qn));

    // Trim overlapping same-pitch notes so an earlier note stops cleanly at the next attack of that pitch.
    std::unordered_map<int, std::size_t> lastByPitch;
    for (std::size_t i = 0; i < out.size(); ++i)
    {
        auto it = lastByPitch.find (out[i].midi);
        if (it != lastByPitch.end())
        {
            auto& prev = out[it->second];
            if (prev.qEnd > out[i].qStart)
                prev.qEnd = std::max (prev.qStart + 1, out[i].qStart);
        }
        lastByPitch[out[i].midi] = i;
    }

    return out;
}

// What a hand has been doing on the path that leads to a state.
struct HandMemory
{
    bool used = false;
    double lastTime = 0.0; // onset of its latest notes
    double heldUntil = 0.0; // the position [lo, hi] still counts up to here
    int lo = 60, hi = 60;
};

struct HandState
{
    double cost = 1e18;
    int prevState = -1;
    std::array<HandMemory, 2> hand; // 0 = right (treble staff), 1 = left (bass staff)
};

constexpr int kHandReach = 16; // an octave and two notes: what one hand covers without a change of position

// Cost of printing one note on a staff: ledger lines below A3 in the treble or above E4 in the bass, and a slight
// pull of each hand to its own side of middle C.
double staffCost (int hand, int midi)
{
    if (hand == 0)
        return 1.5 * std::max (0, 57 - midi) + 0.3 * std::max (0, 60 - midi);
    return 1.5 * std::max (0, midi - 64) + 0.3 * std::max (0, midi - 60);
}

double chordSpanCost (int span)
{
    if (span <= 12) return 0.0;
    if (span <= 14) return 3.0;
    if (span <= kHandReach) return 9.0;
    return 40.0 + 10.0 * (span - kHandReach);
}

// Splits the notes of a piano between the hands by dynamic programming over the onsets; the state is the number of
// notes given to the left hand. A figure that lies under one hand stays on one staff: a hand that joins in for single
// notes pays for each entry, and passing a line from hand to hand inside its reach costs extra.
void assignPianoHands (std::vector<RawNoteItem>& items, int gridStep)
{
    if (items.empty())
        return;

    // Group notes by rough quantized onset (for hand assignment only; raw times remain untouched).
    auto slotOf = [&] (std::size_t i) { return std::llround (items[i].start / gridStep); };
    std::vector<std::size_t> order (items.size());
    std::iota (order.begin(), order.end(), std::size_t { 0 });
    std::stable_sort (order.begin(), order.end(), [&] (std::size_t a, std::size_t b)
    {
        const auto qa = slotOf (a);
        const auto qb = slotOf (b);
        return qa != qb ? qa < qb : items[a].midi < items[b].midi;
    });

    struct Group
    {
        double time = 0.0; // quarter notes
        std::vector<std::size_t> notes; // low to high
    };
    std::vector<Group> groups;
    for (std::size_t i = 0; i < order.size(); ++i)
    {
        if (i == 0 || slotOf (order[i]) != slotOf (order[i - 1]))
            groups.push_back ({ items[order[i]].start / kDiv, {} });
        groups.back().notes.push_back (order[i]);
    }

    std::vector<std::vector<HandState>> dp (groups.size());
    for (std::size_t gi = 0; gi < groups.size(); ++gi)
    {
        const auto& grp = groups[gi];
        const int k = static_cast<int> (grp.notes.size());
        auto pitch = [&] (int i) { return items[grp.notes[static_cast<std::size_t> (i)]].midi; };
        dp[gi].resize (static_cast<std::size_t> (k) + 1);
        int widestGap = 0;
        for (int i = 1; i < k; ++i)
            widestGap = std::max (widestGap, pitch (i) - pitch (i - 1));

        for (int s = 0; s <= k; ++s)
        {
            // Right hand takes [s, k), left hand [0, s).
            const std::array<std::pair<int, int>, 2> range { { { s, k }, { 0, s } } };
            double local = 0.0;
            for (int h = 0; h < 2; ++h)
            {
                const auto [from, to] = range[static_cast<std::size_t> (h)];
                if (from >= to)
                    continue;
                local += chordSpanCost (pitch (to - 1) - pitch (from)) + 30.0 * std::max (0, to - from - 5);
                for (int i = from; i < to; ++i)
                    local += staffCost (h, pitch (i));
            }
            if (s > 0 && s < k)
            {
                local += 0.5 * (widestGap - (pitch (s) - pitch (s - 1))); // two hands meet at the widest gap
                if (pitch (k - 1) - pitch (0) <= 12 && k <= 5)
                    local += 1.0; // one hand could take it all
            }

            auto& state = dp[gi][static_cast<std::size_t> (s)];
            const std::size_t prevCount = gi == 0 ? 1 : dp[gi - 1].size();
            for (std::size_t ps = 0; ps < prevCount; ++ps)
            {
                const HandState start { 0.0, -1, {} };
                const HandState& prev = gi == 0 ? start : dp[gi - 1][ps];
                const double prevTime = gi == 0 ? grp.time : groups[gi - 1].time;
                const bool phraseGoesOn = gi > 0 && grp.time - prevTime <= 2.0;
                double cost = prev.cost + local;
                auto hands = prev.hand;

                for (int h = 0; h < 2; ++h)
                {
                    const auto [from, to] = range[static_cast<std::size_t> (h)];
                    if (from >= to)
                        continue;
                    const int lo = pitch (from);
                    const int hi = pitch (to - 1);
                    const auto& own = prev.hand[static_cast<std::size_t> (h)];
                    const auto& other = prev.hand[static_cast<std::size_t> (1 - h)];

                    const bool playedLast = own.used && own.lastTime >= prevTime;
                    if (phraseGoesOn && ! playedLast)
                    {
                        const bool resumes = own.used && grp.time - own.lastTime <= 2.0 && lo >= own.lo - 7 && hi <= own.hi + 7;
                        cost += resumes ? 1.5 : 6.0;
                        const int reach = std::max (hi, other.hi) - std::min (lo, other.lo);
                        if (range[static_cast<std::size_t> (1 - h)].first >= range[static_cast<std::size_t> (1 - h)].second
                            && grp.time - prevTime <= 1.0 && reach <= kHandReach)
                            cost += 4.0;
                    }

                    HandMemory next { true, grp.time, grp.time + 1.0, lo, hi };
                    if (own.used && grp.time <= own.heldUntil)
                    {
                        next.lo = std::min (lo, own.lo);
                        next.hi = std::max (hi, own.hi);
                        const int excess = next.hi - next.lo - kHandReach;
                        if (excess > 0)
                        {
                            cost += 0.5 * std::min (24, excess);
                            if (lo < own.lo)
                                next.hi = std::max (hi, next.lo + kHandReach);
                            else
                                next.lo = std::min (lo, next.hi - kHandReach);
                        }
                    }
                    for (int i = from; i < to; ++i)
                        next.heldUntil = std::max (next.heldUntil, items[grp.notes[static_cast<std::size_t> (i)]].end / kDiv);
                    hands[static_cast<std::size_t> (h)] = next;
                }

                if (cost < state.cost)
                    state = { cost, gi == 0 ? -1 : static_cast<int> (ps), hands };
            }
        }
    }

    const auto& last = dp.back();
    int cur = static_cast<int> (std::min_element (last.begin(), last.end(), [] (const HandState& a, const HandState& b)
    {
        return a.cost < b.cost;
    }) - last.begin());

    for (std::size_t gi = groups.size(); gi-- > 0;)
    {
        const auto& notes = groups[gi].notes;
        for (int i = 0; i < static_cast<int> (notes.size()); ++i)
            items[notes[static_cast<std::size_t> (i)]].staff = i < cur ? 1 : 0;
        cur = dp[gi][static_cast<std::size_t> (cur)].prevState;
    }
}

struct VoiceCluster
{
    int start = 0;
    int end = 0;
    std::vector<QuantNote> notes; // sorted low to high
    double performed = 0.0; // sounding length of its longest note
    bool staccato = false;
    std::string artText;
};

// Instruments that play one line. Overlaps between their notes are legato or a sampler's release, not a second voice.
bool isSingleLine (Family family)
{
    return family == Family::Winds || family == Family::Brass || family == Family::Voice || family == Family::Bowed;
}

// Allocates quantized notes of one staff into 1 or 2 non-overlapping chord streams.
// Never drops a note or moves an onset; when >2 voices collide, inner notes are shortened.
std::array<std::vector<VoiceCluster>, 2> assignVoices (std::vector<QuantNote> notes,
                                                       bool isDrum, bool singleLine, int totalLen)
{
    std::array<std::vector<VoiceCluster>, 2> out;
    if (notes.empty())
        return out;

    if (isDrum)
    {
        std::map<int, std::vector<QuantNote>> upByOnset;
        std::map<int, std::vector<QuantNote>> downByOnset;
        for (const auto& q : notes)
        {
            if (drumInfoForKey (q.midi).voiceDown)
                downByOnset[q.qStart].push_back (q);
            else
                upByOnset[q.qStart].push_back (q);
        }
        auto pack = [] (std::map<int, std::vector<QuantNote>>& src, std::vector<VoiceCluster>& dst)
        {
            for (auto& [pos, vec] : src)
            {
                int end = 0;
                for (const auto& q : vec)
                    end = std::max (end, q.qEnd);
                VoiceCluster vc;
                vc.start = pos;
                vc.end = std::max (pos + 1, end);
                vc.notes = std::move (vec);
                dst.push_back (std::move (vc));
            }
            for (std::size_t i = 0; i + 1 < dst.size(); ++i)
                if (dst[i].end > dst[i + 1].start)
                    dst[i].end = dst[i + 1].start;
        };
        pack (upByOnset, out[0]);
        pack (downByOnset, out[1]);
        return out;
    }

    // A note that is released a 32nd or less after the next onset is played legato; it does not need a second voice.
    std::set<int> onsets;
    for (const auto& q : notes)
        onsets.insert (q.qStart);
    for (auto& q : notes)
    {
        const int lastOnset = *std::prev (onsets.lower_bound (q.qEnd));
        if (lastOnset > q.qStart && q.qEnd - lastOnset <= kDiv / 8)
            q.qEnd = lastOnset;
    }

    // Group by onset.
    std::map<int, std::vector<QuantNote>> byOnset;
    for (const auto& q : notes)
        byOnset[q.qStart].push_back (q);

    auto performedLength = [] (const std::vector<QuantNote>& chord)
    {
        double longest = 0.0;
        for (const auto& q : chord)
            longest = std::max (longest, q.performed);
        return longest;
    };

    if (singleLine)
    {
        for (auto it = byOnset.begin(); it != byOnset.end(); ++it)
        {
            VoiceCluster vc;
            vc.start = it->first;
            for (const auto& q : it->second)
                vc.end = std::max (vc.end, q.qEnd);
            if (const auto next = std::next (it); next != byOnset.end())
                vc.end = std::min (vc.end, next->first);
            vc.notes = std::move (it->second);
            vc.performed = performedLength (vc.notes);
            for (const auto& q : vc.notes)
                if (vc.artText.empty())
                    vc.artText = q.artText;
            out[0].push_back (std::move (vc));
        }
        return out;
    }

    auto pushNoteToVoice = [&] (std::vector<VoiceCluster>& v, const QuantNote& q)
    {
        if (! v.empty() && v.back().start == q.qStart)
        {
            v.back().notes.push_back (q);
            v.back().end = std::min (v.back().end, q.qEnd);
            std::sort (v.back().notes.begin(), v.back().notes.end(),
                       [] (const QuantNote& a, const QuantNote& b) { return a.midi < b.midi; });
            return;
        }
        if (! v.empty() && v.back().end > q.qStart)
            v.back().end = q.qStart;
        VoiceCluster vc;
        vc.start = q.qStart;
        vc.end = std::min (totalLen, std::max (q.qStart + 1, q.qEnd));
        vc.notes.push_back (q);
        v.push_back (std::move (vc));
    };

    auto voiceActiveEnd = [] (const std::vector<VoiceCluster>& v) { return v.empty() ? -1 : v.back().end; };
    auto voicePitch = [] (const std::vector<VoiceCluster>& v)
    {
        if (v.empty() || v.back().notes.empty())
            return 60;
        return v.back().notes.front().midi;
    };

    for (auto& [onset, grp] : byOnset)
    {
        std::sort (grp.begin(), grp.end(), [] (const QuantNote& a, const QuantNote& b) { return a.midi < b.midi; });

        // Fingers leave a chord one after the other. If nothing else starts meanwhile it is still one chord.
        const auto [firstEnd, lastEnd] = std::minmax_element (grp.begin(), grp.end(),
            [] (const QuantNote& a, const QuantNote& b) { return a.qEnd < b.qEnd; });
        const auto following = onsets.upper_bound (onset);
        if (lastEnd->qEnd - firstEnd->qEnd <= kDiv / 2 && (following == onsets.end() || *following >= lastEnd->qEnd))
        {
            const int end = lastEnd->qEnd;
            for (auto& q : grp)
                q.qEnd = end;
        }

        // Check if distinct end times exist at this onset.
        std::map<int, std::vector<QuantNote>> byEnd;
        for (const auto& q : grp)
            byEnd[q.qEnd].push_back (q);

        const bool v0Busy = voiceActiveEnd (out[0]) > onset;
        const bool v1Busy = voiceActiveEnd (out[1]) > onset;

        if (! v0Busy && ! v1Busy)
        {
            if (byEnd.size() == 1)
            {
                VoiceCluster vc;
                vc.start = onset;
                vc.end = std::min (totalLen, std::max (onset + 1, grp.front().qEnd));
                vc.notes = std::move (grp);
                out[0].push_back (std::move (vc));
            }
            else
            {
                // Split into two voices: highest pitch end-group -> v0, rest -> v1 (shortening middle end-groups to v1's max or v0's min).
                int hiEnd = grp.back().qEnd;
                std::vector<QuantNote> v0Notes, v1Notes;
                for (const auto& q : grp)
                {
                    if (q.qEnd == hiEnd)
                        v0Notes.push_back (q);
                    else
                        v1Notes.push_back (q);
                }
                // Keep lower pitches in v1 (swap if v1 ended up strictly above v0).
                if (! v1Notes.empty() && ! v0Notes.empty() && v1Notes.back().midi > v0Notes.front().midi)
                    std::swap (v0Notes, v1Notes);

                auto addCluster = [&] (std::vector<VoiceCluster>& dst, std::vector<QuantNote>& src)
                {
                    if (src.empty()) return;
                    int end = src.front().qEnd;
                    for (const auto& q : src)
                        end = std::min (end, q.qEnd);
                    VoiceCluster vc;
                    vc.start = onset;
                    vc.end = std::min (totalLen, std::max (onset + 1, end));
                    vc.notes = std::move (src);
                    dst.push_back (std::move (vc));
                };
                addCluster (out[0], v0Notes);
                addCluster (out[1], v1Notes);
            }
            continue;
        }

        if (v0Busy && ! v1Busy)
        {
            // Place new onset in whichever voice preserves pitch order cleanly (v0 upper, v1 lower).
            const int v0Low = out[0].back().notes.front().midi;
            if (grp.front().midi > v0Low && grp.size() == byEnd.begin()->second.size())
            {
                // New note is higher than active v0 note: move old v0 cluster to v1 and start new on v0.
                out[1].push_back (std::move (out[0].back()));
                out[0].pop_back();
                VoiceCluster vc;
                vc.start = onset;
                vc.end = std::min (totalLen, std::max (onset + 1, grp.front().qEnd));
                vc.notes = std::move (grp);
                out[0].push_back (std::move (vc));
            }
            else
            {
                for (const auto& q : grp)
                    pushNoteToVoice (out[1], q);
            }
            continue;
        }

        if (! v0Busy && v1Busy)
        {
            for (const auto& q : grp)
                pushNoteToVoice (out[0], q);
            continue;
        }

        // Both voices active: shorten the voice carrying the inner note (closer to the incoming pitch, preserving extremes).
        const int midPitch = (grp.front().midi + grp.back().midi) / 2;
        const int p0 = voicePitch (out[0]);
        const int p1 = voicePitch (out[1]);
        int target = 0;
        if (midPitch <= p1)
            target = 1;
        else if (midPitch >= p0)
            target = 0;
        else
            target = (out[0].back().end <= out[1].back().end) ? 0 : 1;

        out[static_cast<std::size_t> (target)].back().end = onset;
        for (const auto& q : grp)
            pushNoteToVoice (out[static_cast<std::size_t> (target)], q);
    }

    // Ensure strict non-overlap inside each voice.
    for (int v = 0; v < 2; ++v)
    {
        auto& vec = out[static_cast<std::size_t> (v)];
        for (std::size_t i = 0; i + 1 < vec.size(); ++i)
        {
            if (vec[i].end > vec[i + 1].start)
                vec[i].end = vec[i + 1].start;
        }
        for (auto& vc : vec)
        {
            vc.performed = performedLength (vc.notes);
            for (const auto& q : vc.notes)
                if (vc.artText.empty() && ! q.artText.empty())
                    vc.artText = q.artText;
        }
    }

    return out;
}

// Slots [from, to) of a tuplet as (first slot, number of slots) of each written value.
std::vector<std::pair<int, int>> splitTupletSlots (int from, int to, bool isRest, int unitLog2Den)
{
    std::vector<std::pair<int, int>> out;
    while (from < to)
    {
        int take = 1;
        if (to - from >= 4 && from % 4 == 0 && unitLog2Den >= 2)
            take = 4;
        else if (to - from >= 2 && (from % 2 == 0 || ! isRest) && unitLog2Den >= 1)
            take = 2;
        out.emplace_back (from, take);
        from += take;
    }
    return out;
}

// Counts the symbols that a note or rest over [from, to) needs, in score positions. Rests shorter than a 16th count
// twice: they are what makes a performance unreadable on paper.
int countSymbols (int from, int to, bool isRest, const std::vector<MeasureSpan>& spans, const std::vector<BeatGrid>& beats)
{
    int count = 0;
    auto add = [&] (int a, int b, const MeasureSpan& m)
    {
        for (const auto& v : splitIntoValues (a, b, m, isRest))
            count += isRest && v.dur < kDiv / 4 ? 2 : 1;
    };
    auto m = std::upper_bound (spans.begin(), spans.end(), from, [] (int p, const MeasureSpan& s) { return p < s.globalStart; });
    if (m != spans.begin())
        --m;
    for (; m != spans.end() && m->globalStart < to; ++m)
    {
        const int m0 = m->globalStart;
        const int end = std::min (to, m0 + m->length);
        int cur = std::max (from, m0);
        auto b = std::upper_bound (beats.begin(), beats.end(), cur, [] (int p, const BeatGrid& g) { return p < g.end; });
        for (; b != beats.end() && b->start < end; ++b)
        {
            const bool covered = cur <= b->start && end >= b->end;
            if (! b->isTuplet || covered)
                continue;
            add (cur - m0, b->start - m0, *m);
            const int s0 = (std::max (cur, b->start) - b->start) / b->step;
            const int s1 = (std::min (end, b->end) - b->start + b->step - 1) / b->step;
            count += static_cast<int> (splitTupletSlots (s0, s1, isRest, b->unitLog2Den).size());
            cur = b->end;
        }
        add (cur - m0, end - m0, *m);
    }
    return count;
}

// Decides how long each note is written when it stops before the next one. A note may be lengthened only inside the
// beat in which it ends and only to a single untied value; a note that needs a tie anyway may only close the gap to
// the next onset, or lose a stray 32nd. What remains is a rest. Staccato says that such a single note is held much
// longer on paper than it sounds.
void closeVoiceGaps (std::vector<VoiceCluster>& voice, const std::vector<MeasureSpan>& spans,
                     const std::vector<BeatGrid>& beats, int gridStep)
{
    if (voice.empty() || spans.empty() || beats.empty())
        return;

    const int scoreEnd = spans.back().globalStart + spans.back().length;
    for (std::size_t i = 0; i < voice.size(); ++i)
    {
        auto& cur = voice[i];
        const int next = i + 1 < voice.size() ? voice[i + 1].start : scoreEnd;
        if (cur.end >= next)
            continue;

        const auto& beat = beats[static_cast<std::size_t> (findBeatIndex (beats, cur.end - 1, gridStep, false))];
        const int limit = std::min (next, beat.end);
        const int toNext = next - cur.start;
        const int ownSymbols = countSymbols (cur.start, cur.end, false, spans, beats);
        const auto m = std::prev (std::upper_bound (spans.begin(), spans.end(), cur.end - 1,
                                                    [] (int p, const MeasureSpan& s) { return p < s.globalStart; }));
        const int restEnd = std::min (next, m->globalStart + m->length);

        auto isLong = [&] (int end) { return end - cur.start >= 1.5 * cur.performed; };
        int bestEnd = cur.end;
        int bestCost = ownSymbols + countSymbols (cur.end, restEnd, true, spans, beats);
        for (int slot = (cur.end - beat.start) / beat.step + 1; beat.start + slot * beat.step <= limit; ++slot)
        {
            const int end = beat.start + slot * beat.step;
            const int added = end - cur.end;
            const int symbols = countSymbols (cur.start, end, false, spans, beats);
            const bool closes = end == next && added <= std::max (kDiv / 4, toNext / 4);
            const bool rounds = added <= std::max (kDiv / 8, (cur.end - cur.start) / 4);
            bool allowed = false;
            if (symbols == 1)
                allowed = closes || rounds || (end == limit && toNext <= kDiv);
            else if (symbols < ownSymbols)
                allowed = closes || rounds;
            else if (symbols == ownSymbols)
                allowed = closes || added <= kDiv / 8;
            if (! allowed)
                continue;
            if (closes)
            {
                bestEnd = end;
                break;
            }
            const int cost = symbols + countSymbols (end, restEnd, true, spans, beats) + (isLong (end) ? 1 : 0);
            if (cost < bestCost)
            {
                bestCost = cost;
                bestEnd = end;
            }
        }

        if (bestEnd > cur.end)
        {
            cur.end = bestEnd;
            cur.staccato = isLong (bestEnd) && countSymbols (cur.start, bestEnd, false, spans, beats) == 1;
        }
    }
}

// The length of a drum hit means nothing, so each is written up to the next hit of its voice or the end of the beat, as
// far as one untied value reaches.
void setDrumValues (std::vector<VoiceCluster>& voice, const std::vector<MeasureSpan>& spans,
                    const std::vector<BeatGrid>& beats, int gridStep)
{
    for (std::size_t i = 0; i < voice.size(); ++i)
    {
        auto& cur = voice[i];
        const auto& beat = beats[static_cast<std::size_t> (findBeatIndex (beats, cur.start, gridStep, false))];
        cur.end = i + 1 < voice.size() ? std::min (beat.end, voice[i + 1].start) : beat.end;
        while (cur.end - cur.start > gridStep && countSymbols (cur.start, cur.end, false, spans, beats) > 1)
            cur.end -= gridStep;
    }
}

ScoreVoice buildScoreVoiceForMeasure (const std::vector<VoiceCluster>& voice,
                                      const MeasureSpan& meas,
                                      const std::vector<BeatGrid>& staffBeats,
                                      int partTranspose, int writtenFifths, bool isDrum,
                                      std::string& lastArtText,
                                      std::map<std::pair<const VoiceCluster*, int>, std::pair<int, Spelled>>& clusterSpellCache)
{
    ScoreVoice sv;
    const int m0 = meas.globalStart;
    const int m1 = meas.globalStart + meas.length;

    // Gather clusters overlapping [m0, m1).
    std::vector<const VoiceCluster*> inMeas;
    for (const auto& vc : voice)
        if (vc.start < m1 && vc.end > m0)
            inMeas.push_back (&vc);

    if (inMeas.empty())
    {
        ScoreEvent ev;
        ev.pos = 0;
        ev.dur = meas.length;
        ev.log2den = 0;
        ev.measureRest = true;
        sv.events.push_back (std::move (ev));
        return sv;
    }

    // Neighbouring pitch for the direction of chromatic motion. Repetitions are skipped, so that a repeated note keeps
    // its spelling.
    auto findNeighborMidi = [&] (int clusterIdx, bool next) -> int
    {
        const int own = inMeas[static_cast<std::size_t> (clusterIdx)]->notes.back().midi;
        for (int i = clusterIdx + (next ? 1 : -1); i >= 0 && i < static_cast<int> (inMeas.size()); i += next ? 1 : -1)
            if (const int midi = inMeas[static_cast<std::size_t> (i)]->notes.back().midi; midi != own)
                return midi + partTranspose;
        return -1;
    };

    auto makePitches = [&] (const VoiceCluster& vc, int ci, bool tieStop, bool tieStart)
    {
        std::vector<ScorePitch> pitches;
        pitches.reserve (vc.notes.size());
        const int prevW = findNeighborMidi (ci, false);
        const int nextW = findNeighborMidi (ci, true);
        for (const auto& qn : vc.notes)
        {
            ScorePitch sp;
            if (isDrum)
            {
                const auto info = drumInfoForKey (qn.midi);
                const auto step = std::string ("CDEFGAB").find (info.step);
                sp.spelled = { step < 7 ? static_cast<int> (step) : 0, 0, info.octave, qn.midi };
            }
            else
            {
                const auto cacheKey = std::make_pair (&vc, qn.midi);
                auto cit = clusterSpellCache.find (cacheKey);
                if (cit != clusterSpellCache.end() && cit->second.first == writtenFifths)
                {
                    sp.spelled = cit->second.second;
                }
                else
                {
                    const int written = std::clamp (qn.midi + partTranspose, 0, 127);
                    sp.spelled = spellMidi (written, writtenFifths, meas.minor, prevW, nextW);
                    sp.spelled.midi = qn.midi;
                    clusterSpellCache[cacheKey] = { writtenFifths, sp.spelled };
                }
            }
            sp.tieStop = tieStop;
            sp.tieStart = tieStart;
            sp.notes = qn.ids;
            pitches.push_back (std::move (sp));
        }
        return pitches;
    };

    auto emitBinarySpan = [&] (int gA, int gB, const VoiceCluster* vc, int ci)
    {
        const int locA = gA - m0;
        const int locB = gB - m0;
        if (locB <= locA)
            return;
        const auto pieces = splitIntoValues (locA, locB, meas, vc == nullptr);
        int pos = locA;
        for (std::size_t pi = 0; pi < pieces.size(); ++pi)
        {
            ScoreEvent ev;
            ev.pos = pos;
            ev.dur = pieces[pi].dur;
            ev.log2den = pieces[pi].log2den;
            ev.dots = pieces[pi].dots;
            if (vc != nullptr)
            {
                const bool head = (vc->start >= m0 && gA == vc->start && pi == 0);
                const bool tail = (vc->end <= m1 && gB == vc->end && pi + 1 == pieces.size());
                ev.pitches = makePitches (*vc, ci, ! head, ! tail);
                if (head)
                {
                    ev.staccato = vc->staccato;
                    if (! vc->artText.empty() && vc->artText != lastArtText)
                    {
                        ev.text = vc->artText;
                        lastArtText = vc->artText;
                    }
                }
                int maxVel = 0;
                for (const auto& q : vc->notes)
                    maxVel = std::max (maxVel, q.vel);
                ev.velocity = maxVel;
            }
            sv.events.push_back (std::move (ev));
            pos += pieces[pi].dur;
        }
    };

    auto emitTupletBeat = [&] (const BeatGrid& b)
    {
        struct SlotItem
        {
            const VoiceCluster* vc = nullptr;
            int ci = -1;
            bool tieStop = false;
            bool tieStart = false;
        };
        const int nSlots = std::max (1, (b.end - b.start) / b.step);
        std::vector<SlotItem> slots (static_cast<std::size_t> (nSlots));

        for (std::size_t ci = 0; ci < inMeas.size(); ++ci)
        {
            const auto* vc = inMeas[ci];
            if (vc->end <= b.start || vc->start >= b.end)
                continue;
            const int s0 = std::clamp ((std::max (vc->start, b.start) - b.start) / b.step, 0, nSlots - 1);
            const int s1 = std::clamp ((std::min (vc->end, b.end) - b.start + b.step - 1) / b.step, s0 + 1, nSlots);
            for (int s = s0; s < s1; ++s)
            {
                slots[static_cast<std::size_t> (s)] = {
                    vc,
                    static_cast<int> (ci),
                    (s > s0) || (vc->start < b.start + s * b.step),
                    (s + 1 < s1) || (vc->end > b.start + (s + 1) * b.step)
                };
            }
        }

        // Join adjacent slots of the same rest or note into tuplet values.
        std::vector<std::pair<int, int>> runs; // (first slot, number of slots)
        for (int s = 0; s < nSlots;)
        {
            const auto* vc = slots[static_cast<std::size_t> (s)].vc;
            int end = s + 1;
            while (end < nSlots && slots[static_cast<std::size_t> (end)].vc == vc)
                ++end;
            for (const auto& run : splitTupletSlots (s, end, vc == nullptr, b.unitLog2Den))
                runs.push_back (run);
            s = end;
        }

        for (std::size_t ri = 0; ri < runs.size(); ++ri)
        {
            const int s0 = runs[ri].first;
            const int take = runs[ri].second;
            const auto& item = slots[static_cast<std::size_t> (s0)];
            int log2Shift = 0;
            if (take == 2) log2Shift = 1;
            else if (take == 4) log2Shift = 2;

            ScoreEvent ev;
            ev.pos = (b.start + s0 * b.step) - m0;
            ev.dur = take * b.step;
            ev.log2den = std::max (0, b.unitLog2Den - log2Shift);
            ev.tuplet = Tuplet { b.actual, b.normal, ri == 0, ri + 1 == runs.size(), b.unitLog2Den };

            if (item.vc != nullptr)
            {
                const bool tieStop = item.tieStop;
                const bool tieStart = slots[static_cast<std::size_t> (s0 + take - 1)].tieStart;
                const bool head = ! tieStop;
                ev.pitches = makePitches (*item.vc, item.ci, tieStop, tieStart);
                if (head)
                {
                    ev.staccato = item.vc->staccato;
                    if (! item.vc->artText.empty() && item.vc->artText != lastArtText)
                    {
                        ev.text = item.vc->artText;
                        lastArtText = item.vc->artText;
                    }
                }
                int maxVel = 0;
                for (const auto& q : item.vc->notes)
                    maxVel = std::max (maxVel, q.vel);
                ev.velocity = maxVel;
            }
            sv.events.push_back (std::move (ev));
        }
    };

    // Walk binary stretches and tuplet beats in measure order so tuplet beats stay cleanly self-contained. A voice that
    // only holds or rests through a tuplet of the other voice keeps its plain values.
    auto movesInside = [&] (const BeatGrid& b)
    {
        return std::any_of (inMeas.begin(), inMeas.end(), [&] (const VoiceCluster* vc)
        {
            return (vc->start > b.start && vc->start < b.end) || (vc->end > b.start && vc->end < b.end);
        });
    };
    std::vector<const BeatGrid*> tupletBeats;
    for (const auto& b : staffBeats)
        if (b.isTuplet && b.start >= m0 && b.end <= m1 && movesInside (b))
            tupletBeats.push_back (&b);

    auto emitClusterRange = [&] (int rangeA, int rangeB)
    {
        int cur = rangeA;
        for (std::size_t ci = 0; ci < inMeas.size(); ++ci)
        {
            const auto* vc = inMeas[ci];
            if (vc->end <= rangeA || vc->start >= rangeB)
                continue;
            const int a = std::max (vc->start, rangeA);
            const int b = std::min (vc->end, rangeB);
            if (a > cur)
                emitBinarySpan (cur, a, nullptr, -1);
            emitBinarySpan (a, b, vc, static_cast<int> (ci));
            cur = b;
        }
        if (cur < rangeB)
            emitBinarySpan (cur, rangeB, nullptr, -1);
    };

    int cur = m0;
    for (const auto* tb : tupletBeats)
    {
        if (tb->start > cur)
            emitClusterRange (cur, tb->start);
        emitTupletBeat (*tb);
        cur = tb->end;
    }
    if (cur < m1)
        emitClusterRange (cur, m1);

    return sv;
}

} // namespace

Score buildScore (const Project& project, const ScoreOptions& opts)
{
    Score score;
    score.title = opts.title.empty() ? project.title : opts.title;
    score.subtitle = opts.subtitle.empty() ? project.subtitle : opts.subtitle;
    score.composer = opts.composer.empty() ? project.composer : opts.composer;
    score.arranger = project.arranger;

    // Select tracks in requested or project order.
    std::vector<TrackPtr> selected;
    if (opts.tracks.empty())
    {
        for (const auto& t : project.tracks)
            if (t->notation.include)
                selected.push_back (t);
    }
    else
    {
        for (Id tid : opts.tracks)
            if (auto t = project.findTrack (tid))
                selected.push_back (t);
    }

    TimeMap tm (project);
    const int fromBar = std::max (1, opts.fromBar);
    int toBar = opts.toBar;
    if (toBar < 0)
    {
        int lastNoteBar = fromBar;
        for (const auto& t : selected)
        {
            for (const auto& n : t->notes)
            {
                if (n.end() <= tm.barStart (fromBar))
                    continue;
                const int bar = tm.barAt (std::max (n.start, n.end() - 1));
                lastNoteBar = std::max (lastNoteBar, bar);
            }
        }
        toBar = lastNoteBar;
    }
    toBar = std::max (fromBar, toBar);

    const Tick rangeStart = tm.barStart (fromBar);
    const Tick rangeEnd = tm.barStart (toBar) + tm.barLength (toBar);

    // Key signature source: project keySigs if provided, otherwise one global estimate (no invented modulations).
    std::vector<KeySigEvent> keys = project.keySigs;
    if (keys.empty())
    {
        const auto est = estimateKey (project, rangeStart, rangeEnd);
        keys.push_back ({ 0, est.fifths, est.minor });
    }
    std::stable_sort (keys.begin(), keys.end(),
                      [] (const KeySigEvent& a, const KeySigEvent& b) { return a.tick < b.tick; });

    auto keyAt = [&] (Tick t) -> std::pair<int, bool>
    {
        std::pair<int, bool> active { keys.front().fifths, keys.front().minor };
        for (const auto& k : keys)
        {
            if (k.tick <= t)
                active = { std::clamp (k.fifths, -7, 7), k.minor };
            else
                break;
        }
        return active;
    };

    // Build MeasureSpan list and ScoreMeasure metadata.
    std::vector<MeasureSpan> spans;
    spans.reserve (static_cast<std::size_t> (toBar - fromBar + 1));
    score.measures.reserve (static_cast<std::size_t> (toBar - fromBar + 1));

    int globalPos = 0;
    int prevNum = -1, prevDen = -1;
    int prevFifths = 999;
    bool prevMinor = false;
    std::string printedTempo;

    for (int bar = fromBar; bar <= toBar; ++bar)
    {
        const Tick bStart = tm.barStart (bar);
        const Tick bLen = tm.barLength (bar);
        const Tick bEnd = bStart + bLen;
        const auto sig = tm.timeSigAt (bStart);
        const int num = std::max (1, sig.num);
        const int den = std::max (1, sig.den);
        const int measLen = std::max (1, static_cast<int> (std::llround (static_cast<double> (num) * 4.0 * kDiv / den)));
        const auto [fifths, minor] = keyAt (bStart);

        MeasureSpan ms;
        static_cast<Metre&> (ms) = makeMetre (num, den, measLen);
        ms.number = bar;
        ms.tickStart = bStart;
        ms.tickEnd = bEnd;
        ms.globalStart = globalPos;
        ms.timeChange = (bar == fromBar) || (num != prevNum || den != prevDen);
        ms.fifths = fifths;
        ms.minor = minor;
        ms.keyChange = (bar > fromBar) && (fifths != prevFifths || minor != prevMinor);
        spans.push_back (ms);

        ScoreMeasure sm;
        sm.number = bar;
        sm.start = bStart;
        sm.length = measLen;
        sm.num = num;
        sm.den = den;
        sm.timeChange = ms.timeChange;
        sm.fifths = fifths;
        sm.minor = minor;
        sm.keyChange = ms.keyChange;

        if (bar == fromBar)
        {
            sm.tempo = tm.bpmAt (bStart);
        }
        else
        {
            for (const auto& te : project.tempos)
                if (te.tick >= bStart && te.tick < bEnd)
                    sm.tempo = te.bpm;
            // A change too small to show in the printed number would only repeat it.
            if (sm.tempo && notation_internal::formatTempoValue (*sm.tempo) == printedTempo)
                sm.tempo.reset();
        }
        if (sm.tempo)
            printedTempo = notation_internal::formatTempoValue (*sm.tempo);
        for (const auto& mk : project.markers)
            if (mk.tick >= bStart && mk.tick < bEnd && ! mk.text.empty())
                sm.markers.push_back (mk.text);

        score.measures.push_back (std::move (sm));
        globalPos += measLen;
        prevNum = num;
        prevDen = den;
        prevFifths = fifths;
        prevMinor = minor;
    }

    const int totalLen = globalPos;
    const int finestDiv = normalizeFinestDivision (opts.finestDivision);
    const int gridStep = (4 * kDiv) / finestDiv;

    // Optional chord symbols estimated over the whole range.
    if (opts.chordSymbols && ! selected.empty())
    {
        const auto chords = estimateChords (project, rangeStart, rangeEnd);
        for (const auto& ch : chords)
        {
            if (ch.name.empty() || ch.name == "N.C.")
                continue;
            const int g = tickToGlobalKDiv (ch.start, spans);
            if (g < 0 || g >= totalLen)
                continue;
            for (std::size_t mi = 0; mi < spans.size(); ++mi)
            {
                if (g >= spans[mi].globalStart && g < spans[mi].globalStart + spans[mi].length)
                {
                    const int locPos = ((g - spans[mi].globalStart) / (kDiv / 2)) * (kDiv / 2);
                    score.measures[mi].chords.emplace_back (locPos, ch.name);
                    break;
                }
            }
        }
    }

    // Build each part.
    score.parts.reserve (selected.size());
    for (const auto& track : selected)
    {
        ScorePart part;
        part.track = track->id;
        part.name = track->name;
        part.shortName = track->notation.shortName;
        part.family = track->family;
        part.program = track->arts.empty() ? 0 : track->arts.front().midiProgram;
        part.drum = track->drum;
        part.staves = resolveTrackStaves (*track);
        part.transpose = track->drum ? 0 : track->notation.transpose;

        // Collect raw notes overlapping the selected bar range.
        std::vector<RawNoteItem> rawItems;
        const bool multiArt = track->arts.size() > 1;
        for (const auto& n : track->notes)
        {
            if (n.start >= rangeEnd)
                break;
            if (n.end() <= rangeStart)
                continue;
            const Tick cStart = std::max (n.start, rangeStart);
            const Tick cEnd = std::min (n.end(), rangeEnd);
            if (cEnd <= cStart)
                continue;
            RawNoteItem item;
            item.id = n.id;
            item.start = tickToGlobalKDivFloat (cStart, spans);
            item.end = tickToGlobalKDivFloat (cEnd, spans);
            item.midi = n.pitch;
            item.vel = n.vel;
            item.art = n.art;
            if (multiArt && n.art < track->arts.size())
                item.artText = track->arts[n.art].name;
            item.staff = 0;
            item.drum = track->drum;
            rawItems.push_back (std::move (item));
        }

        if (part.staves == 2 && ! part.drum)
            assignPianoHands (rawItems, gridStep);

        std::array<std::vector<RawNoteItem>, 2> staffRaw;
        for (auto& item : rawItems)
            staffRaw[static_cast<std::size_t> (std::clamp (item.staff, 0, part.staves - 1))].push_back (std::move (item));

        std::vector<Clef> staffClefs (static_cast<std::size_t> (part.staves), Clef::Treble);
        std::vector<std::vector<BeatGrid>> staffBeats (static_cast<std::size_t> (part.staves));
        std::vector<std::array<std::vector<VoiceCluster>, 2>> staffVoices (static_cast<std::size_t> (part.staves));

        for (int s = 0; s < part.staves; ++s)
        {
            const auto su = static_cast<std::size_t> (s);
            std::vector<int> pitches;
            pitches.reserve (staffRaw[su].size());
            for (const auto& item : staffRaw[su])
                pitches.push_back (item.midi);
            staffClefs[su] = resolveClef (*track, pitches, s, part.staves);

            staffBeats[su] = chooseStaffBeatGrids (spans, staffRaw[su], gridStep, opts.tuplets, part.drum);
            auto quantized = quantizeStaffNotes (staffRaw[su], staffBeats[su], gridStep, totalLen, part.drum);
            staffVoices[su] = assignVoices (std::move (quantized), part.drum, isSingleLine (part.family), totalLen);
            for (auto& voice : staffVoices[su])
            {
                if (part.drum)
                    setDrumValues (voice, spans, staffBeats[su], gridStep);
                else
                    closeVoiceGaps (voice, spans, staffBeats[su], gridStep);
            }
        }

        // Convert continuous voice clusters into per-measure ScoreStaffMeasure vectors.
        part.measures.resize (spans.size());
        std::string lastArtText;
        std::array<std::array<std::map<std::pair<const VoiceCluster*, int>, std::pair<int, Spelled>>, 2>, 2> spellCache;
        for (std::size_t mi = 0; mi < spans.size(); ++mi)
        {
            const auto& ms = spans[mi];
            const int writtenFifths = (part.transpose == 0 || part.drum) ? ms.fifths : transposeFifths (ms.fifths, part.transpose);
            part.measures[mi].resize (static_cast<std::size_t> (part.staves));

            for (int s = 0; s < part.staves; ++s)
            {
                const auto su = static_cast<std::size_t> (s);
                ScoreStaffMeasure ssm;
                ssm.clef = staffClefs[su];

                auto sounds = [&] (std::size_t v)
                {
                    return std::any_of (staffVoices[su][v].begin(), staffVoices[su][v].end(), [&] (const VoiceCluster& vc)
                    {
                        return vc.start < ms.globalStart + ms.length && vc.end > ms.globalStart;
                    });
                };
                for (std::size_t v = 0; v < 2; ++v)
                {
                    // Drums never tie over a bar line, so a bar with low drums only can drop the empty upper voice.
                    if (v == 0 ? part.drum && ! sounds (0) && sounds (1) : ! sounds (1))
                        continue;
                    ssm.voices.push_back (buildScoreVoiceForMeasure (
                        staffVoices[su][v], ms, staffBeats[su], part.transpose, writtenFifths, part.drum, lastArtText,
                        spellCache[su][v]));
                }
                part.measures[mi][su] = std::move (ssm);
            }
        }

        score.parts.push_back (std::move (part));
    }

    return score;
}

std::vector<ScoreAttack> scoreAttacks (const Score& score)
{
    std::vector<ScoreAttack> out;
    using TieKey = std::tuple<int, int, int, int>; // part, staff, voice, midi
    std::map<TieKey, std::deque<std::size_t>> openTies;

    for (int pi = 0; pi < static_cast<int> (score.parts.size()); ++pi)
    {
        const auto& part = score.parts[static_cast<std::size_t> (pi)];
        for (int mi = 0; mi < static_cast<int> (part.measures.size()); ++mi)
        {
            const auto& staves = part.measures[static_cast<std::size_t> (mi)];
            for (int si = 0; si < static_cast<int> (staves.size()); ++si)
            {
                const auto& sm = staves[static_cast<std::size_t> (si)];
                for (int vi = 0; vi < static_cast<int> (sm.voices.size()); ++vi)
                {
                    const auto& voice = sm.voices[static_cast<std::size_t> (vi)];
                    for (const auto& ev : voice.events)
                    {
                        for (const auto& sp : ev.pitches)
                        {
                            const TieKey key { pi, si, vi, sp.spelled.midi };
                            auto& queue = openTies[key];
                            if (sp.tieStop && ! queue.empty())
                            {
                                const std::size_t idx = queue.front();
                                out[idx].length += ev.dur;
                                for (Id id : sp.notes)
                                {
                                    if (std::find (out[idx].notes.begin(), out[idx].notes.end(), id) == out[idx].notes.end())
                                        out[idx].notes.push_back (id);
                                }
                                if (! sp.tieStart)
                                    queue.pop_front();
                            }
                            else
                            {
                                const std::size_t idx = out.size();
                                out.push_back ({ pi, mi, ev.pos, sp.spelled.midi, ev.dur, sp.notes });
                                if (sp.tieStart)
                                    queue.push_back (idx);
                            }
                        }
                    }
                }
            }
        }
    }

    std::sort (out.begin(), out.end(), [] (const ScoreAttack& a, const ScoreAttack& b)
    {
        if (a.part != b.part) return a.part < b.part;
        if (a.measure != b.measure) return a.measure < b.measure;
        if (a.pos != b.pos) return a.pos < b.pos;
        return a.midi < b.midi;
    });
    return out;
}

} // namespace bl
