#include "Analysis.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <vector>

namespace bl
{

namespace
{

constexpr std::array<double, 12> kMajorProfile { {
    6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88
} };
constexpr std::array<double, 12> kMinorProfile { {
    6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17
} };

// Indexed by tonic pitch class (C=0 .. B=11).
constexpr std::array<int, 12> kMajorFifths { {
    0, -5, 2, -3, 4, -1, 6, 1, -4, 3, -2, 5
} };

constexpr std::array<const char*, 15> kMajorKeyNames { {
    "Cb", "Gb", "Db", "Ab", "Eb", "Bb", "F", "C", "G", "D", "A", "E", "B", "F#", "C#"
} };
constexpr std::array<const char*, 15> kMinorKeyNames { {
    "Ab", "Eb", "Bb", "F", "C", "G", "D", "A", "E", "B", "F#", "C#", "G#", "D#", "A#"
} };

double pearson (const std::array<double, 12>& x, const std::array<double, 12>& profile, int root)
{
    double meanX = 0.0;
    double meanY = 0.0;
    for (int i = 0; i < 12; ++i)
    {
        meanX += x[static_cast<std::size_t> (i)];
        meanY += profile[static_cast<std::size_t> (i)];
    }
    meanX /= 12.0;
    meanY /= 12.0;

    double num = 0.0;
    double denX = 0.0;
    double denY = 0.0;
    for (int i = 0; i < 12; ++i)
    {
        const double dx = x[static_cast<std::size_t> ((i + root) % 12)] - meanX;
        const double dy = profile[static_cast<std::size_t> (i)] - meanY;
        num += dx * dy;
        denX += dx * dx;
        denY += dy * dy;
    }
    const double den = std::sqrt (denX * denY);
    return den > 0.0 ? num / den : 0.0;
}

struct ChordTemplate
{
    const char* suffix;
    std::array<int, 4> intervals;
    int count;
    double penalty;
};

constexpr std::array<ChordTemplate, 10> kChords { {
    { "",     { 0, 4, 7, 0 },  3, 0.00 }, // maj
    { "m",    { 0, 3, 7, 0 },  3, 0.00 }, // min
    { "7",    { 0, 4, 7, 10 }, 4, 0.04 },
    { "maj7", { 0, 4, 7, 11 }, 4, 0.04 },
    { "m7",   { 0, 3, 7, 10 }, 4, 0.04 },
    { "dim",  { 0, 3, 6, 0 },  3, 0.02 },
    { "aug",  { 0, 4, 8, 0 },  3, 0.02 },
    { "sus4", { 0, 5, 7, 0 },  3, 0.02 },
    { "sus2", { 0, 2, 7, 0 },  3, 0.02 },
    { "5",    { 0, 7, 0, 0 },  2, 0.03 }, // power chord
} };

std::string rootPitchClassName (int pc, bool preferFlats)
{
    static constexpr const char* sharps[12] { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    static constexpr const char* flats[12] { "C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B" };
    const int idx = ((pc % 12) + 12) % 12;
    return (preferFlats ? flats : sharps)[idx];
}

} // namespace

KeyEstimate estimateKey (const Project& project, Tick from, Tick to)
{
    if (to <= from)
        return {};

    std::array<double, 12> weights {};
    double total = 0.0;
    for (const auto& tp : project.tracks)
    {
        if (tp->drum)
            continue;
        for (const auto& n : tp->notes)
        {
            if (n.start >= to)
                break;
            const Tick overlap = std::min (n.end(), to) - std::max (n.start, from);
            if (overlap > 0)
            {
                const double w = static_cast<double> (overlap);
                weights[static_cast<std::size_t> (n.pitch % 12)] += w;
                total += w;
            }
        }
    }

    if (total <= 0.0)
        return {};

    double bestR = -2.0;
    double secondR = -2.0;
    int bestRoot = 0;
    bool bestMinor = false;

    auto consider = [&] (double r, int root, bool minor)
    {
        if (r > bestR)
        {
            secondR = bestR;
            bestR = r;
            bestRoot = root;
            bestMinor = minor;
        }
        else if (r > secondR)
        {
            secondR = r;
        }
    };

    for (int root = 0; root < 12; ++root)
    {
        consider (pearson (weights, kMajorProfile, root), root, false);
        consider (pearson (weights, kMinorProfile, root), root, true);
    }

    const int relMajor = bestMinor ? (bestRoot + 3) % 12 : bestRoot;
    const int fifths = kMajorFifths[static_cast<std::size_t> (relMajor)];
    const double confidence = bestR <= 0.0 ? 0.0 : std::clamp (bestR - std::max (0.0, secondR), 0.0, 1.0);
    return { fifths, bestMinor, confidence };
}

std::string keyName (int fifths, bool minor)
{
    const int idx = std::clamp (fifths, -7, 7) + 7;
    if (minor)
        return std::string (kMinorKeyNames[static_cast<std::size_t> (idx)]) + " minor";
    return std::string (kMajorKeyNames[static_cast<std::size_t> (idx)]) + " major";
}

std::string keyNameZh (int fifths, bool minor)
{
    const int idx = std::clamp (fifths, -7, 7) + 7;
    const std::string relMajor = kMajorKeyNames[static_cast<std::size_t> (idx)];
    if (minor)
    {
        std::string tonic = kMinorKeyNames[static_cast<std::size_t> (idx)];
        if (! tonic.empty())
            tonic[0] = static_cast<char> (std::tolower (static_cast<unsigned char> (tonic[0])));
        return tonic + "小调 (1=" + relMajor + ")";
    }
    return relMajor + "大调 (1=" + relMajor + ")";
}

std::vector<ChordSpan> estimateChords (const Project& project, Tick from, Tick to)
{
    std::vector<ChordSpan> out;
    if (to <= from)
        return out;

    TimeMap tm (project);
    const KeyEstimate key = estimateKey (project, from, to);
    const bool preferFlats = key.fifths < 0;

    const int firstBar = tm.barAt (from);
    const int lastBar = tm.barAt (to - 1);

    for (int bar = firstBar; bar <= lastBar; ++bar)
    {
        const Tick bStart = tm.barStart (bar);
        const Tick bEnd = bStart + tm.barLength (bar);
        const Tick mid = bStart + (bEnd - bStart) / 2;
        const std::array<std::pair<Tick, Tick>, 2> halves { { { bStart, mid }, { mid, bEnd } } };

        for (const auto& [rawStart, rawEnd] : halves)
        {
            const Tick wStart = std::max (rawStart, from);
            const Tick wEnd = std::min (rawEnd, to);
            if (wEnd <= wStart)
                continue;

            std::array<double, 12> pcWeights {};
            std::array<double, 128> pitchWeights {};
            double total = 0.0;
            int lowestPitch = 128;

            for (const auto& tp : project.tracks)
            {
                if (tp->drum)
                    continue;
                for (const auto& n : tp->notes)
                {
                    if (n.start >= wEnd)
                        break;
                    const Tick overlap = std::min (n.end(), wEnd) - std::max (n.start, wStart);
                    if (overlap > 0)
                    {
                        const double w = static_cast<double> (overlap) * (n.pitch < 55 ? 1.4 : 1.0);
                        pcWeights[static_cast<std::size_t> (n.pitch % 12)] += w;
                        pitchWeights[n.pitch] += static_cast<double> (overlap);
                        total += w;
                        lowestPitch = std::min<int> (lowestPitch, n.pitch);
                    }
                }
            }

            std::string label = "N.C.";
            if (total > 0.0)
            {
                int bassPc = lowestPitch % 12;
                double bestBassWeight = -1.0;
                for (int p = lowestPitch; p < std::min (128, lowestPitch + 5); ++p)
                {
                    if (pitchWeights[static_cast<std::size_t> (p)] > bestBassWeight)
                    {
                        bestBassWeight = pitchWeights[static_cast<std::size_t> (p)];
                        bassPc = p % 12;
                    }
                }

                double bestScore = -1e9;
                int bestRoot = 0;
                std::size_t bestTpl = 0;

                for (int root = 0; root < 12; ++root)
                {
                    for (std::size_t ti = 0; ti < kChords.size(); ++ti)
                    {
                        const auto& tpl = kChords[ti];
                        std::array<bool, 12> inChord {};
                        for (int k = 0; k < tpl.count; ++k)
                            inChord[static_cast<std::size_t> ((root + tpl.intervals[static_cast<std::size_t> (k)]) % 12)] = true;

                        double inWeight = 0.0;
                        double outWeight = 0.0;
                        for (int pc = 0; pc < 12; ++pc)
                        {
                            const double w = pcWeights[static_cast<std::size_t> (pc)];
                            if (inChord[static_cast<std::size_t> (pc)])
                                inWeight += w;
                            else
                                outWeight += w;
                        }

                        int covered = 0;
                        for (int k = 0; k < tpl.count; ++k)
                            if (pcWeights[static_cast<std::size_t> ((root + tpl.intervals[static_cast<std::size_t> (k)]) % 12)] > 0.0)
                                ++covered;
                        const double coverage = static_cast<double> (covered) / static_cast<double> (tpl.count);

                        double score = (inWeight - 1.15 * outWeight) / total - tpl.penalty - 0.14 * (1.0 - coverage);
                        if (root == bassPc)
                            score += 0.14;
                        else if (inChord[static_cast<std::size_t> (bassPc)])
                            score += 0.03;

                        if (score > bestScore)
                        {
                            bestScore = score;
                            bestRoot = root;
                            bestTpl = ti;
                        }
                    }
                }

                label = rootPitchClassName (bestRoot, preferFlats) + kChords[bestTpl].suffix;
            }

            if (! out.empty() && out.back().name == label)
                out.back().end = wEnd;
            else
                out.push_back ({ wStart, wEnd, std::move (label) });
        }
    }

    return out;
}

TrackStats trackStats (const Project& project, const Track& track, Tick from, Tick to)
{
    TrackStats stats;
    stats.track = track.id;
    if (to <= from || track.notes.empty())
        return stats;

    TimeMap tm (project);
    struct SweepEvent { Tick tick; int delta; };
    std::vector<SweepEvent> sweep;
    std::vector<int> bars;

    stats.low = 128;
    stats.high = -1;

    for (const auto& n : track.notes)
    {
        if (n.start >= to)
            break;
        if (n.start < from)
            continue;
        ++stats.notes;
        stats.low = std::min<int> (stats.low, n.pitch);
        stats.high = std::max<int> (stats.high, n.pitch);
        sweep.push_back ({ n.start, +1 });
        sweep.push_back ({ n.end(), -1 });
        bars.push_back (tm.barAt (n.start));
    }

    if (stats.notes == 0)
    {
        stats.low = 0;
        stats.high = 0;
        return stats;
    }

    // End events sort before start events at the same tick so sequential notes do not inflate polyphony.
    std::sort (sweep.begin(), sweep.end(),
               [] (const SweepEvent& a, const SweepEvent& b)
               {
                   if (a.tick != b.tick) return a.tick < b.tick;
                   return a.delta < b.delta;
               });
    int active = 0;
    for (const auto& ev : sweep)
    {
        active += ev.delta;
        stats.maxPolyphony = std::max (stats.maxPolyphony, active);
    }

    std::sort (bars.begin(), bars.end());
    bars.erase (std::unique (bars.begin(), bars.end()), bars.end());
    stats.notesPerBar = static_cast<double> (stats.notes) / static_cast<double> (bars.size());

    for (int bar : bars)
    {
        if (! stats.activeBars.empty() && bar == stats.activeBars.back().second + 1)
            stats.activeBars.back().second = bar;
        else
            stats.activeBars.emplace_back (bar, bar);
    }

    return stats;
}

} // namespace bl
