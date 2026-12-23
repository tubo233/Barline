#include "NotationCommon.h"
#include "NoteValues.h"
#include "ScoreRender.h"
#include "SvgPath.h"
#include "core/ProjectEditor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace bl
{

using notation_internal::accidentalWidthMm;
using notation_internal::describeKey;
using notation_internal::drawAccidentalSymbol;
using notation_internal::drawFirstPageTitleBlock;
using notation_internal::drawJianpuKeyLabel;
using notation_internal::drawQuarterNoteSymbol;
using notation_internal::drawRunningHeaderFooter;
using notation_internal::drumInfoForKey;
using notation_internal::firstPageTitleHeightMm;
using notation_internal::floorDiv;
using notation_internal::formatTempoValue;
using notation_internal::headerInfoFromScore;
using notation_internal::JianpuHeaderMeta;
using notation_internal::jianpuTonicOctave;
using notation_internal::kStepPc;
using notation_internal::makeMetre;
using notation_internal::measureJianpuKeyLabel;
using notation_internal::Metre;
using notation_internal::normalizeForJianpu;
using notation_internal::PageHeaderInfo;
using notation_internal::pageFooterHeightMm;
using notation_internal::pathBounds;
using notation_internal::runningHeaderHeightMm;
using notation_internal::spellMidi;
using notation_internal::splitIntoValues;
using notation_internal::WrittenValue;

namespace
{

int eventUnderlines (const ScoreEvent& ev)
{
    if (ev.measureRest)
        return 0;
    return ev.log2den >= 3 ? (ev.log2den - 2) : 0;
}

int eventDashes (const ScoreEvent& ev)
{
    if (ev.measureRest || ev.pitches.empty())
        return 0;
    if (ev.log2den == 0)
        return ev.dots == 1 ? 5 : 3;
    if (ev.log2den == 1)
        return ev.dots == 1 ? 2 : 1;
    return 0;
}

int eventDots (const ScoreEvent& ev)
{
    if (ev.measureRest)
        return 0;
    if (ev.pitches.empty())
        return ev.dots;
    // Half and whole notes carry augmentation dashes instead of dots.
    if (ev.log2den <= 1)
        return 0;
    return ev.dots;
}

struct JianpuPitchInfo
{
    std::string digit; // "1".."7"
    int degree = 0;    // 0..6
    int octaveDots = 0;
    int relAlter = 0;  // -1, 0, +1 relative to key signature
    int shownAcc = 0;  // 0 none, -1 flat, 1 sharp, 2 natural shown
};

// Degree, octave and alteration of a note before the part's octave shift.
JianpuPitchInfo jianpuPitch (const ScorePart& part, const ScoreMeasure& meas, const ScorePitch& sp, const JianpuOptions& opts)
{
    JianpuPitchInfo out;
    const auto key = describeKey (opts.fixedDo ? 0 : meas.fifths, opts.fixedDo ? false : meas.minor);
    const int tonicOct = jianpuTonicOctave (meas.fifths, opts.fixedDo);

    Spelled s = sp.spelled;
    if (opts.fixedDo)
    {
        s = spellMidi (sp.spelled.midi, 0, false, -1, -1);
    }
    else if (part.transpose != 0)
    {
        // Jianpu full scores display concert pitch matching the top-left 1=... key signature.
        s = spellMidi (sp.spelled.midi, meas.fifths, meas.minor, -1, -1);
    }
    normalizeForJianpu (sp.spelled.midi, key.alters, s.step, s.alter, s.octave);

    const int relDiat = (s.octave * 7 + s.step) - (tonicOct * 7 + key.majorStep);
    out.octaveDots = floorDiv (relDiat, 7);
    out.degree = relDiat - out.octaveDots * 7;
    out.digit = std::string (1, static_cast<char> ('1' + out.degree));
    out.relAlter = std::clamp (s.alter - key.alters[static_cast<std::size_t> (std::clamp (s.step, 0, 6))], -1, 1);
    return out;
}

struct PlacedNoteHead
{
    JianpuPitchInfo info;
    std::vector<Id> ids;
    bool tieStart = false;
    bool tieStop = false;
    double centerYOffset = 0.0; // relative to row baseline (<= 0 when stacked upward)
    double topExt = 0.0;        // above baseline
    double botExt = 0.0;        // below baseline (excluding row underlines for lowest note)
};

struct DrumHitDraw
{
    int midi = 60;
    int laneIdx = 0;
    std::vector<Id> ids;
    const char* head = nullptr; // nullptr, "x", "circle-x", "diamond", "triangle"
};

struct RenderedEvent
{
    int pos = 0;
    int dur = 0;
    int underlines = 0;
    int beatMaxUnderlines = 0;
    int dashes = 0;
    int dots = 0;
    bool isRest = false;
    bool barRest = false; // drums: one sign for a bar in which nothing plays
    bool staccato = false;
    std::string text;
    std::optional<Tuplet> tuplet;
    std::vector<PlacedNoteHead> heads; // low to high
    std::vector<DrumHitDraw> drumHits;
    double aboveY = 0.0; // max height above row baseline
    double belowY = 0.0; // max depth below row baseline (including underlines + low octave dots)
};

int voiceRows (const ScorePart& part, std::size_t measure, std::size_t staff)
{
    if (part.drum)
        return 1; // all drums share one rhythm; the lanes tell them apart
    if (measure >= part.measures.size() || staff >= part.measures[measure].size())
        return 0;
    return static_cast<int> (part.measures[measure][staff].voices.size());
}

// Turns the score into jianpu symbols, measure by measure in score order: accidentals last until the bar line and ties
// carry over it. The renderer and jianpuTokens() both read the result, so what is tested is what is drawn.
class JianpuEncoder
{
public:
    JianpuEncoder (const Score& score, const JianpuOptions& opts) : score_ (score), opts_ (opts)
    {
        for (int pi = 0; pi < static_cast<int> (score.parts.size()); ++pi)
            shifts_.push_back (jianpuOctaveShift (score, pi, opts));
    }

    void startMeasure (std::size_t measure)
    {
        measure_ = measure;
        accidentals_.clear();
        const auto& m = score_.measures[measure];
        metre_ = makeMetre (m.num, m.den, m.length);
    }

    const Metre& metre() const { return metre_; }

    std::vector<RenderedEvent> events (int part, int staff, int voice)
    {
        const auto& p = score_.parts[static_cast<std::size_t> (part)];
        const auto& staffMeasure = p.measures[measure_][static_cast<std::size_t> (staff)];
        if (p.drum)
            return drumEvents (staffMeasure);

        std::vector<RenderedEvent> list;
        for (const auto& ev : staffMeasure.voices[static_cast<std::size_t> (voice)].events)
        {
            if (ev.pitches.empty() && ! ev.tuplet)
            {
                appendRest (list, ev);
                continue;
            }
            RenderedEvent re;
            re.pos = ev.pos;
            re.dur = ev.dur;
            re.underlines = eventUnderlines (ev);
            re.dashes = eventDashes (ev);
            re.dots = eventDots (ev);
            re.isRest = ev.pitches.empty();
            re.staccato = ev.staccato && ! re.isRest;
            re.text = ev.text;
            re.tuplet = ev.tuplet;
            for (const auto& sp : ev.pitches)
                re.heads.push_back ({ encode (p, sp, { part, staff, voice }), sp.notes, sp.tieStart, sp.tieStop });
            list.push_back (std::move (re));
        }
        return list;
    }

private:
    static RenderedEvent makeRest (int pos, const WrittenValue& v)
    {
        RenderedEvent re;
        re.pos = pos;
        re.dur = v.dur;
        re.underlines = std::max (0, v.log2den - 2);
        re.dots = v.dots;
        re.isRest = true;
        return re;
    }

    // Rests that cover whole beats become one 0 per beat.
    void appendRest (std::vector<RenderedEvent>& list, const ScoreEvent& ev) const
    {
        const int end = ev.pos + ev.dur;
        bool wholeBeats = false;
        for (const auto& [b0, b1] : metre_.beats)
        {
            if (b0 < ev.pos || b1 > end)
                continue;
            for (const auto& v : splitIntoValues (b0, b1, metre_, true))
                list.push_back (makeRest (b0, v));
            wholeBeats = true;
        }
        if (! wholeBeats)
            list.push_back (makeRest (ev.pos, { ev.dur, ev.log2den, ev.dots }));
    }

    // Merges the two voices of a drum staff into one rhythm: a hit lasts until any other drum plays or the beat ends,
    // so a 0 only stands where the whole kit is silent.
    std::vector<RenderedEvent> drumEvents (const ScoreStaffMeasure& staffMeasure) const
    {
        std::map<int, RenderedEvent> hits;
        for (const auto& voice : staffMeasure.voices)
            for (const auto& ev : voice.events)
                for (const auto& sp : ev.pitches)
                {
                    auto& re = hits[ev.pos];
                    re.pos = ev.pos;
                    re.drumHits.push_back ({ sp.spelled.midi, 0, sp.notes, drumInfoForKey (sp.spelled.midi).notehead });
                    if (re.text.empty())
                        re.text = ev.text;
                }

        std::vector<RenderedEvent> list;
        if (hits.empty())
        {
            RenderedEvent re;
            re.dur = metre_.length;
            re.isRest = true;
            re.barRest = true;
            list.push_back (std::move (re));
            return list;
        }

        auto addRests = [&] (int from, int to)
        {
            for (const auto& v : splitIntoValues (from, to, metre_, true))
            {
                list.push_back (makeRest (from, v));
                from += v.dur;
            }
        };
        for (const auto& [b0, b1] : metre_.beats)
        {
            auto it = hits.lower_bound (b0);
            addRests (b0, it != hits.end() ? std::min (b1, it->first) : b1);
            for (; it != hits.end() && it->first < b1; ++it)
            {
                const auto next = std::next (it);
                const int end = next != hits.end() ? std::min (b1, next->first) : b1;
                const auto v = splitIntoValues (it->first, end, metre_, false).front();
                auto& re = it->second;
                re.dur = v.dur;
                re.underlines = std::max (0, v.log2den - 2);
                re.dots = v.dots;
                list.push_back (std::move (re));
                addRests (it->first + v.dur, end);
            }
        }
        return list;
    }

    struct Row { int part, staff, voice; };

    JianpuPitchInfo encode (const ScorePart& part, const ScorePitch& sp, const Row& row)
    {
        auto out = jianpuPitch (part, score_.measures[measure_], sp, opts_);
        out.octaveDots -= shifts_[static_cast<std::size_t> (row.part)];

        const auto tieKey = std::make_tuple (row.part, row.staff, row.voice, out.degree, out.octaveDots);
        auto& inForce = accidentals_[{ row.part, row.staff, out.octaveDots, out.degree }]; // 0 at the start of a bar
        if (sp.tieStop)
        {
            const auto tie = openTies_.find (tieKey);
            if (tie != openTies_.end() && tie->second == sp.spelled.midi)
            {
                // A tied note repeats no accidental. After one that came over the bar line, the next attack always
                // prints its own, even a natural.
                if (out.relAlter != inForce)
                    inForce = kUnclear;
                if (! sp.tieStart)
                    openTies_.erase (tie);
                return out;
            }
        }

        if (out.relAlter != inForce)
            out.shownAcc = out.relAlter == 0 ? 2 : out.relAlter;
        inForce = out.relAlter;
        if (sp.tieStart)
            openTies_[tieKey] = sp.spelled.midi;
        return out;
    }

    static constexpr int kUnclear = 99;

    const Score& score_;
    JianpuOptions opts_;
    std::vector<int> shifts_;
    std::size_t measure_ = 0;
    Metre metre_;
    std::map<std::tuple<int, int, int, int>, int> accidentals_; // part, staff, octave, degree
    std::map<std::tuple<int, int, int, int, int>, int> openTies_; // part, staff, voice, degree, octave -> pitch
};

// "高两个八度" for +2; what the player has to know when a part is written away from its sounding octave.
std::string octaveShiftText (int shift)
{
    constexpr std::array<const char*, 5> kCounts { { "", "一", "两", "三", "四" } };
    const auto n = static_cast<std::size_t> (std::clamp (std::abs (shift), 0, 4));
    return std::string (shift > 0 ? "高" : "低") + kCounts[n] + "个八度";
}
constexpr const char* kOctaveShiftLead = "实际音高比记谱";

// ---------------------------------------------------------------- Layout structures

struct DrumLane
{
    std::string label;
    std::vector<int> keys;
};

struct MeasureUnit
{
    int startMeas = 0; // index into score.measures
    int count = 1;     // > 1 for multi-measure rests
    bool multiRest = false;
    bool showKeyChange = false;
    bool showTimeChange = false;
    double prefixW = 0.0;
    double minW = 0.0;
    double natW = 0.0;
    // Time-point x positions (normalized inside content area [0..contentW]) computed per system.
    std::vector<int> timePoints;
    std::vector<double> timeMinW;
    std::vector<double> timeNatW;
    std::vector<double> timeAccW; // room for accidentals before the digit, part of the widths above
};

struct LaidOutMeasure
{
    int unitIdx = 0;
    double x0 = 0.0;
    double x1 = 0.0;
    double contentX0 = 0.0;
    double contentX1 = 0.0;
    std::map<int, double> posX; // kDiv pos -> center x of digit column
    double posWidth (int pos, int dur, int measLen) const;
};

double LaidOutMeasure::posWidth (int pos, int dur, int measLen) const
{
    auto it = posX.find (pos);
    if (it == posX.end())
        return 4.0;
    auto next = posX.upper_bound (pos);
    if (next != posX.end() && next->first < pos + dur)
        return std::max (2.0, next->second - it->second);
    if (pos + dur >= measLen)
        return std::max (2.0, contentX1 - it->second);
    auto endIt = posX.lower_bound (pos + dur);
    if (endIt != posX.end())
        return std::max (2.0, endIt->second - it->second);
    return std::max (2.0, contentX1 - it->second);
}

struct RowMetrics
{
    int partIdx = 0;
    int staffIdx = 0;
    int voiceIdx = 0;
    bool drum = false;
    std::vector<int> drumLanes; // the lanes shown in this system, top to bottom, as indices into the part's lanes
    double baselineY = 0.0; // absolute Y on page
    double topExt = 0.0;    // above baseline
    double botExt = 0.0;    // below baseline
};

struct SystemLayout
{
    std::vector<LaidOutMeasure> measures;
    int firstMeas = 0;
    int lastMeas = 0; // inclusive
    double x0 = 0.0;
    double x1 = 0.0;
    double yTop = 0.0;
    double height = 0.0;
    double topAnnotH = 0.0;
    double labelColW = 0.0;
    std::vector<RowMetrics> rows;
    // Keyed by (rowIdx, measIdx).
    std::map<std::pair<int, int>, std::vector<RenderedEvent>> events;
};

struct DigitMetrics
{
    double digitSize = 4.8;
    double capH = 3.2;
    double digitW = 2.6;
    double accSize = 2.9;
    double dotR = 0.28;
    double dotStep = 0.90;
    double highDotGap = 0.65;
    double ulTopGap = 0.78;
    double ulGap = 0.72;
    double ulThick = 0.20;
    double lowDotGap = 0.72;
    double chordGap = 0.95;
    double chordLowDotGap = 0.35;
    double wedgeGap = 0.45; // staccato wedge: distance from the digit or its octave dots, height, half width
    double wedgeH = 1.35;
    double wedgeHalfW = 0.56;
    double tieH = 1.45;
    double tupletH = 2.8;
    double artSize = 2.4;
    double dashThick = 0.24;
    double drumLaneStep = 3.2;
    double drumMarkSize = 2.9;

    explicit DigitMetrics (double s)
    {
        digitSize = 4.9 * s;
        const auto line = TextLayout::layout ("5", digitSize, TextStyle::Numerals);
        double maxH = 0.0;
        double maxW = 0.0;
        for (char c = '0'; c <= '7'; ++c)
        {
            const std::string ch (1, c);
            const auto gl = TextLayout::layout (ch, digitSize, TextStyle::Numerals);
            maxW = std::max (maxW, gl.width);
            if (! gl.glyphs.empty())
            {
                const auto b = pathBounds (gl.glyphs.front().glyph->path,
                                           Affine { gl.glyphs.front().scale, 0.0, 0.0, gl.glyphs.front().scale, 0.0, 0.0 });
                if (b.valid)
                    maxH = std::max (maxH, -b.y0);
            }
        }
        capH = (maxH > 0.5) ? maxH : (digitSize * 0.68);
        digitW = (maxW > 0.5) ? maxW : (digitSize * 0.52);
        accSize = digitSize * 0.58;
        dotR = 0.29 * s;
        dotStep = 0.90 * s;
        highDotGap = 0.62 * s;
        ulTopGap = 0.78 * s;
        ulGap = 0.72 * s;
        ulThick = std::max (0.14, 0.20 * s);
        lowDotGap = 0.72 * s;
        chordGap = 0.58 * s;
        chordLowDotGap = 0.35 * s;
        wedgeGap = 0.45 * s;
        wedgeH = 1.35 * s;
        wedgeHalfW = 0.56 * s;
        tieH = 1.40 * s;
        tupletH = 3.6 * s;
        artSize = std::max (1.9, 2.4 * s);
        dashThick = std::max (0.18, 0.25 * s);
        drumLaneStep = 3.2 * s;
        drumMarkSize = 2.8 * s;
        (void) line;
    }

    double underlineCenterY (double baselineY, int level) const // level is 1-based
    {
        return baselineY + ulTopGap + (level - 1) * ulGap;
    }

    double drumUnderlineCenterY (double baselineY, int level) const // clear of a mark on the lowest lane
    {
        return baselineY + drumMarkSize * 0.42 + 0.75 * ulTopGap + (level - 1) * ulGap;
    }

    double lowDotTopCenterY (double baselineY, int beatMaxUnderlines) const
    {
        const double underBottom = (beatMaxUnderlines > 0)
            ? (underlineCenterY (baselineY, beatMaxUnderlines) + ulThick * 0.5)
            : baselineY;
        return underBottom + lowDotGap + dotR;
    }
};

// One lane per kind of drum, cymbals on top and the kick at the bottom. Where a player hits two drums of one kind at
// once (two toms), each of them gets a lane of its own, because their marks would cover each other.
std::vector<DrumLane> buildDrumLanes (const ScorePart& part)
{
    std::map<int, std::set<int>> keysOfLane;
    std::set<int> crowded;
    for (const auto& meas : part.measures)
        for (const auto& staff : meas)
        {
            std::map<std::pair<int, int>, int> keyAt; // position and lane -> key
            for (const auto& voice : staff.voices)
                for (const auto& ev : voice.events)
                    for (const auto& p : ev.pitches)
                    {
                        const int key = p.spelled.midi;
                        const int lane = drumInfoForKey (key).lane;
                        keysOfLane[lane].insert (key);
                        if (keyAt.try_emplace ({ ev.pos, lane }, key).first->second != key)
                            crowded.insert (lane);
                    }
        }

    if (keysOfLane.empty())
        keysOfLane = { { 4, { 42 } }, { 2, { 38 } }, { 0, { 36 } } };

    constexpr std::array<const char*, 6> kLaneNames { { "底鼓", "低通", "军鼓", "高通", "踩镲", "吊镲" } };
    std::vector<DrumLane> lanes;
    for (auto it = keysOfLane.rbegin(); it != keysOfLane.rend(); ++it)
    {
        const auto& [lane, keys] = *it;
        if (crowded.contains (lane))
            for (auto key = keys.rbegin(); key != keys.rend(); ++key)
                lanes.push_back ({ drumInfoForKey (*key).nameZh, { *key } });
        else
            lanes.push_back ({ keys.size() == 1 ? drumInfoForKey (*keys.begin()).nameZh
                                                : kLaneNames[static_cast<std::size_t> (std::clamp (lane, 0, 5))],
                               { keys.begin(), keys.end() } });
    }
    return lanes;
}

int findDrumLaneIdx (const std::vector<DrumLane>& lanes, int midi)
{
    for (std::size_t i = 0; i < lanes.size(); ++i)
        if (std::find (lanes[i].keys.begin(), lanes[i].keys.end(), midi) != lanes[i].keys.end())
            return static_cast<int> (i);
    return 0;
}

double drumLegendHeightMm (const Score& score, double s)
{
    for (const auto& p : score.parts)
        if (p.drum)
            return 6.2 * s + 1.8;
    return 0.0;
}

void drawDrumMark (Canvas& canvas, double cx, double cy, double sizeMm, const char* head, std::uint32_t argb = 0xFF000000)
{
    const double r = sizeMm * 0.42;
    const double sw = std::max (0.14, sizeMm * 0.095);

    if (head != nullptr && std::string (head) == "diamond")
    {
        VPath d;
        d.moveTo (cx, cy - r);
        d.lineTo (cx + r, cy);
        d.lineTo (cx, cy + r);
        d.lineTo (cx - r, cy);
        d.close();
        canvas.stroke (d, sw, argb, LineCap::Round);
        return;
    }
    if (head != nullptr && std::string (head) == "triangle")
    {
        VPath t;
        t.moveTo (cx, cy - r);
        t.lineTo (cx + r, cy + r * 0.85);
        t.lineTo (cx - r, cy + r * 0.85);
        t.close();
        canvas.stroke (t, sw, argb, LineCap::Round);
        return;
    }
    // Classic "X" mark (with enclosing circle for open hi-hat).
    VPath x;
    x.moveTo (cx - r, cy - r);
    x.lineTo (cx + r, cy + r);
    x.moveTo (cx + r, cy - r);
    x.lineTo (cx - r, cy + r);
    canvas.stroke (x, sw, argb, LineCap::Round);
    if (head != nullptr && std::string (head) == "circle-x")
        canvas.stroke (VPath::circle (cx, cy, r * 1.15), sw * 0.8, argb, LineCap::Round);
}

void drawBarRest (Canvas& canvas, double cx, double cy, double s)
{
    canvas.fill (VPath::rect (cx - 1.5 * s, cy - 0.52 * s, 3.0 * s, 1.05 * s), 0xFF000000);
}

// Explains the signs; the names of the drums stand at the left end of their lanes.
void drawDrumLegend (Canvas& canvas, const Score& score, double leftX, double topY, double width, double s)
{
    std::set<std::string> heads;
    for (const auto& p : score.parts)
        if (p.drum)
            for (const auto& lane : buildDrumLanes (p))
                for (const int key : lane.keys)
                    if (const char* head = drumInfoForKey (key).notehead)
                        heads.insert (head);

    const double fs = std::max (2.2, 2.6 * s);
    const double baseline = topY + fs * 1.1;
    const double cy = baseline - fs * 0.35;
    double cx = leftX;
    auto text = [&] (const std::string& str, double gap)
    {
        TextLayout::draw (canvas, str, cx, baseline, fs, TextStyle::Regular, 0.0, 0xFF333333);
        cx += TextLayout::layout (str, fs, TextStyle::Regular).width + gap;
    };
    auto mark = [&] (const char* head, const char* meaning)
    {
        if (cx > leftX + width - 18.0)
            return;
        drawDrumMark (canvas, cx + 1.4, cy, fs * 0.9, head, 0xFF111111);
        cx += 3.2;
        text (meaning, 3.4);
    };

    text ("打击乐图例：", 0.6);
    mark ("x", "击打（鼓名见各线左端）");
    if (heads.contains ("circle-x")) mark ("circle-x", "开镲");
    if (heads.contains ("diamond")) mark ("diamond", "镲帽");
    if (heads.contains ("triangle")) mark ("triangle", "牛铃");
    TextLayout::draw (canvas, "0", cx + 1.0, baseline, fs * 1.15, TextStyle::Numerals, 0.5, 0xFF111111);
    cx += 2.6;
    text ("各鼓都休止", 3.4);
    drawBarRest (canvas, cx + 1.3, cy, fs / 3.2);
    cx += 3.4;
    text ("整小节休止", 0.0);
}

void drawBrace (Canvas& canvas, double xRight, double yTop, double yBottom, double widthMm)
{
    const double mid = (yTop + yBottom) * 0.5;
    const double h = yBottom - yTop;
    const double w = widthMm;
    VPath p;
    p.moveTo (xRight, yTop);
    p.cubicTo ({ xRight - w * 1.15, yTop + h * 0.02 },
               { xRight - w * 0.15, mid - h * 0.16 },
               { xRight - w * 1.0, mid });
    p.cubicTo ({ xRight - w * 0.15, mid + h * 0.16 },
               { xRight - w * 1.15, yBottom - h * 0.02 },
               { xRight, yBottom });
    p.cubicTo ({ xRight - w * 0.85, yBottom - h * 0.03 },
               { xRight + w * 0.08, mid + h * 0.14 },
               { xRight - w * 0.72, mid });
    p.cubicTo ({ xRight + w * 0.08, mid - h * 0.14 },
               { xRight - w * 0.85, yTop + h * 0.03 },
               { xRight, yTop });
    p.close();
    canvas.fill (p, 0xFF000000);
}

void drawBracket (Canvas& canvas, double xSpine, double yTop, double yBottom, double s)
{
    const double thick = std::max (0.42, 0.56 * s);
    const double wing = 1.65 * s;
    const double hook = 0.90 * s;
    canvas.fill (VPath::rect (xSpine, yTop - 0.5 * s, thick, (yBottom - yTop) + 1.0 * s), 0xFF000000);
    VPath topW;
    topW.moveTo (xSpine, yTop - 0.5 * s);
    topW.cubicTo ({ xSpine + wing * 0.55, yTop - 0.5 * s },
                  { xSpine + wing * 0.9, yTop - hook * 0.5 },
                  { xSpine + wing, yTop - hook });
    canvas.stroke (topW, std::max (0.28, 0.34 * s), 0xFF000000, LineCap::Round);
    VPath botW;
    botW.moveTo (xSpine, yBottom + 0.5 * s);
    botW.cubicTo ({ xSpine + wing * 0.55, yBottom + 0.5 * s },
                  { xSpine + wing * 0.9, yBottom + hook * 0.5 },
                  { xSpine + wing, yBottom + hook });
    canvas.stroke (botW, std::max (0.28, 0.34 * s), 0xFF000000, LineCap::Round);
}

void drawTieArc (Canvas& canvas, double x0, double y0, double x1, double y1, double archH, bool above = true)
{
    if (x1 <= x0 + 0.2)
        return;
    const double dir = above ? -1.0 : 1.0;
    const double span = x1 - x0;
    const double h = std::min (archH, std::max (0.8, span * 0.24));
    const double thick = std::clamp (h * 0.22, 0.16, 0.34);

    VPath p;
    p.moveTo (x0, y0);
    p.cubicTo ({ x0 + span * 0.28, y0 + dir * h },
               { x1 - span * 0.28, y1 + dir * h },
               { x1, y1 });
    p.cubicTo ({ x1 - span * 0.28, y1 + dir * (h - thick) },
               { x0 + span * 0.28, y0 + dir * (h - thick) },
               { x0, y0 });
    p.close();
    canvas.fill (p, 0xFF000000);
}

// A bar that can disappear inside a multi-bar rest. Chord symbols need their bar, so they keep it.
bool isRestMeasure (const Score& score, std::size_t measure)
{
    if (! score.measures[measure].chords.empty())
        return false;
    for (const auto& part : score.parts)
        if (measure < part.measures.size())
            for (const auto& staff : part.measures[measure])
                for (const auto& voice : staff.voices)
                    for (const auto& ev : voice.events)
                        if (! ev.pitches.empty())
                            return false;
    return true;
}

// Bars where something is printed above or after the bar line: a multi-bar rest may start here but not run across.
bool printsSomething (const ScoreMeasure& m)
{
    return m.timeChange || m.keyChange || m.tempo.has_value() || ! m.markers.empty();
}

// Compute measure units, collapsing consecutive whole-measure rests in single-part scores.
std::vector<MeasureUnit> buildMeasureUnits (const Score& score, const DigitMetrics& dm,
                                            const JianpuOptions& opts, double s)
{
    const std::size_t nMeas = score.measures.size();
    const bool collapseRests = (score.parts.size() == 1);
    JianpuEncoder encoder (score, opts);

    std::vector<MeasureUnit> units;
    std::size_t mi = 0;
    while (mi < nMeas)
    {
        const auto& meas = score.measures[mi];
        MeasureUnit u;
        u.startMeas = static_cast<int> (mi);
        u.count = 1;
        u.showKeyChange = (mi > 0 && meas.keyChange && ! opts.fixedDo);
        u.showTimeChange = (mi > 0 && meas.timeChange);

        // Key/time change prefix width right after opening barline.
        if (u.showKeyChange)
            u.prefixW += measureJianpuKeyLabel (meas.fifths, opts.fixedDo, dm.digitSize * 0.62) + 2.2 * s;
        if (u.showTimeChange)
            u.prefixW += dm.digitSize * 0.95 + 1.8 * s;

        if (collapseRests && isRestMeasure (score, mi))
        {
            std::size_t j = mi + 1;
            while (j < nMeas && isRestMeasure (score, j) && ! printsSomething (score.measures[j]))
                ++j;
            if (j - mi >= 2)
            {
                u.count = static_cast<int> (j - mi);
                u.multiRest = true;
                u.minW = u.prefixW + 16.0 * s;
                u.natW = u.prefixW + 20.0 * s;
                units.push_back (u);
                mi = j;
                continue;
            }
        }

        // Collect all unique time points and max required slot width across all parts/staves/voices.
        std::map<int, double> minSlotByPos;
        std::map<int, double> accByPos;
        auto touch = [&] (int pos, double w)
        {
            if (pos < meas.length)
                minSlotByPos[pos] = std::max (minSlotByPos[pos], w);
        };

        encoder.startMeasure (mi);
        for (int pi = 0; pi < static_cast<int> (score.parts.size()); ++pi)
        {
            const auto& part = score.parts[static_cast<std::size_t> (pi)];
            for (int si = 0; si < part.staves; ++si)
            {
                for (int vi = 0; vi < voiceRows (part, mi, static_cast<std::size_t> (si)); ++vi)
                {
                    for (const auto& ev : encoder.events (pi, si, vi))
                    {
                        double maxAccW = 0.0;
                        for (const auto& h : ev.heads)
                            if (h.info.shownAcc != 0)
                                maxAccW = std::max (maxAccW, accidentalWidthMm (h.info.shownAcc == 2 ? 0 : h.info.shownAcc, dm.accSize) + 0.55 * s);
                        const double dotsW = ev.dots > 0 ? (1.1 + 0.85 * ev.dots) * s : 0.0;
                        touch (ev.pos, dm.digitW + maxAccW + dotsW + 1.3 * s);
                        accByPos[ev.pos] = std::max (accByPos[ev.pos], maxAccW);
                        for (int d = 1; d <= ev.dashes; ++d)
                            touch (ev.pos + d * kDiv, dm.digitW + 1.4 * s);
                    }
                }
            }
        }

        if (minSlotByPos.empty())
            minSlotByPos[0] = dm.digitW + 2.0 * s;

        auto startsBeat = [&] (int pos)
        {
            const auto& beats = encoder.metre().beats;
            return std::any_of (beats.begin(), beats.end(), [pos] (const auto& b) { return b.first == pos; });
        };

        double sumMin = 0.0;
        double sumNat = 0.0;
        const double qBase = 6.2 * s; // natural width per quarter note
        for (auto it = minSlotByPos.begin(); it != minSlotByPos.end(); ++it)
        {
            const auto next = std::next (it);
            const int end = next != minSlotByPos.end() ? next->first : meas.length;
            const double dtQ = std::max (0.125, static_cast<double> (end - it->first) / static_cast<double> (kDiv));
            // A little air before each beat keeps the groups apart when the line is full.
            const double mw = it->second + (next != minSlotByPos.end() && startsBeat (end) ? 0.8 * s : 0.0);
            const double nw = std::max (mw + 0.8 * s, qBase * std::pow (dtQ, 0.62));
            u.timePoints.push_back (it->first);
            u.timeMinW.push_back (mw);
            u.timeNatW.push_back (nw);
            u.timeAccW.push_back (accByPos[it->first]);
            sumMin += mw;
            sumNat += nw;
        }

        u.minW = u.prefixW + sumMin + 2.6 * s;
        u.natW = u.prefixW + sumNat + 3.8 * s;
        units.push_back (std::move (u));
        ++mi;
    }

    return units;
}

// Fills the lines evenly: chooses the breaks that keep every line closest to its natural width. Squeezing costs more
// than stretching; the last line may stay short but should not hold a single leftover bar.
std::vector<std::vector<int>> breakIntoSystems (const std::vector<MeasureUnit>& units, double availW)
{
    const std::size_t n = units.size();
    std::vector<double> best (n + 1, std::numeric_limits<double>::max());
    std::vector<std::size_t> lineStart (n + 1, 0);
    best[0] = 0.0;
    for (std::size_t end = 1; end <= n; ++end)
    {
        double minW = 0.0, natW = 0.0;
        for (std::size_t start = end; start-- > 0;)
        {
            minW += units[start].minW;
            natW += units[start].natW;
            if (minW > availW && start + 1 < end)
                break;
            const double off = (natW - availW) / availW;
            double cost = off > 0.0 ? 4.0 * off * off : off * off;
            if (end == n && off < 0.0)
                cost = end - start == 1 && start > 0 && units[start].count == 1 ? 0.3 : 0.0;
            if (best[start] + cost + 0.02 < best[end])
            {
                best[end] = best[start] + cost + 0.02;
                lineStart[end] = start;
            }
        }
    }

    std::vector<std::vector<int>> systems;
    for (std::size_t end = n; end > 0; end = lineStart[end])
    {
        std::vector<int> line (end - lineStart[end]);
        std::iota (line.begin(), line.end(), static_cast<int> (lineStart[end]));
        systems.push_back (std::move (line));
    }
    std::reverse (systems.begin(), systems.end());
    return systems;
}

// Builds complete per-system geometry, event token encoding, chord stacking, and row heights.
std::vector<SystemLayout> layoutAllSystems (const Score& score, const PageSetup& setup,
                                            const JianpuOptions& opts, double s,
                                            const DigitMetrics& dm, double labelColW,
                                            const std::vector<std::vector<DrumLane>>& partDrumLanes,
                                            const std::vector<MeasureUnit>& units)
{
    const double sysLeft = setup.margin + labelColW;
    const double sysRight = setup.width - setup.margin;
    const double availW = std::max (20.0, sysRight - sysLeft);
    const auto sysGroups = breakIntoSystems (units, availW);

    // Encode all measures once sequentially so tie-accidental state stays exact across systems.
    // Keyed by (part, staff, voice, measIdx).
    using EvKey = std::tuple<int, int, int, int>;
    std::map<EvKey, std::vector<RenderedEvent>> allEvents;
    JianpuEncoder encoder (score, opts);

    for (std::size_t mi = 0; mi < score.measures.size(); ++mi)
    {
        encoder.startMeasure (mi);
        const auto& beamGroups = encoder.metre().beats;
        auto beamGroupOf = [&] (int pos) -> int
        {
            for (std::size_t bi = 0; bi < beamGroups.size(); ++bi)
                if (pos >= beamGroups[bi].first && pos < beamGroups[bi].second)
                    return static_cast<int> (bi);
            return -1;
        };

        for (int pi = 0; pi < static_cast<int> (score.parts.size()); ++pi)
        {
            const auto& part = score.parts[static_cast<std::size_t> (pi)];
            for (int si = 0; si < part.staves; ++si)
            {
                for (int vi = 0; vi < voiceRows (part, mi, static_cast<std::size_t> (si)); ++vi)
                {
                    auto list = encoder.events (pi, si, vi);
                    for (auto& re : list)
                        for (auto& hit : re.drumHits)
                            hit.laneIdx = findDrumLaneIdx (partDrumLanes[static_cast<std::size_t> (pi)], hit.midi);

                    // Compute max underline count per beat group so low octave dots clear every underline cleanly.
                    std::map<int, int> maxUlByGroup;
                    for (const auto& re : list)
                    {
                        const int g = beamGroupOf (re.pos);
                        if (g >= 0)
                            maxUlByGroup[g] = std::max (maxUlByGroup[g], re.underlines);
                    }
                    for (auto& re : list)
                    {
                        const int g = beamGroupOf (re.pos);
                        re.beatMaxUnderlines = (g >= 0) ? maxUlByGroup[g] : re.underlines;

                        // Compute exact stacked chord Y offsets and event vertical extents.
                        if (part.drum)
                        {
                            re.belowY = (re.underlines > 0 ? (dm.drumUnderlineCenterY (0.0, re.underlines) + dm.ulThick * 0.5) : dm.drumMarkSize * 0.5) + 0.4 * s;
                            continue;
                        }

                        if (re.isRest || re.heads.empty())
                        {
                            re.aboveY = dm.capH + 0.4 * s;
                            re.belowY = (re.beatMaxUnderlines > 0
                                ? (dm.underlineCenterY (0.0, re.beatMaxUnderlines) + dm.ulThick * 0.5)
                                : 0.0) + 0.5 * s;
                            continue;
                        }

                        // Stack chord heads low -> high (heads[0] sits on baseline 0).
                        double curTop = 0.0;
                        for (std::size_t hi = 0; hi < re.heads.size(); ++hi)
                        {
                            auto& h = re.heads[hi];
                            const int highDots = std::max (0, h.info.octaveDots);
                            const int lowDots = std::max (0, -h.info.octaveDots);

                            if (hi == 0)
                            {
                                h.centerYOffset = 0.0;
                                h.topExt = dm.capH + (highDots > 0 ? (dm.highDotGap + (highDots - 1) * dm.dotStep + dm.dotR) : 0.0);
                                double lowBottom = 0.0;
                                if (re.beatMaxUnderlines > 0)
                                    lowBottom = dm.underlineCenterY (0.0, re.beatMaxUnderlines) + dm.ulThick * 0.5;
                                if (lowDots > 0)
                                    lowBottom = dm.lowDotTopCenterY (0.0, re.beatMaxUnderlines) + (lowDots - 1) * dm.dotStep + dm.dotR;
                                h.botExt = lowBottom;
                                curTop = h.topExt;
                            }
                            else
                            {
                                // Upper chord note keeps its own low dots cleanly above the previous note's high dots.
                                // Dots between two digits must clearly sit closer to the digit they belong to.
                                const bool dotsBetween = lowDots > 0 || re.heads[hi - 1].info.octaveDots > 0;
                                const double ownLow = (lowDots > 0 ? dm.chordLowDotGap + (lowDots - 1) * dm.dotStep + 2.0 * dm.dotR : 0.0)
                                                    + (dotsBetween ? 0.4 * s : 0.0);
                                h.centerYOffset = -(curTop + dm.chordGap + ownLow);
                                h.topExt = -h.centerYOffset + dm.capH
                                         + (highDots > 0 ? (dm.highDotGap + (highDots - 1) * dm.dotStep + dm.dotR) : 0.0);
                                h.botExt = ownLow;
                                curTop = h.topExt;
                            }
                        }

                        re.aboveY = curTop;
                        if (re.staccato)
                            re.aboveY += dm.wedgeGap + dm.wedgeH;
                        re.belowY = re.heads.front().botExt;
                        if (re.heads.front().tieStart || re.heads.front().tieStop)
                            re.aboveY += dm.tieH + 0.5 * s;
                        if (re.tuplet.has_value())
                            re.aboveY += dm.tupletH + 0.9 * s;
                        if (! re.text.empty())
                            re.aboveY += dm.artSize + 1.4 * s;
                    }

                    allEvents[{ pi, si, vi, static_cast<int> (mi) }] = std::move (list);
                }
            }
        }
    }

    // Lanes of a drum part between two bars. A full score that hides resting staves also leaves out drums that rest.
    auto shownLanes = [&] (int part, int firstMeas, int lastMeas)
    {
        std::vector<int> lanes (partDrumLanes[static_cast<std::size_t> (part)].size());
        std::iota (lanes.begin(), lanes.end(), 0);
        if (! setup.hideEmptyStaves || score.parts.size() < 2)
            return lanes;
        std::set<int> played;
        for (int m = firstMeas; m <= lastMeas; ++m)
            if (const auto it = allEvents.find ({ part, 0, 0, m }); it != allEvents.end())
                for (const auto& re : it->second)
                    for (const auto& hit : re.drumHits)
                        played.insert (hit.laneIdx);
        if (played.empty())
            return std::vector<int> { lanes.back() };
        return std::vector<int> (played.begin(), played.end());
    };

    // Build SystemLayout records with exact horizontal alignment and dynamic row heights.
    std::vector<SystemLayout> systems;
    systems.reserve (sysGroups.size());

    for (std::size_t siIdx = 0; siIdx < sysGroups.size(); ++siIdx)
    {
        const auto& grp = sysGroups[siIdx];
        const bool isLastSys = (siIdx + 1 == sysGroups.size());

        double sumMin = 0.0;
        double sumNat = 0.0;
        for (int ui : grp)
        {
            sumMin += units[static_cast<std::size_t> (ui)].minW;
            sumNat += units[static_cast<std::size_t> (ui)].natW;
        }

        // Right-align all non-last systems to availW; never overstretch a sparse last line.
        double targetW = availW;
        if (isLastSys && sumNat < availW * 0.72)
            targetW = std::min (availW, std::max (sumMin, sumNat * 1.10));

        const double slack = std::max (0.0, targetW - sumMin);
        const double natSlack = std::max (0.0, sumNat - sumMin);

        SystemLayout sys;
        sys.x0 = sysLeft;
        sys.x1 = sysLeft + targetW;
        sys.labelColW = labelColW;
        sys.firstMeas = units[static_cast<std::size_t> (grp.front())].startMeas;
        const auto& lastU = units[static_cast<std::size_t> (grp.back())];
        sys.lastMeas = lastU.startMeas + lastU.count - 1;

        double curX = sysLeft;
        for (std::size_t gi = 0; gi < grp.size(); ++gi)
        {
            const int ui = grp[gi];
            const auto& u = units[static_cast<std::size_t> (ui)];
            double w = u.minW;
            if (natSlack > 1e-6)
                w += slack * ((u.natW - u.minW) / natSlack);
            else
                w += slack / static_cast<double> (grp.size());

            // Snap final barline exactly on right edge of system.
            if (gi + 1 == grp.size())
                w = sys.x1 - curX;

            LaidOutMeasure lm;
            lm.unitIdx = ui;
            lm.x0 = curX;
            lm.x1 = curX + w;
            const double padL = 1.4 * s;
            const double padR = 1.4 * s;
            lm.contentX0 = curX + u.prefixW + padL;
            lm.contentX1 = curX + w - padR;

            if (! u.multiRest && ! u.timePoints.empty())
            {
                const double cW = std::max (2.0, lm.contentX1 - lm.contentX0);
                double tMinSum = 0.0, tNatSum = 0.0;
                for (double v : u.timeMinW) tMinSum += v;
                for (double v : u.timeNatW) tNatSum += v;
                const double tSlack = std::max (0.0, cW - tMinSum);
                const double tNatSlack = std::max (0.0, tNatSum - tMinSum);

                double tx = lm.contentX0;
                for (std::size_t ti = 0; ti < u.timePoints.size(); ++ti)
                {
                    double tw = u.timeMinW[ti];
                    if (tNatSlack > 1e-6)
                        tw += tSlack * ((u.timeNatW[ti] - u.timeMinW[ti]) / tNatSlack);
                    else
                        tw += tSlack / static_cast<double> (u.timePoints.size());
                    const double digitX = std::min (tw * 0.42, dm.digitW * 0.65 + 1.2 * s);
                    lm.posX[u.timePoints[ti]] = tx + std::max (digitX, u.timeAccW[ti] + dm.digitW * 0.5);
                    tx += tw;
                }
            }

            sys.measures.push_back (std::move (lm));
            curX += w;
        }

        // Determine active rows (part, staff, voice) in this system.
        for (int pi = 0; pi < static_cast<int> (score.parts.size()); ++pi)
        {
            const auto& part = score.parts[static_cast<std::size_t> (pi)];
            for (int st = 0; st < part.staves; ++st)
            {
                int maxVoices = 1;
                for (int m = sys.firstMeas; m <= sys.lastMeas; ++m)
                    maxVoices = std::max (maxVoices, voiceRows (part, static_cast<std::size_t> (m), static_cast<std::size_t> (st)));

                // Skip empty staves if hideEmptyStaves is requested on multi-part scores.
                if (setup.hideEmptyStaves && score.parts.size() > 1 && siIdx > 0)
                {
                    bool anyNote = false;
                    for (int m = sys.firstMeas; m <= sys.lastMeas && ! anyNote; ++m)
                        for (int vi = 0; vi < maxVoices && ! anyNote; ++vi)
                        {
                            auto it = allEvents.find ({ pi, st, vi, m });
                            if (it != allEvents.end())
                                for (const auto& re : it->second)
                                    if (! re.isRest)
                                        anyNote = true;
                        }
                    if (! anyNote)
                        continue;
                }

                for (int vi = 0; vi < maxVoices; ++vi)
                {
                    RowMetrics rm;
                    rm.partIdx = pi;
                    rm.staffIdx = st;
                    rm.voiceIdx = vi;
                    rm.drum = part.drum;
                    if (part.drum)
                        rm.drumLanes = shownLanes (pi, sys.firstMeas, sys.lastMeas);
                    const double lanesH = static_cast<double> (std::max<std::size_t> (1, rm.drumLanes.size()) - 1) * dm.drumLaneStep;
                    rm.topExt = part.drum ? lanesH + dm.drumMarkSize * 0.7 : dm.capH + 1.0 * s;
                    rm.botExt = dm.ulTopGap + 1.2 * s;

                    const int rowIdx = static_cast<int> (sys.rows.size());
                    for (int m = sys.firstMeas; m <= sys.lastMeas; ++m)
                    {
                        auto it = allEvents.find ({ pi, st, vi, m });
                        if (it == allEvents.end())
                            continue;
                        for (auto& re : it->second)
                        {
                            if (part.drum)
                                re.aboveY = lanesH + dm.drumMarkSize * 0.65;
                            for (auto& hit : re.drumHits)
                                hit.laneIdx = static_cast<int> (std::find (rm.drumLanes.begin(), rm.drumLanes.end(), hit.laneIdx) - rm.drumLanes.begin());
                            rm.topExt = std::max (rm.topExt, re.aboveY);
                            rm.botExt = std::max (rm.botExt, re.belowY);
                        }
                        sys.events[{ rowIdx, m }] = it->second;
                    }
                    sys.rows.push_back (rm);
                }
            }
        }

        // Compute top annotation band height for bar numbers, rehearsal markers, tempo changes, chord symbols.
        bool hasMarker = false;
        bool hasTempo = false;
        bool hasChord = false;
        for (int m = sys.firstMeas; m <= sys.lastMeas; ++m)
        {
            const auto& sm = score.measures[static_cast<std::size_t> (m)];
            if (! sm.markers.empty()) hasMarker = true;
            if (m > 0 && sm.tempo.has_value()) hasTempo = true;
            if (! sm.chords.empty()) hasChord = true;
        }
        sys.topAnnotH = 0.0;
        if (setup.barNumbers) sys.topAnnotH = 3.7 * s;
        if (hasChord) sys.topAnnotH += 3.8 * s;
        if (hasMarker || hasTempo) sys.topAnnotH += 4.6 * s;

        // Assign relative baseline offsets inside the system.
        double curY = sys.topAnnotH;
        for (std::size_t ri = 0; ri < sys.rows.size(); ++ri)
        {
            if (ri > 0)
            {
                const bool samePart = (sys.rows[ri].partIdx == sys.rows[ri - 1].partIdx);
                const bool sameStaff = samePart && (sys.rows[ri].staffIdx == sys.rows[ri - 1].staffIdx);
                const double gap = sameStaff ? (1.4 * s) : (samePart ? (2.6 * s) : (3.4 * s));
                curY += gap;
            }
            sys.rows[ri].baselineY = curY + sys.rows[ri].topExt;
            curY = sys.rows[ri].baselineY + sys.rows[ri].botExt;
        }
        sys.height = curY + 0.8 * s;
        systems.push_back (std::move (sys));
    }

    return systems;
}

class JianpuScorePages final : public ScorePages
{
public:
    JianpuScorePages (Score score, PageSetup setup, JianpuOptions opts)
        : score_ (std::move (score)), setup_ (setup), opts_ (opts)
    {
        headerInfo_ = headerInfoFromScore (score_);
        partDrumLanes_.resize (score_.parts.size());
        for (std::size_t pi = 0; pi < score_.parts.size(); ++pi)
            if (score_.parts[pi].drum)
                partDrumLanes_[pi] = buildDrumLanes (score_.parts[pi]);

        if (! score_.measures.empty())
        {
            const auto& m0 = score_.measures.front();
            JianpuHeaderMeta jm;
            jm.fifths = m0.fifths;
            jm.fixedDo = opts_.fixedDo;
            jm.num = m0.num;
            jm.den = m0.den;
            jm.tempo = m0.tempo;
            if (score_.parts.size() == 1)
                if (const int shift = jianpuOctaveShift (score_, 0, opts_); shift != 0)
                    jm.note = kOctaveShiftLead + octaveShiftText (shift);
            meta_ = jm;
        }

        const double availW = std::max (20.0, setup_.width - 2.0 * setup_.margin);
        firstTopH_ = firstPageTitleHeightMm (headerInfo_, availW, meta_);
        otherTopH_ = runningHeaderHeightMm (headerInfo_);
        footerH_ = pageFooterHeightMm();

        // Choose scale (shrinking automatically for full scores so a whole system fits on a page).
        scale_ = std::max (0.25, setup_.scale);
        if (setup_.autoScale && score_.parts.size() > 1)
        {
            int totalStaves = 0;
            for (const auto& p : score_.parts)
                totalStaves += p.staves;
            const double p1AvailH = std::max (20.0, setup_.height - 2.0 * setup_.margin - firstTopH_ - footerH_);
            const double estScale = p1AvailH / (static_cast<double> (totalStaves) * 14.5 + 8.0);
            scale_ = std::min (scale_, std::clamp (estScale, 0.36, setup_.scale));
        }

        for (int iter = 0; iter < 5; ++iter)
        {
            dm_ = DigitMetrics (scale_);
            legendH_ = drumLegendHeightMm (score_, scale_);
            labelColW_ = computeLabelColumnWidth();
            units_ = buildMeasureUnits (score_, dm_, opts_, scale_);
            systems_ = layoutAllSystems (score_, setup_, opts_, scale_, dm_, labelColW_, partDrumLanes_, units_);

            const double p1H = std::max (20.0, setup_.height - 2.0 * setup_.margin - firstTopH_ - legendH_ - footerH_);
            double maxSysH = 0.0;
            for (const auto& sys : systems_)
                maxSysH = std::max (maxSysH, sys.height);

            if (setup_.autoScale && maxSysH > p1H && scale_ > 0.32)
            {
                scale_ = std::max (0.32, scale_ * (p1H / maxSysH) * 0.94);
                continue;
            }
            break;
        }

        paginate();
    }

    int count() const override { return static_cast<int> (pages_.size()); }

    void draw (int pageIdx, Canvas& canvas) const override
    {
        if (pageIdx < 0 || pageIdx >= static_cast<int> (pages_.size()))
            throw EditError ("页码超出范围：" + std::to_string (pageIdx + 1) + " / " + std::to_string (pages_.size()));

        canvas.beginPage (setup_.width, setup_.height);
        if (pageIdx == 0)
        {
            drawFirstPageTitleBlock (canvas, headerInfo_, setup_.width, setup_.margin, meta_);
            if (legendH_ > 0.0)
                drawDrumLegend (canvas, score_, setup_.margin, setup_.margin + firstTopH_,
                                setup_.width - 2.0 * setup_.margin, scale_);
        }

        const auto& pg = pages_[static_cast<std::size_t> (pageIdx)];
        for (const auto& ps : pg)
            drawSystem (ps.sysIdx, ps.yTop, canvas);

        drawRunningHeaderFooter (canvas, headerInfo_, pageIdx, count(), setup_.width, setup_.height, setup_.margin);
        canvas.endPage();
    }

private:
    struct PlacedSystem
    {
        int sysIdx = 0;
        double yTop = 0.0;
    };

    double lanesHeight (const RowMetrics& row) const // from the highest to the lowest drum lane
    {
        return row.drumLanes.empty() ? 0.0 : static_cast<double> (row.drumLanes.size() - 1) * dm_.drumLaneStep;
    }

    double shiftNoteSize() const { return std::max (1.6, 2.0 * scale_); }
    double laneLabelSize() const { return std::max (1.5, 2.4 * scale_); }

    // Room taken by the names of the drums between the part's name and its lanes.
    double laneLabelsWidth (std::size_t part) const
    {
        double w = 0.0;
        for (const auto& lane : partDrumLanes_[part])
            w = std::max (w, TextLayout::layout (lane.label, laneLabelSize(), TextStyle::Regular).width);
        return w > 0.0 ? w + 1.5 * scale_ : 0.0;
    }

    double computeLabelColumnWidth() const
    {
        if (score_.parts.empty() || (score_.parts.size() == 1 && ! score_.parts.front().drum))
            return 0.0;
        if (score_.parts.size() == 1)
            return laneLabelsWidth (0) + 1.0 * scale_;

        double maxW = 0.0;
        const double fs = std::max (2.5, 3.2 * scale_);
        for (std::size_t pi = 0; pi < score_.parts.size(); ++pi)
        {
            const auto& part = score_.parts[pi];
            const std::string& abbr = part.shortName.empty() ? part.name : part.shortName;
            double w = std::max (TextLayout::layout (part.name, fs, TextStyle::Regular).width,
                                 TextLayout::layout (abbr, fs, TextStyle::Regular).width);
            if (jianpuOctaveShift (score_, static_cast<int> (pi), opts_) != 0)
                w = std::max (w, TextLayout::layout (kOctaveShiftLead, shiftNoteSize(), TextStyle::Regular).width);
            maxW = std::max (maxW, w + laneLabelsWidth (pi) - (part.drum ? 3.0 * scale_ : 0.0));
        }
        return maxW + 8.8 * scale_; // space for family bracket / piano brace + margin
    }

    void paginate()
    {
        pages_.clear();
        if (systems_.empty())
        {
            pages_.push_back ({});
            return;
        }

        const double baseGap = std::max (4.0, 6.2 * scale_);
        std::size_t si = 0;
        while (si < systems_.size())
        {
            const int pageIdx = static_cast<int> (pages_.size());
            const double topStart = setup_.margin + (pageIdx == 0 ? (firstTopH_ + legendH_) : otherTopH_);
            const double bottomLimit = setup_.height - setup_.margin - footerH_;
            const double availH = std::max (20.0, bottomLimit - topStart);

            std::vector<PlacedSystem> placed;
            double used = 0.0;
            while (si < systems_.size())
            {
                const double add = systems_[si].height + (placed.empty() ? 0.0 : baseGap);
                if (! placed.empty() && used + add > availH)
                    break;
                placed.push_back ({ static_cast<int> (si), used + (placed.empty() ? 0.0 : baseGap) });
                used += add;
                ++si;
            }

            // Gently spread vertical spacing on full (non-last) pages without over-stretching short last pages.
            double extraPerGap = 0.0;
            if (placed.size() >= 2 && si < systems_.size())
                extraPerGap = std::min (6.0, (availH - used) / static_cast<double> (placed.size() - 1));

            for (std::size_t k = 0; k < placed.size(); ++k)
                placed[k].yTop += topStart + extraPerGap * static_cast<double> (k);

            pages_.push_back (std::move (placed));
        }
    }

    void drawSystem (int sysIdx, double yTop, Canvas& canvas) const
    {
        const auto& sys = systems_[static_cast<std::size_t> (sysIdx)];
        if (sys.rows.empty() || sys.measures.empty())
            return;

        const bool isFirstSystem = (sysIdx == 0);
        const bool isFinalSystem = (sysIdx + 1 == static_cast<int> (systems_.size()));
        const double barW = std::max (0.16, 0.22 * scale_);
        const double thickBarW = std::max (0.48, 0.65 * scale_);

        // Helper mapping part/staff span top..bottom Y for barlines, braces, and brackets.
        auto rowTopY = [&] (const RowMetrics& rm)
        {
            if (rm.drum)
                return yTop + rm.baselineY - lanesHeight (rm) - dm_.drumMarkSize * 0.5;
            return yTop + rm.baselineY - dm_.capH - 0.5 * scale_;
        };
        auto rowBotY = [&] (const RowMetrics& rm)
        {
            return yTop + rm.baselineY + (rm.drum ? dm_.drumMarkSize * 0.5 : dm_.ulTopGap + 0.9 * scale_);
        };

        // Top annotations: bar number, rehearsal markers, tempo changes, chord symbols.
        const double annotTop = yTop;
        double firstBarNumRight = sys.x0;
        if (setup_.barNumbers && sys.firstMeas < static_cast<int> (score_.measures.size()))
        {
            const int bNum = score_.measures[static_cast<std::size_t> (sys.firstMeas)].number;
            const std::string bStr = std::to_string (bNum);
            const double bSize = std::max (2.1, 2.5 * scale_);
            TextLayout::draw (canvas, bStr, sys.x0, annotTop + 2.8 * scale_, bSize, TextStyle::Italic, 0.0, 0xFF444444);
            firstBarNumRight = sys.x0 + TextLayout::layout (bStr, bSize, TextStyle::Italic).width;
        }

        for (std::size_t mi = 0; mi < sys.measures.size(); ++mi)
        {
            const auto& lm = sys.measures[mi];
            const auto& u = units_[static_cast<std::size_t> (lm.unitIdx)];
            const auto& sm = score_.measures[static_cast<std::size_t> (u.startMeas)];
            double mx = lm.x0 + 0.6 * scale_;
            if (mi == 0 && setup_.barNumbers && (! sm.markers.empty() || (u.startMeas > 0 && sm.tempo.has_value())))
                mx = std::max (mx, firstBarNumRight + 2.0 * scale_);

            for (const auto& mk : sm.markers)
            {
                const double mSize = std::max (2.5, 3.1 * scale_);
                const auto line = TextLayout::layout (mk, mSize, TextStyle::Bold);
                const double padX = 1.2 * scale_;
                const double boxW = line.width + 2.0 * padX;
                const double boxH = mSize + 1.5 * scale_;
                const double boxY = annotTop + 0.2 * scale_;
                canvas.stroke (VPath::rect (mx, boxY, boxW, boxH), std::max (0.20, 0.25 * scale_), 0xFF000000, LineCap::Butt);
                TextLayout::draw (canvas, mk, mx + padX, boxY + boxH - 0.9 * scale_, mSize, TextStyle::Bold, 0.0, 0xFF000000);
                mx += boxW + 1.6 * scale_;
            }

            if (u.startMeas > 0 && sm.tempo.has_value())
            {
                const double tSize = std::max (2.2, 2.7 * scale_);
                const double tBase = annotTop + tSize + 0.9 * scale_;
                mx += drawQuarterNoteSymbol (canvas, mx, tBase - 0.1, tSize * 1.1, 0xFF000000) + 0.4 * scale_;
                const std::string bpm = "=" + formatTempoValue (*sm.tempo);
                TextLayout::draw (canvas, bpm, mx, tBase, tSize, TextStyle::Regular, 0.0, 0xFF000000);
            }

            for (const auto& [cPos, cName] : sm.chords)
            {
                double cx = lm.contentX0;
                if (auto it = lm.posX.find (cPos); it != lm.posX.end())
                    cx = it->second;
                else if (sm.length > 0)
                    cx = lm.contentX0 + (lm.contentX1 - lm.contentX0) * (static_cast<double> (cPos) / static_cast<double> (sm.length));
                const double cBase = annotTop + sys.topAnnotH - 1.1 * scale_;
                TextLayout::draw (canvas, cName, cx, cBase, std::max (2.4, 2.9 * scale_), TextStyle::Bold, 0.5, 0xFF111111);
            }
        }

        // Part labels, piano braces, and family brackets on the left.
        if (score_.parts.size() > 1 || (score_.parts.size() == 1 && score_.parts.front().staves == 2))
        {
            const double labelFs = std::max (2.4, 3.1 * scale_);
            std::size_t ri = 0;
            while (ri < sys.rows.size())
            {
                const int pi = sys.rows[ri].partIdx;
                std::size_t rj = ri;
                while (rj + 1 < sys.rows.size() && sys.rows[rj + 1].partIdx == pi)
                    ++rj;

                const double pTop = rowTopY (sys.rows[ri]);
                const double pBot = rowBotY (sys.rows[rj]);
                const double midY = (pTop + pBot) * 0.5;
                const auto& part = score_.parts[static_cast<std::size_t> (pi)];

                if (score_.parts.size() > 1)
                {
                    const std::string& label = isFirstSystem ? part.name : (part.shortName.empty() ? part.name : part.shortName);
                    const double labelRight = sys.x0 - (part.staves == 2 ? 5.6 : part.drum ? 1.4 : 4.4) * scale_
                                            - laneLabelsWidth (static_cast<std::size_t> (pi));
                    double labelY = midY + labelFs * 0.35;
                    if (const int shift = jianpuOctaveShift (score_, pi, opts_); isFirstSystem && shift != 0)
                    {
                        const double noteFs = shiftNoteSize();
                        labelY -= noteFs * 1.2;
                        TextLayout::draw (canvas, kOctaveShiftLead, labelRight, labelY + noteFs * 1.35, noteFs, TextStyle::Regular, 1.0, 0xFF444444);
                        TextLayout::draw (canvas, octaveShiftText (shift), labelRight, labelY + noteFs * 2.55, noteFs, TextStyle::Regular, 1.0, 0xFF444444);
                    }
                    TextLayout::draw (canvas, label, labelRight, labelY, labelFs, TextStyle::Regular, 1.0, 0xFF000000);
                }
                if (part.staves == 2 && rj > ri)
                    drawBrace (canvas, sys.x0 - 0.8 * scale_, pTop, pBot, 2.2 * scale_);

                ri = rj + 1;
            }

            // Family brackets spanning >= 2 consecutive non-drum parts sharing the same family.
            if (score_.parts.size() > 1)
            {
                std::size_t gi = 0;
                while (gi < sys.rows.size())
                {
                    const int p0 = sys.rows[gi].partIdx;
                    const auto fam = score_.parts[static_cast<std::size_t> (p0)].family;
                    const bool isDrum = score_.parts[static_cast<std::size_t> (p0)].drum;
                    std::size_t gj = gi;
                    std::set<int> partSet { p0 };
                    while (gj + 1 < sys.rows.size())
                    {
                        const int pn = sys.rows[gj + 1].partIdx;
                        const auto& nextPart = score_.parts[static_cast<std::size_t> (pn)];
                        if (nextPart.family != fam || nextPart.drum != isDrum)
                            break;
                        partSet.insert (pn);
                        ++gj;
                    }
                    if (! isDrum && partSet.size() >= 2)
                        drawBracket (canvas, sys.x0 - 2.6 * scale_, rowTopY (sys.rows[gi]), rowBotY (sys.rows[gj]), scale_);
                    gi = gj + 1;
                }
            }
        }

        for (const auto& rm : sys.rows)
        {
            for (std::size_t li = 0; li < rm.drumLanes.size(); ++li)
            {
                const auto& lane = partDrumLanes_[static_cast<std::size_t> (rm.partIdx)][static_cast<std::size_t> (rm.drumLanes[li])];
                const double ly = yTop + rm.baselineY - lanesHeight (rm) + static_cast<double> (li) * dm_.drumLaneStep;
                TextLayout::draw (canvas, lane.label, sys.x0 - 1.2 * scale_, ly + laneLabelSize() * 0.35, laneLabelSize(),
                                  TextStyle::Regular, 1.0, 0xFF444444);
            }
        }

        // Draw system start barline (full height across all staves in a full score or grand staff).
        const double fullTop = rowTopY (sys.rows.front());
        const double fullBot = rowBotY (sys.rows.back());
        if (score_.parts.size() > 1 || (score_.parts.size() == 1 && score_.parts.front().staves == 2))
        {
            VPath startBar;
            startBar.moveTo (sys.x0, fullTop);
            startBar.lineTo (sys.x0, fullBot);
            canvas.stroke (startBar, barW, 0xFF000000, LineCap::Butt);
        }

        // Draw measure barlines and key/time changes.
        for (std::size_t mi = 0; mi < sys.measures.size(); ++mi)
        {
            const auto& lm = sys.measures[mi];
            const auto& u = units_[static_cast<std::size_t> (lm.unitIdx)];
            const auto& sm = score_.measures[static_cast<std::size_t> (u.startMeas)];
            const bool isLastMeasInSys = (mi + 1 == sys.measures.size());
            const bool isPieceEnd = (isFinalSystem && isLastMeasInSys);

            auto drawVertical = [&] (double x, double w, int measIdx)
            {
                if (score_.parts.size() > 1 || (score_.parts.size() == 1 && score_.parts.front().staves == 2))
                {
                    VPath ln;
                    ln.moveTo (x, fullTop);
                    ln.lineTo (x, fullBot);
                    canvas.stroke (ln, w, 0xFF000000, LineCap::Butt);
                }
                else
                {
                    for (std::size_t ri = 0; ri < sys.rows.size(); ++ri)
                    {
                        const auto& rm = sys.rows[ri];
                        if (rm.voiceIdx > 0 && measIdx >= 0 && ! sys.events.contains ({ static_cast<int> (ri), measIdx }))
                            continue;
                        VPath ln;
                        ln.moveTo (x, rowTopY (rm));
                        ln.lineTo (x, rowBotY (rm));
                        canvas.stroke (ln, w, 0xFF000000, LineCap::Butt);
                    }
                }
            };

            if (isPieceEnd)
            {
                drawVertical (lm.x1 - thickBarW * 0.5 - 0.9 * scale_ - barW * 0.5, barW, u.startMeas);
                drawVertical (lm.x1 - thickBarW * 0.5, thickBarW, u.startMeas);
            }
            else
            {
                drawVertical (lm.x1, barW, u.startMeas);
            }

            // Key/time signature changes printed right after opening barline.
            double px = lm.x0 + 1.1 * scale_;
            if (u.showKeyChange)
            {
                const double ks = dm_.digitSize * 0.62;
                for (const auto& rm : sys.rows)
                {
                    if (rm.drum || rm.voiceIdx > 0)
                        continue;
                    drawJianpuKeyLabel (canvas, sm.fifths, opts_.fixedDo, px, yTop + rm.baselineY - dm_.capH * 0.25, ks, 0xFF000000);
                }
                px += measureJianpuKeyLabel (sm.fifths, opts_.fixedDo, ks) + 2.0 * scale_;
            }
            if (u.showTimeChange)
            {
                const double ts = dm_.digitSize * 0.58;
                for (const auto& rm : sys.rows)
                {
                    if (rm.voiceIdx > 0)
                        continue;
                    const double mid = yTop + rm.baselineY - dm_.capH * 0.45;
                    TextLayout::draw (canvas, std::to_string (sm.num), px + ts * 0.55, mid - 0.35 * scale_, ts, TextStyle::Numerals, 0.5, 0xFF000000);
                    TextLayout::draw (canvas, std::to_string (sm.den), px + ts * 0.55, mid + ts * 0.85, ts, TextStyle::Numerals, 0.5, 0xFF000000);
                    VPath divLine;
                    divLine.moveTo (px, mid - 0.05 * scale_);
                    divLine.lineTo (px + ts * 1.1, mid - 0.05 * scale_);
                    canvas.stroke (divLine, std::max (0.14, 0.16 * scale_), 0xFF000000, LineCap::Butt);
                }
            }
        }

        // Draw subtle horizontal lanes for drum rows.
        for (const auto& rm : sys.rows)
        {
            for (std::size_t li = 0; li < rm.drumLanes.size(); ++li)
            {
                const double ly = yTop + rm.baselineY - lanesHeight (rm) + static_cast<double> (li) * dm_.drumLaneStep;
                VPath guide;
                guide.moveTo (sys.x0, ly);
                guide.lineTo (sys.x1, ly);
                canvas.stroke (guide, 0.11, 0xFFD0D0D0, LineCap::Butt);
            }
        }

        // Draw events, underlines, ties, tuplets, and multi-measure rests per row.
        for (std::size_t ri = 0; ri < sys.rows.size(); ++ri)
        {
            const auto& rm = sys.rows[ri];
            const double baseY = yTop + rm.baselineY;

            std::optional<Pt> openTie; // where the arc of the last tied note or chord starts

            for (std::size_t mi = 0; mi < sys.measures.size(); ++mi)
            {
                const auto& lm = sys.measures[mi];
                const auto& u = units_[static_cast<std::size_t> (lm.unitIdx)];

                if (u.multiRest)
                {
                    if (rm.voiceIdx > 0)
                        continue;
                    const double cy = baseY - dm_.capH * 0.45;
                    const double xL = lm.x0 + u.prefixW + 2.4 * scale_;
                    const double xR = lm.x1 - 2.4 * scale_;
                    const double barH = 1.05 * scale_;
                    canvas.fill (VPath::rect (xL, cy - barH * 0.5, xR - xL, barH), 0xFF000000);
                    const double capH = 3.6 * scale_;
                    canvas.fill (VPath::rect (xL, cy - capH * 0.5, 0.36 * scale_, capH), 0xFF000000);
                    canvas.fill (VPath::rect (xR - 0.36 * scale_, cy - capH * 0.5, 0.36 * scale_, capH), 0xFF000000);
                    TextLayout::draw (canvas, std::to_string (u.count), (xL + xR) * 0.5, cy - 1.45 * scale_,
                                      dm_.digitSize * 0.85, TextStyle::Bold, 0.5, 0xFF000000);
                    continue;
                }

                const auto evIt = sys.events.find ({ static_cast<int> (ri), u.startMeas });
                if (evIt == sys.events.end())
                    continue;
                const auto& evList = evIt->second;
                const auto& sm = score_.measures[static_cast<std::size_t> (u.startMeas)];
                const auto beamGroups = makeMetre (sm.num, sm.den, sm.length).beats;

                auto beamGroupOf = [&] (int pos) -> int
                {
                    for (std::size_t bi = 0; bi < beamGroups.size(); ++bi)
                        if (pos >= beamGroups[bi].first && pos < beamGroups[bi].second)
                            return static_cast<int> (bi);
                    return -1;
                };

                // Record horizontal extent of each event for crisp connected underlines.
                struct Span { double xL; double xR; int ul; int pos; int endPos; int group; bool inTuplet; };
                std::vector<Span> ulSpans;

                // Track tuplet brackets in this measure.
                bool inTuplet = false;
                double tupX0 = 0.0, tupX1 = 0.0, tupTopY = 1e30;
                int tupActual = 1;

                for (const auto& ev : evList)
                {
                    const double cx = lm.posX.contains (ev.pos) ? lm.posX.at (ev.pos) : lm.contentX0;
                    double evLeft = cx - dm_.digitW * 0.5;
                    double evRight = cx + dm_.digitW * 0.5;

                    if (rm.drum)
                    {
                        const double lanesMidY = baseY - 0.5 * lanesHeight (rm);
                        if (ev.barRest)
                        {
                            drawBarRest (canvas, (lm.contentX0 + lm.contentX1) * 0.5, lanesMidY, scale_);
                        }
                        else if (ev.isRest)
                        {
                            // A 0 means that the whole kit rests, so it stands in the middle of the lanes, not on one of them.
                            const double digitH = dm_.capH * 0.82;
                            canvas.fill (VPath::rect (cx - dm_.digitW * 0.46, lanesMidY - digitH * 0.55, dm_.digitW * 0.92, digitH * 1.1), 0xFFFFFFFF);
                            TextLayout::draw (canvas, "0", cx, lanesMidY + digitH * 0.5, dm_.digitSize * 0.82, TextStyle::Numerals, 0.5, 0xFF000000);
                        }
                        else
                        {
                            std::vector<std::uint32_t> noteIds;
                            for (const auto& dh : ev.drumHits)
                                for (Id id : dh.ids)
                                    noteIds.push_back (static_cast<std::uint32_t> (id));
                            if (! noteIds.empty())
                                canvas.beginNote (noteIds);
                            for (const auto& dh : ev.drumHits)
                            {
                                const double ly = baseY - lanesHeight (rm) + dh.laneIdx * dm_.drumLaneStep;
                                drawDrumMark (canvas, cx, ly, dm_.drumMarkSize, dh.head, 0xFF000000);
                            }
                            if (! noteIds.empty())
                                canvas.endNote();
                        }
                    }
                    else if (ev.isRest)
                    {
                        TextLayout::draw (canvas, "0", cx, baseY, dm_.digitSize, TextStyle::Numerals, 0.5, 0xFF000000);
                    }
                    else
                    {
                        // Draw each stacked chord head with its own note box, accidental, and octave dots.
                        double chordTopY = baseY - dm_.capH;
                        for (std::size_t hi = 0; hi < ev.heads.size(); ++hi)
                        {
                            const auto& h = ev.heads[hi];
                            const double hy = baseY + h.centerYOffset;

                            std::vector<std::uint32_t> ids;
                            ids.reserve (h.ids.size());
                            for (Id id : h.ids)
                                ids.push_back (static_cast<std::uint32_t> (id));
                            canvas.beginNote (ids);

                            TextLayout::draw (canvas, h.info.digit, cx, hy, dm_.digitSize, TextStyle::Numerals, 0.5, 0xFF000000);

                            // Small accidental at upper-left of digit.
                            if (h.info.shownAcc != 0)
                            {
                                const int alter = (h.info.shownAcc == 2) ? 0 : h.info.shownAcc;
                                const double accW = accidentalWidthMm (alter, dm_.accSize);
                                const double accCx = cx - dm_.digitW * 0.5 - 0.35 * scale_ - accW * 0.5;
                                const double accCy = hy - dm_.capH * 0.72;
                                drawAccidentalSymbol (canvas, alter, accCx, accCy, dm_.accSize, 0xFF000000);
                                evLeft = std::min (evLeft, accCx - accW * 0.5);
                            }

                            // High octave dots stacked vertically above digit.
                            if (h.info.octaveDots > 0)
                            {
                                for (int k = 0; k < h.info.octaveDots; ++k)
                                {
                                    const double dy = hy - dm_.capH - dm_.highDotGap - k * dm_.dotStep;
                                    canvas.fill (VPath::circle (cx, dy, dm_.dotR), 0xFF000000);
                                    chordTopY = std::min (chordTopY, dy - dm_.dotR);
                                }
                            }
                            else
                            {
                                chordTopY = std::min (chordTopY, hy - dm_.capH);
                            }

                            // Low octave dots: below underlines for the lowest chord head; tucked below head for upper chord heads.
                            if (h.info.octaveDots < 0)
                            {
                                const int nLow = -h.info.octaveDots;
                                const double firstY = (hi == 0)
                                    ? dm_.lowDotTopCenterY (hy, ev.beatMaxUnderlines)
                                    : (hy + dm_.chordLowDotGap + dm_.dotR);
                                for (int k = 0; k < nLow; ++k)
                                    canvas.fill (VPath::circle (cx, firstY + k * dm_.dotStep, dm_.dotR), 0xFF000000);
                            }

                            // Augmentation dot right of the digit (only draw once per event or alongside lowest/all heads).
                            if (ev.dots > 0 && hi == 0)
                            {
                                for (int d = 0; d < ev.dots; ++d)
                                {
                                    const double dx = cx + dm_.digitW * 0.5 + (0.9 + d * 0.85) * scale_;
                                    canvas.fill (VPath::circle (dx, hy - dm_.capH * 0.40, dm_.dotR * 0.96), 0xFF000000);
                                    evRight = std::max (evRight, dx + dm_.dotR);
                                }
                            }

                            canvas.endNote();
                        }

                        // One arc above the whole chord: its notes are always tied together.
                        const auto tied = [&] (bool PlacedNoteHead::* flag)
                        {
                            return std::any_of (ev.heads.begin(), ev.heads.end(), [flag] (const PlacedNoteHead& h) { return h.*flag; });
                        };
                        if (tied (&PlacedNoteHead::tieStop))
                        {
                            if (openTie)
                            {
                                const double tieY = std::min (openTie->y, chordTopY) - 0.55 * scale_;
                                drawTieArc (canvas, openTie->x, tieY, cx - 0.15 * scale_, tieY, dm_.tieH, true);
                            }
                            else if (mi == 0 && ! isFirstSystem)
                            {
                                // Second half of a tie crossing from the previous system.
                                const double tieY = chordTopY - 0.55 * scale_;
                                drawTieArc (canvas, lm.x0 + 0.4 * scale_, tieY, cx - 0.15 * scale_, tieY, dm_.tieH * 0.85, true);
                            }
                        }
                        openTie.reset();
                        if (tied (&PlacedNoteHead::tieStart))
                            openTie = Pt { cx + 0.15 * scale_, chordTopY };

                        // A dot would read as an octave dot, so staccato is the solid wedge of printed jianpu.
                        if (ev.staccato)
                        {
                            const double tip = chordTopY - dm_.wedgeGap;
                            VPath wedge;
                            wedge.moveTo (cx - dm_.wedgeHalfW, tip - dm_.wedgeH);
                            wedge.lineTo (cx + dm_.wedgeHalfW, tip - dm_.wedgeH);
                            wedge.lineTo (cx, tip);
                            wedge.close();
                            canvas.fill (wedge, 0xFF000000);
                            chordTopY = tip - dm_.wedgeH;
                        }

                        // Articulation technique text (e.g. "轮指", "拨弦") above note/tuplet.
                        if (! ev.text.empty())
                        {
                            const double ty = chordTopY - (ev.tuplet.has_value() ? (dm_.tupletH + 0.8 * scale_) : (0.9 * scale_));
                            TextLayout::draw (canvas, ev.text, cx, ty, dm_.artSize, TextStyle::Regular, 0.5, 0xFF222222);
                        }
                    }

                    // Augmentation dots on dotted rests.
                    if (ev.isRest && ev.dots > 0)
                    {
                        for (int d = 0; d < ev.dots; ++d)
                        {
                            const double dx = cx + dm_.digitW * 0.5 + (0.9 + d * 0.85) * scale_;
                            canvas.fill (VPath::circle (dx, baseY - dm_.capH * 0.40, dm_.dotR * 0.96), 0xFF000000);
                            evRight = std::max (evRight, dx + dm_.dotR);
                        }
                    }

                    // Augmentation dashes each occupy a full beat slot.
                    for (int d = 1; d <= ev.dashes; ++d)
                    {
                        const int dPos = ev.pos + d * kDiv;
                        const double dx = lm.posX.contains (dPos)
                            ? lm.posX.at (dPos)
                            : (cx + d * (lm.posWidth (ev.pos, ev.dur, sm.length) / std::max (1, ev.dashes + 1)));
                        const double dashY = baseY - dm_.capH * 0.44;
                        const double halfLen = dm_.digitW * 0.72;
                        VPath dash;
                        dash.moveTo (dx - halfLen, dashY);
                        dash.lineTo (dx + halfLen, dashY);
                        canvas.stroke (dash, dm_.dashThick, 0xFF000000, LineCap::Round);
                    }

                    if (ev.underlines > 0)
                        ulSpans.push_back ({ evLeft - 0.15 * scale_, evRight + 0.15 * scale_,
                                             ev.underlines, ev.pos, ev.pos + ev.dur,
                                             beamGroupOf (ev.pos), ev.tuplet.has_value() });

                    // Tuplet bracket arc + centered number above notes.
                    if (ev.tuplet.has_value())
                    {
                        const double textPad = ev.text.empty() ? 0.0 : (dm_.artSize + 1.4 * scale_);
                        const double topEst = baseY - ev.aboveY + dm_.tupletH + textPad - 0.6 * scale_;
                        if (ev.tuplet->start)
                        {
                            inTuplet = true;
                            tupX0 = evLeft;
                            tupX1 = evRight;
                            tupTopY = topEst;
                            tupActual = ev.tuplet->actual;
                        }
                        if (inTuplet)
                        {
                            tupX1 = std::max (tupX1, evRight);
                            tupTopY = std::min (tupTopY, topEst);
                        }
                        if (ev.tuplet->stop && inTuplet)
                        {
                            const double numSize = std::max (2.0, 2.3 * scale_);
                            const std::string numStr = std::to_string (tupActual);
                            const double numW = TextLayout::layout (numStr, numSize, TextStyle::Numerals).width + 0.9 * scale_;
                            const double midX = (tupX0 + tupX1) * 0.5;
                            const double arcY = tupTopY - 0.9 * scale_;
                            const double sw = std::max (0.13, 0.17 * scale_);

                            VPath leftArc;
                            leftArc.moveTo (tupX0, arcY + 1.0 * scale_);
                            leftArc.cubicTo ({ tupX0, arcY }, { midX - numW * 0.5 - 0.4 * scale_, arcY }, { midX - numW * 0.5, arcY });
                            canvas.stroke (leftArc, sw, 0xFF000000, LineCap::Round);

                            VPath rightArc;
                            rightArc.moveTo (midX + numW * 0.5, arcY);
                            rightArc.cubicTo ({ midX + numW * 0.5 + 0.4 * scale_, arcY }, { tupX1, arcY }, { tupX1, arcY + 1.0 * scale_ });
                            canvas.stroke (rightArc, sw, 0xFF000000, LineCap::Round);

                            TextLayout::draw (canvas, numStr, midX, arcY + numSize * 0.35, numSize, TextStyle::Numerals, 0.5, 0xFF000000);
                            inTuplet = false;
                        }
                    }
                }

                // Draw connected horizontal underlines per beat group with multi-layer alignment.
                int maxUl = 0;
                for (const auto& sp : ulSpans)
                    maxUl = std::max (maxUl, sp.ul);
                for (int level = 1; level <= maxUl; ++level)
                {
                    const double uy = rm.drum ? dm_.drumUnderlineCenterY (baseY, level) : dm_.underlineCenterY (baseY, level);
                    std::size_t idx = 0;
                    while (idx < ulSpans.size())
                    {
                        if (ulSpans[idx].ul < level)
                        {
                            ++idx;
                            continue;
                        }
                        std::size_t end = idx;
                        while (end + 1 < ulSpans.size()
                               && ulSpans[end + 1].ul >= level
                               && ulSpans[end + 1].group == ulSpans[idx].group
                               && ulSpans[end + 1].pos == ulSpans[end].endPos)
                        {
                            ++end;
                        }
                        VPath line;
                        line.moveTo (ulSpans[idx].xL, uy);
                        line.lineTo (ulSpans[end].xR, uy);
                        canvas.stroke (line, dm_.ulThick, 0xFF000000, LineCap::Butt);
                        idx = end + 1;
                    }
                }
            }

            // First half of any tie that continues onto the next system.
            if (openTie)
            {
                const double tieY = openTie->y - 0.55 * scale_;
                drawTieArc (canvas, openTie->x, tieY, sys.x1 - 0.4 * scale_, tieY, dm_.tieH * 0.85, true);
            }
        }
    }

    Score score_;
    PageSetup setup_;
    JianpuOptions opts_;
    PageHeaderInfo headerInfo_;
    std::optional<JianpuHeaderMeta> meta_;
    std::vector<std::vector<DrumLane>> partDrumLanes_;
    double firstTopH_ = 0.0;
    double otherTopH_ = 0.0;
    double footerH_ = 0.0;
    double legendH_ = 0.0;
    double labelColW_ = 0.0;
    double scale_ = 1.0;
    DigitMetrics dm_ { 1.0 };
    std::vector<MeasureUnit> units_;
    std::vector<SystemLayout> systems_;
    std::vector<std::vector<PlacedSystem>> pages_;
};

} // namespace

int jianpuOctaveShift (const Score& score, int part, const JianpuOptions& opts)
{
    if (! opts.octaveShift || part < 0 || part >= static_cast<int> (score.parts.size()))
        return 0;
    const auto& p = score.parts[static_cast<std::size_t> (part)];
    if (p.drum)
        return 0;

    std::map<int, int> heads; // octave dots without a shift -> number of notes
    int total = 0;
    for (std::size_t mi = 0; mi < p.measures.size() && mi < score.measures.size(); ++mi)
        for (const auto& staff : p.measures[mi])
            for (const auto& voice : staff.voices)
                for (const auto& ev : voice.events)
                    for (const auto& sp : ev.pitches)
                        if (! sp.tieStop)
                        {
                            ++heads[jianpuPitch (p, score.measures[mi], sp, opts).octaveDots];
                            ++total;
                        }

    int readable = 0;
    for (const auto& [dots, count] : heads)
        if (std::abs (dots) <= 1)
            readable += count;
    // The remark costs the player attention too, so a part keeps its octave while few notes need more than one dot.
    if (total == 0 || readable * 100 >= total * 85)
        return 0;

    int best = 0;
    long long bestCost = std::numeric_limits<long long>::max();
    for (const int shift : { 0, 1, -1, 2, -2, 3, -3, 4, -4 })
    {
        long long cost = 0;
        for (const auto& [dots, count] : heads)
            cost += static_cast<long long> (count) * (dots - shift) * (dots - shift);
        if (cost < bestCost)
        {
            bestCost = cost;
            best = shift;
        }
    }
    return best;
}

std::vector<JianpuToken> jianpuTokens (const Score& score, const JianpuOptions& opts)
{
    std::vector<JianpuToken> tokens;
    JianpuEncoder encoder (score, opts);
    for (std::size_t mi = 0; mi < score.measures.size(); ++mi)
    {
        encoder.startMeasure (mi);
        for (int pi = 0; pi < static_cast<int> (score.parts.size()); ++pi)
        {
            const auto& part = score.parts[static_cast<std::size_t> (pi)];
            for (int si = 0; si < part.staves; ++si)
            {
                for (int vi = 0; vi < voiceRows (part, mi, static_cast<std::size_t> (si)); ++vi)
                {
                    for (const auto& ev : encoder.events (pi, si, vi))
                    {
                        JianpuToken tok { pi, si, vi, static_cast<int> (mi), ev.pos, ev.barRest ? "R" : "0" };
                        tok.underlines = ev.underlines;
                        tok.dashes = ev.dashes;
                        tok.dots = ev.dots;
                        tok.tupletActual = ev.tuplet ? ev.tuplet->actual : 1;
                        tok.tupletNormal = ev.tuplet ? ev.tuplet->normal : 1;
                        tok.staccato = ev.staccato;
                        if (ev.isRest)
                            tokens.push_back (tok);
                        for (std::size_t i = 0; i < ev.drumHits.size(); ++i)
                        {
                            tok.digit = "X";
                            tokens.push_back (tok);
                        }
                        for (const auto& h : ev.heads)
                        {
                            tok.digit = h.info.digit;
                            tok.accidental = h.info.shownAcc;
                            tok.octaveDots = h.info.octaveDots;
                            tok.tieStart = h.tieStart;
                            tok.tieStop = h.tieStop;
                            tokens.push_back (tok);
                        }
                    }
                }
            }
        }
    }
    return tokens;
}

std::vector<ScoreAttack> decodeJianpu (const Score& context, const std::vector<JianpuToken>& tokens,
                                       const JianpuOptions& opts)
{
    std::vector<ScoreAttack> out;
    using TieKey = std::tuple<int, int, int, std::string, int>; // part, staff, voice, digit, octaveDots
    std::map<TieKey, std::deque<std::size_t>> openTies;
    std::map<std::tuple<int, int, int, int, std::string>, int> barAccState; // part, staff, measure, octaveDots, digit

    std::vector<int> shifts;
    for (int pi = 0; pi < static_cast<int> (context.parts.size()); ++pi)
        shifts.push_back (jianpuOctaveShift (context, pi, opts));

    auto tokenDur = [] (const JianpuToken& tok) -> int
    {
        int base = kDiv;
        if (tok.dashes > 0)
            base = kDiv * (1 + tok.dashes);
        else if (tok.underlines > 0)
            base = kDiv >> tok.underlines;

        int dur = base;
        int add = base / 2;
        for (int d = 0; d < tok.dots; ++d)
        {
            dur += add;
            add /= 2;
        }
        if (tok.tupletActual > 0 && tok.tupletNormal > 0 && tok.tupletActual != tok.tupletNormal)
            dur = (dur * tok.tupletNormal) / tok.tupletActual;
        return dur;
    };

    for (const auto& tok : tokens)
    {
        if (tok.digit.empty() || tok.digit[0] < '1' || tok.digit[0] > '7')
            continue; // rests and drum hits
        if (tok.measure < 0 || tok.measure >= static_cast<int> (context.measures.size()))
            continue;
        if (tok.part < 0 || tok.part >= static_cast<int> (context.parts.size()))
            continue;
        if (context.parts[static_cast<std::size_t> (tok.part)].drum)
            continue;

        const char dch = tok.digit[0];

        const int dur = tokenDur (tok);
        const TieKey tieKey { tok.part, tok.staff, tok.voice, tok.digit, tok.octaveDots };

        if (tok.tieStop)
        {
            auto& q = openTies[tieKey];
            if (! q.empty())
            {
                const std::size_t idx = q.front();
                out[idx].length += dur;
                if (! tok.tieStart)
                    q.pop_front();
                continue;
            }
        }

        const auto& meas = context.measures[static_cast<std::size_t> (tok.measure)];
        const auto key = describeKey (opts.fixedDo ? 0 : meas.fifths, opts.fixedDo ? false : meas.minor);
        const int tonicOct = jianpuTonicOctave (meas.fifths, opts.fixedDo);

        const auto stateKey = std::make_tuple (tok.part, tok.staff, tok.measure, tok.octaveDots, tok.digit);
        int relAlter = barAccState.contains (stateKey) ? barAccState.at (stateKey) : 0;
        if (tok.accidental == 1)
        {
            relAlter = 1;
            barAccState[stateKey] = 1;
        }
        else if (tok.accidental == -1)
        {
            relAlter = -1;
            barAccState[stateKey] = -1;
        }
        else if (tok.accidental == 2)
        {
            relAlter = 0;
            barAccState[stateKey] = 0;
        }

        const int degree = dch - '1';
        const int diatFromC = (tonicOct + shifts[static_cast<std::size_t> (tok.part)] + tok.octaveDots) * 7 + key.majorStep + degree;
        const int oct = floorDiv (diatFromC, 7);
        const int step = diatFromC - oct * 7;
        const int midi = 12 * (oct + 1) + kStepPc[static_cast<std::size_t> (step)]
                       + key.alters[static_cast<std::size_t> (step)] + relAlter;

        const std::size_t idx = out.size();
        out.push_back ({ tok.part, tok.measure, tok.pos, midi, dur, {} });
        if (tok.tieStart)
            openTies[tieKey].push_back (idx);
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

std::unique_ptr<ScorePages> engraveJianpu (const Score& score, const PageSetup& setup, const JianpuOptions& opts)
{
    if (setup.width <= 0.0 || setup.height <= 0.0 || setup.margin < 0.0
        || 2.0 * setup.margin >= setup.width || 2.0 * setup.margin >= setup.height)
        throw EditError ("页面尺寸或页边距无效。");
    if (setup.scale <= 0.0)
        throw EditError ("缩放比例必须大于 0。");
    return std::make_unique<JianpuScorePages> (score, setup, opts);
}

} // namespace bl
