#include "NotationCommon.h"
#include "SvgPath.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace bl::notation_internal
{

namespace
{

constexpr std::array<std::pair<int, int>, 15> kMajorTonicStepAlter { {
    { 0, -1 }, // -7 Cb
    { 4, -1 }, // -6 Gb
    { 1, -1 }, // -5 Db
    { 5, -1 }, // -4 Ab
    { 2, -1 }, // -3 Eb
    { 6, -1 }, // -2 Bb
    { 3,  0 }, // -1 F
    { 0,  0 }, //  0 C
    { 4,  0 }, // +1 G
    { 1,  0 }, // +2 D
    { 5,  0 }, // +3 A
    { 2,  0 }, // +4 E
    { 6,  0 }, // +5 B
    { 3,  1 }, // +6 F#
    { 0,  1 }, // +7 C#
} };

constexpr std::array<const char*, 7> kStepLetters { { "C", "D", "E", "F", "G", "A", "B" } };

// Pitch class (0..11) -> {sharpStep, flatStep}
constexpr std::array<int, 12> kSharpStepForPc { { 0, 0, 1, 1, 2, 3, 3, 4, 4, 5, 5, 6 } };
constexpr std::array<int, 12> kSharpAlterForPc { { 0, 1, 0, 1, 0, 0, 1, 0, 1, 0, 1, 0 } };
constexpr std::array<int, 12> kFlatStepForPc { { 0, 1, 1, 2, 2, 3, 4, 4, 5, 5, 6, 6 } };
constexpr std::array<int, 12> kFlatAlterForPc { { 0, -1, 0, -1, 0, 0, -1, 0, -1, 0, -1, 0 } };

constexpr std::array<int, 12> kFifthDeltaForSemi { { 0, -5, 2, -3, 4, -1, 6, 1, -4, 3, -2, 5 } };
constexpr std::array<int, 12> kDiatonicForSemi { { 0, 1, 1, 2, 2, 3, 4, 4, 5, 5, 6, 6 } };

int mod12 (int x)
{
    const int r = x % 12;
    return r < 0 ? r + 12 : r;
}

int octaveFor (int midi, int step, int alter)
{
    return floorDiv (midi - kStepPc[static_cast<std::size_t> (step)] - alter, 12) - 1;
}

std::string buildAttribution (const Score& score)
{
    if (! score.composer.empty() && ! score.arranger.empty() && score.arranger != score.composer)
        return "曲：" + score.composer + "  编曲：" + score.arranger;
    if (! score.composer.empty())
        return score.composer;
    if (! score.arranger.empty())
        return "编曲：" + score.arranger;
    return {};
}

constexpr double kTitleSizeMm = 7.5;
constexpr double kSubtitleSizeMm = 4.0;
constexpr double kMetaSizeMm = 3.4;
constexpr double kMetaNoteSizeMm = 2.7;
constexpr double kMetaNoteGapMm = 4.5;

double metaNoteWidth (const JianpuHeaderMeta& meta)
{
    return meta.note.empty() ? 0.0 : kMetaNoteGapMm + TextLayout::layout (meta.note, kMetaNoteSizeMm, TextStyle::Regular).width;
}

bool isReservedWindowsName (const std::string& upperStem)
{
    if (upperStem == "CON" || upperStem == "PRN" || upperStem == "AUX" || upperStem == "NUL")
        return true;
    if (upperStem.size() == 4 && upperStem[3] >= '1' && upperStem[3] <= '9')
    {
        const std::string p = upperStem.substr (0, 3);
        if (p == "COM" || p == "LPT")
            return true;
    }
    return false;
}

} // namespace

int floorDiv (int a, int b)
{
    int q = a / b;
    int r = a % b;
    if (r != 0 && ((r < 0) != (b < 0)))
        --q;
    return q;
}

KeyInfo describeKey (int fifths, bool minor)
{
    KeyInfo info;
    info.fifths = std::clamp (fifths, -7, 7);
    info.minor = minor;
    const auto [ms, ma] = kMajorTonicStepAlter[static_cast<std::size_t> (info.fifths + 7)];
    info.majorStep = ms;
    info.majorAlter = ma;
    if (info.fifths > 0)
        for (int i = 0; i < info.fifths; ++i)
            info.alters[static_cast<std::size_t> (kSharpOrder[static_cast<std::size_t> (i)])] = 1;
    else if (info.fifths < 0)
        for (int i = 0; i < -info.fifths; ++i)
            info.alters[static_cast<std::size_t> (kFlatOrder[static_cast<std::size_t> (i)])] = -1;
    return info;
}

int transposeFifths (int fifths, int semitones)
{
    const int semi = mod12 (semitones);
    int df = kFifthDeltaForSemi[static_cast<std::size_t> (semi)];
    if (semi == 6 && fifths > 0)
        df = -6;
    int target = fifths + df;
    while (target > 7)
        target -= 12;
    while (target < -7)
        target += 12;
    return target;
}

int jianpuTonicOctave (int fifths, bool fixedDo)
{
    if (fixedDo)
        return 4;
    const auto key = describeKey (fifths, false);
    const int midiAt4 = 12 * (4 + 1) + kStepPc[static_cast<std::size_t> (key.majorStep)] + key.majorAlter;
    // Keep "1" in [G3 (55) .. F#4 (66)] around middle C.
    return midiAt4 <= 66 ? 4 : 3;
}

XmlTranspose xmlTransposeFor (int transposeSemitones)
{
    XmlTranspose out;
    if (transposeSemitones == 0)
        return out;
    // written = sounding + transposeSemitones, so MusicXML <transpose> is sounding - written.
    const int semi = mod12 (transposeSemitones);
    const int octWrittenMinusSounding = (transposeSemitones - semi) / 12;
    out.octaveChange = -octWrittenMinusSounding;
    if (semi == 0)
        return out;
    // Prefer downward chromatic shift for <= 7 semitones (e.g. Horn in F: +7 -> -7 chromatic, -4 diatonic).
    if (semi <= 7)
    {
        out.chromatic = -semi;
        out.diatonic = -kDiatonicForSemi[static_cast<std::size_t> (semi)];
    }
    else
    {
        const int inv = 12 - semi;
        out.chromatic = inv;
        out.diatonic = kDiatonicForSemi[static_cast<std::size_t> (inv)];
        out.octaveChange -= 1;
    }
    return out;
}

Spelled spellMidi (int midi, int fifths, bool minor, int prevMidi, int nextMidi)
{
    const auto key = describeKey (fifths, minor);
    const int pc = mod12 (midi);

    // 1. Prefer exact diatonic match in the key signature.
    for (int step = 0; step < 7; ++step)
    {
        const int alter = key.alters[static_cast<std::size_t> (step)];
        if (mod12 (kStepPc[static_cast<std::size_t> (step)] + alter) == pc)
            return { step, alter, octaveFor (midi, step, alter), midi };
    }

    // 2. In minor keys, prefer the raised harmonic-minor leading tone (e.g. G# in A minor).
    if (minor)
    {
        const int minorTonic = (key.majorStep + 5) % 7;
        const int leadingStep = (minorTonic + 6) % 7;
        const int leadingAlter = key.alters[static_cast<std::size_t> (leadingStep)] + 1;
        if (leadingAlter >= -2 && leadingAlter <= 2
            && mod12 (kStepPc[static_cast<std::size_t> (leadingStep)] + leadingAlter) == pc)
        {
            return { leadingStep, leadingAlter, octaveFor (midi, leadingStep, leadingAlter), midi };
        }
    }

    // 3. Chromatic pitch: follow half-step direction of motion when present, else key bias.
    bool useFlat = key.fifths < 0;
    if (nextMidi >= 0 && std::abs (nextMidi - midi) == 1)
        useFlat = (nextMidi < midi);
    else if (prevMidi >= 0 && std::abs (midi - prevMidi) == 1)
        useFlat = (midi < prevMidi);
    else if (nextMidi >= 0 && std::abs (nextMidi - midi) == 2)
        useFlat = (nextMidi < midi);

    const int step = (useFlat ? kFlatStepForPc : kSharpStepForPc)[static_cast<std::size_t> (pc)];
    const int alter = (useFlat ? kFlatAlterForPc : kSharpAlterForPc)[static_cast<std::size_t> (pc)];
    return { step, alter, octaveFor (midi, step, alter), midi };
}

void normalizeForJianpu (int midi, const std::array<int, 7>& keyAlters, int& step, int& alter, int& octave)
{
    const int sIdx = std::clamp (step, 0, 6);
    const int rel = alter - keyAlters[static_cast<std::size_t> (sIdx)];
    if (rel >= -1 && rel <= 1)
        return;

    const int pc = mod12 (midi);
    for (int cand = 0; cand < 7; ++cand)
    {
        const int ka = keyAlters[static_cast<std::size_t> (cand)];
        if (mod12 (kStepPc[static_cast<std::size_t> (cand)] + ka) == pc)
        {
            step = cand;
            alter = ka;
            octave = octaveFor (midi, step, alter);
            return;
        }
    }
    for (int cand = 0; cand < 7; ++cand)
    {
        const int ka = keyAlters[static_cast<std::size_t> (cand)];
        for (int da : { 1, -1 })
        {
            const int alt = ka + da;
            if (alt >= -2 && alt <= 2 && mod12 (kStepPc[static_cast<std::size_t> (cand)] + alt) == pc)
            {
                step = cand;
                alter = alt;
                octave = octaveFor (midi, step, alter);
                return;
            }
        }
    }
}

std::vector<std::pair<int, int>> measureBeamGroups (int num, int den, int measLen)
{
    std::vector<std::pair<int, int>> groups;
    if (measLen <= 0 || num <= 0 || den <= 0)
        return groups;

    auto pushUnits = [&] (const std::vector<int>& counts, int unitLen)
    {
        int pos = 0;
        for (int c : counts)
        {
            const int next = std::min (measLen, pos + c * unitLen);
            if (next > pos)
                groups.emplace_back (pos, next);
            pos = next;
        }
        if (pos < measLen)
            groups.emplace_back (pos, measLen);
    };

    if (den == 8)
    {
        const int eighth = kDiv / 2;
        if (num == 3)
            pushUnits ({ 3 }, eighth);
        else if (num == 6)
            pushUnits ({ 3, 3 }, eighth);
        else if (num == 9)
            pushUnits ({ 3, 3, 3 }, eighth);
        else if (num == 12)
            pushUnits ({ 3, 3, 3, 3 }, eighth);
        else if (num == 5)
            pushUnits ({ 3, 2 }, eighth);
        else if (num == 7)
            pushUnits ({ 2, 2, 3 }, eighth);
        else if (num == 8)
            pushUnits ({ 3, 3, 2 }, eighth);
        else
            pushUnits (std::vector<int> (static_cast<std::size_t> (num), 1), eighth);
        return groups;
    }

    if (den == 16)
    {
        const int sixteenth = kDiv / 4;
        std::vector<int> counts;
        int rem = num;
        while (rem >= 4)
        {
            counts.push_back (4);
            rem -= 4;
        }
        if (rem > 0)
            counts.push_back (rem);
        pushUnits (counts, sixteenth);
        return groups;
    }

    // Simple metres (2/4, 3/4, 4/4, 5/4, 2/2...): group per quarter beat for clear beams and jianpu underlines.
    int pos = 0;
    while (pos < measLen)
    {
        const int next = std::min (measLen, pos + kDiv);
        groups.emplace_back (pos, next);
        pos = next;
    }
    return groups;
}

DrumGlyphInfo drumInfoForKey (int midiKey)
{
    switch (midiKey)
    {
        case 35: return { 'F', 4, nullptr,    "底鼓二",   "Acoustic Bass Drum", 0, true };
        case 36: return { 'F', 4, nullptr,    "底鼓",   "Bass Drum 1",        0, true };
        case 37: return { 'C', 5, "x",        "鼓边",   "Side Stick",         2, false };
        case 38: return { 'C', 5, nullptr,    "军鼓",   "Acoustic Snare",     2, false };
        case 39: return { 'C', 5, "x",        "击掌",   "Hand Clap",          2, false };
        case 40: return { 'C', 5, nullptr,    "军鼓二", "Electric Snare",     2, false };
        case 41: return { 'A', 4, nullptr,    "落地通", "Low Floor Tom",      1, true };
        case 42: return { 'G', 5, "x",        "踩镲",   "Closed Hi-Hat",      4, false };
        case 43: return { 'B', 4, nullptr,    "高落地通", "High Floor Tom",     1, true };
        case 44: return { 'D', 4, "x",        "脚踩镲", "Pedal Hi-Hat",       0, true };
        case 45: return { 'D', 5, nullptr,    "低通",   "Low Tom",            1, true };
        case 46: return { 'G', 5, "circle-x", "开镲",   "Open Hi-Hat",        4, false };
        case 47: return { 'E', 5, nullptr,    "中通",   "Low-Mid Tom",        3, false };
        case 48: return { 'E', 5, nullptr,    "中高通", "Hi-Mid Tom",         3, false };
        case 49: return { 'A', 5, "x",        "吊镲",   "Crash Cymbal 1",     5, false };
        case 50: return { 'F', 5, nullptr,    "高通",   "High Tom",           3, false };
        case 51: return { 'F', 5, "x",        "叮叮镲", "Ride Cymbal 1",      5, false };
        case 52: return { 'A', 5, "x",        "中国镲", "Chinese Cymbal",     5, false };
        case 53: return { 'F', 5, "diamond",  "镲帽",   "Ride Bell",          5, false };
        case 54: return { 'E', 5, "x",        "铃鼓",   "Tambourine",         4, false };
        case 55: return { 'A', 5, "x",        "水镲",   "Splash Cymbal",      5, false };
        case 56: return { 'G', 5, "triangle", "牛铃",   "Cowbell",            4, false };
        case 57: return { 'B', 5, "x",        "吊镲二", "Crash Cymbal 2",     5, false };
        case 59: return { 'F', 5, "x",        "叮叮镲二", "Ride Cymbal 2",      5, false };
        default: break;
    }
    if (midiKey >= 52 && midiKey <= 60)
        return { 'G', 5, "x", "镲", "Cymbal", 5, false };
    return { 'C', 5, nullptr, "打击", "Percussion", 2, false };
}

PageHeaderInfo headerInfoFromScore (const Score& score)
{
    PageHeaderInfo info;
    info.title = score.title;
    info.subtitle = score.subtitle;
    info.attribution = buildAttribution (score);
    info.isFullScore = score.parts.size() > 1;
    return info;
}

double firstPageTitleHeightMm (const PageHeaderInfo& info, double availWidthMm,
                               const std::optional<JianpuHeaderMeta>& jianpuMeta)
{
    const bool hasTitle = ! info.title.empty();
    const bool hasSub = ! info.subtitle.empty();
    const bool hasAttr = ! info.attribution.empty();
    const bool hasMeta = jianpuMeta.has_value();
    if (! hasTitle && ! hasSub && ! hasAttr && ! hasMeta)
        return 0.0;

    double h = 0.0;
    if (hasTitle)
        h += 9.5;
    if (hasSub)
        h += 5.8;

    if (hasAttr && hasMeta)
    {
        const double attrW = TextLayout::layout (info.attribution, kMetaSizeMm, TextStyle::Regular).width;
        double metaW = measureJianpuKeyLabel (jianpuMeta->fifths, jianpuMeta->fixedDo, kMetaSizeMm + 0.3) + 3.0;
        metaW += TextLayout::layout (std::to_string (jianpuMeta->num) + "/" + std::to_string (jianpuMeta->den),
                                     kMetaSizeMm + 0.3, TextStyle::Regular).width;
        if (jianpuMeta->tempo.has_value())
            metaW += 4.5 + TextLayout::layout ("=" + formatTempoValue (*jianpuMeta->tempo), kMetaSizeMm, TextStyle::Regular).width;
        metaW += metaNoteWidth (*jianpuMeta);
        h += (attrW + metaW + 8.0 <= availWidthMm) ? 6.2 : 11.2;
    }
    else if (hasAttr || hasMeta)
    {
        h += 6.2;
    }

    h += 3.5; // breathing room before the first system
    return h;
}

double runningHeaderHeightMm (const PageHeaderInfo& info)
{
    return (info.isFullScore && ! info.title.empty()) ? 7.0 : 0.0;
}

double pageFooterHeightMm()
{
    return 6.0;
}

void drawFirstPageTitleBlock (Canvas& canvas, const PageHeaderInfo& info, double pageWidthMm, double marginMm,
                              const std::optional<JianpuHeaderMeta>& jianpuMeta)
{
    const double leftX = marginMm;
    const double rightX = pageWidthMm - marginMm;
    const double centerX = pageWidthMm * 0.5;
    const double availW = rightX - leftX;

    double y = marginMm;
    if (! info.title.empty())
    {
        const auto line = TextLayout::layout (info.title, kTitleSizeMm, TextStyle::Bold);
        const double drawSize = (line.width > availW && line.width > 0.0) ? kTitleSizeMm * (availW / line.width) : kTitleSizeMm;
        const double baseline = y + drawSize * 0.88;
        TextLayout::draw (canvas, info.title, centerX, baseline, drawSize, TextStyle::Bold, 0.5, 0xFF000000);
        y += 9.5;
    }

    if (! info.subtitle.empty())
    {
        const auto line = TextLayout::layout (info.subtitle, kSubtitleSizeMm, TextStyle::Regular);
        const double drawSize = (line.width > availW && line.width > 0.0) ? kSubtitleSizeMm * (availW / line.width) : kSubtitleSizeMm;
        const double baseline = y + drawSize * 0.88;
        TextLayout::draw (canvas, info.subtitle, centerX, baseline, drawSize, TextStyle::Regular, 0.5, 0xFF222222);
        y += 5.8;
    }

    const bool hasAttr = ! info.attribution.empty();
    const bool hasMeta = jianpuMeta.has_value();

    auto drawMetaLeft = [&] (double baseline)
    {
        if (! hasMeta)
            return;
        const double mSize = kMetaSizeMm + 0.3;
        double cx = leftX;
        cx += drawJianpuKeyLabel (canvas, jianpuMeta->fifths, jianpuMeta->fixedDo, cx, baseline, mSize, 0xFF000000);
        cx += 3.2;
        const std::string timeStr = std::to_string (jianpuMeta->num) + "/" + std::to_string (jianpuMeta->den);
        const auto tLine = TextLayout::layout (timeStr, mSize, TextStyle::Regular);
        TextLayout::draw (canvas, timeStr, cx, baseline, mSize, TextStyle::Regular, 0.0, 0xFF000000);
        cx += tLine.width;
        if (jianpuMeta->tempo.has_value())
        {
            cx += 4.0;
            cx += drawQuarterNoteSymbol (canvas, cx, baseline - 0.1, mSize * 1.1, 0xFF000000);
            cx += 0.6;
            const std::string bpm = "=" + formatTempoValue (*jianpuMeta->tempo);
            TextLayout::draw (canvas, bpm, cx, baseline, kMetaSizeMm, TextStyle::Regular, 0.0, 0xFF000000);
            cx += TextLayout::layout (bpm, kMetaSizeMm, TextStyle::Regular).width;
        }
        if (! jianpuMeta->note.empty())
            TextLayout::draw (canvas, jianpuMeta->note, cx + kMetaNoteGapMm, baseline, kMetaNoteSizeMm, TextStyle::Regular, 0.0, 0xFF333333);
    };

    if (hasAttr && hasMeta)
    {
        const double attrW = TextLayout::layout (info.attribution, kMetaSizeMm, TextStyle::Regular).width;
        double metaW = measureJianpuKeyLabel (jianpuMeta->fifths, jianpuMeta->fixedDo, kMetaSizeMm + 0.3) + 3.2;
        metaW += TextLayout::layout (std::to_string (jianpuMeta->num) + "/" + std::to_string (jianpuMeta->den),
                                     kMetaSizeMm + 0.3, TextStyle::Regular).width;
        if (jianpuMeta->tempo.has_value())
            metaW += 4.0 + 3.5 + TextLayout::layout ("=" + formatTempoValue (*jianpuMeta->tempo), kMetaSizeMm, TextStyle::Regular).width;
        metaW += metaNoteWidth (*jianpuMeta);

        if (attrW + metaW + 8.0 <= availW)
        {
            const double baseline = y + 4.0;
            drawMetaLeft (baseline);
            TextLayout::draw (canvas, info.attribution, rightX, baseline, kMetaSizeMm, TextStyle::Regular, 1.0, 0xFF222222);
        }
        else
        {
            TextLayout::draw (canvas, info.attribution, rightX, y + 3.8, kMetaSizeMm, TextStyle::Regular, 1.0, 0xFF222222);
            drawMetaLeft (y + 9.0);
        }
    }
    else if (hasAttr)
    {
        TextLayout::draw (canvas, info.attribution, rightX, y + 4.0, kMetaSizeMm, TextStyle::Regular, 1.0, 0xFF222222);
    }
    else if (hasMeta)
    {
        drawMetaLeft (y + 4.0);
    }
}

void drawRunningHeaderFooter (Canvas& canvas, const PageHeaderInfo& info, int pageIndex, int,
                              double pageWidthMm, double pageHeightMm, double marginMm)
{
    if (pageIndex > 0 && info.isFullScore && ! info.title.empty())
    {
        const double baseline = marginMm + 3.4;
        TextLayout::draw (canvas, info.title, pageWidthMm * 0.5, baseline, 3.2, TextStyle::Regular, 0.5, 0xFF333333);
    }
    const double footerBaseline = pageHeightMm - marginMm - 1.0;
    TextLayout::draw (canvas, std::to_string (pageIndex + 1), pageWidthMm * 0.5, footerBaseline,
                      3.1, TextStyle::Regular, 0.5, 0xFF333333);
}

double accidentalWidthMm (int alter, double heightMm)
{
    switch (alter)
    {
        case 1:  return heightMm * 0.52;
        case -1: return heightMm * 0.44;
        case 0:  return heightMm * 0.44; // natural
        case 2:  return heightMm * 0.62;
        case -2: return heightMm * 0.72;
        default: return 0.0;
    }
}

void drawAccidentalSymbol (Canvas& canvas, int alter, double cx, double cy, double heightMm, std::uint32_t argb)
{
    const double h = heightMm;
    const double sw = std::max (0.10, h * 0.095);

    if (alter == 1) // sharp
    {
        const double dx = h * 0.125;
        const double dy = h * 0.16;
        const double tilt = h * 0.05;
        VPath stems;
        stems.moveTo (cx - dx, cy - h * 0.46);
        stems.lineTo (cx - dx, cy + h * 0.48);
        stems.moveTo (cx + dx, cy - h * 0.50);
        stems.lineTo (cx + dx, cy + h * 0.44);
        canvas.stroke (stems, sw * 0.85, argb, LineCap::Butt);

        VPath bars;
        bars.moveTo (cx - h * 0.24, cy - dy + tilt);
        bars.lineTo (cx + h * 0.24, cy - dy - tilt);
        bars.moveTo (cx - h * 0.24, cy + dy + tilt);
        bars.lineTo (cx + h * 0.24, cy + dy - tilt);
        canvas.stroke (bars, sw * 1.65, argb, LineCap::Butt);
        return;
    }

    if (alter == -1) // flat
    {
        const double xL = cx - h * 0.12;
        VPath stem;
        stem.moveTo (xL, cy - h * 0.52);
        stem.lineTo (xL, cy + h * 0.42);
        canvas.stroke (stem, sw * 0.95, argb, LineCap::Round);

        VPath belly;
        belly.moveTo (xL, cy + h * 0.02);
        belly.cubicTo ({ xL + h * 0.18, cy - h * 0.16 },
                       { xL + h * 0.34, cy + h * 0.04 },
                       { xL, cy + h * 0.40 });
        canvas.stroke (belly, sw * 1.05, argb, LineCap::Round);
        return;
    }

    if (alter == 0) // natural
    {
        const double dx = h * 0.115;
        const double dy = h * 0.14;
        const double tilt = h * 0.04;
        VPath stems;
        stems.moveTo (cx - dx, cy - h * 0.48);
        stems.lineTo (cx - dx, cy + dy + tilt);
        stems.moveTo (cx + dx, cy - dy - tilt);
        stems.lineTo (cx + dx, cy + h * 0.48);
        canvas.stroke (stems, sw * 0.85, argb, LineCap::Butt);

        VPath bars;
        bars.moveTo (cx - dx - sw * 0.2, cy - dy + tilt);
        bars.lineTo (cx + dx + sw * 0.2, cy - dy - tilt);
        bars.moveTo (cx - dx - sw * 0.2, cy + dy + tilt);
        bars.lineTo (cx + dx + sw * 0.2, cy + dy - tilt);
        canvas.stroke (bars, sw * 1.55, argb, LineCap::Butt);
        return;
    }

    if (alter == -2) // double flat
    {
        drawAccidentalSymbol (canvas, -1, cx - h * 0.15, cy, h, argb);
        drawAccidentalSymbol (canvas, -1, cx + h * 0.15, cy, h, argb);
        return;
    }

    if (alter == 2) // double sharp
    {
        const double r = h * 0.23;
        VPath p;
        p.moveTo (cx - r, cy - r);
        p.lineTo (cx + r, cy + r);
        p.moveTo (cx + r, cy - r);
        p.lineTo (cx - r, cy + r);
        canvas.stroke (p, sw * 1.2, argb, LineCap::Round);
    }
}

double drawQuarterNoteSymbol (Canvas& canvas, double x, double baselineY, double heightMm, std::uint32_t argb)
{
    const double rx = heightMm * 0.21;
    const double ry = heightMm * 0.145;
    const double cx = x + rx * 1.15;
    const double cy = baselineY - ry * 0.95;

    // Slightly tilted filled notehead.
    const double rad = -0.35;
    const double ca = std::cos (rad);
    const double sa = std::sin (rad);
    const VPath head = transformPath (ellipsePath (0.0, 0.0, rx, ry), Affine { ca, sa, -sa, ca, cx, cy });
    canvas.fill (head, argb);

    VPath stem;
    stem.moveTo (cx + rx * 0.85, cy - ry * 0.15);
    stem.lineTo (cx + rx * 0.85, baselineY - heightMm);
    canvas.stroke (stem, std::max (0.12, heightMm * 0.052), argb, LineCap::Round);
    return rx * 2.5;
}

double measureJianpuKeyLabel (int fifths, bool fixedDo, double sizeMm)
{
    const auto key = describeKey (fixedDo ? 0 : fifths, false);
    double w = TextLayout::layout ("1=", sizeMm, TextStyle::Regular).width;
    if (key.majorAlter != 0)
        w += accidentalWidthMm (key.majorAlter, sizeMm * 0.8) + 0.15;
    w += TextLayout::layout (kStepLetters[static_cast<std::size_t> (key.majorStep)], sizeMm, TextStyle::Regular).width;
    return w;
}

double drawJianpuKeyLabel (Canvas& canvas, int fifths, bool fixedDo, double x, double baselineY, double sizeMm,
                           std::uint32_t argb)
{
    const auto key = describeKey (fixedDo ? 0 : fifths, false);
    double cx = x;
    const auto prefix = TextLayout::layout ("1=", sizeMm, TextStyle::Regular);
    TextLayout::draw (canvas, "1=", cx, baselineY, sizeMm, TextStyle::Regular, 0.0, argb);
    cx += prefix.width;
    if (key.majorAlter != 0)
    {
        const double accH = sizeMm * 0.82;
        const double accW = accidentalWidthMm (key.majorAlter, accH);
        drawAccidentalSymbol (canvas, key.majorAlter, cx + accW * 0.5, baselineY - sizeMm * 0.42, accH, argb);
        cx += accW + 0.15;
    }
    const std::string letter = kStepLetters[static_cast<std::size_t> (key.majorStep)];
    TextLayout::draw (canvas, letter, cx, baselineY, sizeMm, TextStyle::Regular, 0.0, argb);
    cx += TextLayout::layout (letter, sizeMm, TextStyle::Regular).width;
    return cx - x;
}

std::string sanitizeFilename (const std::string& name)
{
    std::string out;
    out.reserve (name.size());
    for (unsigned char c : name)
    {
        if (c < 0x20 || c == '<' || c == '>' || c == ':' || c == '"'
            || c == '/' || c == '\\' || c == '|' || c == '?' || c == '*')
        {
            out.push_back ('_');
        }
        else
        {
            out.push_back (static_cast<char> (c));
        }
    }
    while (! out.empty() && (out.back() == ' ' || out.back() == '.'))
        out.pop_back();
    while (! out.empty() && out.front() == ' ')
        out.erase (out.begin());
    if (out.empty())
        return "轨道";

    std::string upperStem = out;
    const auto dotPos = upperStem.find ('.');
    if (dotPos != std::string::npos)
        upperStem.resize (dotPos);
    for (char& ch : upperStem)
        ch = static_cast<char> (std::toupper (static_cast<unsigned char> (ch)));
    if (isReservedWindowsName (upperStem))
        out = "_" + out;
    return out;
}

std::string formatTempoValue (double bpm)
{
    if (std::abs (bpm - std::round (bpm)) < 0.05)
        return std::to_string (static_cast<int> (std::llround (bpm)));
    char buf[32];
    std::snprintf (buf, sizeof (buf), "%.1f", bpm);
    return buf;
}

} // namespace bl::notation_internal
