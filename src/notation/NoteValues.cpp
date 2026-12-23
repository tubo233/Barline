#include "NoteValues.h"
#include "NotationCommon.h"

#include <algorithm>
#include <array>

namespace bl::notation_internal
{

namespace
{

// Longest first: the splitter prefers the earlier of two equally good values.
constexpr std::array<WrittenValue, 13> kStandardValues { {
    { 6 * kDiv,      0, 1 }, // dotted whole
    { 4 * kDiv,      0, 0 }, // whole
    { 3 * kDiv,      1, 1 }, // dotted half
    { 2 * kDiv,      1, 0 }, // half
    { (3 * kDiv) / 2, 2, 1 }, // dotted quarter
    { kDiv,          2, 0 }, // quarter
    { (3 * kDiv) / 4, 3, 1 }, // dotted eighth
    { kDiv / 2,      3, 0 }, // eighth
    { (3 * kDiv) / 8, 4, 1 }, // dotted 16th
    { kDiv / 4,      4, 0 }, // 16th
    { (3 * kDiv) / 16, 5, 1 }, // dotted 32nd
    { kDiv / 8,      5, 0 }, // 32nd
    { kDiv / 16,     6, 0 }, // 64th
} };

constexpr int kValueUnit = kDiv / 16;
constexpr int kEighth = kDiv / 2;
constexpr int kCompoundBeat = (3 * kDiv) / 2;

// Decides which single written values are readable where. Positions are kDiv units from the start of the measure;
// [from, to) is the whole note or rest that is being written.
struct ValueRules
{
    const Metre& metre;
    int from, to;
    bool rest;

    bool allows (int p, const WrittenValue& v) const
    {
        const int d = v.dur;
        for (const auto& [b0, b1] : metre.beats)
            if (p >= b0 && p < b1)
                return p + d <= b1 ? insideBeat (p, p - b0, b1 - b0, v) : acrossBeats (p, p == b0, d);
        return false;
    }

    // How weak the position is at which one value ends and the next is tied on; 0 = a beat.
    int splitLevel (int p) const
    {
        for (const auto& [b0, b1] : metre.beats)
        {
            if (p <= b0 || p >= b1)
                continue;
            const bool compound = b1 - b0 == kCompoundBeat;
            int len = compound ? kEighth : b1 - b0;
            int level = compound ? 1 : 0;
            for (; (p - b0) % len != 0 && level < 5; len /= 2)
                ++level;
            return level;
        }
        return 0;
    }

private:
    bool isWhole (int p, int d) const { return p == from && p + d == to; }

    // Inside a unit that divides by two (a quarter beat, an eighth) a value may cross the middle only in the shapes
    // that are read at sight: dotted 8th + 16th, 16th + dotted 8th, 16th-8th-16th and the same one level down.
    bool insideUnit (int p, int off, int d, int unit) const
    {
        for (int len = unit; len >= kValueUnit; len /= 2)
        {
            if (off == 0 && d == len)
                return true;
            const int half = len / 2;
            if (off + d <= half)
                continue;
            if (off >= half)
            {
                off -= half;
                continue;
            }
            const int quarter = len / 4;
            if (quarter < kValueUnit || off % quarter != 0 || d % quarter != 0)
                return false;
            return off == 0 || (p == from && (off + d == len || p + d == to));
        }
        return false;
    }

    bool insideBeat (int p, int off, int beatLen, const WrittenValue& v) const
    {
        const int d = v.dur;
        if (off == 0 && d == beatLen)
            return true;
        const bool insideEighth = off % kEighth + d <= kEighth;
        if (rest)
        {
            if (beatLen == kCompoundBeat && ! insideEighth)
                return off == 0 && d == kDiv;
            return v.dots == 0 && off % d == 0; // rests show where the beat divides
        }
        if (beatLen != kCompoundBeat)
            return insideUnit (p, off, d, beatLen);
        if (insideEighth)
            return insideUnit (p, off % kEighth, d, kEighth);
        if (off % kEighth == 0)
            return d == kDiv || d == (3 * kDiv) / 4;
        if (off % (kEighth / 2) != 0)
            return false;
        return (d == kEighth && isWhole (p, d)) || (d == (3 * kDiv) / 4 && p == from);
    }

