#include "NoteText.h"
#include "ProjectEditor.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numeric>
#include <sstream>
#include <tuple>
#include <vector>

namespace bl
{

namespace
{

std::string stripTrailingZeros (std::string s)
{
    if (s.find ('.') != std::string::npos)
    {
        while (! s.empty() && s.back() == '0')
            s.pop_back();
        if (! s.empty() && s.back() == '.')
            s.pop_back();
    }
    return s;
}

std::string formatDecimal (double val, int decimals)
{
    char buf[64] {};
    std::snprintf (buf, sizeof (buf), "%.*f", decimals, val);
    return stripTrailingZeros (buf);
}

std::string formatBeat (const TimeMap& tm, int bar, Tick start)
{
    const Tick offset = start - tm.barStart (bar);
    const Tick bt = tm.beatTicks (bar);
    if (offset % bt == 0)
        return std::to_string (1 + offset / bt);

    const double beat = 1.0 + static_cast<double> (offset) / static_cast<double> (bt);
    for (int d = 1; d <= 9; ++d)
    {
        const std::string s = formatDecimal (beat, d);
        if (tm.fromBarBeat (bar, std::stod (s)) == start)
            return s;
    }
    return formatDecimal (beat, 12);
}

std::string formatDuration (Tick dur, Tick bt)
{
    if (dur % bt == 0)
        return std::to_string (dur / bt);

    const double beats = static_cast<double> (dur) / static_cast<double> (bt);
    for (int d = 1; d <= 4; ++d)
    {
        const std::string s = formatDecimal (beats, d);
        const Tick roundTrip = static_cast<Tick> (std::llround (std::stod (s) * static_cast<double> (bt)));
        if (roundTrip == dur)
            return s;
    }

    const Tick g = std::gcd (dur, bt);
    const Tick num = dur / g;
    const Tick den = bt / g;
    const Tick fracTrip = static_cast<Tick> (
        std::llround (static_cast<double> (num) / static_cast<double> (den) * static_cast<double> (bt)));
    if (fracTrip == dur)
        return std::to_string (num) + "/" + std::to_string (den);

    return std::to_string (dur) + "t";
}

bool canUseArtName (const Track& track, std::uint8_t artIdx)
{
    if (artIdx >= track.arts.size())
        return false;
    const std::string& name = track.arts[artIdx].name;
    if (name.empty() || name.front() == '#')
        return false;
    for (char ch : name)
        if (std::isspace (static_cast<unsigned char> (ch)))
            return false;
    // Require uniqueness so parsing @name resolves back to the same index.
    int count = 0;
    for (const auto& a : track.arts)
        if (a.name == name)
            ++count;
    return count == 1;
}

bool parsePositiveInt (const std::string& s, std::int64_t& out)
{
    if (s.empty())
        return false;
    std::int64_t v = 0;
    for (char ch : s)
    {
        if (! std::isdigit (static_cast<unsigned char> (ch)))
            return false;
        if (v > (std::numeric_limits<std::int64_t>::max() - (ch - '0')) / 10)
            return false;
        v = v * 10 + (ch - '0');
    }
    out = v;
    return true;
}

bool parseStrictDouble (const std::string& s, double& out)
{
    if (s.empty())
        return false;
    char* end = nullptr;
    const double v = std::strtod (s.c_str(), &end);
    if (end != s.c_str() + s.size() || ! std::isfinite (v))
        return false;
    out = v;
    return true;
}

std::string stripComment (const std::string& line)
{
    bool prevSpace = true;
    for (std::size_t i = 0; i < line.size(); ++i)
    {
        const unsigned char c = static_cast<unsigned char> (line[i]);
        if (c == '#' && prevSpace)
            return line.substr (0, i);
        prevSpace = std::isspace (c) != 0;
    }
    return line;
}

std::vector<std::string> splitWhitespace (const std::string& s)
{
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < s.size())
    {
        while (i < s.size() && std::isspace (static_cast<unsigned char> (s[i])))
            ++i;
        if (i >= s.size())
            break;
        const std::size_t start = i;
        while (i < s.size() && ! std::isspace (static_cast<unsigned char> (s[i])))
            ++i;
        out.push_back (s.substr (start, i - start));
    }
    return out;
}

std::vector<std::string> splitChar (const std::string& s, char delim)
{
    std::vector<std::string> out;
    std::size_t start = 0;
    for (;;)
    {
        const std::size_t pos = s.find (delim, start);
        if (pos == std::string::npos)
        {
            out.push_back (s.substr (start));
            break;
        }
        out.push_back (s.substr (start, pos - start));
        start = pos + 1;
    }
    return out;
}

struct LineGroup
{
    Tick start = 0;
    Tick dur = 0;
    std::uint8_t vel = 96;
    std::uint8_t art = 0;
    std::vector<const Note*> notes;
};

} // namespace

