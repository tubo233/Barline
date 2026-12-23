#include "Engrave.h"
#include "NotationCommon.h"
#include "Score.h"
#include "ScoreRender.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace bl
{

using notation_internal::describeKey;
using notation_internal::drumInfoForKey;
using notation_internal::formatTempoValue;
using notation_internal::measureBeamGroups;
using notation_internal::transposeFifths;
using notation_internal::xmlTransposeFor;

namespace
{

constexpr std::array<const char*, 7> kStepChars { { "C", "D", "E", "F", "G", "A", "B" } };

std::string xmlEscape (const std::string& s)
{
    std::string out;
    out.reserve (s.size());
    for (char c : s)
    {
        switch (c)
        {
            case '&':  out += "&amp;"; break;
            case '<':  out += "&lt;"; break;
            case '>':  out += "&gt;"; break;
            case '"':  out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default:   out.push_back (c); break;
        }
    }
    return out;
}

const char* accidentalName (int alter)
{
    constexpr std::array<const char*, 5> kNames { { "flat-flat", "flat", "natural", "sharp", "double-sharp" } };
    return kNames[static_cast<std::size_t> (std::clamp (alter, -2, 2) + 2)];
}

using HeadIndex = std::tuple<std::size_t, std::size_t, std::size_t>; // voice, event, note of the chord

// The heads that need a printed accidental. <alter> only says what sounds: Verovio prints an accidental only where the
// file asks for one. An accidental holds for its line in all voices of the staff until the bar line. A note tied over
// the bar line repeats none; the next attack on its line then always prints its own, even a natural.
std::set<HeadIndex> printedAccidentals (const ScoreStaffMeasure& measure, int fifths, bool minor)
{
    struct Head { HeadIndex index; const Spelled* pitch; bool tied; };
    std::map<int, std::vector<Head>> attacks; // by position
    for (std::size_t vi = 0; vi < measure.voices.size(); ++vi)
        for (std::size_t ei = 0; ei < measure.voices[vi].events.size(); ++ei)
        {
            const auto& ev = measure.voices[vi].events[ei];
            for (std::size_t hi = 0; hi < ev.pitches.size(); ++hi)
                attacks[ev.pos].push_back ({ { vi, ei, hi }, &ev.pitches[hi].spelled, ev.pitches[hi].tieStop });
        }

    const auto key = describeKey (fifths, minor);
    constexpr int kUnclear = 99;
    std::map<std::pair<int, int>, int> inForce; // step, octave -> alteration
    auto current = [&] (const Spelled& p)
    {
        const auto it = inForce.find ({ p.step, p.octave });
        return it != inForce.end() ? it->second : key.alters[static_cast<std::size_t> (std::clamp (p.step, 0, 6))];
    };
    std::set<HeadIndex> out;
    for (const auto& [pos, heads] : attacks)
    {
        std::map<std::pair<int, int>, std::set<int>> alters;
        for (const auto& h : heads)
        {
            alters[{ h.pitch->step, h.pitch->octave }].insert (h.pitch->alter);
            if (h.tied && h.pitch->alter != current (*h.pitch))
                inForce[{ h.pitch->step, h.pitch->octave }] = kUnclear;
        }
        for (const auto& h : heads)
            if (! h.tied && (h.pitch->alter != current (*h.pitch) || alters[{ h.pitch->step, h.pitch->octave }].size() > 1))
                out.insert (h.index);
        for (const auto& h : heads)
            if (out.contains (h.index))
                inForce[{ h.pitch->step, h.pitch->octave }] = h.pitch->alter;
        for (const auto& [line, values] : alters)
            if (values.size() > 1)
                inForce[line] = kUnclear;
    }
    return out;
}

const char* noteTypeFromLog2Den (int log2den)
{
    switch (log2den)
    {
        case 0: return "whole";
        case 1: return "half";
        case 2: return "quarter";
        case 3: return "eighth";
        case 4: return "16th";
        case 5: return "32nd";
        case 6: return "64th";
        default: return "16th";
    }
}

struct ClefSpec
{
    const char* sign;
    int line;
    int octaveChange;
};

ClefSpec clefSpec (Clef c)
{
    switch (c)
    {
        case Clef::Bass:       return { "F", 4, 0 };
        case Clef::Alto:       return { "C", 3, 0 };
        case Clef::Tenor:      return { "C", 4, 0 };
        case Clef::Treble8va:  return { "G", 2, 1 };
        case Clef::Treble8vb:  return { "G", 2, -1 };
        case Clef::Bass8vb:    return { "F", 4, -1 };
        case Clef::Percussion: return { "percussion", 3, 0 };
        case Clef::Auto:
        case Clef::Treble:
        default:               return { "G", 2, 0 };
    }
}

struct ParsedChord
{
    char rootStep = 'C';
    int rootAlter = 0;
    const char* kind = "major";
    std::string text;
};

bool parseChordSymbol (const std::string& raw, ParsedChord& out)
{
    if (raw.empty() || raw == "N.C.")
        return false;
    const char letter = static_cast<char> (std::toupper (static_cast<unsigned char> (raw[0])));
    if (letter < 'A' || letter > 'G')
        return false;

    out.rootStep = letter;
    out.rootAlter = 0;
    std::size_t pos = 1;
    if (pos < raw.size() && raw[pos] == '#') { out.rootAlter = 1; ++pos; }
    else if (pos < raw.size() && raw[pos] == 'b') { out.rootAlter = -1; ++pos; }
    else if (raw.compare (pos, 3, "\xE2\x99\xAF") == 0) { out.rootAlter = 1; pos += 3; }
    else if (raw.compare (pos, 3, "\xE2\x99\xAD") == 0) { out.rootAlter = -1; pos += 3; }

    const std::string suffix = raw.substr (pos);
    out.text = suffix;
    if (suffix.empty()) out.kind = "major";
    else if (suffix == "m") out.kind = "minor";
    else if (suffix == "7") out.kind = "dominant";
    else if (suffix == "maj7") out.kind = "major-seventh";
    else if (suffix == "m7") out.kind = "minor-seventh";
    else if (suffix == "dim") out.kind = "diminished";
    else if (suffix == "aug") out.kind = "augmented";
    else if (suffix == "sus4") out.kind = "suspended-fourth";
    else if (suffix == "sus2") out.kind = "suspended-second";
    else if (suffix == "5") out.kind = "power";
    else out.kind = "other";
    return true;
}

void writeHarmony (std::ostringstream& xml, const std::string& symbol, int offset)
{
    ParsedChord ch;
    if (! parseChordSymbol (symbol, ch))
        return;
    xml << "      <harmony>\n";
    xml << "        <root>\n";
    xml << "          <root-step>" << ch.rootStep << "</root-step>\n";
    if (ch.rootAlter != 0)
        xml << "          <root-alter>" << ch.rootAlter << "</root-alter>\n";
    xml << "        </root>\n";
    xml << "        <kind text=\"" << xmlEscape (ch.text) << "\">" << ch.kind << "</kind>\n";
    if (offset > 0)
        xml << "        <offset>" << offset << "</offset>\n";
    xml << "      </harmony>\n";
}

// Compute beam state strings per event index and beam level (1..4).
std::vector<std::vector<std::pair<int, const char*>>> computeVoiceBeams (const ScoreVoice& voice,
                                                                          const ScoreMeasure& meas)
{
    const std::size_t n = voice.events.size();
    std::vector<std::vector<std::pair<int, const char*>>> beams (n);
    const auto groups = measureBeamGroups (meas.num, meas.den, meas.length);

    auto beamGroupOf = [&] (int pos) -> int
    {
        for (std::size_t i = 0; i < groups.size(); ++i)
            if (pos >= groups[i].first && pos < groups[i].second)
                return static_cast<int> (i);
        return -1;
    };

    struct BeamItem { std::size_t idx; int start; int end; int lvl; };
    std::map<int, std::vector<BeamItem>> nonTupletGroups;
    std::vector<std::vector<BeamItem>> tupletSpans;
    std::vector<BeamItem> curTuplet;

    for (std::size_t i = 0; i < n; ++i)
    {
        const auto& ev = voice.events[i];
        const bool isRest = ev.pitches.empty();
        const int lvl = (! isRest && ! ev.measureRest && ev.log2den >= 3) ? (ev.log2den - 2) : 0;

        if (ev.tuplet.has_value())
        {
            if (ev.tuplet->start)
                curTuplet.clear();
            if (lvl > 0)
                curTuplet.push_back ({ i, ev.pos, ev.pos + ev.dur, lvl });
            if (ev.tuplet->stop)
            {
                if (curTuplet.size() >= 2)
                    tupletSpans.push_back (curTuplet);
                curTuplet.clear();
            }
        }
        else if (lvl > 0)
        {
            const int g = beamGroupOf (ev.pos);
            if (g >= 0)
                nonTupletGroups[g].push_back ({ i, ev.pos, ev.pos + ev.dur, lvl });
        }
    }

    auto assign = [&] (const std::vector<BeamItem>& gg)
    {
        for (std::size_t j = 0; j < gg.size(); ++j)
        {
            const auto& cur = gg[j];
            const int prev = (j > 0 && gg[j - 1].end == cur.start) ? gg[j - 1].lvl : 0;
            const int next = (j + 1 < gg.size() && gg[j + 1].start == cur.end) ? gg[j + 1].lvl : 0;
            if (prev == 0 && next == 0)
                continue;
            for (int lev = 1; lev <= cur.lvl; ++lev)
            {
                const char* what = nullptr;
                if (prev >= lev)
                    what = (next >= lev) ? "continue" : "end";
                else if (next >= lev)
                    what = "begin";
                else if (prev > 0)
                    what = "backward hook";
                else
                    what = "forward hook";
                beams[cur.idx].emplace_back (lev, what);
            }
        }
    };

    for (const auto& [g, gg] : nonTupletGroups)
        assign (gg);
    for (const auto& gg : tupletSpans)
        assign (gg);

    return beams;
}

std::vector<int> collectDrumKeys (const ScorePart& part)
{
    std::set<int> keys;
    for (const auto& meas : part.measures)
        for (const auto& staff : meas)
            for (const auto& voice : staff.voices)
                for (const auto& ev : voice.events)
                    for (const auto& p : ev.pitches)
                        keys.insert (p.spelled.midi);
    if (keys.empty())
        return { 36, 38, 42 };
    return { keys.begin(), keys.end() };
}

} // namespace

namespace notation_internal
{

std::string buildMusicXml (const Score& score, XmlNoteIds* outNoteIds)
{
    if (outNoteIds != nullptr)
        outNoteIds->clear();

    std::ostringstream xml;
    xml << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    xml << "<!DOCTYPE score-partwise PUBLIC \"-//Recordare//DTD MusicXML 4.0 Partwise//EN\" "
           "\"http://www.musicxml.org/dtds/partwise.dtd\">\n";
    xml << "<score-partwise version=\"4.0\">\n";

    if (! score.title.empty())
    {
        xml << "  <work>\n    <work-title>" << xmlEscape (score.title) << "</work-title>\n  </work>\n";
        xml << "  <movement-title>" << xmlEscape (score.title) << "</movement-title>\n";
    }

    xml << "  <identification>\n";
    if (! score.composer.empty())
        xml << "    <creator type=\"composer\">" << xmlEscape (score.composer) << "</creator>\n";
    if (! score.arranger.empty())
        xml << "    <creator type=\"arranger\">" << xmlEscape (score.arranger) << "</creator>\n";
    xml << "    <encoding>\n      <software>Barline</software>\n    </encoding>\n";
    xml << "  </identification>\n";

    // Write <credit> entries for external editors (engraveMusicXml ignores them).
    if (! score.title.empty())
        xml << "  <credit page=\"1\"><credit-type>title</credit-type><credit-words>"
            << xmlEscape (score.title) << "</credit-words></credit>\n";
    if (! score.subtitle.empty())
        xml << "  <credit page=\"1\"><credit-type>subtitle</credit-type><credit-words>"
            << xmlEscape (score.subtitle) << "</credit-words></credit>\n";
    if (! score.composer.empty())
        xml << "  <credit page=\"1\"><credit-type>composer</credit-type><credit-words>"
            << xmlEscape (score.composer) << "</credit-words></credit>\n";

    // <part-list> with bracket-only <part-group> (no <group-name> so labels never overlap part names).
    xml << "  <part-list>\n";
    int nextChannel = 1;
    int groupNumber = 0;
    const std::size_t numParts = score.parts.size();

    for (std::size_t pi = 0; pi < numParts; ++pi)
    {
        const auto& part = score.parts[pi];
        const bool sameAsPrev = (pi > 0 && score.parts[pi - 1].family == part.family);
        const bool sameAsNext = (pi + 1 < numParts && score.parts[pi + 1].family == part.family);
        const bool startGroup = (! sameAsPrev && sameAsNext && ! part.drum);
        const bool stopGroup = (sameAsPrev && ! sameAsNext && ! part.drum);

        if (startGroup)
        {
            ++groupNumber;
            xml << "    <part-group type=\"start\" number=\"" << groupNumber << "\">\n";
            xml << "      <group-symbol>bracket</group-symbol>\n";
            xml << "      <group-barline>yes</group-barline>\n";
            xml << "    </part-group>\n";
        }

        const std::string pid = "P" + std::to_string (pi + 1);
        const std::string partLabel = part.name.empty() ? ("声部 " + std::to_string (pi + 1)) : part.name;
        const std::string partAbbr = part.shortName.empty() ? partLabel : part.shortName;
        xml << "    <score-part id=\"" << pid << "\">\n";
        xml << "      <part-name>" << xmlEscape (partLabel) << "</part-name>\n";
        xml << "      <part-abbreviation>" << xmlEscape (partAbbr) << "</part-abbreviation>\n";

        if (part.drum)
        {
            const auto keys = collectDrumKeys (part);
            for (int key : keys)
            {
                const auto info = drumInfoForKey (key);
                xml << "      <score-instrument id=\"" << pid << "-I" << key << "\">\n";
                xml << "        <instrument-name>" << xmlEscape (info.nameEn) << "</instrument-name>\n";
                xml << "      </score-instrument>\n";
            }
            for (int key : keys)
            {
                xml << "      <midi-instrument id=\"" << pid << "-I" << key << "\">\n";
                xml << "        <midi-channel>10</midi-channel>\n";
                xml << "        <midi-program>1</midi-program>\n";
                xml << "        <midi-unpitched>" << std::clamp (key + 1, 1, 128) << "</midi-unpitched>\n";
                xml << "      </midi-instrument>\n";
            }
        }
        else
        {
            if (nextChannel == 10)
                ++nextChannel;
            const int ch = ((nextChannel - 1) % 16) + 1;
            ++nextChannel;
            if (nextChannel == 10)
                ++nextChannel;
            const int prog = std::clamp (part.program + 1, 1, 128);
            xml << "      <score-instrument id=\"" << pid << "-I1\">\n";
            xml << "        <instrument-name>" << xmlEscape (part.name) << "</instrument-name>\n";
            xml << "      </score-instrument>\n";
            xml << "      <midi-instrument id=\"" << pid << "-I1\">\n";
            xml << "        <midi-channel>" << ch << "</midi-channel>\n";
            xml << "        <midi-program>" << prog << "</midi-program>\n";
            xml << "      </midi-instrument>\n";
        }
        xml << "    </score-part>\n";

        if (stopGroup)
            xml << "    <part-group type=\"stop\" number=\"" << groupNumber << "\"/>\n";
    }
    xml << "  </part-list>\n";

    // Write <part> contents.
    for (std::size_t pi = 0; pi < numParts; ++pi)
    {
        const auto& part = score.parts[pi];
        const std::string pid = "P" + std::to_string (pi + 1);
        xml << "  <part id=\"" << pid << "\">\n";
        int noteIndex = 0;

        for (std::size_t mi = 0; mi < score.measures.size(); ++mi)
        {
            const auto& meas = score.measures[mi];
            xml << "    <measure number=\"" << meas.number << "\">\n";

            // <attributes>
            const bool needAttrs = (mi == 0) || meas.timeChange || meas.keyChange;
            if (needAttrs)
            {
                xml << "      <attributes>\n";
                if (mi == 0)
                    xml << "        <divisions>" << kDiv << "</divisions>\n";
                if (mi == 0 || meas.keyChange)
                {
                    const int fifths = (part.drum) ? 0
                        : ((part.transpose != 0) ? transposeFifths (meas.fifths, part.transpose) : meas.fifths);
                    xml << "        <key>\n";
                    xml << "          <fifths>" << fifths << "</fifths>\n";
                    if (! part.drum)
                        xml << "          <mode>" << (meas.minor ? "minor" : "major") << "</mode>\n";
                    xml << "        </key>\n";
                }
                if (mi == 0 || meas.timeChange)
                {
                    xml << "        <time>\n";
                    xml << "          <beats>" << meas.num << "</beats>\n";
                    xml << "          <beat-type>" << meas.den << "</beat-type>\n";
                    xml << "        </time>\n";
                }
                if (mi == 0)
                {
                    if (part.staves == 2)
                        xml << "        <staves>2</staves>\n";
                    const auto& staves = part.measures[mi];
                    for (std::size_t si = 0; si < staves.size(); ++si)
                    {
                        const auto cs = clefSpec (staves[si].clef);
                        if (part.staves == 2)
                            xml << "        <clef number=\"" << (si + 1) << "\">\n";
                        else
                            xml << "        <clef>\n";
                        xml << "          <sign>" << cs.sign << "</sign>\n";
                        xml << "          <line>" << cs.line << "</line>\n";
                        if (cs.octaveChange != 0)
                            xml << "          <clef-octave-change>" << cs.octaveChange << "</clef-octave-change>\n";
                        xml << "        </clef>\n";
                    }
                    if (part.drum)
                        xml << "        <staff-details><staff-lines>5</staff-lines></staff-details>\n";
                    if (! part.drum && part.transpose != 0)
                    {
                        const auto tr = xmlTransposeFor (part.transpose);
                        xml << "        <transpose>\n";
                        xml << "          <diatonic>" << tr.diatonic << "</diatonic>\n";
                        xml << "          <chromatic>" << tr.chromatic << "</chromatic>\n";
                        if (tr.octaveChange != 0)
                            xml << "          <octave-change>" << tr.octaveChange << "</octave-change>\n";
                        xml << "        </transpose>\n";
                    }
                }
                xml << "      </attributes>\n";
            }

            // Score-wide rehearsal markers & tempo marks on part 0. "only-top" moves them to the highest staff that is
            // still printed when the empty staves of a system are hidden.
            if (pi == 0)
            {
                for (const auto& mk : meas.markers)
                {
                    xml << "      <direction placement=\"above\" system=\"only-top\">\n";
                    xml << "        <direction-type><rehearsal enclosure=\"square\">"
                        << xmlEscape (mk) << "</rehearsal></direction-type>\n";
                    xml << "      </direction>\n";
                }
                if (meas.tempo.has_value())
                {
                    const std::string bpmStr = formatTempoValue (*meas.tempo);
                    xml << "      <direction placement=\"above\" system=\"only-top\">\n";
                    xml << "        <direction-type>\n";
                    xml << "          <metronome parentheses=\"no\"><beat-unit>quarter</beat-unit><per-minute>"
                        << bpmStr << "</per-minute></metronome>\n";
                    xml << "        </direction-type>\n";
                    xml << "        <sound tempo=\"" << bpmStr << "\"/>\n";
                    xml << "      </direction>\n";
                }
            }

            if (mi >= part.measures.size())
            {
                xml << "    </measure>\n";
                continue;
            }

            const auto& staves = part.measures[mi];
            bool firstVoiceInMeasure = true;
            std::size_t chordIdx = 0;

            for (std::size_t si = 0; si < staves.size(); ++si)
            {
                const auto& sm = staves[si];
                const bool twoVoices = sm.voices.size() > 1;
                const auto accidentals = part.drum ? std::set<HeadIndex> {}
                                                   : printedAccidentals (sm, transposeFifths (meas.fifths, part.transpose), meas.minor);
                for (std::size_t vi = 0; vi < sm.voices.size(); ++vi)
                {
                    if (! firstVoiceInMeasure)
                        xml << "      <backup><duration>" << meas.length << "</duration></backup>\n";
                    firstVoiceInMeasure = false;

                    const auto& voice = sm.voices[vi];
                    const int vno = static_cast<int> (si * 4 + vi + 1);
                    const auto beams = computeVoiceBeams (voice, meas);

                    for (std::size_t ei = 0; ei < voice.events.size(); ++ei)
                    {
                        const auto& ev = voice.events[ei];

                        // Emit chord symbols on part 0, staff 0, voice 0 at matching position (with <offset> if mid-event).
                        if (pi == 0 && si == 0 && vi == 0)
                        {
                            while (chordIdx < meas.chords.size()
                                   && meas.chords[chordIdx].first < ev.pos + ev.dur)
                            {
                                const int cPos = meas.chords[chordIdx].first;
                                writeHarmony (xml, meas.chords[chordIdx].second, std::max (0, cPos - ev.pos));
                                ++chordIdx;
                            }
                        }

                        if (! ev.text.empty())
                        {
                            xml << "      <direction placement=\"above\">\n";
                            xml << "        <direction-type><words>" << xmlEscape (ev.text) << "</words></direction-type>\n";
                            if (part.staves == 2)
                                xml << "        <staff>" << (si + 1) << "</staff>\n";
                            xml << "      </direction>\n";
                        }

                        const bool isRest = ev.pitches.empty();
                        const std::size_t heads = isRest ? 1 : ev.pitches.size();

                        for (std::size_t hi = 0; hi < heads; ++hi)
                        {
                            if (isRest)
                            {
                                xml << "      <note>\n";
                            }
                            else
                            {
                                const std::string xid = "n" + std::to_string (pi) + "-" + std::to_string (noteIndex++);
                                if (outNoteIds != nullptr)
                                    (*outNoteIds)[xid] = ev.pitches[hi].notes;
                                xml << "      <note id=\"" << xid << "\">\n";
                            }

                            if (hi > 0)
                                xml << "        <chord/>\n";

                            if (isRest)
                            {
                                if (ev.measureRest)
                                    xml << "        <rest measure=\"yes\"/>\n";
                                else
                                    xml << "        <rest/>\n";
                            }
                            else if (part.drum)
                            {
                                const auto dInfo = drumInfoForKey (ev.pitches[hi].spelled.midi);
                                xml << "        <unpitched>\n";
                                xml << "          <display-step>" << dInfo.step << "</display-step>\n";
                                xml << "          <display-octave>" << dInfo.octave << "</display-octave>\n";
                                xml << "        </unpitched>\n";
                            }
                            else
                            {
                                const auto& sp = ev.pitches[hi].spelled;
                                xml << "        <pitch>\n";
                                xml << "          <step>" << kStepChars[static_cast<std::size_t> (std::clamp (sp.step, 0, 6))] << "</step>\n";
                                if (sp.alter != 0)
                                    xml << "          <alter>" << sp.alter << "</alter>\n";
                                xml << "          <octave>" << sp.octave << "</octave>\n";
                                xml << "        </pitch>\n";
                            }

                            xml << "        <duration>" << ev.dur << "</duration>\n";

                            if (! isRest)
                            {
                                if (ev.pitches[hi].tieStop)
                                    xml << "        <tie type=\"stop\"/>\n";
                                if (ev.pitches[hi].tieStart)
                                    xml << "        <tie type=\"start\"/>\n";
                                if (part.drum)
                                    xml << "        <instrument id=\"" << pid << "-I" << ev.pitches[hi].spelled.midi << "\"/>\n";
                            }

                            xml << "        <voice>" << vno << "</voice>\n";

                            if (! ev.measureRest)
                            {
                                xml << "        <type>" << noteTypeFromLog2Den (ev.log2den) << "</type>\n";
                                for (int d = 0; d < ev.dots; ++d)
                                    xml << "        <dot/>\n";
                                if (accidentals.contains ({ vi, ei, hi }))
                                    xml << "        <accidental>" << accidentalName (ev.pitches[hi].spelled.alter) << "</accidental>\n";
                                if (ev.tuplet.has_value())
                                {
                                    xml << "        <time-modification>\n";
                                    xml << "          <actual-notes>" << ev.tuplet->actual << "</actual-notes>\n";
                                    xml << "          <normal-notes>" << ev.tuplet->normal << "</normal-notes>\n";
                                    xml << "          <normal-type>" << noteTypeFromLog2Den (ev.tuplet->unit) << "</normal-type>\n";
                                    xml << "        </time-modification>\n";
                                }
                            }

                            if (! isRest && (twoVoices || part.drum))
                            {
                                const bool down = part.drum ? drumInfoForKey (ev.pitches.front().spelled.midi).voiceDown : vi > 0;
                                xml << "        <stem>" << (down ? "down" : "up") << "</stem>\n";
                            }

                            if (! isRest && part.drum)
                            {
                                const auto dInfo = drumInfoForKey (ev.pitches[hi].spelled.midi);
                                if (dInfo.notehead != nullptr)
                                    xml << "        <notehead>" << dInfo.notehead << "</notehead>\n";
                            }

                            if (part.staves == 2)
                                xml << "        <staff>" << (si + 1) << "</staff>\n";

                            if (hi == 0)
                            {
                                for (const auto& [lev, what] : beams[ei])
                                    xml << "        <beam number=\"" << lev << "\">" << what << "</beam>\n";
                            }

                            const bool hasTied = (! isRest && (ev.pitches[hi].tieStop || ev.pitches[hi].tieStart));
                            const bool hasTupletNot = (hi == 0 && ev.tuplet.has_value() && (ev.tuplet->start || ev.tuplet->stop));
                            const bool hasStaccato = (hi == 0 && ! isRest && ev.staccato && ! ev.pitches[hi].tieStop);
                            if (hasTied || hasTupletNot || hasStaccato)
                            {
                                xml << "        <notations>\n";
                                if (hasTied)
                                {
                                    if (ev.pitches[hi].tieStop)
                                        xml << "          <tied type=\"stop\"/>\n";
                                    if (ev.pitches[hi].tieStart)
                                        xml << "          <tied type=\"start\"/>\n";
                                }
                                if (hasTupletNot)
                                {
                                    if (ev.tuplet->start)
                                        xml << "          <tuplet type=\"start\" number=\"1\" bracket=\"yes\" show-number=\"actual\"/>\n";
                                    if (ev.tuplet->stop)
                                        xml << "          <tuplet type=\"stop\" number=\"1\"/>\n";
                                }
                                if (hasStaccato)
                                    xml << "          <articulations><staccato/></articulations>\n";
                                xml << "        </notations>\n";
                            }

                            xml << "      </note>\n";
                        }
                    }
                }
            }

            if (mi + 1 == score.measures.size())
            {
                xml << "      <barline location=\"right\">\n";
                xml << "        <bar-style>light-heavy</bar-style>\n";
                xml << "      </barline>\n";
            }

            xml << "    </measure>\n";
        }

        xml << "  </part>\n";
    }

    xml << "</score-partwise>\n";
    return xml.str();
}

} // namespace notation_internal

std::string toMusicXml (const Score& score)
{
    return notation_internal::buildMusicXml (score, nullptr);
}

std::unique_ptr<ScorePages> engraveStaff (const Score& score, const PageSetup& setup)
{
    XmlNoteIds ids;
    const std::string xml = notation_internal::buildMusicXml (score, &ids);
    const auto headerInfo = notation_internal::headerInfoFromScore (score);

    EngraveChrome chrome;
    chrome.enabled = true;
    const double availW = std::max (10.0, setup.width - 2.0 * setup.margin);
    chrome.firstPageTopMm = notation_internal::firstPageTitleHeightMm (headerInfo, availW);
    chrome.otherPageTopMm = notation_internal::runningHeaderHeightMm (headerInfo);
    chrome.footerMm = notation_internal::pageFooterHeightMm();
    chrome.draw = [headerInfo, setup] (int page, int pageCount, Canvas& canvas)
    {
        if (page == 0)
            notation_internal::drawFirstPageTitleBlock (canvas, headerInfo, setup.width, setup.margin);
        notation_internal::drawRunningHeaderFooter (canvas, headerInfo, page, pageCount,
                                                    setup.width, setup.height, setup.margin);
    };

    return engraveMusicXml (xml, setup, ids, chrome);
}

} // namespace bl