    bool acrossBeats (int p, bool onBeat, int d) const
    {
        const bool twelveEight = metre.den == 8 && metre.num == 12;
        if (metre.den > 4) // compound and irregular bars: a longer value covers whole groups
        {
            const bool endsOnGroup = std::any_of (metre.beats.begin(), metre.beats.end(),
                                                  [&] (const auto& b) { return b.second == p + d; });
            if (! onBeat || ! endsOnGroup)
                return false;
            if (rest)
                return twelveEight && d == 3 * kDiv && p % d == 0;
            return ! twelveEight || d != 3 * kDiv || p % d == 0 || isWhole (p, d);
        }

        // Bars made of two halves show their middle; 3/4 and 5/4 have no such point.
        const int half = metre.length == 4 * kDiv || metre.den <= 2 ? 2 * kDiv : 0;
        if (rest)
            return half > 0 && (d == 2 * kDiv || d == 4 * kDiv) && p % d == 0;

        const bool crosses = half > 0 && p / half != (p + d - 1) / half;
        if (! onBeat)
        {
            if (crosses || p % kEighth != 0)
                return false;
            if (d == kDiv)
                return isWhole (p, d); // 8th-quarter-8th
            return d == (3 * kDiv) / 2 && (isWhole (p, d) || (p == from && half > 0 && (p + d) % half == 0));
        }
        switch (d)
        {
            case (3 * kDiv) / 2: return ! crosses;
            case 2 * kDiv:       return ! crosses || isWhole (p, d); // quarter-half-quarter
            case 3 * kDiv:       return half == 0 || p % half == 0 || isWhole (p, d);
            case 4 * kDiv:       return half == 0 ? metre.length >= 7 * kDiv : p % d == 0 || isWhole (p, d);
            case 6 * kDiv:       return p == 0;
            default:             return false;
        }
    }
};

} // namespace

Metre makeMetre (int num, int den, int length)
{
    return { num, den, length, measureBeamGroups (num, den, length) };
}

std::vector<WrittenValue> splitIntoValues (int a, int b, const Metre& metre, bool isRest)
{
    std::vector<WrittenValue> out;
    if (b <= a)
        return out;

    if (a % kValueUnit == 0 && b % kValueUnit == 0)
    {
        const ValueRules rules { metre, a, b, isRest };
        const int steps = (b - a) / kValueUnit;
        constexpr int kSymbolCost = 16;
        constexpr int kUnreachable = 1 << 28;
        std::vector<std::pair<int, int>> best (static_cast<std::size_t> (steps) + 1, { kUnreachable, -1 }); // cost to the end, value
        best.back() = { 0, -1 };
        for (int i = steps - 1; i >= 0; --i)
        {
            const int p = a + i * kValueUnit;
            for (int v = 0; v < static_cast<int> (kStandardValues.size()); ++v)
            {
                const auto& spec = kStandardValues[static_cast<std::size_t> (v)];
                const int next = i + spec.dur / kValueUnit;
                if (next > steps || best[static_cast<std::size_t> (next)].first >= kUnreachable || ! rules.allows (p, spec))
                    continue;
                const int cost = best[static_cast<std::size_t> (next)].first + kSymbolCost
                               + (next < steps ? rules.splitLevel (p + spec.dur) : 0);
                if (cost < best[static_cast<std::size_t> (i)].first)
                    best[static_cast<std::size_t> (i)] = { cost, v };
            }
        }
        if (best.front().first < kUnreachable)
        {
            for (int i = 0; i < steps;)
            {
                const auto& spec = kStandardValues[static_cast<std::size_t> (best[static_cast<std::size_t> (i)].second)];
                out.push_back (spec);
                i += spec.dur / kValueUnit;
            }
            return out;
        }
    }

    // Positions off the 64th grid: only reached by degenerate input, but the durations must still add up.
    for (int cur = a; cur < b;)
    {
        const auto it = std::find_if (kStandardValues.begin(), kStandardValues.end(),
                                      [&] (const WrittenValue& v) { return v.dots == 0 && v.dur <= b - cur; });
        out.push_back (it != kStandardValues.end() ? *it : WrittenValue { b - cur, 6, 0 });
        cur += out.back().dur;
    }
    return out;
}

} // namespace bl::notation_internal
