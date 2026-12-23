// Tests for Score quantisation, MusicXML export, jianpu tokens/engraving, page geometry, and atomic file export.
// Real MIDI checks require BARLINE_TEST_DATA (score18.mid, bingge5.mid, freljord.mid); PNG/PDF dumps are written
// when BARLINE_TEST_OUT is also set.
#include "core/Midi.h"
#include "core/ProjectEditor.h"
#include "core/TimeMap.h"
#include "notation/Canvas.h"
#include "notation/Engrave.h"
#include "notation/Score.h"
#include "notation/ScoreRender.h"
#include "notation/SvgPath.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

using namespace bl;
using Catch::Approx;

namespace
{

std::filesystem::path envPath (const char* name)
{
    const char* v = std::getenv (name);
    return (v != nullptr && *v != '\0') ? std::filesystem::path (v) : std::filesystem::path();
}

void writeBytes (const std::filesystem::path& path, const std::string& bytes)
{
    std::filesystem::create_directories (path.parent_path());
    std::ofstream out (path, std::ios::binary | std::ios::trunc);
    REQUIRE (out.good());
    out.write (bytes.data(), static_cast<std::streamsize> (bytes.size()));
    REQUIRE (out.good());
}

juce::Path vpathToJuce (const VPath& vp)
{
    juce::Path jp;
    std::size_t pi = 0;
    for (auto op : vp.ops)
    {
        switch (op)
        {
            case VPath::Op::Move:
                jp.startNewSubPath (static_cast<float> (vp.pts[pi].x), static_cast<float> (vp.pts[pi].y));
                ++pi;
                break;
            case VPath::Op::Line:
                jp.lineTo (static_cast<float> (vp.pts[pi].x), static_cast<float> (vp.pts[pi].y));
                ++pi;
                break;
            case VPath::Op::Cubic:
                jp.cubicTo (static_cast<float> (vp.pts[pi].x), static_cast<float> (vp.pts[pi].y),
                            static_cast<float> (vp.pts[pi + 1].x), static_cast<float> (vp.pts[pi + 1].y),
                            static_cast<float> (vp.pts[pi + 2].x), static_cast<float> (vp.pts[pi + 2].y));
                pi += 3;
                break;
            case VPath::Op::Close:
                jp.closeSubPath();
                break;
        }
    }
    return jp;
}

void renderPageToPng (const RecordedPage& page, double pxPerMm, const std::filesystem::path& outPath)
{
    const int w = std::max (1, static_cast<int> (std::lround (page.width * pxPerMm)));
    const int h = std::max (1, static_cast<int> (std::lround (page.height * pxPerMm)));
    juce::Image img (juce::Image::ARGB, w, h, true);
    {
        juce::Graphics g (img);
        g.fillAll (juce::Colours::white);
        g.addTransform (juce::AffineTransform::scale (static_cast<float> (pxPerMm)));
        std::map<const Glyph*, juce::Path> cache;
        for (const auto& item : page.items)
        {
            g.setColour (juce::Colour (item.argb));
            if (item.kind == RecordedPage::Item::Kind::Fill)
            {
                g.fillPath (vpathToJuce (item.path));
            }
            else if (item.kind == RecordedPage::Item::Kind::Stroke)
            {
                const auto endStyle = (item.cap == LineCap::Round) ? juce::PathStrokeType::rounded : juce::PathStrokeType::butt;
                const auto joinStyle = (item.cap == LineCap::Round) ? juce::PathStrokeType::curved : juce::PathStrokeType::mitered;
                g.strokePath (vpathToJuce (item.path), juce::PathStrokeType (static_cast<float> (item.width), joinStyle, endStyle));
            }
            else if (item.kind == RecordedPage::Item::Kind::Glyph && item.glyph != nullptr)
            {
                auto it = cache.find (item.glyph.get());
                if (it == cache.end())
                    it = cache.emplace (item.glyph.get(), vpathToJuce (item.glyph->path)).first;
                const auto& m = item.transform;
                g.fillPath (it->second, juce::AffineTransform (
                    static_cast<float> (m.a), static_cast<float> (m.c), static_cast<float> (m.tx),
                    static_cast<float> (m.b), static_cast<float> (m.d), static_cast<float> (m.ty)));
            }
        }
    }
    std::filesystem::create_directories (outPath.parent_path());
    juce::File f (juce::String::fromUTF8 (reinterpret_cast<const char*> (outPath.u8string().c_str())));
    f.deleteFile();
    juce::FileOutputStream fos (f);
    REQUIRE (fos.openedOk());
    juce::PNGImageFormat png;
    REQUIRE (png.writeImageToStream (img, fos));
}

ProjectPtr makeEmptyProject (int ppq = 960, double bpm = 120.0, int num = 4, int den = 4)
{
    auto p = std::make_shared<Project>();
    p->title = "测试曲目";
    p->subtitle = "副标题";
    p->composer = "Barline";
    p->ppq = ppq;
    p->tempos = { { 0, bpm } };
    p->timeSigs = { { 0, num, den } };
    return p;
}

void verifyVoiceDurations (const Score& score)
{
    for (std::size_t pi = 0; pi < score.parts.size(); ++pi)
    {
        const auto& part = score.parts[pi];
        REQUIRE (part.measures.size() == score.measures.size());
        for (std::size_t mi = 0; mi < score.measures.size(); ++mi)
        {
            const int expected = score.measures[mi].length;
            REQUIRE (static_cast<int> (part.measures[mi].size()) == part.staves);
            for (const auto& sm : part.measures[mi])
            {
                REQUIRE (sm.voices.size() >= 1);
                REQUIRE (sm.voices.size() <= 2);
                for (const auto& v : sm.voices)
                {
                    int sum = 0;
                    int expectedPos = 0;
                    for (const auto& ev : v.events)
                    {
                        INFO ("part=" << pi << " meas=" << mi << " pos=" << ev.pos << " expectedPos=" << expectedPos);
                        CHECK (ev.pos == expectedPos);
                        CHECK (ev.dur > 0);
                        CHECK (ev.log2den >= 0);
                        CHECK (ev.log2den <= 6);
                        sum += ev.dur;
                        expectedPos += ev.dur;
                    }
                    INFO ("part=" << pi << " meas=" << mi << " sum=" << sum << " expected=" << expected);
                    CHECK (sum == expected);
                }
            }
        }
    }
}

struct FlatAttack
{
    double onsetQ = 0.0;
    double durQ = 0.0;
    int midi = 60;
};

std::vector<FlatAttack> scoreNonDrumFlat (const Score& score)
{
    std::vector<double> measStartQ (score.measures.size(), 0.0);
    double acc = 0.0;
    for (std::size_t i = 0; i < score.measures.size(); ++i)
    {
        measStartQ[i] = acc;
        acc += static_cast<double> (score.measures[i].length) / static_cast<double> (kDiv);
    }
    const auto attacks = scoreAttacks (score);
    std::vector<FlatAttack> out;
    for (const auto& a : attacks)
    {
        if (score.parts[static_cast<std::size_t> (a.part)].drum)
            continue;
        out.push_back ({
            measStartQ[static_cast<std::size_t> (a.measure)] + static_cast<double> (a.pos) / kDiv,
            static_cast<double> (a.length) / kDiv,
            a.midi
        });
    }
    return out;
}

void compareAttacks (const std::string& label, std::vector<FlatAttack> got, std::vector<FlatAttack> want, bool checkDur = true)
{
    auto cmp = [] (const FlatAttack& a, const FlatAttack& b)
    {
        if (std::abs (a.onsetQ - b.onsetQ) > 1e-4)
            return a.onsetQ < b.onsetQ;
        if (a.midi != b.midi)
            return a.midi < b.midi;
        return a.durQ < b.durQ;
    };
    std::sort (got.begin(), got.end(), cmp);
    std::sort (want.begin(), want.end(), cmp);

    CAPTURE (label);
    INFO (label << ": got=" << got.size() << " want=" << want.size());
    std::size_t ia = 0, ib = 0;
    int diffs = 0;
    while (ia < got.size() && ib < want.size())
    {
        const bool ok = std::abs (got[ia].onsetQ - want[ib].onsetQ) <= 1e-3
                     && got[ia].midi == want[ib].midi
                     && (! checkDur || std::abs (got[ia].durQ - want[ib].durQ) <= 1e-3);
        if (ok)
        {
            ++ia;
            ++ib;
            continue;
        }
        if (diffs < 12)
        {
            std::cerr << label << " diff got=(" << got[ia].onsetQ << "," << got[ia].durQ << "," << got[ia].midi
                      << ") want=(" << want[ib].onsetQ << "," << want[ib].durQ << "," << want[ib].midi << ")\n";
        }
        ++diffs;
        if (cmp (got[ia], want[ib])) ++ia;
        else ++ib;
    }
    diffs += static_cast<int> ((got.size() - ia) + (want.size() - ib));
    CHECK (got.size() == want.size());
    CHECK (diffs == 0);
}

// Reads the MusicXML like a player: key signature, printed accidentals and bar lines must give the pitch of every
// attack, and no accidental may be printed without a reason.
void verifyPrintedAccidentals (const std::string& label, const std::string& xmlText)
{
    const auto xml = juce::parseXML (juce::String::fromUTF8 (xmlText.c_str(), static_cast<int> (xmlText.size())));
    REQUIRE (xml != nullptr);
    const std::string steps = "CDEFGAB";
    const std::map<std::string, int> names { { "flat-flat", -2 }, { "flat", -1 }, { "natural", 0 }, { "sharp", 1 }, { "double-sharp", 2 } };
    const std::array<int, 7> sharpOrder { 3, 0, 4, 1, 5, 2, 6 }; // F C G D A E B

    int wrong = 0, needless = 0;
    for (const auto* part : xml->getChildWithTagNameIterator ("part"))
    {
        std::array<int, 7> key {};
        for (const auto* measure : part->getChildWithTagNameIterator ("measure"))
        {
            struct Head { int staff, step, octave, alter; std::optional<int> printed; bool tied; };
            std::map<int, std::vector<Head>> heads; // by position
            int now = 0, last = 0;
            for (const auto* e : measure->getChildIterator())
            {
                const int duration = e->getChildElementAllSubText ("duration", "0").getIntValue();
                if (e->hasTagName ("attributes") && e->getChildByName ("key") != nullptr)
                {
                    const int fifths = e->getChildByName ("key")->getChildElementAllSubText ("fifths", "0").getIntValue();
                    key.fill (0);
                    for (int i = 0; i < std::abs (fifths); ++i)
                        key[static_cast<std::size_t> (sharpOrder[static_cast<std::size_t> (fifths > 0 ? i : 6 - i)])] = fifths > 0 ? 1 : -1;
                }
                else if (e->hasTagName ("backup"))
                {
                    now -= duration;
                }
                else if (e->hasTagName ("note"))
                {
                    if (e->getChildByName ("chord") == nullptr)
                    {
                        last = now;
                        now += duration;
                    }
                    const auto* pitch = e->getChildByName ("pitch");
                    if (pitch == nullptr)
                        continue;
                    Head h { e->getChildElementAllSubText ("staff", "1").getIntValue(),
                             static_cast<int> (steps.find (pitch->getChildElementAllSubText ("step", "C").toStdString())),
                             pitch->getChildElementAllSubText ("octave", "4").getIntValue(),
                             pitch->getChildElementAllSubText ("alter", "0").getIntValue(), std::nullopt, false };
                    if (const auto* accidental = e->getChildByName ("accidental"))
                        h.printed = names.at (accidental->getAllSubText().toStdString());
                    for (const auto* tie : e->getChildWithTagNameIterator ("tie"))
                        h.tied = h.tied || tie->getStringAttribute ("type") == "stop";
                    heads[last].push_back (h);
                }
            }

            std::map<std::tuple<int, int, int>, int> inForce;
            std::set<std::tuple<int, int, int>> unclear; // after a tie over the bar line or two alterations at once
            for (const auto& [pos, chord] : heads)
            {
                for (const auto& h : chord)
                {
                    const auto line = std::make_tuple (h.staff, h.step, h.octave);
                    const int current = inForce.contains (line) ? inForce[line] : key[static_cast<std::size_t> (h.step)];
                    if (h.tied)
                    {
                        if (h.alter != current)
                            unclear.insert (line);
                        continue;
                    }
                    const bool clash = std::any_of (chord.begin(), chord.end(), [&] (const Head& o)
                    {
                        return o.staff == h.staff && o.step == h.step && o.octave == h.octave && o.alter != h.alter;
                    });
                    const bool open = clash || unclear.contains (line);
                    if (h.printed ? *h.printed != h.alter : (open || current != h.alter))
                        ++wrong;
                    if (h.printed && ! open && current == h.alter)
                        ++needless;
                }
                for (const auto& h : chord)
                    if (h.printed)
                    {
                        inForce[{ h.staff, h.step, h.octave }] = *h.printed;
                        unclear.erase ({ h.staff, h.step, h.octave });
                    }
            }
        }
    }
    CAPTURE (label);
    CHECK (wrong == 0);
    CHECK (needless == 0);
}

// Drum hits have no pitch in jianpu, so they are counted: every written hit appears as one X.
void verifyJianpuDrumHits (const std::string& label, const Score& score)
{
    std::map<std::tuple<int, int, int>, int> balance; // part, measure, position -> written hits minus X
    for (const auto& a : scoreAttacks (score))
        if (score.parts[static_cast<std::size_t> (a.part)].drum)
            ++balance[{ a.part, a.measure, a.pos }];
    for (const auto& t : jianpuTokens (score))
        if (t.digit == "X")
            --balance[{ t.part, t.measure, t.pos }];
    CAPTURE (label);
    CHECK (std::all_of (balance.begin(), balance.end(), [] (const auto& b) { return b.second == 0; }));
}

void verifyMusicXmlAndJianpuRoundTrip (const std::string& label, const Score& score)
{
    verifyVoiceDurations (score);
    verifyJianpuDrumHits (label, score);

    const auto want = scoreNonDrumFlat (score);
    const std::string xml = toMusicXml (score);
    REQUIRE_FALSE (xml.empty());

    verifyPrintedAccidentals (label, xml);

    // Check MusicXML carries id="n<part>-<index>" on note heads.
    if (! want.empty())
        CHECK (xml.find ("<note id=\"n") != std::string::npos);

    // Check Verovio readBack matches scoreAttacks on non-drum parts.
    const auto rb = readBack (xml);
    std::vector<FlatAttack> xmlGot;
    xmlGot.reserve (rb.size());
    for (const auto& n : rb)
        xmlGot.push_back ({ n.onset, n.duration, n.midi });
    compareAttacks (label + " [MusicXML]", std::move (xmlGot), want, true);

    // Check both movable-do and fixed-do jianpu token round-trips match scoreAttacks.
    for (bool fixedDo : { false, true })
    {
        JianpuOptions jopts;
        jopts.fixedDo = fixedDo;
        const auto toks = jianpuTokens (score, jopts);
        const auto decoded = decodeJianpu (score, toks, jopts);

        std::vector<double> measStartQ (score.measures.size(), 0.0);
        double acc = 0.0;
        for (std::size_t i = 0; i < score.measures.size(); ++i)
        {
            measStartQ[i] = acc;
            acc += static_cast<double> (score.measures[i].length) / kDiv;
        }
        std::vector<FlatAttack> jGot;
        for (const auto& a : decoded)
        {
            jGot.push_back ({
                measStartQ[static_cast<std::size_t> (a.measure)] + static_cast<double> (a.pos) / kDiv,
                static_cast<double> (a.length) / kDiv,
                a.midi
            });
        }
        compareAttacks (label + (fixedDo ? " [Jianpu fixed]" : " [Jianpu movable]"), std::move (jGot), want, true);
    }
}

void verifyJianpuPageGeometry (const std::string& label, const Score& score, const PageSetup& setup,
                               const JianpuOptions& jopts = {})
{
    const auto pages = engraveJianpu (score, setup, jopts);
    REQUIRE (pages->count() >= 1);
    RecordingCanvas rc;
    for (int i = 0; i < pages->count(); ++i)
        pages->draw (i, rc);

    CAPTURE (label);
    for (std::size_t pi = 0; pi < rc.pages.size(); ++pi)
    {
        const auto& pg = rc.pages[pi];
        CHECK (pg.width == Approx (setup.width));
        CHECK (pg.height == Approx (setup.height));

        // 1. All note boxes inside page margins (small 1.5 mm allowance for outer edge stroke/accidental overhang).
        for (std::size_t ni = 0; ni < pg.notes.size(); ++ni)
        {
            const auto& b = pg.notes[ni];
            INFO (label << " p=" << pi << " note=" << ni << " box=[" << b.x0 << "," << b.y0 << ".." << b.x1 << "," << b.y1 << "]");
            CHECK (b.x0 >= setup.margin - 1.0);
            CHECK (b.y0 >= setup.margin - 1.0);
            CHECK (b.x1 <= setup.width - setup.margin + 1.0);
            CHECK (b.y1 <= setup.height - setup.margin + 1.0);
        }

        // 2. Distinct note boxes do not overlap on the page.
        int overlaps = 0;
        for (std::size_t i = 0; i < pg.notes.size(); ++i)
        {
            const auto& a = pg.notes[i];
            for (std::size_t j = i + 1; j < pg.notes.size(); ++j)
            {
                const auto& b = pg.notes[j];
                // Ignore identical ids (should not happen).
                const double ox = std::min (a.x1, b.x1) - std::max (a.x0, b.x0);
                const double oy = std::min (a.y1, b.y1) - std::max (a.y0, b.y0);
                if (ox > 0.15 && oy > 0.15)
                {
                    if (overlaps < 8)
                    {
                        std::cerr << label << " p=" << pi << " note overlap: [" << a.x0 << "," << a.y0 << ".." << a.x1 << "," << a.y1
                                  << "] vs [" << b.x0 << "," << b.y0 << ".." << b.x1 << "," << b.y1 << "]\n";
                    }
                    ++overlaps;
                }
            }
        }
        CHECK (overlaps == 0);

        // 3. Collect horizontal underline strokes and verify no small filled circle (octave dot) intersects them.
        struct HLine { double x0, x1, y0, y1; };
        std::vector<HLine> underlines;
        for (const auto& item : pg.items)
        {
            if (item.kind != RecordedPage::Item::Kind::Stroke || item.path.ops.size() != 2
                || item.path.ops[0] != VPath::Op::Move || item.path.ops[1] != VPath::Op::Line)
                continue;
            const Pt p0 = item.path.pts[0];
            const Pt p1 = item.path.pts[1];
            if (std::abs (p0.y - p1.y) < 1e-4 && item.width <= 0.30 && std::abs (p1.x - p0.x) > 1.0)
                underlines.push_back ({ std::min (p0.x, p1.x), std::max (p0.x, p1.x), p0.y - item.width * 0.5, p0.y + item.width * 0.5 });
        }

        int dotHits = 0;
        for (const auto& item : pg.items)
        {
            if (item.kind != RecordedPage::Item::Kind::Fill || item.note < 0)
                continue;
            const auto b = notation_internal::pathBounds (item.path);
            if (! b.valid)
                continue;
            const double w = b.x1 - b.x0;
            const double h = b.y1 - b.y0;
            if (w > 0.9 || h > 0.9 || w < 0.25 || h < 0.25)
                continue;
            for (const auto& ul : underlines)
            {
                if (b.x1 > ul.x0 && b.x0 < ul.x1 && b.y1 > ul.y0 && b.y0 < ul.y1)
                {
                    ++dotHits;
                    if (dotHits <= 5)
                    {
                        std::cerr << label << " dot-underline hit at y=[" << b.y0 << "," << b.y1
                                  << "] vs ul y=[" << ul.y0 << "," << ul.y1 << "]\n";
                    }
                }
            }
        }
        CHECK (dotHits == 0);
    }
}

void verifyQuantisationAgainstProject (const std::string& label, const Project& proj,
                                       const Score& score, int finestDivision)
{
    TimeMap tm (proj);
    std::vector<double> measStartQ (score.measures.size(), 0.0);
    double acc = 0.0;
    for (std::size_t i = 0; i < score.measures.size(); ++i)
    {
        measStartQ[i] = acc;
        acc += static_cast<double> (score.measures[i].length) / kDiv;
    }

    const auto attacks = scoreAttacks (score);
    // Index ScoreAttack by project note id for exact accounting (including unison merges).
    std::map<Id, const ScoreAttack*> byNoteId;
    int mergedExtraNotes = 0;
    for (const auto& a : attacks)
    {
        if (a.notes.size() > 1)
            mergedExtraNotes += static_cast<int> (a.notes.size() - 1);
        for (Id id : a.notes)
            byNoteId[id] = &a;
    }

    const double maxGridErrQ = (4.0 / finestDivision) * 0.5 + 1e-3;
    const double maxTupletErrQ = (1.0 / 3.0) * 0.5 + 1e-3; // eighth triplet half-step

    std::size_t rawCount = 0;
    int matched = 0;
    int withinHalfGrid = 0;
    double maxObservedErrQ = 0.0;
    std::vector<std::string> mergedLog;

    for (const auto& tp : proj.tracks)
    {
        if (! tp->notation.include)
            continue;
        for (const auto& n : tp->notes)
        {
            ++rawCount;
            auto it = byNoteId.find (n.id);
            if (it == byNoteId.end())
                continue;
            const auto& sa = *it->second;
            CHECK (sa.midi == n.pitch);

            const double rawBar = tm.barAt (n.start);
            const Tick bStart = tm.barStart (static_cast<int> (rawBar));
            const Tick bLen = std::max<Tick> (1, tm.barLength (static_cast<int> (rawBar)));
            const std::size_t mi = static_cast<std::size_t> (std::clamp<int> (static_cast<int> (rawBar) - score.measures.front().number,
                                                                               0, static_cast<int> (score.measures.size()) - 1));
            const double rawQ = measStartQ[mi] + (static_cast<double> (n.start - bStart) / bLen)
                                               * (static_cast<double> (score.measures[mi].length) / kDiv);
            const double scoreQ = measStartQ[static_cast<std::size_t> (sa.measure)] + static_cast<double> (sa.pos) / kDiv;
            const double err = std::abs (scoreQ - rawQ);
            maxObservedErrQ = std::max (maxObservedErrQ, err);
            if (err <= maxGridErrQ)
                ++withinHalfGrid;
            CHECK (err <= maxTupletErrQ);
            ++matched;
        }
    }

    for (const auto& a : attacks)
    {
        if (a.notes.size() > 1 && mergedLog.size() < 12)
        {
            mergedLog.push_back ("p" + std::to_string (a.part) + " m" + std::to_string (a.measure + 1)
                                 + " pos=" + std::to_string (a.pos) + " midi=" + std::to_string (a.midi)
                                 + " count=" + std::to_string (a.notes.size()));
        }
    }

    std::cout << label << ": raw=" << rawCount << " attacks=" << attacks.size()
              << " mergedExtra=" << mergedExtraNotes
              << " withinHalfGrid=" << withinHalfGrid
              << " maxErrQ=" << std::fixed << std::setprecision (4) << maxObservedErrQ << "\n";
    for (const auto& s : mergedLog)
        std::cout << "  merged: " << s << "\n";

    CHECK (matched == static_cast<int> (rawCount));
    CHECK (attacks.size() + static_cast<std::size_t> (mergedExtraNotes) == rawCount);
}

// Checks written lengths against the performance. A note may be shorter on paper only because another note of its staff
// starts at that point, longer only up to the end of the beat in which it stops, and it is staccato only as a single
// note of at least 1.5 times the sounding length. The notes of a chord share the length of the longest; on instruments
// that can hold two voices they may differ by an eighth at most.
void verifyWrittenLengths (const std::string& label, const Project& proj, const Score& score)
{
    std::map<Id, std::pair<double, double>> sounding; // note -> start, end in quarter notes from the first bar
    for (const auto& tp : proj.tracks)
        for (const auto& n : tp->notes)
            sounding[n.id] = { static_cast<double> (n.start - score.measures.front().start) / proj.ppq,
                               static_cast<double> (n.start + n.dur - score.measures.front().start) / proj.ppq };

    constexpr double kTolerance = 1.0 / 6.0 + 1e-3; // half a step of an eighth triplet, as for the onsets
    int cut = 0, lengthened = 0, staccato = 0, wrong = 0;
    for (const auto& part : score.parts)
    {
        if (part.drum)
            continue;
        for (int staff = 0; staff < part.staves; ++staff)
        {
            struct Written { double start = 0.0, end = 0.0; std::vector<Id> notes; bool staccato = false, tied = false; };
            std::vector<Written> written;
            std::set<long long> onsets; // in kDiv units
            std::map<std::pair<std::size_t, int>, std::size_t> open; // voice, pitch -> note still tied
            long long barStart = 0;
            for (std::size_t mi = 0; mi < score.measures.size(); ++mi)
            {
                const auto& voices = part.measures[mi][static_cast<std::size_t> (staff)].voices;
                for (std::size_t vi = 0; vi < voices.size(); ++vi)
                    for (const auto& ev : voices[vi].events)
                        for (const auto& p : ev.pitches)
                        {
                            const auto key = std::make_pair (vi, p.spelled.midi);
                            const double end = static_cast<double> (barStart + ev.pos + ev.dur) / kDiv;
                            if (const auto it = open.find (key); p.tieStop && it != open.end())
                            {
                                written[it->second].end = end;
                                written[it->second].staccato |= ev.staccato;
                                if (! p.tieStart)
                                    open.erase (it);
                                continue;
                            }
                            onsets.insert (barStart + ev.pos);
                            written.push_back ({ static_cast<double> (barStart + ev.pos) / kDiv, end, p.notes, ev.staccato, p.tieStart });
                            if (p.tieStart)
                                open[key] = written.size() - 1;
                        }
                barStart += score.measures[mi].length;
            }

            std::map<std::pair<double, double>, std::pair<double, double>> chords; // written start, end -> longest end, length
            for (const auto& w : written)
                for (Id id : w.notes)
                {
                    auto& longest = chords[{ w.start, w.end }];
                    longest.first = std::max (longest.first, sounding[id].second);
                    longest.second = std::max (longest.second, sounding[id].second - sounding[id].first);
                }

            const bool oneVoice = part.family == Family::Winds || part.family == Family::Brass || part.family == Family::Voice
                               || part.family == Family::Bowed;
            for (const auto& w : written)
            {
                const auto [end, length] = chords[{ w.start, w.end }];
                double ownEnd = 0.0;
                for (Id id : w.notes)
                    ownEnd = std::max (ownEnd, sounding[id].second);
                bool ok = oneVoice || end - ownEnd <= 0.5 + kTolerance;
                if (w.end < end - kTolerance)
                {
                    ++cut;
                    ok = ok && onsets.contains (std::llround (w.end * kDiv));
                }
                else if (w.end > end + kTolerance)
                {
                    ++lengthened;
                    ok = ok && w.end <= std::ceil (std::max (end, w.start + 1e-3) - 1e-3) + 1e-6;
                }
                if (w.staccato)
                {
                    ++staccato;
                    ok = ok && ! w.tied && w.end - w.start >= 1.5 * length - 2e-3;
                }
                if (! ok && ++wrong <= 8)
                    std::cerr << label << " " << part.name << " length: written " << w.start << ".." << w.end << " sounds to " << end
                              << (w.staccato ? " staccato" : "") << (w.tied ? " tied" : "") << "\n";
            }
        }
    }
    std::cout << label << ": cut at a later onset=" << cut << " lengthened inside the beat=" << lengthened << " staccato=" << staccato << "\n";
    CHECK (wrong == 0);
}

int findTrackByHint (const Project& proj, std::initializer_list<const char*> hints, bool wantDrum = false)
{
    for (std::size_t i = 0; i < proj.tracks.size(); ++i)
    {
        if (proj.tracks[i]->drum != wantDrum)
            continue;
        std::string name = proj.tracks[i]->name;
        std::string lower = name;
        for (char& c : lower)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char> (c - 'A' + 'a');
        for (const char* h : hints)
            if (name.find (h) != std::string::npos || lower.find (h) != std::string::npos)
                return static_cast<int> (i);
    }
    return -1;
}

void dumpPages (const ScorePages& pages, const std::string& title, const std::string& author,
                const std::filesystem::path& outDir, const std::string& stem, int maxPngPages)
{
    if (outDir.empty())
        return;
    PdfCanvas pdf (title, author);
    RecordingCanvas rec;
    for (int i = 0; i < pages.count(); ++i)
    {
        pages.draw (i, pdf);
        if (i < maxPngPages)
            pages.draw (i, rec);
    }
    writeBytes (outDir / (stem + ".pdf"), pdf.finish());
    // 1 mm = 8 px as requested in task brief.
    for (std::size_t i = 0; i < rec.pages.size(); ++i)
        renderPageToPng (rec.pages[i], 8.0, outDir / (stem + "_p" + std::to_string (i + 1) + ".png"));
}

} // namespace