std::string formatNotes (const Project& project, const Track& track, Tick from, Tick to, const NoteTextOptions& opts)
{
    if (to <= from || track.notes.empty())
        return {};

    TimeMap tm (project);
    std::vector<const Note*> selected;
    selected.reserve (track.notes.size());
    for (const auto& n : track.notes)
        if (n.start >= from && n.start < to)
            selected.push_back (&n);

    if (selected.empty())
        return {};

    std::sort (selected.begin(), selected.end(),
               [] (const Note* a, const Note* b)
               {
                   if (a->start != b->start) return a->start < b->start;
                   if (a->pitch != b->pitch) return a->pitch < b->pitch;
                   return a->id < b->id;
               });

    const bool doMerge = opts.mergeChords && ! opts.withIds;
    std::vector<LineGroup> groups;
    groups.reserve (selected.size());

    std::size_t i = 0;
    while (i < selected.size())
    {
        const Tick start = selected[i]->start;
        std::size_t j = i;
        while (j < selected.size() && selected[j]->start == start)
            ++j;

        if (! doMerge)
        {
            for (std::size_t k = i; k < j; ++k)
                groups.push_back ({ start, selected[k]->dur, selected[k]->vel, selected[k]->art, { selected[k] } });
        }
        else
        {
            std::vector<LineGroup> atTick;
            for (std::size_t k = i; k < j; ++k)
            {
                const Note* n = selected[k];
                auto it = std::find_if (atTick.begin(), atTick.end(),
                                        [n] (const LineGroup& g)
                                        {
                                            return g.dur == n->dur && g.vel == n->vel && g.art == n->art;
                                        });
                if (it != atTick.end())
                    it->notes.push_back (n);
                else
                    atTick.push_back ({ start, n->dur, n->vel, n->art, { n } });
            }
            for (auto& g : atTick)
                groups.push_back (std::move (g));
        }

        i = j;
    }

    std::string out;
    out.reserve (std::min (groups.size(), opts.maxLines) * 24);
    std::size_t emittedLines = 0;
    std::size_t emittedNotes = 0;

    for (const auto& g : groups)
    {
        if (emittedLines >= opts.maxLines)
        {
            const std::size_t remaining = selected.size() - emittedNotes;
            out += "# ... " + std::to_string (remaining) + " more\n";
            break;
        }

        const int bar = tm.barAt (g.start);
        const Tick bt = tm.beatTicks (bar);

        out += std::to_string (bar);
        out += ':';
        out += formatBeat (tm, bar, g.start);
        out += ' ';

        for (std::size_t k = 0; k < g.notes.size(); ++k)
        {
            if (k > 0) out += '+';
            out += pitchName (g.notes[k]->pitch);
        }

        out += ' ';
        out += formatDuration (g.dur, bt);

        if (g.vel != 96)
        {
            out += " v";
            out += std::to_string (g.vel);
        }

        if (g.art != 0)
        {
            out += " @";
            if (canUseArtName (track, g.art))
                out += track.arts[g.art].name;
            else
                out += std::to_string (g.art);
        }

        if (opts.withIds && ! g.notes.empty())
        {
            out += " #";
            out += std::to_string (g.notes.front()->id);
        }

        out += '\n';
        ++emittedLines;
        emittedNotes += g.notes.size();
    }

    return out;
}