// ---------------------------------------------------------------- Unit tests

TEST_CASE ("All 30 key signatures (-7..+7 major and minor) round-trip MusicXML and Jianpu", "[score][keys]")
{
    const std::array<int, 12> offsets { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
    for (int fifths = -7; fifths <= 7; ++fifths)
    {
        for (bool minor : { false, true })
        {
            ProjectEditor ed (makeEmptyProject (960, 120.0, 4, 4));
            ed.meta().keySigs = { { 0, fifths, minor } };
            auto& tr = ed.addTrack ("Melody");
            tr.family = Family::Winds;
            for (std::size_t i = 0; i < offsets.size(); ++i)
                ed.addNote (tr.id, { 0, static_cast<Tick> (i * 480), 480, static_cast<std::uint8_t> (60 + offsets[i]), 90, 64, 0 });
            const auto proj = ed.finish();
            const Score score = buildScore (*proj, {});
            const std::string tag = "fifths=" + std::to_string (fifths) + (minor ? "m" : "M");
            verifyMusicXmlAndJianpuRoundTrip (tag, score);

            // G# in A minor must be spelled as G# (step=4, alter=+1), not Ab.
            if (fifths == 0 && minor)
            {
                bool foundGSharp = false;
                for (const auto& m : score.parts[0].measures)
                    for (const auto& ev : m[0].voices[0].events)
                        for (const auto& p : ev.pitches)
                            if (p.spelled.midi == 68)
                                foundGSharp = (p.spelled.step == 4 && p.spelled.alter == 1);
                CHECK (foundGSharp);
            }
        }
    }
}

TEST_CASE ("Time signatures 4/4, 3/4, 2/4, 6/8, 7/8, 5/4 and mid-piece changes", "[score][metre]")
{
    ProjectEditor ed (makeEmptyProject (960, 110.0, 4, 4));
    ed.meta().timeSigs = {
        { 0, 4, 4 },
        { 3840, 3, 4 },
        { 6720, 2, 4 },
        { 8640, 6, 8 },
        { 11520, 7, 8 },
        { 14880, 5, 4 },
    };
    auto& tr = ed.addTrack ("Lead");
    TimeMap tm (ed.view());
    for (int bar = 1; bar <= 6; ++bar)
    {
        const Tick b0 = tm.barStart (bar);
        const Tick bLen = tm.barLength (bar);
        for (Tick t = 0; t < bLen; t += 480)
            ed.addNote (tr.id, { 0, b0 + t, std::min<Tick> (480, bLen - t), static_cast<std::uint8_t> (60 + (bar + t / 480) % 12), 96, 64, 0 });
    }
    const auto proj = ed.finish();
    const Score score = buildScore (*proj, {});
    REQUIRE (score.measures.size() == 6);
    CHECK (score.measures[0].length == 4 * kDiv);
    CHECK (score.measures[1].length == 3 * kDiv);
    CHECK (score.measures[2].length == 2 * kDiv);
    CHECK (score.measures[3].length == 3 * kDiv);
    CHECK (score.measures[4].length == (7 * kDiv) / 2);
    CHECK (score.measures[5].length == 5 * kDiv);
    verifyMusicXmlAndJianpuRoundTrip ("mixed-metres", score);
    verifyJianpuPageGeometry ("mixed-metres", score, PageSetup {});
}

TEST_CASE ("Synthetic edge cases: tuplets, ties, pickup, voices, short notes, overlaps, empty, drums, transpose", "[score][edge]")
{
    SECTION ("Triplet, triplet with rest, quintuplet")
    {
        ProjectEditor ed (makeEmptyProject (960, 120.0, 4, 4));
        auto& tr = ed.addTrack ("Flute");
        // Beat 1: triplet (3 notes in 960 ticks -> 320 each)
        ed.addNote (tr.id, { 0, 0, 320, 60, 90, 64, 0 });
        ed.addNote (tr.id, { 0, 320, 320, 62, 90, 64, 0 });
        ed.addNote (tr.id, { 0, 640, 320, 64, 90, 64, 0 });
        // Beat 2: triplet with rest in middle
        ed.addNote (tr.id, { 0, 960, 320, 65, 90, 64, 0 });
        ed.addNote (tr.id, { 0, 1600, 320, 67, 90, 64, 0 });
        // Beat 3: quintuplet (5 notes in 960 ticks -> 192 each)
        for (int i = 0; i < 5; ++i)
            ed.addNote (tr.id, { 0, 1920 + i * 192, 192, static_cast<std::uint8_t> (69 + i), 90, 64, 0 });
        // Beat 4: quarter note
        ed.addNote (tr.id, { 0, 2880, 960, 72, 90, 64, 0 });

        const auto proj = ed.finish();
        const Score score = buildScore (*proj, {});
        verifyMusicXmlAndJianpuRoundTrip ("tuplets", score);
        verifyJianpuPageGeometry ("tuplets", score, PageSetup {});

        bool saw3 = false, saw5 = false;
        for (const auto& ev : score.parts[0].measures[0][0].voices[0].events)
        {
            if (ev.tuplet && ev.tuplet->actual == 3) saw3 = true;
            if (ev.tuplet && ev.tuplet->actual == 5) saw5 = true;
        }
        CHECK (saw3);
        CHECK (saw5);
    }

    SECTION ("Cross-bar sustained tie, ultra-short notes, overlap, unison merge, and pickup")
    {
        ProjectEditor ed (makeEmptyProject (960, 120.0, 4, 4));
        auto& tr = ed.addTrack ("Erhu");
        tr.arts = { { "长音", {}, 110, 0, 0 }, { "拨弦", {}, 45, 0, 0 } };
        // Sustained note starting beat 4 of bar 1 and lasting through bar 2 into bar 3 beat 2.
        ed.addNote (tr.id, { 0, 2880, 5760, 62, 95, 64, 0 });
        // Ultra-short slide artifact (5 ticks) and overlapping same-pitch notes.
        ed.addNote (tr.id, { 0, 8640, 5, 64, 70, 64, 1 });
        ed.addNote (tr.id, { 0, 8650, 480, 64, 92, 64, 1 }); // unison-merges with 5-tick note at beat 3 start
        ed.addNote (tr.id, { 0, 9600, 1200, 67, 90, 64, 0 });
        ed.addNote (tr.id, { 0, 10080, 480, 67, 90, 64, 0 }); // same-pitch overlap trimmed

        const auto proj = ed.finish();
        const Score score = buildScore (*proj, {});
        verifyMusicXmlAndJianpuRoundTrip ("ties-overlap-short", score);
        verifyJianpuPageGeometry ("ties-overlap-short", score, PageSetup {});

        // Verify no 128th rests or shorter events were created.
        for (const auto& m : score.parts[0].measures)
            for (const auto& v : m[0].voices)
                for (const auto& ev : v.events)
                    CHECK (ev.log2den <= 6);

        // Verify unison merging recorded >1 project note ID.
        const auto atts = scoreAttacks (score);
        bool sawMerged = false;
        for (const auto& a : atts)
            if (a.notes.size() > 1)
                sawMerged = true;
        CHECK (sawMerged);

        // Verify articulation text change emitted.
        int textCount = 0;
        for (const auto& m : score.parts[0].measures)
            for (const auto& v : m[0].voices)
                for (const auto& ev : v.events)
                    if (! ev.text.empty())
                        ++textCount;
        CHECK (textCount >= 2);
    }

    SECTION ("Two voices and 3-voice reduction keep all onsets")
    {
        ProjectEditor ed (makeEmptyProject (960, 120.0, 4, 4));
        auto& tr = ed.addTrack ("Poly");
        ed.addNote (tr.id, { 0, 0, 3840, 48, 90, 64, 0 });     // whole bass
        ed.addNote (tr.id, { 0, 0, 1920, 64, 90, 64, 0 });     // half inner
        ed.addNote (tr.id, { 0, 960, 1920, 67, 90, 64, 0 });   // overlapping 3rd voice
        ed.addNote (tr.id, { 0, 1920, 1920, 72, 90, 64, 0 });  // upper

        const auto proj = ed.finish();
        const Score score = buildScore (*proj, {});
        verifyMusicXmlAndJianpuRoundTrip ("poly-voices", score);
        CHECK (scoreAttacks (score).size() == 4);
    }

    SECTION ("Empty track, drum-only score, chords, and transposing Horn in F")
    {
        {
            ProjectEditor ed (makeEmptyProject());
            ed.addTrack ("Empty");
            const auto proj = ed.finish();
            const Score score = buildScore (*proj, {});
            verifyVoiceDurations (score);
            verifyJianpuPageGeometry ("empty", score, PageSetup {});
        }
        {
            ProjectEditor ed (makeEmptyProject());
            auto& dr = ed.addTrack ("架子鼓");
            dr.drum = true;
            dr.family = Family::Drums;
            for (int b = 0; b < 4; ++b)
            {
                ed.addNote (dr.id, { 0, b * 960, 240, 36, 100, 64, 0 });
                ed.addNote (dr.id, { 0, b * 960, 240, 42, 85, 64, 0 });
                ed.addNote (dr.id, { 0, b * 960 + 480, 240, 42, 80, 64, 0 });
                if (b % 2 == 1)
                    ed.addNote (dr.id, { 0, b * 960, 240, 38, 105, 64, 0 });
            }
            const auto proj = ed.finish();
            const Score score = buildScore (*proj, {});
            verifyVoiceDurations (score);
            const std::string xml = toMusicXml (score);
            CHECK (xml.find ("<unpitched>") != std::string::npos);
            CHECK (xml.find ("<notehead>x</notehead>") != std::string::npos);
            verifyJianpuPageGeometry ("drums", score, PageSetup {});
        }
        {
            ProjectEditor ed (makeEmptyProject());
            auto& horn = ed.addTrack ("圆号 (F)");
            horn.notation.transpose = 7;
            horn.family = Family::Brass;
            ed.addNote (horn.id, { 0, 0, 3840, 60, 96, 64, 0 }); // sounding C4 -> written G4
            ScoreOptions sopts;
            sopts.chordSymbols = true;
            const auto proj = ed.finish();
            const Score score = buildScore (*proj, sopts);
            const std::string xml = toMusicXml (score);
            CHECK (xml.find ("<transpose>") != std::string::npos);
            CHECK (xml.find ("<harmony>") != std::string::npos);
            verifyMusicXmlAndJianpuRoundTrip ("horn-transpose", score);
        }
    }
}

TEST_CASE ("exportScore sanitizes Windows filenames, handles collisions, and writes atomically", "[score][export]")
{
    const auto tmpDir = std::filesystem::temp_directory_path() / "barline_score_export_test";
    std::error_code ec;
    std::filesystem::remove_all (tmpDir, ec);

    ProjectEditor ed (makeEmptyProject());
    auto& tr = ed.addTrack ("笛:声/部*?");
    tr.family = Family::Winds;
    ed.addNote (tr.id, { 0, 0, 960, 60, 90, 64, 0 });
    ed.addNote (tr.id, { 0, 960, 960, 62, 90, 64, 0 });
    ed.addNote (tr.id, { 0, 1920, 960, 64, 90, 64, 0 });
    ed.addNote (tr.id, { 0, 2880, 960, 65, 90, 64, 0 });
    const auto proj = ed.finish();

    ScoreExport ex;
    ex.kind = NotationKind::Jianpu;
    ex.format = ScoreFormat::Pdf;
    ex.parts = true;

    const auto target = tmpDir / "test_score.pdf";
    const auto w1 = exportScore (*proj, ex, target);
    REQUIRE (w1.size() == 2);
    CHECK (std::filesystem::exists (w1[0]));
    CHECK (std::filesystem::exists (w1[1]));

    // Second export to same target appends _2 instead of overwriting.
    ex.parts = false;
    const auto w2 = exportScore (*proj, ex, target);
    REQUIRE (w2.size() == 1);
    CHECK (w2[0] != w1[0]);
    CHECK (w2[0].stem().u8string().find (u8"_2") != std::u8string::npos);

    // MusicXML & SVG export smoke tests.
    ex.format = ScoreFormat::MusicXml;
    const auto wx = exportScore (*proj, ex, tmpDir / "out.musicxml");
    REQUIRE (wx.size() == 1);
    ex.format = ScoreFormat::Svg;
    const auto ws = exportScore (*proj, ex, tmpDir / "out.svg");
    REQUIRE (ws.size() >= 1);

    // Confirm no stray temp files left behind.
    for (const auto& entry : std::filesystem::directory_iterator (tmpDir))
        CHECK (entry.path().filename().string().find (".tmp.") == std::string::npos);

    std::filesystem::remove_all (tmpDir, ec);
}

// ---------------------------------------------------------------- Real MIDI integration & visual dump tests

TEST_CASE ("Real MIDI files quantise, round-trip MusicXML/Jianpu, and dump PNG/PDF outputs", "[score][real]")
{
    const auto dataDir = envPath ("BARLINE_TEST_DATA");
    if (dataDir.empty())
        SKIP ("BARLINE_TEST_DATA not set");
    const auto outDir = envPath ("BARLINE_TEST_OUT");

    const std::vector<std::string> files { "score18.mid", "bingge5.mid", "freljord.mid" };
    for (const auto& fname : files)
    {
        const auto midiPath = dataDir / fname;
        if (! std::filesystem::exists (midiPath))
            continue;

        const auto t0 = std::chrono::steady_clock::now();
        CAPTURE (fname);
        auto proj = importMidiFile (midiPath);
        REQUIRE (proj != nullptr);

        ScoreOptions sopts;
        sopts.finestDivision = 32;
        sopts.tuplets = true;
        const Score score = buildScore (*proj, sopts);
        REQUIRE_FALSE (score.parts.empty());

        verifyQuantisationAgainstProject (fname, *proj, score, sopts.finestDivision);
        verifyWrittenLengths (fname, *proj, score);
        verifyMusicXmlAndJianpuRoundTrip (fname, score);

        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds> (
            std::chrono::steady_clock::now() - t0).count();
        std::cout << fname << " full check done in " << ms << " ms ("
                  << score.parts.size() << " parts, " << score.measures.size() << " bars)\n";

        if (! outDir.empty() && fname == "score18.mid")
        {
            PageSetup setup;
            setup.width = 210.0;
            setup.height = 297.0;
            setup.margin = 14.0;
            setup.autoScale = true;
            setup.barNumbers = true;

            ScoreOptions titled = sopts;
            titled.title = "示例曲目 · 民乐合奏";
            titled.composer = "作曲者";

            // Requested single-part jianpu checks: dizi, erhu, pipa (p1-2), piano (p1-2), drums (p1).
            auto exportPart = [&] (const char* tag, const char* subtitle, std::initializer_list<const char*> hints, bool isDrum, int maxPng)
            {
                const int ti = findTrackByHint (*proj, hints, isDrum);
                if (ti < 0)
                {
                    std::cout << "  (track not found for " << tag << ")\n";
                    return;
                }
                ScoreOptions po = titled;
                po.subtitle = subtitle;
                po.tracks = { proj->tracks[static_cast<std::size_t> (ti)]->id };
                const Score ps = buildScore (*proj, po);
                const auto jp = engraveJianpu (ps, setup, {});
                dumpPages (*jp, ps.title, ps.composer, outDir, std::string ("score18_jianpu_") + tag, maxPng);
                verifyJianpuPageGeometry (std::string ("score18_jianpu_") + tag, ps, setup, {});

                if (std::string (tag) == "piano")
                {
                    ScoreOptions pso = titled;
                    pso.subtitle = "钢琴分谱（五线谱）";
                    pso.tracks = po.tracks;
                    const Score pss = buildScore (*proj, pso);
                    const auto sp = engraveStaff (pss, setup);
                    dumpPages (*sp, pss.title, pss.composer, outDir, "score18_staff_piano", 1);
                }
            };

            exportPart ("dizi",  "竹笛分谱（简谱）", { "竹笛", "笛", "dizi", "flute" }, false, 2);
            exportPart ("erhu",  "二胡分谱（简谱）", { "二胡", "erhu" }, false, 2);
            exportPart ("pipa",  "琵琶分谱（简谱）", { "琵琶", "pipa" }, false, 2);
            exportPart ("piano", "钢琴分谱（简谱）", { "钢琴", "piano" }, false, 2);
            exportPart ("drums", "架子鼓分谱（简谱）", { "架子鼓", "鼓", "drum", "perc" }, true, 1);

            // Full score jianpu + staff (pages 1-2 PNG + full PDF).
            PageSetup fullSetup = setup;
            fullSetup.hideEmptyStaves = true;
            ScoreOptions fullJOpts = titled;
            fullJOpts.subtitle = "总谱（简谱）";
            const Score fullJScore = buildScore (*proj, fullJOpts);
            const auto jpFull = engraveJianpu (fullJScore, fullSetup, {});
            dumpPages (*jpFull, fullJScore.title, fullJScore.composer, outDir, "score18_jianpu_full", 2);
            verifyJianpuPageGeometry ("score18_jianpu_full", fullJScore, fullSetup, {});

            ScoreOptions fullSOpts = titled;
            fullSOpts.subtitle = "总谱（五线谱）";
            const Score fullSScore = buildScore (*proj, fullSOpts);
            const auto stFull = engraveStaff (fullSScore, fullSetup);
            dumpPages (*stFull, fullSScore.title, fullSScore.composer, outDir, "score18_staff_full", 2);
        }
    }
}