std::vector<Note> parseNotes (const Project& project, const Track& track, const std::string& text)
{
    TimeMap tm (project);
    std::vector<Note> out;

    std::size_t pos = 0;
    int lineNo = 0;
    while (pos <= text.size())
    {
        ++lineNo;
        const std::size_t nl = text.find ('\n', pos);
        std::string rawLine = nl == std::string::npos ? text.substr (pos) : text.substr (pos, nl - pos);
        if (! rawLine.empty() && rawLine.back() == '\r')
            rawLine.pop_back();

        const auto tokens = splitWhitespace (stripComment (rawLine));
        if (! tokens.empty())
        {
            const std::string linePrefix = "第 " + std::to_string (lineNo) + " 行：";
            if (tokens.size() < 3)
                throw EditError (linePrefix + "字段不足（需要至少：小节:拍 音高 时值）");

            // Position: bar:beat
            const std::size_t colon = tokens[0].find (':');
            if (colon == std::string::npos || colon == 0 || colon + 1 >= tokens[0].size())
                throw EditError (linePrefix + "位置格式无效：" + tokens[0] + "（需要 小节:拍，如 17:2.5）");

            std::int64_t bar64 = 0;
            double beat = 0.0;
            if (! parsePositiveInt (tokens[0].substr (0, colon), bar64) || bar64 < 1)
                throw EditError (linePrefix + "小节号无效：" + tokens[0] + "（必须为 >= 1 的整数）");
            if (! parseStrictDouble (tokens[0].substr (colon + 1), beat) || beat < 1.0)
                throw EditError (linePrefix + "拍号无效：" + tokens[0] + "（必须为 >= 1 的数字）");

            const int bar = static_cast<int> (bar64);
            const Tick start = tm.fromBarBeat (bar, beat);

            // Pitches (single or '+'-separated chord)
            const auto pitchParts = splitChar (tokens[1], '+');
            std::vector<std::uint8_t> pitches;
            pitches.reserve (pitchParts.size());
            for (const auto& pp : pitchParts)
            {
                const auto parsed = parsePitch (pp);
                if (! parsed)
                    throw EditError (linePrefix + "音高无效：" + pp + "（例如 C4、F#3、Bb5）");
                pitches.push_back (static_cast<std::uint8_t> (*parsed));
            }

            // Duration: <int>t, <num>/<den>, or <decimal> beats
            const std::string& durTok = tokens[2];
            Tick dur = 0;
            const Tick bt = tm.beatTicks (bar);
            if (durTok.back() == 't' || durTok.back() == 'T')
            {
                std::int64_t ticks = 0;
                if (! parsePositiveInt (durTok.substr (0, durTok.size() - 1), ticks) || ticks <= 0)
                    throw EditError (linePrefix + "tick 时值无效：" + durTok + "（例如 120t）");
                dur = static_cast<Tick> (ticks);
            }
            else if (const std::size_t slash = durTok.find ('/'); slash != std::string::npos)
            {
                double num = 0.0;
                double den = 0.0;
                if (! parseStrictDouble (durTok.substr (0, slash), num)
                    || ! parseStrictDouble (durTok.substr (slash + 1), den)
                    || num <= 0.0 || den <= 0.0)
                    throw EditError (linePrefix + "分数时值无效：" + durTok + "（例如 1/3）");
                dur = static_cast<Tick> (std::llround ((num / den) * static_cast<double> (bt)));
                if (dur <= 0)
                    throw EditError (linePrefix + "时值换算后必须大于 0 tick：" + durTok);
            }
            else
            {
                double beats = 0.0;
                if (! parseStrictDouble (durTok, beats) || beats <= 0.0)
                    throw EditError (linePrefix + "时值无效：" + durTok + "（需要正数、分数或 123t）");
                dur = static_cast<Tick> (std::llround (beats * static_cast<double> (bt)));
                if (dur <= 0)
                    throw EditError (linePrefix + "时值换算后必须大于 0 tick：" + durTok);
            }

            std::uint8_t vel = 96;
            std::uint8_t art = 0;
            for (std::size_t ti = 3; ti < tokens.size(); ++ti)
            {
                const std::string& tok = tokens[ti];
                if ((tok[0] == 'v' || tok[0] == 'V') && tok.size() > 1)
                {
                    std::int64_t v = 0;
                    if (! parsePositiveInt (tok.substr (1), v) || v < 1 || v > 127)
                        throw EditError (linePrefix + "力度无效：" + tok + "（可接受范围 v1..v127）");
                    vel = static_cast<std::uint8_t> (v);
                }
                else if (tok[0] == '@' && tok.size() > 1)
                {
                    const std::string name = tok.substr (1);
                    bool found = false;
                    for (std::size_t ai = 0; ai < track.arts.size(); ++ai)
                    {
                        if (track.arts[ai].name == name)
                        {
                            art = static_cast<std::uint8_t> (ai);
                            found = true;
                            break;
                        }
                    }
                    if (! found)
                    {
                        std::int64_t idx = -1;
                        if (parsePositiveInt (name, idx) && idx >= 0 && static_cast<std::size_t> (idx) < track.arts.size())
                        {
                            art = static_cast<std::uint8_t> (idx);
                        }
                        else
                        {
                            std::string avail;
                            for (std::size_t ai = 0; ai < track.arts.size(); ++ai)
                            {
                                if (ai > 0) avail += ", ";
                                avail += std::to_string (ai);
                                if (! track.arts[ai].name.empty())
                                    avail += ":" + track.arts[ai].name;
                            }
                            throw EditError (linePrefix + "未知技法：" + tok + "（可选：" + avail + "）");
                        }
                    }
                }
                else
                {
                    throw EditError (linePrefix + "无法识别的标记：" + tok + "（可选：v<1..127>、@技法名、#id）");
                }
            }

            for (std::uint8_t pitch : pitches)
            {
                Note n;
                n.id = 0;
                n.start = start;
                n.dur = dur;
                n.pitch = pitch;
                n.vel = vel;
                n.offVel = 64;
                n.art = art;
                out.push_back (n);
            }
        }

        if (nl == std::string::npos)
            break;
        pos = nl + 1;
    }

    return out;
}

} // namespace bl
