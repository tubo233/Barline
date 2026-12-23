#include "PianoRoll.h"
#include "Theme.h"
#include "core/TimeMap.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>

namespace bl::ui
{

namespace
{

constexpr std::array<int, 7> kMajorIntervals { { 0, 2, 4, 5, 7, 9, 11 } };
constexpr std::array<int, 7> kMinorIntervals { { 0, 2, 3, 5, 7, 8, 10 } };

int tonicPitchClass (int fifths, bool minor)
{
    // C = 0 on fifths; each step up adds 7 semitones mod 12.
    const int majorPc = ((fifths * 7) % 12 + 12) % 12;
    return minor ? ((majorPc + 9) % 12) : majorPc;
}

bool isBlackKey (int pitch)
{
    const int pc = ((pitch % 12) + 12) % 12;
    return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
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
    int count = 0;
    for (const auto& a : track.arts)
        if (a.name == name)
            ++count;
    return count == 1;
}

std::string stripZeros (std::string s)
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

Tick parseGridString (const std::string& grid, int ppq)
{
    if (grid.size() < 3 || grid[0] != '1' || grid[1] != '/')
        return std::max<Tick> (1, ppq / 4);
    std::size_t end = 2;
    while (end < grid.size() && std::isdigit (static_cast<unsigned char> (grid[end])))
        ++end;
    if (end == 2)
        return std::max<Tick> (1, ppq / 4);
    const int den = std::clamp (std::stoi (grid.substr (2, end - 2)), 1, 128);
    double ticks = 4.0 * static_cast<double> (std::max (1, ppq)) / static_cast<double> (den);
    const std::string suffix = grid.substr (end);
    if (suffix == "T" || suffix == "t")
        ticks *= 2.0 / 3.0;
    else if (suffix == ".")
        ticks *= 1.5;
    return std::max<Tick> (1, static_cast<Tick> (std::llround (ticks)));
}

bool notePresentInTrack (const Track& track, const Note& n)
{
    const auto& notes = track.notes;
    const auto it = std::lower_bound (notes.begin(), notes.end(), n.start,
                                      [] (const Note& a, Tick s) { return a.start < s; });
    for (auto p = it; p != notes.end() && p->start == n.start; ++p)
        if (p->dur == n.dur && p->pitch == n.pitch && p->vel == n.vel && p->art == n.art)
            return true;
    return false;
}

std::uint64_t splitMix64 (std::uint64_t& state)
{
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

juce::String snapLabel (SnapMode mode)
{
    switch (mode)
    {
        case SnapMode::Auto: return juce::String::fromUTF8 ("自动");
        case SnapMode::Quarter: return "1/4";
        case SnapMode::Eighth: return "1/8";
        case SnapMode::Sixteenth: return "1/16";
        case SnapMode::ThirtySecond: return "1/32";
        case SnapMode::EighthTriplet: return juce::String::fromUTF8 ("1/8三");
        case SnapMode::SixteenthTriplet: return juce::String::fromUTF8 ("1/16三");
        case SnapMode::Off: return juce::String::fromUTF8 ("关闭");
    }
    return "1/16";
}

// Finds nearest control event index with tick <= targetTick; returns notes.size() if none before target.
std::size_t lowerBoundControl (const std::vector<ControlEvent>& list, Tick tick)
{
    const auto it = std::lower_bound (list.begin(), list.end(), tick,
                                      [] (const ControlEvent& c, Tick t) { return c.tick < t; });
    return static_cast<std::size_t> (it - list.begin());
}

void measureTextAndFit (juce::Graphics& g, const juce::String& text, juce::Rectangle<int> box,
                        juce::Justification just, juce::Colour col, float fontHeight, bool bold = false)
{
    g.setColour (col);
    g.setFont (theme::ui (fontHeight, bold));
    g.drawText (text, box, just, true);
}

struct NoteTuple
{
    Tick start = 0;
    Tick dur = 0;
    std::uint8_t pitch = 0;
    std::uint8_t vel = 0;
    std::uint8_t art = 0;
    bool operator== (const NoteTuple&) const = default;
};

} // namespace

// ---------------------------------------------------------------- static musical helpers
Tick PianoRoll::gridTicksFor (const Project& project, Tick refTick, SnapMode mode, double pixelsPerQuarter)
{
    const int ppq = std::max (1, project.ppq);
    switch (mode)
    {
        case SnapMode::Quarter: return ppq;
        case SnapMode::Eighth: return std::max<Tick> (1, ppq / 2);
        case SnapMode::Sixteenth: return std::max<Tick> (1, ppq / 4);
        case SnapMode::ThirtySecond: return std::max<Tick> (1, ppq / 8);
        case SnapMode::EighthTriplet: return std::max<Tick> (1, static_cast<Tick> (std::llround (static_cast<double> (ppq) / 3.0)));
        case SnapMode::SixteenthTriplet: return std::max<Tick> (1, static_cast<Tick> (std::llround (static_cast<double> (ppq) / 6.0)));
        case SnapMode::Off: return 1;
        case SnapMode::Auto:
        {
            if (pixelsPerQuarter >= 240.0) return std::max<Tick> (1, ppq / 8);
            if (pixelsPerQuarter >= 96.0) return std::max<Tick> (1, ppq / 4);
            if (pixelsPerQuarter >= 42.0) return std::max<Tick> (1, ppq / 2);
            return ppq;
        }
    }
    (void) refTick;
    return std::max<Tick> (1, ppq / 4);
}

Tick PianoRoll::snapTick (const Project& project, Tick tick, SnapMode mode, double pixelsPerQuarter)
{
    if (tick <= 0)
        return 0;
    if (mode == SnapMode::Off)
        return tick;

    const TimeMap tm (project);
    const int bar = tm.barAt (tick);
    const Tick barStart = tm.barStart (bar);
    const Tick barLen = std::max<Tick> (1, tm.barLength (bar));
    const Tick grid = std::max<Tick> (1, gridTicksFor (project, tick, mode, pixelsPerQuarter));
    const Tick rel = tick - barStart;
    const auto step = static_cast<std::int64_t> (std::llround (static_cast<double> (rel) / static_cast<double> (grid)));
    const Tick snappedRel = step * grid;

    // Treat the next bar line as an exact snap anchor even when a meter is not divisible by the triplet grid.
    const Tick candidate = barStart + std::max<Tick> (0, snappedRel);
    const Tick nextBar = barStart + barLen;
    if (candidate >= nextBar)
        return nextBar;
    if (std::abs (tick - nextBar) < std::abs (tick - candidate))
        return nextBar;
    return std::max<Tick> (0, candidate);
}

bool PianoRoll::isPitchInScale (int pitch, int fifths, bool minor, bool* outIsTonic)
{
    const int tonic = tonicPitchClass (fifths, minor);
    const int rel = (((pitch % 12) + 12) % 12 - tonic + 12) % 12;
    if (outIsTonic != nullptr)
        *outIsTonic = (rel == 0);
    const auto& scale = minor ? kMinorIntervals : kMajorIntervals;
    return std::find (scale.begin(), scale.end(), rel) != scale.end();
}

int PianoRoll::transposeDiatonic (int pitch, int steps, int fifths, bool minor)
{
    if (steps == 0)
        return std::clamp (pitch, 0, 127);

    const int tonic = tonicPitchClass (fifths, minor);
    const auto& scale = minor ? kMinorIntervals : kMajorIntervals;
    const int pc = ((pitch % 12) + 12) % 12;
    const int rel = (pc - tonic + 12) % 12;

    // Map chromatic notes cleanly onto the nearest lower diatonic degree.
    int degree = 0;
    for (int i = 0; i < 7; ++i)
    {
        if (scale[static_cast<std::size_t> (i)] <= rel)
            degree = i;
    }

    const int octaveBase = pitch - rel;
    const int targetDegree = degree + steps;
    const int octShift = targetDegree >= 0 ? (targetDegree / 7) : ((targetDegree - 6) / 7);
    const int wrappedDeg = ((targetDegree % 7) + 7) % 7;
    const int result = octaveBase + octShift * 12 + scale[static_cast<std::size_t> (wrappedDeg)];
    return std::clamp (result, 0, 127);
}

juce::String PianoRoll::gmDrumName (int pitch)
{
    switch (pitch)
    {
        case 35: return juce::String::fromUTF8 ("底鼓 2");
        case 36: return juce::String::fromUTF8 ("底鼓 1");
        case 37: return juce::String::fromUTF8 ("边击");
        case 38: return juce::String::fromUTF8 ("军鼓 1");
        case 39: return juce::String::fromUTF8 ("拍手");
        case 40: return juce::String::fromUTF8 ("军鼓 2");
        case 41: return juce::String::fromUTF8 ("低地鼓");
        case 42: return juce::String::fromUTF8 ("闭镲");
        case 43: return juce::String::fromUTF8 ("高地鼓");
        case 44: return juce::String::fromUTF8 ("踩镲");
        case 45: return juce::String::fromUTF8 ("中低通鼓");
        case 46: return juce::String::fromUTF8 ("开镲");
        case 47: return juce::String::fromUTF8 ("中高通鼓");
        case 48: return juce::String::fromUTF8 ("高通鼓 2");
        case 49: return juce::String::fromUTF8 ("吊镲 1");
        case 50: return juce::String::fromUTF8 ("高通鼓 1");
        case 51: return juce::String::fromUTF8 ("叮叮镲 1");
        case 52: return juce::String::fromUTF8 ("中国镲");
        case 53: return juce::String::fromUTF8 ("镲帽");
        case 54: return juce::String::fromUTF8 ("铃鼓");
        case 55: return juce::String::fromUTF8 ("水镲");
        case 56: return juce::String::fromUTF8 ("牛铃");
        case 57: return juce::String::fromUTF8 ("吊镲 2");
        case 58: return juce::String::fromUTF8 ("震音棒");
        case 59: return juce::String::fromUTF8 ("叮叮镲 2");
        case 60: return juce::String::fromUTF8 ("高邦戈");
        case 61: return juce::String::fromUTF8 ("低邦戈");
        case 62: return juce::String::fromUTF8 ("闷音康加");
        case 63: return juce::String::fromUTF8 ("高康加");
        case 64: return juce::String::fromUTF8 ("低康加");
        case 65: return juce::String::fromUTF8 ("高天巴鼓");
        case 66: return juce::String::fromUTF8 ("低天巴鼓");
        case 67: return juce::String::fromUTF8 ("高阿哥哥");
        case 68: return juce::String::fromUTF8 ("低阿哥哥");
        case 69: return juce::String::fromUTF8 ("卡巴萨");
        case 70: return juce::String::fromUTF8 ("沙锤");
        case 71: return juce::String::fromUTF8 ("短哨");
        case 72: return juce::String::fromUTF8 ("长哨");
        case 73: return juce::String::fromUTF8 ("短刮瓜");
        case 74: return juce::String::fromUTF8 ("长刮瓜");
        case 75: return juce::String::fromUTF8 ("响棒");
        case 76: return juce::String::fromUTF8 ("高木鱼");
        case 77: return juce::String::fromUTF8 ("低木鱼");
        case 78: return juce::String::fromUTF8 ("闷音锯齿鼓");
        case 79: return juce::String::fromUTF8 ("开放锯齿鼓");
        case 80: return juce::String::fromUTF8 ("闷音三角铁");
        case 81: return juce::String::fromUTF8 ("开放三角铁");
        default: return juce::String::fromUTF8 ("鼓 ") + juce::String::fromUTF8 (pitchName (pitch).c_str());
    }
}

std::string PianoRoll::formatNoteTextLine (const TimeMap& tm, const Track& track, const Note& note)
{
    const Tick start = std::max<Tick> (0, note.start);
    const Tick dur = std::max<Tick> (1, note.dur);
    const int bar = tm.barAt (start);
    const Tick offset = start - tm.barStart (bar);
    const Tick bt = std::max<Tick> (1, tm.beatTicks (bar));

    std::string beatStr;
    if (offset % bt == 0)
    {
        beatStr = std::to_string (1 + offset / bt);
    }
    else
    {
        const double beat = 1.0 + static_cast<double> (offset) / static_cast<double> (bt);
        char buf[64] {};
        bool found = false;
        for (int d = 1; d <= 12; ++d)
        {
            std::snprintf (buf, sizeof (buf), "%.*f", d, beat);
            std::string cand = stripZeros (buf);
            if (tm.fromBarBeat (bar, std::stod (cand)) == start)
            {
                beatStr = std::move (cand);
                found = true;
                break;
            }
        }
        if (! found)
        {
            std::snprintf (buf, sizeof (buf), "%.12f", beat);
            beatStr = stripZeros (buf);
        }
    }

    std::string line = std::to_string (bar) + ":" + beatStr
        + " " + pitchName (std::clamp<int> (note.pitch, 0, 127))
        + " " + std::to_string (dur) + "t"
        + " v" + std::to_string (std::clamp<int> (note.vel, 1, 127));

    if (note.art != 0)
    {
        line += " @";
        if (canUseArtName (track, note.art))
            line += track.arts[note.art].name;
        else
            line += std::to_string (note.art);
    }
    return line;
}

std::vector<Note> PianoRoll::computeQuantizedNotes (const Project& project, const std::vector<Note>& notes,
                                                    const QuantizeOptions& opts)
{
    std::vector<Note> out;
    out.reserve (notes.size());
    const TimeMap tm (project);
    const Tick gridTicks = parseGridString (opts.grid, project.ppq);
    const double strength = std::clamp (opts.strength, 0.0, 1.0);
    const double swing = std::clamp (opts.swing, 0.0, 0.5);

    auto quantTick = [&] (Tick t) -> Tick
    {
        const int bar = tm.barAt (t);
        const Tick bs = tm.barStart (bar);
        const Tick rel = t - bs;
        const auto step = static_cast<std::int64_t> (std::llround (static_cast<double> (rel) / static_cast<double> (gridTicks)));
        double target = static_cast<double> (bs + step * gridTicks);
        if (swing > 0.0 && (step & 1) != 0)
            target += swing * static_cast<double> (gridTicks);
        return std::max<Tick> (0, static_cast<Tick> (std::llround (static_cast<double> (t) + (target - static_cast<double> (t)) * strength)));
    };

    for (Note n : notes)
    {
        const Tick newStart = quantTick (n.start);
        Tick newEnd = opts.ends ? quantTick (n.end()) : (newStart + n.dur);
        if (newEnd <= newStart)
            newEnd = newStart + 1;
        n.start = newStart;
        n.dur = newEnd - newStart;
        out.push_back (n);
    }
    return out;
}

std::vector<Note> PianoRoll::computeLegatoNotes (const std::vector<Note>& trackNotes,
                                                 const std::unordered_set<Id>& selectedIds)
{
    std::vector<const Note*> targets;
    if (! selectedIds.empty())
    {
        for (const auto& n : trackNotes)
            if (selectedIds.contains (n.id))
                targets.push_back (&n);
    }
    else
    {
        for (const auto& n : trackNotes)
            targets.push_back (&n);
    }

    std::vector<Note> modified;
    if (targets.empty())
        return modified;

    const std::vector<const Note*>& pool = targets.size() >= 2 ? targets : [&] () -> const std::vector<const Note*>&
    {
        static thread_local std::vector<const Note*> allPtrs;
        allPtrs.clear();
        allPtrs.reserve (trackNotes.size());
        for (const auto& n : trackNotes)
            allPtrs.push_back (&n);
        return allPtrs;
    }();

    for (const Note* n : targets)
    {
        std::optional<Tick> nextStart;
        for (const Note* cand : pool)
        {
            if (cand->start > n->start)
            {
                nextStart = cand->start;
                break;
            }
        }
        if (nextStart)
        {
            const Tick targetDur = std::max<Tick> (1, *nextStart - n->start);
            if (targetDur != n->dur)
            {
                Note copy = *n;
                copy.dur = targetDur;
                modified.push_back (copy);
            }
        }
    }
    return modified;
}

std::vector<Note> PianoRoll::applyVelocityLine (const std::vector<Note>& notes,
                                                const std::unordered_set<Id>& selectedIds,
                                                Tick startTick, int startVel,
                                                Tick endTick, int endVel,
                                                bool* outAnyChanged)
{
    const Tick t0 = std::min (startTick, endTick);
    const Tick t1 = std::max (startTick, endTick);
    const int v0 = startTick <= endTick ? startVel : endVel;
    const int v1 = startTick <= endTick ? endVel : startVel;
    const bool filterSel = ! selectedIds.empty();

    std::vector<Note> modified;
    for (const auto& n : notes)
    {
        if (filterSel && ! selectedIds.contains (n.id))
            continue;
        if (n.start < t0 || n.start > t1)
            continue;

        const double alpha = (t1 > t0) ? (static_cast<double> (n.start - t0) / static_cast<double> (t1 - t0)) : 0.0;
        const int targetVel = std::clamp (static_cast<int> (std::llround (v0 + (v1 - v0) * alpha)), 1, 127);
        if (targetVel != static_cast<int> (n.vel))
        {
            Note copy = n;
            copy.vel = static_cast<std::uint8_t> (targetVel);
            modified.push_back (copy);
        }
    }
    if (outAnyChanged != nullptr)
        *outAnyChanged = ! modified.empty();
    return modified;
}

// ---------------------------------------------------------------- ctor / dtor
PianoRoll::PianoRoll (AppContext& ctx, TimelineView& timeline)
    : ctx_ (ctx), timeline_ (timeline)
{
    setTitle (juce::String::fromUTF8 ("钢琴卷帘"));
    setOpaque (true);
    setWantsKeyboardFocus (true);

    buildToolbar();

    hScroll_.setAutoHide (false);
    hScroll_.addListener (this);
    addAndMakeVisible (hScroll_);

    vScroll_.setAutoHide (false);
    vScroll_.addListener (this);
    addAndMakeVisible (vScroll_);

    ctx_.addChangeListener (this);
    pruneSelectionAndSyncTrack();
    centerOnTrackPitches();
    updateToolbarState();
}

PianoRoll::~PianoRoll()
{
    ctx_.removeChangeListener (this);
    hScroll_.removeListener (this);
    vScroll_.removeListener (this);
}

void PianoRoll::buildToolbar()
{
    auto makeBtn = [this] (const char* text, ButtonStyle style = ButtonStyle::Subtle)
    {
        auto b = std::make_unique<FlatButton> (juce::String::fromUTF8 (text), IconKind::None, style);
        b->setCornerRadius (3.0f);
        b->setFontHeight (11.5f);
        addAndMakeVisible (*b);
        return b;
    };

    toolSelectBtn_ = makeBtn ("选择");
    toolSelectBtn_->setTooltip (juce::String::fromUTF8 ("选择工具（1）：点选、框选、拖动、双击空白画音符"));
    toolSelectBtn_->onClickAction = [this] { setTool (RollTool::Select); };

    toolDrawBtn_ = makeBtn ("画笔");
    toolDrawBtn_->setTooltip (juce::String::fromUTF8 ("画笔工具（2）：拖动绘制新音符"));
    toolDrawBtn_->onClickAction = [this] { setTool (RollTool::Draw); };

    toolEraseBtn_ = makeBtn ("擦除");
    toolEraseBtn_->setTooltip (juce::String::fromUTF8 ("擦除工具（3）：点击或拖过音符删除"));
    toolEraseBtn_->onClickAction = [this] { setTool (RollTool::Erase); };

    toolSplitBtn_ = makeBtn ("切割");
    toolSplitBtn_->setTooltip (juce::String::fromUTF8 ("切割工具（4）：在点击位置切分音符"));
    toolSplitBtn_->onClickAction = [this] { setTool (RollTool::Split); };

    snapBtn_ = makeBtn ("吸附: 自动", ButtonStyle::Solid);
    snapBtn_->setTooltip (juce::String::fromUTF8 ("选择吸附网格（按住 Alt 临时关闭）"));
    snapBtn_->onClickAction = [this] { showSnapMenu(); };

    resizeModeBtn_ = makeBtn ("等量", ButtonStyle::Solid);
    resizeModeBtn_->setTooltip (juce::String::fromUTF8 ("多选改长度方式：等量 / 比例"));
    resizeModeBtn_->onClickAction = [this]
    {
        setResizeMode (resizeMode_ == ResizeMode::Equal ? ResizeMode::Proportional : ResizeMode::Equal);
    };

    syncBtn_ = makeBtn ("同步");
    syncBtn_->setTooltip (juce::String::fromUTF8 ("与主时间线同步缩放与滚动"));
    syncBtn_->onClickAction = [this] { setSyncWithTimeline (! syncWithTimeline_); };

    ghostBtn_ = makeBtn ("参考");
    ghostBtn_->setTooltip (juce::String::fromUTF8 ("显示其他选中轨作为淡色背景参考"));
    ghostBtn_->onClickAction = [this] { setShowGhostNotes (! showGhostNotes_); };

    scaleBtn_ = makeBtn ("调内");
    scaleBtn_->setTooltip (juce::String::fromUTF8 ("高亮当前调内的音级与根音"));
    scaleBtn_->onClickAction = [this] { setShowScaleHighlight (! showScaleHighlight_); };

    chordBtn_ = makeBtn ("和弦");
    chordBtn_->setTooltip (juce::String::fromUTF8 ("显示和弦识别条"));
    chordBtn_->onClickAction = [this] { setShowChords (! showChords_); };

    quantizeBtn_ = makeBtn ("量化", ButtonStyle::Solid);
    quantizeBtn_->setTooltip (juce::String::fromUTF8 ("量化选中音符或当前轨"));
    quantizeBtn_->onClickAction = [this] { showQuantizeMenu(); };

    moreBtn_ = makeBtn ("编辑…", ButtonStyle::Solid);
    moreBtn_->setTooltip (juce::String::fromUTF8 ("移调、力度、技法、连奏、反选等"));
    moreBtn_->onClickAction = [this] { showMoreMenu(); };

    velModeBtn_ = makeBtn ("力度");
    velModeBtn_->onClickAction = [this] { setLaneMode (LaneMode::Velocity); };
    pbModeBtn_ = makeBtn ("弯音");
    pbModeBtn_->onClickAction = [this] { setLaneMode (LaneMode::PitchBend); };
    exprModeBtn_ = makeBtn ("表情");
    exprModeBtn_->onClickAction = [this] { setLaneMode (LaneMode::Expression); };
    susModeBtn_ = makeBtn ("延音");
    susModeBtn_->onClickAction = [this] { setLaneMode (LaneMode::Sustain); };
}

void PianoRoll::updateToolbarState()
{
    toolSelectBtn_->setToggleState (tool_ == RollTool::Select, juce::dontSendNotification);
    toolDrawBtn_->setToggleState (tool_ == RollTool::Draw, juce::dontSendNotification);
    toolEraseBtn_->setToggleState (tool_ == RollTool::Erase, juce::dontSendNotification);
    toolSplitBtn_->setToggleState (tool_ == RollTool::Split, juce::dontSendNotification);

    toolSelectBtn_->setActiveColour (theme::col::controlActive);
    toolDrawBtn_->setActiveColour (theme::col::controlActive);
    toolEraseBtn_->setActiveColour (theme::col::danger.withAlpha (0.45f));
    toolSplitBtn_->setActiveColour (theme::col::accent.withAlpha (0.40f));

    snapBtn_->setButtonText (juce::String::fromUTF8 ("吸附: ") + snapLabel (snapMode_));
    resizeModeBtn_->setButtonText (juce::String::fromUTF8 (resizeMode_ == ResizeMode::Equal ? "等量" : "比例"));
    syncBtn_->setToggleState (syncWithTimeline_, juce::dontSendNotification);
    syncBtn_->setActiveColour (theme::col::accent.withAlpha (0.35f));
    ghostBtn_->setToggleState (showGhostNotes_, juce::dontSendNotification);
    scaleBtn_->setToggleState (showScaleHighlight_, juce::dontSendNotification);
    chordBtn_->setToggleState (showChords_, juce::dontSendNotification);

    velModeBtn_->setToggleState (laneMode_ == LaneMode::Velocity, juce::dontSendNotification);
    pbModeBtn_->setToggleState (laneMode_ == LaneMode::PitchBend, juce::dontSendNotification);
    exprModeBtn_->setToggleState (laneMode_ == LaneMode::Expression, juce::dontSendNotification);
    susModeBtn_->setToggleState (laneMode_ == LaneMode::Sustain, juce::dontSendNotification);
}

// ---------------------------------------------------------------- coordinate & view math
int PianoRoll::keyWidth() const
{
    if (const auto t = focusTrack (ctx_.shown()); t && t->drum)
        return kDrumKeyWidth;
    return kDefaultKeyWidth;
}

double PianoRoll::pixelsPerTick() const
{
    const auto p = ctx_.shown();
    const int ppq = p && p->ppq > 0 ? p->ppq : kDefaultPpq;
    return pixelsPerQuarter_ / static_cast<double> (ppq);
}

double PianoRoll::tickToX (double tick) const
{
    return (tick - scrollTicks_) * pixelsPerTick();
}

double PianoRoll::xToTick (double x) const
{
    const double ppt = pixelsPerTick();
    if (ppt <= 1e-9)
        return scrollTicks_;
    return scrollTicks_ + x / ppt;
}

double PianoRoll::pitchToY (int pitch) const
{
    return static_cast<double> (127 - pitch) * rowHeight_ - scrollY_;
}

int PianoRoll::yToPitch (double y) const
{
    const double totalY = y + scrollY_;
    const int row = static_cast<int> (std::floor (totalY / std::max (1.0, rowHeight_)));
    return std::clamp (127 - row, 0, 127);
}

void PianoRoll::setHorizontalView (double scrollTicks, double pixelsPerQuarter, bool pushToTimeline)
{
    pixelsPerQuarter_ = std::clamp (pixelsPerQuarter, kMinPixelsPerQuarter, kMaxPixelsPerQuarter);
    scrollTicks_ = std::max (0.0, scrollTicks);
    if (pushToTimeline && syncWithTimeline_ && ! updatingFromTimeline_)
    {
        updatingFromTimeline_ = true;
        ctx_.view.pixelsPerQuarter = std::clamp (pixelsPerQuarter_, TimelineView::kMinPixelsPerQuarter,
                                                 TimelineView::kMaxPixelsPerQuarter);
        ctx_.view.scrollTicks = scrollTicks_;
        ctx_.sendChangeMessage();
        updatingFromTimeline_ = false;
    }
    updateScrollBars();
    repaint();
}

void PianoRoll::setVerticalScrollY (double y)
{
    const double totalH = 128.0 * rowHeight_;
    const double viewH = std::max (1.0, static_cast<double> (gridBounds_.getHeight()));
    const double maxY = std::max (0.0, totalH - viewH);
    const double clamped = std::clamp (y, 0.0, maxY);
    if (std::abs (clamped - scrollY_) > 0.01)
    {
        scrollY_ = clamped;
        updateScrollBars();
        repaint();
    }
}

void PianoRoll::zoomHorizontalAt (double anchorX, double factor)
{
    if (! std::isfinite (factor) || factor <= 0.0)
        return;
    const double anchorTick = xToTick (anchorX);
    const double nextPpq = std::clamp (pixelsPerQuarter_ * factor, kMinPixelsPerQuarter, kMaxPixelsPerQuarter);
    const auto p = ctx_.shown();
    const int ppq = p && p->ppq > 0 ? p->ppq : kDefaultPpq;
    const double nextPpt = nextPpq / static_cast<double> (ppq);
    const double nextScroll = std::max (0.0, anchorTick - anchorX / std::max (1e-9, nextPpt));
    setHorizontalView (nextScroll, nextPpq, true);
}

void PianoRoll::zoomVertical (double factor)
{
    if (! std::isfinite (factor) || factor <= 0.0)
        return;
    const double centerPitchY = scrollY_ + static_cast<double> (gridBounds_.getHeight()) * 0.5;
    const double centerRow = centerPitchY / std::max (1.0, rowHeight_);
    rowHeight_ = std::clamp (rowHeight_ * factor, static_cast<double> (kMinRowHeight), static_cast<double> (kMaxRowHeight));
    setVerticalScrollY (centerRow * rowHeight_ - static_cast<double> (gridBounds_.getHeight()) * 0.5);
    repaint();
}

void PianoRoll::frameAroundTick (double tick, double barsToShow)
{
    const auto p = ctx_.shown();
    if (! p)
        return;
    const TimeMap tm (*p);
    const int bar = tm.barAt (static_cast<Tick> (std::max (0.0, tick)));
    const double barLen = static_cast<double> (std::max<Tick> (1, tm.barLength (bar)));
    const double span = std::max (static_cast<double> (p->ppq), barLen * std::max (0.5, barsToShow));
    const double gw = std::max (200.0, static_cast<double> (gridBounds_.getWidth() > 0 ? gridBounds_.getWidth() : 1200));
    const double nextPpq = std::clamp (gw * static_cast<double> (p->ppq) / span, kMinPixelsPerQuarter, kMaxPixelsPerQuarter);
    const double start = std::max (0.0, tick - span * 0.25);
    setHorizontalView (start, nextPpq, true);
}

void PianoRoll::centerOnTrackPitches()
{
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    int targetPitch = 60;
    if (tr && ! tr->notes.empty())
    {
        const double visFrom = std::max (0.0, scrollTicks_);
        const double visSpan = gridBounds_.getWidth() > 0
            ? static_cast<double> (gridBounds_.getWidth()) / std::max (1e-9, pixelsPerTick())
            : static_cast<double> (p->ppq * 16);
        const double visTo = visFrom + visSpan;

        int lo = 127, hi = 0;
        bool foundInView = false;
        for (const auto& n : tr->notes)
        {
            if (static_cast<double> (n.end()) >= visFrom && static_cast<double> (n.start) <= visTo)
            {
                lo = std::min<int> (lo, n.pitch);
                hi = std::max<int> (hi, n.pitch);
                foundInView = true;
            }
        }
        if (! foundInView)
        {
            lo = 127;
            hi = 0;
            for (const auto& n : tr->notes)
            {
                lo = std::min<int> (lo, n.pitch);
                hi = std::max<int> (hi, n.pitch);
            }
        }
        targetPitch = (lo + hi) / 2;
        if (tr->drum && targetPitch < 35)
            targetPitch = 44;
    }
    else if (tr && tr->drum)
    {
        targetPitch = 44;
    }
    const double viewH = std::max (80.0, static_cast<double> (gridBounds_.getHeight()));
    const double centerY = static_cast<double> (127 - targetPitch) * rowHeight_ + rowHeight_ * 0.5;
    scrollY_ = std::clamp (centerY - viewH * 0.5, 0.0, std::max (0.0, 128.0 * rowHeight_ - viewH));
    updateScrollBars();
    repaint();
}

void PianoRoll::syncFromTimeline()
{
    if (! syncWithTimeline_ || updatingFromTimeline_)
        return;
    updatingFromTimeline_ = true;
    pixelsPerQuarter_ = std::clamp (ctx_.view.pixelsPerQuarter, kMinPixelsPerQuarter, kMaxPixelsPerQuarter);
    scrollTicks_ = std::max (0.0, ctx_.view.scrollTicks);
    updatingFromTimeline_ = false;
    updateScrollBars();
}

// ---------------------------------------------------------------- state setters
void PianoRoll::setTool (RollTool t)
{
    if (tool_ == t)
        return;
    tool_ = t;
    updateToolbarState();
    emitHint (juce::String::fromUTF8 (t == RollTool::Select ? "选择工具（1）"
                                      : (t == RollTool::Draw ? "画笔工具（2）：拖动画音符"
                                      : (t == RollTool::Erase ? "擦除工具（3）：拖过音符删除"
                                      : "切割工具（4）：点击音符位置切割"))));
    repaint();
}

void PianoRoll::setSnapMode (SnapMode m)
{
    snapMode_ = m;
    updateToolbarState();
    repaint();
}

void PianoRoll::setLaneMode (LaneMode m)
{
    laneMode_ = m;
    updateToolbarState();
    repaint();
}

void PianoRoll::setResizeMode (ResizeMode m)
{
    resizeMode_ = m;
    updateToolbarState();
    emitHint (juce::String::fromUTF8 (m == ResizeMode::Equal ? "多选改长度：等量" : "多选改长度：比例"));
}

void PianoRoll::setSyncWithTimeline (bool sync)
{
    syncWithTimeline_ = sync;
    if (sync)
        syncFromTimeline();
    updateToolbarState();
    repaint();
}

void PianoRoll::setShowGhostNotes (bool show)
{
    showGhostNotes_ = show;
    updateToolbarState();
    repaint();
}

void PianoRoll::setShowScaleHighlight (bool show)
{
    showScaleHighlight_ = show;
    updateToolbarState();
    repaint();
}

void PianoRoll::setShowChords (bool show)
{
    showChords_ = show;
    chordCacheProject_.reset();
    updateToolbarState();
    computeSubBounds();
    updateScrollBars();
    repaint();
}

void PianoRoll::setVelocityLaneHeight (int h)
{
    velHeight_ = std::clamp (h, kMinVelHeight, kMaxVelHeight);
    computeSubBounds();
    updateScrollBars();
    repaint();
}

// ---------------------------------------------------------------- tracks, keys & selection
TrackPtr PianoRoll::focusTrack (const ProjectPtr& p) const
{
    if (! p || ctx_.view.focusTrack == 0)
        return nullptr;
    return p->findTrack (ctx_.view.focusTrack);
}

int PianoRoll::focusTrackIndex (const ProjectPtr& p) const
{
    if (! p || ctx_.view.focusTrack == 0)
        return -1;
    return p->trackIndex (ctx_.view.focusTrack);
}

void PianoRoll::pruneSelectionAndSyncTrack()
{
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    const Id curId = tr ? tr->id : 0;

    if (curId != lastFocusTrackId_)
    {
        lastFocusTrackId_ = curId;
        lastFocusTrackPtr_ = tr;
        selectedIds_.clear();
        dragKind_ = DragKind::None;
        dragOrigNotes_.clear();
        dragEraseIds_.clear();
        agentNoteGlowUntil_.clear();
        computeSubBounds();
        centerOnTrackPitches();
        return;
    }

    lastFocusTrackPtr_ = tr;
    if (! tr)
    {
        selectedIds_.clear();
        dragKind_ = DragKind::None;
        return;
    }

    // Remove IDs that vanished (e.g. deleted by agent or undo) without crashing.
    if (! selectedIds_.empty())
    {
        std::unordered_set<Id> valid;
        valid.reserve (tr->notes.size());
        for (const auto& n : tr->notes)
            valid.insert (n.id);
        std::erase_if (selectedIds_, [&] (Id id) { return ! valid.contains (id); });
    }
    if (dragKind_ != DragKind::None)
    {
        // Cancel in-flight drag if the underlying track changed externally while dragging.
        dragKind_ = DragKind::None;
        dragOrigNotes_.clear();
        dragEraseIds_.clear();
    }
}

void PianoRoll::onSessionChanged (const Change& ch)
{
    const auto oldTrack = lastFocusTrackPtr_;
    const auto p = ctx_.shown();
    const auto newTrack = focusTrack (p);

    if (ch.what == Change::What::Document && ch.actor.kind == Actor::Kind::Agent && newTrack)
    {
        const bool touched = ch.tracks.empty()
            || std::find (ch.tracks.begin(), ch.tracks.end(), newTrack->id) != ch.tracks.end();
        if (touched)
        {
            const double now = TimelineView::currentSeconds();
            std::unordered_map<Id, const Note*> oldById;
            if (oldTrack && oldTrack->id == newTrack->id)
            {
                oldById.reserve (oldTrack->notes.size());
                for (const auto& n : oldTrack->notes)
                    oldById[n.id] = &n;
            }
            for (const auto& n : newTrack->notes)
            {
                auto it = oldById.find (n.id);
                if (it == oldById.end() || ! (*it->second == n))
                    agentNoteGlowUntil_[n.id] = now + 3.0;
            }
            lastAnimNow_ = now;
        }
    }
    else if (ch.what == Change::What::Replaced)
    {
        agentNoteGlowUntil_.clear();
        selectedIds_.clear();
        lastFocusTrackId_ = 0;
        lastFocusTrackPtr_.reset();
    }

    chordCacheProject_.reset();
    keyCacheProject_.reset();
    pruneSelectionAndSyncTrack();
    computeSubBounds();
    updateScrollBars();
    repaint();
}

void PianoRoll::tickFrame (double nowSeconds)
{
    lastAnimNow_ = nowSeconds;
    bool needRepaint = false;

    for (auto it = agentNoteGlowUntil_.begin(); it != agentNoteGlowUntil_.end();)
    {
        if (nowSeconds >= it->second)
        {
            it = agentNoteGlowUntil_.erase (it);
            needRepaint = true;
        }
        else
        {
            needRepaint = true;
            ++it;
        }
    }

    const double pos = ctx_.playback.positionTicks();
    if (std::abs (pos - lastPlayheadTick_) >= 0.5 || ctx_.playback.playing())
    {
        lastPlayheadTick_ = pos;
        needRepaint = true;
    }

    if (needRepaint && isVisible())
        repaint();
}

void PianoRoll::changeListenerCallback (juce::ChangeBroadcaster*)
{
    const auto p = ctx_.shown();
    const Id curId = ctx_.view.focusTrack;
    if (curId != lastFocusTrackId_)
    {
        pruneSelectionAndSyncTrack();
        updateScrollBars();
    }
    if (syncWithTimeline_)
        syncFromTimeline();
    repaint();
    (void) p;
}

void PianoRoll::scrollBarMoved (juce::ScrollBar* sb, double newRangeStart)
{
    if (sb == &hScroll_)
        setHorizontalView (newRangeStart, pixelsPerQuarter_, true);
    else if (sb == &vScroll_)
        setVerticalScrollY (newRangeStart);
}

std::pair<int, bool> PianoRoll::activeKeyAt (const Project& project, Tick tick) const
{
    if (! project.keySigs.empty())
    {
        const KeySigEvent* best = &project.keySigs.front();
        for (const auto& k : project.keySigs)
        {
            if (k.tick <= tick)
                best = &k;
            else
                break;
        }
        return { best->fifths, best->minor };
    }
    if (keyCacheProject_.get() != &project)
    {
        keyCacheProject_ = ctx_.shown();
        keyCacheEstimate_ = estimateKey (project, 0, std::min<Tick> (project.endTick(), static_cast<Tick> (project.ppq) * 64));
    }
    if (keyCacheEstimate_.confidence > 0.01)
        return { keyCacheEstimate_.fifths, keyCacheEstimate_.minor };
    return { 0, false };
}

juce::Colour PianoRoll::noteBaseColour (const Project& project, int trackIdx, const Note& n) const
{
    juce::Colour c = theme::track (trackColor (project, trackIdx));
    if (n.art > 0)
    {
        const float hueShift = std::fmod (static_cast<float> (n.art) * 0.085f, 0.35f);
        const float sat = std::clamp (c.getSaturation() * (n.art % 2 == 0 ? 1.0f : 0.88f), 0.25f, 0.95f);
        const float val = std::clamp (c.getBrightness() * (n.art % 2 == 0 ? 1.05f : 0.86f), 0.45f, 1.0f);
        c = juce::Colour::fromHSV (std::fmod (c.getHue() + hueShift, 1.0f), sat, val, 1.0f);
    }
    // Map velocity 1..127 gently to brightness factor so quiet notes remain readable.
    const float velFactor = 0.48f + 0.52f * (static_cast<float> (std::clamp<int> (n.vel, 1, 127)) / 127.0f);
    return juce::Colour::fromHSV (c.getHue(),
                                  std::clamp (c.getSaturation() * (0.80f + 0.20f * velFactor), 0.0f, 1.0f),
                                  std::clamp (c.getBrightness() * velFactor, 0.22f, 1.0f),
                                  1.0f);
}

juce::String PianoRoll::drumLabelFor (const TrackPtr& track, int pitch) const
{
    if (! track)
        return gmDrumName (pitch);

    const SoundRef ref = track->arts.empty() ? SoundRef {} : track->arts.front().sound;
    if (drumMapTrack_ != track || drumMapRef_ != ref)
    {
        drumMapTrack_ = track;
        drumMapRef_ = ref;
        drumNameCache_.clear();
        if (ctx_.app != nullptr && ! ref.empty())
        {
            if (const auto info = ctx_.app->bank().info (ref))
            {
                for (const auto& [k, name] : info->keyNames)
                    if (! name.empty())
                        drumNameCache_[k] = juce::String::fromUTF8 (name.c_str());
            }
        }
    }

    if (const auto it = drumNameCache_.find (pitch); it != drumNameCache_.end())
        return it->second;
    return gmDrumName (pitch);
}

void PianoRoll::previewPitch (const TrackPtr& track, int pitch, int vel, int art)
{
    if (! track)
        return;
    const int p = std::clamp (pitch, 0, 127);
    if (p == dragLastPreviewPitch_ && dragKind_ != DragKind::KeyPress)
        return;
    dragLastPreviewPitch_ = p;
    const int safeArt = (! track->arts.empty() && art >= 0 && static_cast<std::size_t> (art) < track->arts.size()) ? art : 0;
    ctx_.playback.previewNote (track->id, safeArt, p, std::clamp (vel, 1, 127), 0.28);
}

// ---------------------------------------------------------------- selection ops
void PianoRoll::setSelectedNoteIds (const std::unordered_set<Id>& ids)
{
    pruneSelectionAndSyncTrack();
    selectedIds_.clear();
    if (const auto tr = focusTrack (ctx_.shown()))
    {
        for (const auto& n : tr->notes)
            if (ids.contains (n.id))
                selectedIds_.insert (n.id);
    }
    repaint();
}

void PianoRoll::selectAllNotes()
{
    pruneSelectionAndSyncTrack();
    selectedIds_.clear();
    if (const auto tr = focusTrack (ctx_.shown()))
    {
        selectedIds_.reserve (tr->notes.size());
        for (const auto& n : tr->notes)
            selectedIds_.insert (n.id);
    }
    repaint();
}

void PianoRoll::invertSelection()
{
    pruneSelectionAndSyncTrack();
    if (const auto tr = focusTrack (ctx_.shown()))
    {
        std::unordered_set<Id> next;
        next.reserve (tr->notes.size());
        for (const auto& n : tr->notes)
            if (! selectedIds_.contains (n.id))
                next.insert (n.id);
        selectedIds_ = std::move (next);
    }
    repaint();
}

void PianoRoll::selectPitchRow (int pitch, bool additive)
{
    pruneSelectionAndSyncTrack();
    if (! additive)
        selectedIds_.clear();
    if (const auto tr = focusTrack (ctx_.shown()))
    {
        for (const auto& n : tr->notes)
            if (static_cast<int> (n.pitch) == pitch)
                selectedIds_.insert (n.id);
    }
    repaint();
}

void PianoRoll::clearSelection()
{
    if (! selectedIds_.empty())
    {
        selectedIds_.clear();
        repaint();
    }
}

// ---------------------------------------------------------------- commit helpers
bool PianoRoll::commitBatchReplace (const std::string& label, const Track& track,
                                    const std::vector<Id>& deleteIds,
                                    const std::vector<Note>& addNotes,
                                    bool reselectAdded)
{
    const auto p = ctx_.shown();
    if (! p)
        return false;

    const TimeMap tm (*p);
    std::string noteText;
    noteText.reserve (addNotes.size() * 28);
    for (const auto& n : addNotes)
    {
        noteText += formatNoteTextLine (tm, track, n);
        noteText += '\n';
    }

    std::unordered_set<Id> oldIds;
    if (reselectAdded)
    {
        oldIds.reserve (track.notes.size());
        for (const auto& n : track.notes)
            oldIds.insert (n.id);
    }

    Json steps = Json::array();
    if (! deleteIds.empty())
    {
        Json idArr = Json::array();
        for (Id id : deleteIds)
            idArr.push_back (id);
        steps.push_back ({ { "op", "delete_notes" }, { "args", { { "track", track.id }, { "ids", std::move (idArr) } } } });
    }
    if (! noteText.empty())
    {
        steps.push_back ({ { "op", "write_notes" },
                           { "args", { { "track", track.id }, { "text", std::move (noteText) }, { "mode", "add" } } } });
    }
    if (steps.empty())
        return false;

    Json res;
    if (steps.size() == 1)
    {
        res = ctx_.run (steps[0]["op"].get<std::string>(), steps[0]["args"]);
    }
    else
    {
        res = ctx_.run ("batch", { { "label", label }, { "steps", std::move (steps) } });
    }

    if (! res.value ("ok", false))
        return false;

    if (reselectAdded)
    {
        selectedIds_.clear();
        if (const auto after = focusTrack (ctx_.shown()))
        {
            for (const auto& n : after->notes)
                if (! oldIds.contains (n.id))
                    selectedIds_.insert (n.id);
        }
    }
    repaint();
    return true;
}

std::vector<Note> PianoRoll::targetNotesForTransform (const Track& track) const
{
    std::vector<Note> out;
    if (! selectedIds_.empty())
    {
        out.reserve (selectedIds_.size());
        for (const auto& n : track.notes)
            if (selectedIds_.contains (n.id))
                out.push_back (n);
    }
    else
    {
        out = track.notes;
    }
    return out;
}

// ---------------------------------------------------------------- note editing ops
bool PianoRoll::deleteSelectedNotes()
{
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    if (! tr || selectedIds_.empty())
        return false;

    std::vector<Id> ids (selectedIds_.begin(), selectedIds_.end());
    Json idArr = Json::array();
    for (Id id : ids)
        idArr.push_back (id);
    const auto res = ctx_.run ("delete_notes", { { "track", tr->id }, { "ids", std::move (idArr) } });
    if (res.value ("ok", false))
    {
        selectedIds_.clear();
        repaint();
        return true;
    }
    return false;
}

bool PianoRoll::copySelectedNotes()
{
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    if (! p || ! tr || selectedIds_.empty())
        return false;

    std::vector<const Note*> sel;
    Tick minStart = std::numeric_limits<Tick>::max();
    for (const auto& n : tr->notes)
    {
        if (selectedIds_.contains (n.id))
        {
            sel.push_back (&n);
            minStart = std::min (minStart, n.start);
        }
    }
    if (sel.empty())
        return false;

    clipboard_.clear();
    clipboard_.reserve (sel.size());
    clipboardPpq_ = std::max (1, p->ppq);
    for (const Note* n : sel)
        clipboard_.push_back ({ n->start - minStart, n->dur, n->pitch, n->vel, n->offVel, n->art });
    emitHint (juce::String::fromUTF8 ("已复制 ") + juce::String (clipboard_.size()) + juce::String::fromUTF8 (" 个音符"));
    return true;
}

bool PianoRoll::cutSelectedNotes()
{
    if (! copySelectedNotes())
        return false;
    return deleteSelectedNotes();
}

bool PianoRoll::pasteAtPlayhead()
{
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    if (! p || ! tr || clipboard_.empty())
        return false;

    const Tick playhead = static_cast<Tick> (std::max (0.0, ctx_.playback.positionTicks()));
    const double ratio = static_cast<double> (std::max (1, p->ppq)) / static_cast<double> (std::max (1, clipboardPpq_));
    std::vector<Note> add;
    add.reserve (clipboard_.size());
    for (const auto& cn : clipboard_)
    {
        Note n;
        n.start = std::max<Tick> (0, playhead + static_cast<Tick> (std::llround (static_cast<double> (cn.relStart) * ratio)));
        n.dur = std::max<Tick> (1, static_cast<Tick> (std::llround (static_cast<double> (cn.dur) * ratio)));
        n.pitch = cn.pitch;
        n.vel = cn.vel;
        n.offVel = cn.offVel;
        n.art = cn.art < tr->arts.size() ? cn.art : 0;
        add.push_back (n);
    }
    return commitBatchReplace ("粘贴音符", *tr, {}, add, true);
}

bool PianoRoll::duplicateSelectedNotes()
{
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    if (! p || ! tr || selectedIds_.empty())
        return false;

    Tick minStart = std::numeric_limits<Tick>::max();
    Tick maxEnd = 0;
    std::vector<Note> sel;
    for (const auto& n : tr->notes)
    {
        if (selectedIds_.contains (n.id))
        {
            sel.push_back (n);
            minStart = std::min (minStart, n.start);
            maxEnd = std::max (maxEnd, n.end());
        }
    }
    if (sel.empty())
        return false;

    const Tick span = std::max<Tick> (gridTicksFor (*p, minStart, snapMode_, pixelsPerQuarter_), maxEnd - minStart);
    for (auto& n : sel)
        n.start += span;
    return commitBatchReplace ("重复音符", *tr, {}, sel, true);
}

bool PianoRoll::moveSelection (Tick deltaTick, int deltaPitch, bool copy)
{
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    if (! p || ! tr || selectedIds_.empty() || (deltaTick == 0 && deltaPitch == 0 && ! copy))
        return false;

    std::vector<Note> orig;
    std::vector<Id> delIds;
    Tick minStart = std::numeric_limits<Tick>::max();
    int minPitch = 127;
    int maxPitch = 0;
    for (const auto& n : tr->notes)
    {
        if (selectedIds_.contains (n.id))
        {
            orig.push_back (n);
            delIds.push_back (n.id);
            minStart = std::min (minStart, n.start);
            minPitch = std::min<int> (minPitch, n.pitch);
            maxPitch = std::max<int> (maxPitch, n.pitch);
        }
    }
    if (orig.empty())
        return false;

    // Clamp shared delta so group intervals remain intact.
    const Tick safeDt = std::max (-minStart, deltaTick);
    const int safeDp = std::clamp (deltaPitch, -minPitch, 127 - maxPitch);
    if (! copy && safeDt == 0 && safeDp == 0)
        return false;

    if (! copy && safeDt == 0 && safeDp != 0)
    {
        Json idArr = Json::array();
        for (Id id : delIds)
            idArr.push_back (id);
        return ctx_.run ("update_notes", { { "track", tr->id }, { "ids", std::move (idArr) }, { "transpose", safeDp } }).value ("ok", false);
    }

    for (auto& n : orig)
    {
        n.start = std::max<Tick> (0, n.start + safeDt);
        n.pitch = static_cast<std::uint8_t> (std::clamp<int> (n.pitch + safeDp, 0, 127));
    }
    return commitBatchReplace (copy ? "复制音符" : "移动音符", *tr, copy ? std::vector<Id> {} : delIds, orig, true);
}

bool PianoRoll::resizeSelection (bool leftEdge, Tick deltaTick, ResizeMode mode)
{
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    if (! p || ! tr || selectedIds_.empty() || deltaTick == 0)
        return false;

    std::vector<Note> orig;
    std::vector<Id> delIds;
    Tick groupStart = std::numeric_limits<Tick>::max();
    Tick groupEnd = 0;
    for (const auto& n : tr->notes)
    {
        if (selectedIds_.contains (n.id))
        {
            orig.push_back (n);
            delIds.push_back (n.id);
            groupStart = std::min (groupStart, n.start);
            groupEnd = std::max (groupEnd, n.end());
        }
    }
    if (orig.empty())
        return false;

    const Tick groupSpan = std::max<Tick> (1, groupEnd - groupStart);
    const double ratio = leftEdge
        ? static_cast<double> (std::max<Tick> (1, groupSpan - deltaTick)) / static_cast<double> (groupSpan)
        : static_cast<double> (std::max<Tick> (1, groupSpan + deltaTick)) / static_cast<double> (groupSpan);

    bool changed = false;
    std::vector<Note> next;
    next.reserve (orig.size());
    for (Note n : orig)
    {
        const Tick origStart = n.start;
        const Tick origDur = n.dur;
        if (mode == ResizeMode::Proportional && orig.size() > 1)
        {
            if (leftEdge)
            {
                const Tick newStart = std::max<Tick> (0, static_cast<Tick> (std::llround (static_cast<double> (groupEnd) - static_cast<double> (groupEnd - n.start) * ratio)));
                const Tick newEnd = static_cast<Tick> (std::llround (static_cast<double> (groupEnd) - static_cast<double> (groupEnd - n.end()) * ratio));
                n.start = newStart;
                n.dur = std::max<Tick> (1, newEnd - newStart);
            }
            else
            {
                const Tick newStart = std::max<Tick> (0, static_cast<Tick> (std::llround (static_cast<double> (groupStart) + static_cast<double> (n.start - groupStart) * ratio)));
                const Tick newEnd = static_cast<Tick> (std::llround (static_cast<double> (groupStart) + static_cast<double> (n.end() - groupStart) * ratio));
                n.start = newStart;
                n.dur = std::max<Tick> (1, newEnd - newStart);
            }
        }
        else
        {
            if (leftEdge)
            {
                const Tick origEnd = n.end();
                const Tick newStart = std::clamp<Tick> (n.start + deltaTick, 0, std::max<Tick> (0, origEnd - 1));
                n.start = newStart;
                n.dur = std::max<Tick> (1, origEnd - newStart);
            }
            else
            {
                n.dur = std::max<Tick> (1, n.dur + deltaTick);
            }
        }
        if (n.start != origStart || n.dur != origDur)
            changed = true;
        next.push_back (n);
    }

    if (! changed)
        return false;
    return commitBatchReplace ("调整音符长度", *tr, delIds, next, true);
}

bool PianoRoll::nudgeSelection (int deltaSemitones, int gridSteps)
{
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    if (! p || ! tr || selectedIds_.empty())
        return false;

    Tick dt = 0;
    if (gridSteps != 0)
    {
        const Tick step = snapMode_ == SnapMode::Off
            ? std::max<Tick> (1, p->ppq / 4)
            : gridTicksFor (*p, 0, snapMode_, pixelsPerQuarter_);
        dt = step * gridSteps;
    }

    if (deltaSemitones != 0)
    {
        for (const auto& n : tr->notes)
        {
            if (selectedIds_.contains (n.id))
            {
                previewPitch (tr, n.pitch + deltaSemitones, n.vel, n.art);
                break;
            }
        }
    }
    return moveSelection (dt, deltaSemitones, false);
}

bool PianoRoll::applyQuantize (const QuantizeOptions& opts)
{
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    if (! p || ! tr || tr->notes.empty())
        return false;
    lastQuantize_ = opts;

    if (selectedIds_.empty())
    {
        return ctx_.run ("quantize", {
            { "tracks", Json::array ({ tr->id }) },
            { "grid", opts.grid },
            { "strength", std::clamp (opts.strength, 0.0, 1.0) },
            { "ends", opts.ends },
            { "swing", std::clamp (opts.swing, 0.0, 0.5) }
        }).value ("ok", false);
    }

    const auto orig = targetNotesForTransform (*tr);
    const auto quant = computeQuantizedNotes (*p, orig, opts);
    std::vector<Id> delIds;
    std::vector<Note> add;
    for (std::size_t i = 0; i < orig.size(); ++i)
    {
        if (quant[i].start != orig[i].start || quant[i].dur != orig[i].dur)
        {
            delIds.push_back (orig[i].id);
            add.push_back (quant[i]);
        }
    }
    if (delIds.empty())
        return false;
    return commitBatchReplace ("量化 " + opts.grid, *tr, delIds, add, true);
}

bool PianoRoll::transposeSelectionSemitones (int semitones)
{
    const auto tr = focusTrack (ctx_.shown());
    if (! tr || semitones == 0)
        return false;
    const auto targets = targetNotesForTransform (*tr);
    if (targets.empty())
        return false;
    Json idArr = Json::array();
    for (const auto& n : targets)
        idArr.push_back (n.id);
    return ctx_.run ("update_notes", { { "track", tr->id }, { "ids", std::move (idArr) }, { "transpose", semitones } }).value ("ok", false);
}

bool PianoRoll::transposeSelectionDiatonic (int steps)
{
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    if (! p || ! tr || steps == 0)
        return false;
    const auto targets = targetNotesForTransform (*tr);
    if (targets.empty())
        return false;

    const auto [fifths, minor] = activeKeyAt (*p, targets.front().start);
    std::vector<Id> delIds;
    std::vector<Note> add;
    for (Note n : targets)
    {
        const int np = transposeDiatonic (n.pitch, steps, fifths, minor);
        if (np != static_cast<int> (n.pitch))
        {
            delIds.push_back (n.id);
            n.pitch = static_cast<std::uint8_t> (np);
            add.push_back (n);
        }
    }
    if (delIds.empty())
        return false;
    return commitBatchReplace ("调内移调", *tr, delIds, add, ! selectedIds_.empty());
}

bool PianoRoll::setSelectionVelocity (int vel)
{
    const auto tr = focusTrack (ctx_.shown());
    if (! tr)
        return false;
    const auto targets = targetNotesForTransform (*tr);
    if (targets.empty())
        return false;
    Json idArr = Json::array();
    for (const auto& n : targets)
        idArr.push_back (n.id);
    return ctx_.run ("update_notes", {
        { "track", tr->id }, { "ids", std::move (idArr) }, { "velocity_set", std::clamp (vel, 1, 127) }
    }).value ("ok", false);
}

bool PianoRoll::scaleSelectionVelocity (double factor)
{
    const auto tr = focusTrack (ctx_.shown());
    if (! tr)
        return false;
    const auto targets = targetNotesForTransform (*tr);
    if (targets.empty())
        return false;
    Json idArr = Json::array();
    for (const auto& n : targets)
        idArr.push_back (n.id);
    return ctx_.run ("update_notes", {
        { "track", tr->id }, { "ids", std::move (idArr) }, { "velocity_scale", std::clamp (factor, 0.01, 10.0) }
    }).value ("ok", false);
}

bool PianoRoll::randomizeSelectionVelocity (int maxDelta, std::uint64_t seed)
{
    const auto tr = focusTrack (ctx_.shown());
    if (! tr || maxDelta <= 0)
        return false;
    if (selectedIds_.empty())
    {
        return ctx_.run ("humanize", {
            { "tracks", Json::array ({ tr->id }) },
            { "timing_beats", 0.0 },
            { "velocity", std::clamp (maxDelta, 1, 64) },
            { "seed", seed }
        }).value ("ok", false);
    }

    const auto targets = targetNotesForTransform (*tr);
    if (targets.empty())
        return false;
    std::uint64_t rng = seed;
    std::vector<Id> delIds;
    std::vector<Note> add;
    for (Note n : targets)
    {
        const double u = static_cast<double> (splitMix64 (rng) >> 11) * (1.0 / 9007199254740992.0) * 2.0 - 1.0;
        const int dv = static_cast<int> (std::llround (u * static_cast<double> (maxDelta)));
        const int nv = std::clamp (static_cast<int> (n.vel) + dv, 1, 127);
        if (nv != static_cast<int> (n.vel))
        {
            delIds.push_back (n.id);
            n.vel = static_cast<std::uint8_t> (nv);
            add.push_back (n);
        }
    }
    if (delIds.empty())
        return false;
    return commitBatchReplace ("随机力度", *tr, delIds, add, true);
}

bool PianoRoll::setSelectionArticulation (std::size_t artIndex)
{
    const auto tr = focusTrack (ctx_.shown());
    if (! tr || artIndex >= tr->arts.size())
        return false;
    const auto targets = targetNotesForTransform (*tr);
    if (targets.empty())
        return false;
    Json idArr = Json::array();
    for (const auto& n : targets)
        idArr.push_back (n.id);
    return ctx_.run ("update_notes", {
        { "track", tr->id }, { "ids", std::move (idArr) }, { "articulation", static_cast<int> (artIndex) }
    }).value ("ok", false);
}

bool PianoRoll::applyLegato()
{
    const auto tr = focusTrack (ctx_.shown());
    if (! tr || tr->notes.empty())
        return false;
    const auto mod = computeLegatoNotes (tr->notes, selectedIds_);
    if (mod.empty())
        return false;
    std::vector<Id> delIds;
    delIds.reserve (mod.size());
    for (const auto& n : mod)
        delIds.push_back (n.id);
    return commitBatchReplace ("连奏", *tr, delIds, mod, ! selectedIds_.empty());
}

bool PianoRoll::splitNoteAt (Id noteId, Tick rawTick, bool disableSnap)
{
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    if (! p || ! tr)
        return false;

    const Tick cutTick = disableSnap ? std::max<Tick> (0, rawTick) : snapTick (*p, rawTick, snapMode_, pixelsPerQuarter_);
    std::vector<const Note*> targets;
    if (selectedIds_.contains (noteId))
    {
        for (const auto& n : tr->notes)
            if (selectedIds_.contains (n.id) && n.start < cutTick && n.end() > cutTick)
                targets.push_back (&n);
    }
    else
    {
        for (const auto& n : tr->notes)
            if (n.id == noteId && n.start < cutTick && n.end() > cutTick)
                targets.push_back (&n);
    }

    if (targets.empty())
        return false;

    std::vector<Id> delIds;
    std::vector<Note> add;
    for (const Note* n : targets)
    {
        delIds.push_back (n->id);
        Note left = *n;
        left.dur = cutTick - n->start;
        Note right = *n;
        right.start = cutTick;
        right.dur = n->end() - cutTick;
        add.push_back (left);
        add.push_back (right);
    }
    return commitBatchReplace ("切割音符", *tr, delIds, add, true);
}

bool PianoRoll::addNoteDirect (Tick start, Tick dur, int pitch, int vel, int art)
{
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    if (! p || ! tr || dur <= 0)
        return false;

    Note n;
    n.start = std::max<Tick> (0, start);
    n.dur = std::max<Tick> (1, dur);
    n.pitch = static_cast<std::uint8_t> (std::clamp (pitch, 0, 127));
    n.vel = static_cast<std::uint8_t> (std::clamp (vel, 1, 127));
    n.art = (! tr->arts.empty() && art >= 0 && static_cast<std::size_t> (art) < tr->arts.size())
        ? static_cast<std::uint8_t> (art) : 0;
    defaultDrawDur_ = n.dur;
    return commitBatchReplace ("添加音符", *tr, {}, { n }, true);
}

bool PianoRoll::applyVelocityRamp (Tick startTick, int startVel, Tick endTick, int endVel)
{
    const auto tr = focusTrack (ctx_.shown());
    if (! tr || tr->notes.empty())
        return false;
    bool changed = false;
    const auto mod = applyVelocityLine (tr->notes, selectedIds_, startTick, startVel, endTick, endVel, &changed);
    if (! changed || mod.empty())
        return false;
    std::vector<Id> delIds;
    for (const auto& n : mod)
        delIds.push_back (n.id);
    return commitBatchReplace ("力度渐变", *tr, delIds, mod, ! selectedIds_.empty());
}

// ---------------------------------------------------------------- layout
void PianoRoll::computeSubBounds()
{
    const int w = getWidth();
    const int h = getHeight();
    toolbarBounds_ = { 0, 0, w, kToolbarHeight };

    const int kw = keyWidth();
    const int chordH = showChords_ ? kChordStripHeight : 0;
    int y = kToolbarHeight;
    rulerBounds_ = { kw, y, std::max (0, w - kw - kScrollBarThickness), kRulerHeight };
    y += kRulerHeight;

    chordBounds_ = { kw, y, std::max (0, w - kw - kScrollBarThickness), chordH };
    y += chordH;

    const int availH = std::max (80, h - y - kScrollBarThickness);
    const int vh = std::clamp (velHeight_, kMinVelHeight, std::max (kMinVelHeight, availH - 70));
    const int gridH = std::max (40, availH - kSplitterHeight - vh);

    keysBounds_ = { 0, y, kw, gridH };
    gridBounds_ = { kw, y, std::max (0, w - kw - kScrollBarThickness), gridH };
    velSplitterBounds_ = { 0, y + gridH, w, kSplitterHeight };
    velHeaderBounds_ = { 0, y + gridH + kSplitterHeight, kw, vh };
    velBounds_ = { kw, y + gridH + kSplitterHeight, std::max (0, w - kw - kScrollBarThickness), vh };

    // Layout toolbar buttons cleanly from left to right.
    int x = 8;
    const int by = 5;
    const int bh = kToolbarHeight - 10;
    auto place = [&] (FlatButton& b, int bw)
    {
        b.setBounds (x, by, bw, bh);
        x += bw + 3;
    };
    place (*toolSelectBtn_, 44);
    place (*toolDrawBtn_, 44);
    place (*toolEraseBtn_, 44);
    place (*toolSplitBtn_, 44);
    x += 8;
    place (*snapBtn_, 82);
    place (*resizeModeBtn_, 44);
    x += 8;
    place (*syncBtn_, 42);
    place (*ghostBtn_, 42);
    place (*scaleBtn_, 42);
    place (*chordBtn_, 42);
    x += 8;
    place (*quantizeBtn_, 44);
    place (*moreBtn_, 52);

    // Hide lane-mode buttons inside velocity header cleanly stacked in 2x2 grid or column.
    const int hw = std::max (24, kw - 10);
    const int colW = (hw - 4) / 2;
    const int lby = velHeaderBounds_.getY() + 6;
    const int lbh = std::clamp ((vh - 18) / 2, 16, 22);
    velModeBtn_->setBounds (5, lby, colW, lbh);
    pbModeBtn_->setBounds (5 + colW + 4, lby, colW, lbh);
    exprModeBtn_->setBounds (5, lby + lbh + 4, colW, lbh);
    susModeBtn_->setBounds (5 + colW + 4, lby + lbh + 4, colW, lbh);

    hScroll_.setBounds (kw, h - kScrollBarThickness, std::max (0, w - kw - kScrollBarThickness), kScrollBarThickness);
    vScroll_.setBounds (w - kScrollBarThickness, y, kScrollBarThickness, gridH);
}

void PianoRoll::updateScrollBars()
{
    const auto p = ctx_.shown();
    const double endTick = p ? static_cast<double> (std::max<Tick> (p->endTick(), static_cast<Tick> (p->ppq) * 32)) : 32.0 * kDefaultPpq;
    const double visTicks = std::max (1.0, static_cast<double> (std::max (1, gridBounds_.getWidth())) / std::max (1e-9, pixelsPerTick()));
    const double totalTicks = std::max (visTicks, endTick + static_cast<double> (p ? p->ppq * 16 : kDefaultPpq * 16));
    hScroll_.setRangeLimits (0.0, totalTicks, juce::dontSendNotification);
    hScroll_.setCurrentRange (scrollTicks_, visTicks, juce::dontSendNotification);

    const double totalH = 128.0 * rowHeight_;
    const double visH = std::max (1.0, static_cast<double> (gridBounds_.getHeight()));
    scrollY_ = std::clamp (scrollY_, 0.0, std::max (0.0, totalH - visH));
    vScroll_.setRangeLimits (0.0, totalH, juce::dontSendNotification);
    vScroll_.setCurrentRange (scrollY_, visH, juce::dontSendNotification);
}

void PianoRoll::resized()
{
    computeSubBounds();
    updateScrollBars();
}

// ---------------------------------------------------------------- hit-testing
std::optional<std::size_t> PianoRoll::hitTestNote (const Track& track, double gx, double gy,
                                                   bool* outLeftEdge, bool* outRightEdge) const
{
    if (outLeftEdge != nullptr) *outLeftEdge = false;
    if (outRightEdge != nullptr) *outRightEdge = false;
    if (track.notes.empty())
        return std::nullopt;

    const int pitch = yToPitch (gy);
    const double fromTick = xToTick (gx - 8.0);
    const double toTick = xToTick (gx + 8.0);

    std::optional<std::size_t> hit;
    for (std::size_t i = 0; i < track.notes.size(); ++i)
    {
        const auto& n = track.notes[i];
        if (static_cast<double> (n.start) > toTick)
            break;
        if (static_cast<int> (n.pitch) != pitch)
            continue;
        if (static_cast<double> (n.end()) < fromTick)
            continue;

        const double x0 = tickToX (static_cast<double> (n.start));
        const double x1 = std::max (x0 + 4.0, tickToX (static_cast<double> (n.end())));
        if (gx >= x0 - 2.0 && gx <= x1 + 2.0)
        {
            hit = i;
            const double edgeZone = std::min (6.0, (x1 - x0) * 0.30);
            if (outLeftEdge != nullptr && gx <= x0 + edgeZone)
                *outLeftEdge = true;
            else if (outRightEdge != nullptr && gx >= x1 - edgeZone)
                *outRightEdge = true;
        }
    }
    return hit;
}

int PianoRoll::velYToValue (double localY) const
{
    const double top = static_cast<double> (velBounds_.getY()) + 8.0;
    const double bot = static_cast<double> (velBounds_.getBottom()) - 6.0;
    const double t = std::clamp ((bot - localY) / std::max (1.0, bot - top), 0.0, 1.0);
    return std::clamp (static_cast<int> (std::llround (1.0 + t * 126.0)), 1, 127);
}

double PianoRoll::velValueToY (int vel) const
{
    const double top = static_cast<double> (velBounds_.getY()) + 8.0;
    const double bot = static_cast<double> (velBounds_.getBottom()) - 6.0;
    const double t = static_cast<double> (std::clamp (vel, 1, 127) - 1) / 126.0;
    return bot - t * (bot - top);
}

std::optional<std::size_t> PianoRoll::hitTestVelocityBar (const Track& track, double gx, double gy) const
{
    if (track.notes.empty() || laneMode_ != LaneMode::Velocity)
        return std::nullopt;
    const double tMin = xToTick (gx - 6.0);
    const double tMax = xToTick (gx + 6.0);

    std::optional<std::size_t> best;
    double bestDist = 7.0;
    for (std::size_t i = 0; i < track.notes.size(); ++i)
    {
        const auto& n = track.notes[i];
        if (static_cast<double> (n.start) > tMax)
            break;
        if (static_cast<double> (n.start) < tMin)
            continue;
        const double nx = tickToX (static_cast<double> (n.start));
        const double d = std::abs (gx - nx);
        const double headY = velValueToY (n.vel);
        if (d < bestDist && gy >= headY - 8.0 && gy <= velBounds_.getBottom())
        {
            bestDist = d;
            best = i;
        }
    }
    return best;
}

// ---------------------------------------------------------------- caching & painting
void PianoRoll::ensureChordCache (const Project& p, Tick fromTick, Tick toTick)
{
    const Tick padFrom = std::max<Tick> (0, fromTick - p.ppq * 4);
    const Tick padTo = std::max (padFrom + 1, toTick + p.ppq * 4);
    if (chordCacheProject_.get() == &p && chordCacheFrom_ <= fromTick && chordCacheTo_ >= toTick)
        return;
    chordCacheProject_ = ctx_.shown();
    chordCacheFrom_ = padFrom;
    chordCacheTo_ = padTo;
    cachedChords_ = estimateChords (p, padFrom, padTo);
}

void PianoRoll::ensureGridCache (const Project& p, const TrackPtr& track, double scale)
{
    const bool drum = track && track->drum;
    const auto [fifths, minor] = activeKeyAt (p, static_cast<Tick> (std::max (0.0, scrollTicks_)));
    const bool valid = gridCache_.isValid()
        && gridCacheW_ == gridBounds_.getWidth()
        && gridCacheH_ == gridBounds_.getHeight()
        && std::abs (gridCacheScale_ - scale) < 0.01
        && std::abs (gridCacheScrollTicks_ - scrollTicks_) < 1e-4
        && std::abs (gridCachePpqPx_ - pixelsPerQuarter_) < 1e-4
        && std::abs (gridCacheScrollY_ - scrollY_) < 0.01
        && std::abs (gridCacheRowH_ - rowHeight_) < 0.01
        && gridCacheDrum_ == drum
        && gridCacheScaleOn_ == showScaleHighlight_
        && gridCacheKeyFifths_ == fifths
        && gridCacheKeyMinor_ == minor
        && gridCachePpq_ == p.ppq
        && gridCacheTimeSigs_ == p.timeSigs
        && gridCacheSnap_ == snapMode_;
    if (valid)
        return;

    const int pw = std::max (1, static_cast<int> (std::ceil (gridBounds_.getWidth() * scale)));
    const int ph = std::max (1, static_cast<int> (std::ceil (gridBounds_.getHeight() * scale)));
    if (gridCache_.getWidth() != pw || gridCache_.getHeight() != ph)
        gridCache_ = juce::Image (juce::Image::RGB, pw, ph, false);

    gridCacheW_ = gridBounds_.getWidth();
    gridCacheH_ = gridBounds_.getHeight();
    gridCacheScale_ = scale;
    gridCacheScrollTicks_ = scrollTicks_;
    gridCachePpqPx_ = pixelsPerQuarter_;
    gridCacheScrollY_ = scrollY_;
    gridCacheRowH_ = rowHeight_;
    gridCacheDrum_ = drum;
    gridCacheScaleOn_ = showScaleHighlight_;
    gridCacheKeyFifths_ = fifths;
    gridCacheKeyMinor_ = minor;
    gridCachePpq_ = p.ppq;
    gridCacheTimeSigs_ = p.timeSigs;
    gridCacheSnap_ = snapMode_;

    const float px = theme::pixelThickness (scale);
    const float w = static_cast<float> (gridCacheW_);
    const float h = static_cast<float> (gridCacheH_);
    const int minPitch = yToPitch (h);
    const int maxPitch = yToPitch (0.0);

    {
        juce::Graphics g (gridCache_);
        g.addTransform (juce::AffineTransform::scale (static_cast<float> (scale)));
        g.fillAll (theme::col::window);

        for (int pitch = minPitch; pitch <= maxPitch; ++pitch)
        {
            const float ry = static_cast<float> (pitchToY (pitch));
            juce::Colour rowBg;
            if (drum)
            {
                rowBg = (pitch % 2 == 0) ? theme::col::laneA : theme::col::laneB;
            }
            else if (showScaleHighlight_)
            {
                bool tonic = false;
                const bool inScale = isPitchInScale (pitch, fifths, minor, &tonic);
                if (tonic)
                    rowBg = theme::col::pianoRowTonic;
                else if (inScale)
                    rowBg = theme::col::pianoRowScale;
                else
                    rowBg = isBlackKey (pitch) ? theme::col::pianoRowBlack : theme::col::pianoRowWhite;
            }
            else
            {
                rowBg = isBlackKey (pitch) ? theme::col::pianoRowBlack : theme::col::pianoRowWhite;
            }
            g.setColour (rowBg);
            g.fillRect (0.0f, ry, w, static_cast<float> (rowHeight_));

            // Slightly stronger separator under C and F mirrors piano white-key boundaries.
            const int pc = pitch % 12;
            g.setColour ((! drum && (pc == 0 || pc == 5)) ? theme::col::line.withAlpha (0.55f) : theme::col::lineSoft);
            g.fillRect (0.0f, theme::snapEdge (ry + rowHeight_, scale) - px, w, px);
        }

        const TimeMap& tm = timeline_.timeMapFor (p);
        const double startTick = std::max (0.0, xToTick (0.0));
        const double endTick = std::max (startTick + 1.0, xToTick (w));
        const int firstBar = std::max (1, tm.barAt (static_cast<Tick> (startTick)));
        const int lastBar = std::max (firstBar, tm.barAt (static_cast<Tick> (endTick)) + 1);
        const Tick subGrid = snapMode_ == SnapMode::Off
            ? gridTicksFor (p, 0, SnapMode::Auto, pixelsPerQuarter_)
            : gridTicksFor (p, 0, snapMode_, pixelsPerQuarter_);

        for (int bar = firstBar; bar <= lastBar; ++bar)
        {
            const Tick bs = tm.barStart (bar);
            const Tick bLen = tm.barLength (bar);
            const Tick beatLen = std::max<Tick> (1, tm.beatTicks (bar));

            if (subGrid < beatLen && static_cast<double> (subGrid) * pixelsPerTick() >= 7.0)
            {
                g.setColour (theme::col::gridBeat.withAlpha (0.45f));
                for (Tick t = bs + subGrid; t < bs + bLen; t += subGrid)
                {
                    if ((t - bs) % beatLen == 0)
                        continue;
                    const float sx = theme::snapEdge (tickToX (static_cast<double> (t)), scale);
                    g.fillRect (sx, 0.0f, px, h);
                }
            }

            g.setColour (theme::col::gridBeat.brighter (0.12f));
            for (Tick bt = bs + beatLen; bt < bs + bLen; bt += beatLen)
            {
                const float bx = theme::snapEdge (tickToX (static_cast<double> (bt)), scale);
                g.fillRect (bx, 0.0f, px, h);
            }

            const float barX = theme::snapEdge (tickToX (static_cast<double> (bs)), scale);
            g.setColour (theme::col::gridBar.brighter (0.15f));
            g.fillRect (barX, 0.0f, px, h);
        }
    }
}

void PianoRoll::paintToolbarArea (juce::Graphics& g)
{
    g.setColour (theme::col::bar);
    g.fillRect (toolbarBounds_);
    g.setColour (theme::col::line);
    g.fillRect (0, toolbarBounds_.getBottom() - 1, getWidth(), 1);

    // Subtle vertical separators between toolbar groups.
    g.setColour (theme::col::lineSoft);
    auto drawSep = [&] (const FlatButton& leftBtn)
    {
        g.fillRect (leftBtn.getRight() + 4, 7, 1, kToolbarHeight - 14);
    };
    drawSep (*toolSplitBtn_);
    drawSep (*resizeModeBtn_);
    drawSep (*chordBtn_);

    // Draw focus track badge + active key readout on the right side of the toolbar.
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    const int rightReserve = std::max (moreBtn_->getRight() + 12, getWidth() - 360);
    if (rightReserve + 120 < getWidth())
    {
        if (tr)
        {
            const int idx = focusTrackIndex (p);
            const juce::Colour col = theme::track (trackColor (*p, idx));
            const auto [fifths, minor] = activeKeyAt (*p, static_cast<Tick> (std::max (0.0, scrollTicks_)));
            const juce::String keyLabel = tr->drum ? juce::String::fromUTF8 ("打击乐")
                                                   : juce::String::fromUTF8 (keyName (fifths, minor).c_str())
                                                         .replace (" minor", juce::String::fromUTF8 (" 小调"))
                                                         .replace (" major", juce::String::fromUTF8 (" 大调"));
            const juce::String text = juce::String::fromUTF8 (tr->name.c_str())
                + juce::String::fromUTF8 (" · ") + theme::formatCount (tr->notes.size())
                + juce::String::fromUTF8 (" 音符 · ") + keyLabel;

            const int pillX = rightReserve;
            const int pillW = getWidth() - rightReserve - 10;
            g.setColour (col);
            g.fillRoundedRectangle (static_cast<float> (pillX), 11.0f, 6.0f, 12.0f, 2.0f);
            measureTextAndFit (g, text, { pillX + 12, 0, pillW - 12, kToolbarHeight },
                               juce::Justification::centredLeft, theme::col::textMid, 11.5f);
        }
        else
        {
            measureTextAndFit (g, juce::String::fromUTF8 ("未选择轨道"),
                               { rightReserve, 0, getWidth() - rightReserve - 10, kToolbarHeight },
                               juce::Justification::centredRight, theme::col::textDim, 11.5f);
        }
    }
}

void PianoRoll::paintRuler (juce::Graphics& g, const Project& p, double scale)
{
    const float px = theme::pixelThickness (scale);
    const auto headerRect = juce::Rectangle<int> (0, rulerBounds_.getY(), keyWidth(), kRulerHeight + (showChords_ ? kChordStripHeight : 0));
    g.setColour (theme::col::panel);
    g.fillRect (headerRect);
    g.setColour (theme::col::line);
    g.fillRect (headerRect.getRight() - 1, headerRect.getY(), 1, headerRect.getHeight());
    g.fillRect (0, headerRect.getBottom() - 1, getWidth(), 1);
    measureTextAndFit (g, juce::String::fromUTF8 ("音符"), headerRect.reduced (10, 0),
                       juce::Justification::centredLeft, theme::col::textDim, 11.0f);

    g.setColour (theme::col::ruler);
    g.fillRect (rulerBounds_);
    g.setColour (theme::col::line);
    g.fillRect (rulerBounds_.getX(), rulerBounds_.getBottom() - 1, rulerBounds_.getWidth(), 1);

    g.saveState();
    g.reduceClipRegion (rulerBounds_);

    if (const auto loop = ctx_.playback.loop())
    {
        const float lx0 = static_cast<float> (rulerBounds_.getX()) + static_cast<float> (tickToX (static_cast<double> (loop->first)));
        const float lx1 = static_cast<float> (rulerBounds_.getX()) + static_cast<float> (tickToX (static_cast<double> (loop->second)));
        g.setColour (theme::col::loopFill);
        g.fillRect (lx0, static_cast<float> (rulerBounds_.getY()), std::max (1.0f, lx1 - lx0), static_cast<float> (kRulerHeight));
        g.setColour (theme::col::loopEdge);
        g.fillRect (lx0, static_cast<float> (rulerBounds_.getY()), std::max (1.5f, px * 1.5f), static_cast<float> (kRulerHeight));
        g.fillRect (lx1 - px, static_cast<float> (rulerBounds_.getY()), std::max (1.5f, px * 1.5f), static_cast<float> (kRulerHeight));
    }

    const TimeMap& tm = timeline_.timeMapFor (p);
    const double startTick = std::max (0.0, xToTick (0.0));
    const double endTick = std::max (startTick + 1.0, xToTick (static_cast<double> (rulerBounds_.getWidth())));
    const int firstBar = std::max (1, tm.barAt (static_cast<Tick> (startTick)));
    const int lastBar = std::max (firstBar, tm.barAt (static_cast<Tick> (endTick)) + 1);
    const double avgBarPx = std::max (1.0, static_cast<double> (tm.barLength (firstBar)) * pixelsPerTick());
    int barStep = 1;
    if (avgBarPx < 18.0) barStep = 8;
    else if (avgBarPx < 34.0) barStep = 4;
    else if (avgBarPx < 54.0) barStep = 2;

    const float rx = static_cast<float> (rulerBounds_.getX());
    const float ry = static_cast<float> (rulerBounds_.getY());
    const float rh = static_cast<float> (rulerBounds_.getHeight());

    for (int bar = firstBar; bar <= lastBar; ++bar)
    {
        const Tick bs = tm.barStart (bar);
        const float bx = theme::snapEdge (rx + tickToX (static_cast<double> (bs)), scale);
        g.setColour (theme::col::gridBar.brighter (0.18f));
        g.fillRect (bx, ry + rh - 12.0f, px, 12.0f);
        if ((bar - 1) % barStep == 0)
        {
            g.setColour (theme::col::textMid);
            g.setFont (theme::digits (11.0f));
            g.drawText (juce::String (bar), static_cast<int> (bx) + 4, rulerBounds_.getY() + 2, 42, 12,
                        juce::Justification::centredLeft, false);
        }
        if (avgBarPx >= 48.0)
        {
            const Tick bLen = tm.barLength (bar);
            const Tick step = std::max<Tick> (1, tm.beatTicks (bar));
            g.setColour (theme::col::gridBeat.brighter (0.20f));
            for (Tick bt = bs + step; bt < bs + bLen; bt += step)
            {
                const float tx = theme::snapEdge (rx + tickToX (static_cast<double> (bt)), scale);
                g.fillRect (tx, ry + rh - 6.0f, px, 6.0f);
            }
        }
    }

    for (const auto& m : p.markers)
    {
        const float mx = rx + static_cast<float> (tickToX (static_cast<double> (m.tick)));
        if (mx < rx - 120.0f || mx > static_cast<float> (rulerBounds_.getRight()) + 20.0f)
            continue;
        const juce::String text = juce::String::fromUTF8 (m.text.c_str());
        juce::GlyphArrangement glyphs;
        glyphs.addLineOfText (theme::ui (10.0f, true), text, 0.0f, 0.0f);
        const float mw = std::max (24.0f, std::ceil (glyphs.getBoundingBox (0, -1, true).getWidth()) + 10.0f);
        const juce::Rectangle<float> pill (mx + 2.0f, ry + 16.0f, mw, 14.0f);
        g.setColour (theme::col::accent);
        g.fillRoundedRectangle (pill, 2.0f);
        g.setColour (theme::col::well);
        g.setFont (theme::ui (10.0f, true));
        g.drawText (text, pill.toNearestInt(), juce::Justification::centred, true);
    }

    const float phX = theme::snapEdge (rx + tickToX (ctx_.playback.positionTicks()), scale);
    g.setColour (theme::col::playhead);
    juce::Path tri;
    tri.addTriangle (phX - 5.0f, ry + rh - 8.0f, phX + 5.0f, ry + rh - 8.0f, phX, ry + rh - 0.5f);
    g.fillPath (tri);
    g.restoreState();
}

void PianoRoll::paintChordStrip (juce::Graphics& g, const Project& p, double scale)
{
    if (! showChords_ || chordBounds_.isEmpty())
        return;

    const float px = theme::pixelThickness (scale);
    g.setColour (theme::col::chordStrip);
    g.fillRect (chordBounds_);
    g.setColour (theme::col::line);
    g.fillRect (chordBounds_.getX(), chordBounds_.getBottom() - 1, chordBounds_.getWidth(), 1);

    const Tick fromTick = static_cast<Tick> (std::max (0.0, xToTick (0.0)));
    const Tick toTick = static_cast<Tick> (std::max (static_cast<double> (fromTick + 1), xToTick (static_cast<double> (chordBounds_.getWidth()))));
    ensureChordCache (p, fromTick, toTick);

    g.saveState();
    g.reduceClipRegion (chordBounds_);
    for (const auto& c : cachedChords_)
    {
        if (c.end < fromTick || c.start > toTick)
            continue;
        const float x0 = static_cast<float> (chordBounds_.getX()) + static_cast<float> (tickToX (static_cast<double> (c.start)));
        const float x1 = static_cast<float> (chordBounds_.getX()) + static_cast<float> (tickToX (static_cast<double> (c.end)));
        if (x1 - x0 < 20.0f)
            continue;
        g.setColour (theme::col::line);
        g.fillRect (theme::snapEdge (x0, scale), static_cast<float> (chordBounds_.getY() + 2), px, static_cast<float> (chordBounds_.getHeight() - 4));
        const bool emptyChord = (c.name == "N.C.");
        if (! emptyChord && x1 - x0 >= 30.0f)
        {
            g.setColour (theme::col::accent.withAlpha (0.14f));
            g.fillRoundedRectangle (x0 + 3.0f, static_cast<float> (chordBounds_.getY() + 2),
                                    std::min (x1 - x0 - 6.0f, 68.0f), static_cast<float> (chordBounds_.getHeight() - 4), 2.5f);
        }
        g.setColour (emptyChord ? theme::col::textDim : theme::col::accent);
        g.setFont (theme::ui (10.5f, ! emptyChord));
        g.drawText (juce::String::fromUTF8 (c.name.c_str()),
                    juce::Rectangle<float> (x0 + 6.0f, static_cast<float> (chordBounds_.getY()), x1 - x0 - 10.0f, static_cast<float> (chordBounds_.getHeight())).toNearestInt(),
                    juce::Justification::centredLeft, true);
    }
    g.restoreState();
}

void PianoRoll::paintKeys (juce::Graphics& g, const Project& p, const TrackPtr& track, double scale)
{
    g.setColour (theme::col::panel);
    g.fillRect (keysBounds_);

    const float px = theme::pixelThickness (scale);
    const int minPitch = yToPitch (static_cast<double> (keysBounds_.getHeight()));
    const int maxPitch = yToPitch (0.0);
    const bool drum = track && track->drum;
    const bool playing = ctx_.playback.playing();
    const Tick ph = static_cast<Tick> (std::max (0.0, ctx_.playback.positionTicks()));

    std::array<bool, 128> soundingPitch {};
    if (playing && track)
    {
        const auto& idx = timeline_.noteIndexFor (p, track);
        const auto [first, last] = idx.candidateRange (ph, ph + 1);
        for (std::size_t i = first; i < last; ++i)
        {
            const auto& n = track->notes[i];
            if (n.start <= ph && n.end() > ph)
                soundingPitch[n.pitch] = true;
        }
    }

    g.saveState();
    g.reduceClipRegion (keysBounds_);
    const float kw = static_cast<float> (keysBounds_.getWidth());
    const float ky0 = static_cast<float> (keysBounds_.getY());

    for (int pitch = minPitch; pitch <= maxPitch; ++pitch)
    {
        const float y = ky0 + static_cast<float> (pitchToY (pitch));
        const float rh = static_cast<float> (rowHeight_);
        const bool active = soundingPitch[static_cast<std::size_t> (pitch)] || pressedKey_ == pitch;
        const bool hovered = hoverPitch_ == pitch;

        if (drum)
        {
            g.setColour (active ? theme::col::accent.withAlpha (0.35f)
                                : (hovered ? theme::col::controlHover : ((pitch % 2 == 0) ? theme::col::control : theme::col::panel)));
            g.fillRect (0.0f, y, kw - 1.0f, rh);
            g.setColour (theme::col::pianoKeyLine);
            g.fillRect (0.0f, theme::snapEdge (y + rh, scale) - px, kw, px);
            if (rh >= 10.0f)
            {
                g.setColour (active ? theme::col::text : theme::col::textMid);
                g.setFont (theme::ui (std::min (10.5f, rh * 0.72f), active));
                g.drawText (drumLabelFor (track, pitch),
                            juce::Rectangle<float> (6.0f, y, kw - 10.0f, rh).toNearestInt(),
                            juce::Justification::centredLeft, true);
            }
        }
        else
        {
            const bool black = isBlackKey (pitch);
            juce::Colour bg = black
                ? (active ? theme::col::pianoBlackKeyActive : theme::col::pianoBlackKey)
                : (active ? theme::col::pianoWhiteKeyActive : theme::col::pianoWhiteKey.darker (0.22f));
            if (active && ! black)
                bg = bg.interpolatedWith (theme::col::accent, 0.35f);
            else if (active && black)
                bg = bg.interpolatedWith (theme::col::accent, 0.45f);
            g.setColour (bg);
            g.fillRect (0.0f, y, kw - 1.0f, rh);

            if (hovered && ! active)
            {
                g.setColour (theme::col::pianoRowHover);
                g.fillRect (0.0f, y, kw - 1.0f, rh);
            }
            if (black)
            {
                g.setColour (theme::col::line.withAlpha (0.65f));
                g.fillRect (kw * 0.62f, y, kw * 0.38f - 1.0f, rh);
            }
            g.setColour (theme::col::pianoKeyLine);
            g.fillRect (0.0f, theme::snapEdge (y + rh, scale) - px, kw, px);

            const int pc = pitch % 12;
            if ((pc == 0 && rh >= 8.0f) || ((hovered || active) && rh >= 10.0f))
            {
                g.setColour (black ? theme::col::textMid : theme::col::well);
                g.setFont (theme::digits (std::min (10.5f, rh * 0.78f)));
                g.drawText (juce::String::fromUTF8 (pitchName (pitch).c_str()),
                            juce::Rectangle<float> (4.0f, y, kw - 10.0f, rh).toNearestInt(),
                            juce::Justification::centredRight, false);
            }
        }
    }

    g.setColour (theme::col::line);
    g.fillRect (keysBounds_.getRight() - 1, keysBounds_.getY(), 1, keysBounds_.getHeight());
    g.restoreState();
}

void PianoRoll::paintGrid (juce::Graphics& g, const Project& p, const TrackPtr& track, int trackIdx, double scale)
{
    ensureGridCache (p, track, scale);
    g.drawImageAt (gridCache_, gridBounds_.getX(), gridBounds_.getY());

    g.saveState();
    g.reduceClipRegion (gridBounds_);

    const float gx0 = static_cast<float> (gridBounds_.getX());
    const float gy0 = static_cast<float> (gridBounds_.getY());
    const float gw = static_cast<float> (gridBounds_.getWidth());
    const float gh = static_cast<float> (gridBounds_.getHeight());
    const Tick fromTick = static_cast<Tick> (std::max (0.0, xToTick (-16.0)));
    const Tick toTick = static_cast<Tick> (std::max (static_cast<double> (fromTick + 1), xToTick (gw + 16.0)));
    const int minPitch = yToPitch (gh);
    const int maxPitch = yToPitch (0.0);

    // Subtle hover row highlight.
    if (hoverPitch_ >= minPitch && hoverPitch_ <= maxPitch)
    {
        g.setColour (theme::col::pianoRowHover);
        g.fillRect (gx0, gy0 + static_cast<float> (pitchToY (hoverPitch_)), gw, static_cast<float> (rowHeight_));
    }

    // Ghost reference notes from other selected tracks.
    if (showGhostNotes_)
    {
        for (Id sid : ctx_.view.selectedTracks)
        {
            if (track && sid == track->id)
                continue;
            const int gIdx = p.trackIndex (sid);
            if (gIdx < 0)
                continue;
            const auto& gTrack = p.tracks[static_cast<std::size_t> (gIdx)];
            const juce::Colour gCol = theme::track (trackColor (p, gIdx)).withAlpha (0.20f);
            g.setColour (gCol);
            const auto& idx = timeline_.noteIndexFor (p, gTrack);
            const auto [first, last] = idx.candidateRange (fromTick, toTick);
            for (std::size_t i = first; i < last; ++i)
            {
                const auto& n = gTrack->notes[i];
                if (n.end() <= fromTick || static_cast<int> (n.pitch) < minPitch || static_cast<int> (n.pitch) > maxPitch)
                    continue;
                const float x = gx0 + static_cast<float> (tickToX (static_cast<double> (n.start)));
                const float w = std::max (2.0f, static_cast<float> (tickToX (static_cast<double> (n.end()))) - (x - gx0));
                const float y = gy0 + static_cast<float> (pitchToY (n.pitch)) + 1.0f;
                g.fillRoundedRectangle (x, y, w, std::max (2.0f, static_cast<float> (rowHeight_) - 2.0f), 1.5f);
            }
        }
    }

    if (track)
    {
        const bool playing = ctx_.playback.playing();
        const Tick ph = static_cast<Tick> (std::max (0.0, ctx_.playback.positionTicks()));
        const TrackPtr mainDiff = (ctx_.view.showDraft && ctx_.session.hasDraft())
            ? ctx_.session.project()->findTrack (track->id)
            : TrackPtr {};

        auto drawNoteRect = [&] (const Note& n, bool selected, bool previewGhost, bool erasedPreview, bool agentRing)
        {
            const int pitch = n.pitch;
            if (pitch < minPitch || pitch > maxPitch)
                return;
            if (n.end() <= fromTick || n.start >= toTick)
                return;

            const float x = gx0 + static_cast<float> (tickToX (static_cast<double> (n.start)));
            const float xEnd = gx0 + static_cast<float> (tickToX (static_cast<double> (n.end())));
            const float w = std::max (3.0f, xEnd - x);
            const float rh = static_cast<float> (rowHeight_);
            const float y = gy0 + static_cast<float> (pitchToY (pitch)) + 1.0f;
            const float h = std::max (3.0f, rh - 2.0f);
            const juce::Rectangle<float> r (x, y, w, h);

            if (agentRing)
            {
                // Soft outer halo + crisp cyan-teal ring so Agent edits stand out unmistakably.
                g.setColour (theme::col::agent.withAlpha (0.35f));
                g.drawRoundedRectangle (r.expanded (2.6f), 3.5f, 2.4f);
                g.setColour (theme::col::agent.withAlpha (0.95f));
                g.drawRoundedRectangle (r.expanded (1.2f), 2.5f, 1.5f);
            }

            const bool isSounding = playing && ! previewGhost && ! erasedPreview && n.start <= ph && n.end() > ph;
            juce::Colour fill = noteBaseColour (p, trackIdx, n);
            if (isSounding)
                fill = fill.brighter (0.45f);
            if (erasedPreview)
                fill = fill.withAlpha (0.20f);
            else if (previewGhost)
                fill = fill.withAlpha (0.78f);

            g.setColour (fill);
            g.fillRoundedRectangle (r, 2.0f);

            if (selected)
            {
                g.setColour (theme::col::accent);
                g.drawRoundedRectangle (r.reduced (0.5f), 2.0f, 1.5f);
            }
            else if (! erasedPreview)
            {
                g.setColour (fill.darker (0.45f).withAlpha (0.85f));
                g.drawRoundedRectangle (r, 2.0f, 0.7f);
            }

            if (w >= 26.0f && h >= 10.0f && ! erasedPreview)
            {
                const juce::String lbl = track->drum ? drumLabelFor (track, pitch)
                                                     : juce::String::fromUTF8 (pitchName (pitch).c_str());
                const juce::Colour textCol = fill.getPerceivedBrightness() > 0.56f ? theme::col::well : theme::col::white;
                g.setColour (textCol.withAlpha (0.92f));
                g.setFont (theme::ui (std::min (10.0f, h * 0.78f)));
                g.drawText (lbl, r.reduced (3.0f, 0.0f).toNearestInt(), juce::Justification::centredLeft, true);
            }
        };

        const auto& idx = timeline_.noteIndexFor (p, track);
        const auto [first, last] = idx.candidateRange (fromTick, toTick);
        for (std::size_t i = first; i < last; ++i)
        {
            const auto& n = track->notes[i];
            if (n.end() <= fromTick)
                continue;
            const bool selected = selectedIds_.contains (n.id);
            const bool movingThis = selected && ! dragCopyMode_
                && (dragKind_ == DragKind::MoveNotes || dragKind_ == DragKind::ResizeLeft || dragKind_ == DragKind::ResizeRight);
            const bool erased = dragKind_ == DragKind::EraseSweep && dragEraseIds_.contains (n.id);
            const bool agentGlow = agentNoteGlowUntil_.contains (n.id)
                || (mainDiff && ! notePresentInTrack (*mainDiff, n));

            if (movingThis)
            {
                // Draw original faintly under live drag preview.
                drawNoteRect (n, false, false, true, false);
                continue;
            }

            Note shown = n;
            if (dragKind_ == DragKind::VelocityBar && (n.id == dragLeadNoteId_ || (selected && dragOrigSelection_.contains (dragLeadNoteId_))))
                shown.vel = static_cast<std::uint8_t> (std::clamp (static_cast<int> (n.vel) + dragDeltaVel_, 1, 127));
            drawNoteRect (shown, selected, false, erased, agentGlow);
        }

        // Live preview ghosts for dragging / resizing / drawing.
        if (dragKind_ == DragKind::MoveNotes || dragKind_ == DragKind::ResizeLeft || dragKind_ == DragKind::ResizeRight)
        {
            Tick minStart = std::numeric_limits<Tick>::max();
            int minPitchVal = 127, maxPitchVal = 0;
            Tick groupStart = std::numeric_limits<Tick>::max();
            Tick groupEnd = 0;
            for (const auto& n : dragOrigNotes_)
            {
                minStart = std::min (minStart, n.start);
                minPitchVal = std::min<int> (minPitchVal, n.pitch);
                maxPitchVal = std::max<int> (maxPitchVal, n.pitch);
                groupStart = std::min (groupStart, n.start);
                groupEnd = std::max (groupEnd, n.end());
            }
            const Tick safeDt = std::max (-minStart, dragDeltaTick_);
            const int safeDp = std::clamp (dragDeltaPitch_, -minPitchVal, 127 - maxPitchVal);
            const Tick groupSpan = std::max<Tick> (1, groupEnd - groupStart);
            const double ratio = dragKind_ == DragKind::ResizeLeft
                ? static_cast<double> (std::max<Tick> (1, groupSpan - dragDeltaTick_)) / static_cast<double> (groupSpan)
                : static_cast<double> (std::max<Tick> (1, groupSpan + dragDeltaTick_)) / static_cast<double> (groupSpan);

            for (Note n : dragOrigNotes_)
            {
                if (dragKind_ == DragKind::MoveNotes)
                {
                    n.start = std::max<Tick> (0, n.start + safeDt);
                    n.pitch = static_cast<std::uint8_t> (std::clamp<int> (n.pitch + safeDp, 0, 127));
                }
                else if (resizeMode_ == ResizeMode::Proportional && dragOrigNotes_.size() > 1)
                {
                    if (dragKind_ == DragKind::ResizeLeft)
                    {
                        const Tick ns = std::max<Tick> (0, static_cast<Tick> (std::llround (static_cast<double> (groupEnd) - static_cast<double> (groupEnd - n.start) * ratio)));
                        const Tick ne = static_cast<Tick> (std::llround (static_cast<double> (groupEnd) - static_cast<double> (groupEnd - n.end()) * ratio));
                        n.start = ns;
                        n.dur = std::max<Tick> (1, ne - ns);
                    }
                    else
                    {
                        const Tick ns = std::max<Tick> (0, static_cast<Tick> (std::llround (static_cast<double> (groupStart) + static_cast<double> (n.start - groupStart) * ratio)));
                        const Tick ne = static_cast<Tick> (std::llround (static_cast<double> (groupStart) + static_cast<double> (n.end() - groupStart) * ratio));
                        n.start = ns;
                        n.dur = std::max<Tick> (1, ne - ns);
                    }
                }
                else if (dragKind_ == DragKind::ResizeLeft)
                {
                    const Tick origEnd = n.end();
                    n.start = std::clamp<Tick> (n.start + dragDeltaTick_, 0, std::max<Tick> (0, origEnd - 1));
                    n.dur = std::max<Tick> (1, origEnd - n.start);
                }
                else
                {
                    n.dur = std::max<Tick> (1, n.dur + dragDeltaTick_);
                }
                drawNoteRect (n, true, true, false, false);
            }
        }
        else if (dragKind_ == DragKind::DrawNote)
        {
            Note draft;
            draft.start = std::min (drawStartTick_, drawEndTick_);
            draft.dur = std::max<Tick> (1, std::abs (drawEndTick_ - drawStartTick_));
            draft.pitch = static_cast<std::uint8_t> (std::clamp (drawPitch_, 0, 127));
            draft.vel = 96;
            drawNoteRect (draft, true, true, false, false);
        }
    }
    else
    {
        measureTextAndFit (g, juce::String::fromUTF8 ("在时间线中选择一条轨道以编辑音符"),
                           gridBounds_, juce::Justification::centred, theme::col::textDim, 13.0f);
    }

    // Marquee selection box.
    if (dragKind_ == DragKind::Marquee && ! marqueeRect_.isEmpty())
    {
        g.setColour (theme::col::marqueeFill);
        g.fillRect (marqueeRect_);
        g.setColour (theme::col::marqueeEdge);
        g.drawRect (marqueeRect_, 1);
    }

    // Playhead line.
    const float phX = theme::snapEdge (gx0 + tickToX (ctx_.playback.positionTicks()), scale);
    if (phX >= gx0 && phX <= static_cast<float> (gridBounds_.getRight()))
    {
        g.setColour (theme::col::playhead);
        g.fillRect (phX, gy0, theme::pixelThickness (scale), gh);
    }

    g.restoreState();
}

void PianoRoll::paintVelocityLane (juce::Graphics& g, const Project& p, const TrackPtr& track, int trackIdx, double scale)
{
    g.setColour (theme::col::splitter);
    g.fillRect (velSplitterBounds_);
    g.setColour (theme::col::line);
    g.fillRect (velSplitterBounds_.getX(), velSplitterBounds_.getY(), velSplitterBounds_.getWidth(), 1);

    g.setColour (theme::col::panel);
    g.fillRect (velHeaderBounds_);
    g.setColour (theme::col::line);
    g.fillRect (velHeaderBounds_.getRight() - 1, velHeaderBounds_.getY(), 1, velHeaderBounds_.getHeight());

    g.setColour (theme::col::well);
    g.fillRect (velBounds_);

    const float px = theme::pixelThickness (scale);
    const float vx0 = static_cast<float> (velBounds_.getX());
    const float vy0 = static_cast<float> (velBounds_.getY());
    const float vw = static_cast<float> (velBounds_.getWidth());
    const float vh = static_cast<float> (velBounds_.getHeight());

    // Reference guide lines.
    g.setColour (theme::col::lineSoft);
    g.fillRect (vx0, vy0 + vh * 0.25f, vw, px);
    g.fillRect (vx0, vy0 + vh * 0.50f, vw, px);
    g.fillRect (vx0, vy0 + vh * 0.75f, vw, px);

    if (! track)
        return;

    const Tick fromTick = static_cast<Tick> (std::max (0.0, xToTick (-12.0)));
    const Tick toTick = static_cast<Tick> (std::max (static_cast<double> (fromTick + 1), xToTick (vw + 12.0)));

    g.saveState();
    g.reduceClipRegion (velBounds_);

    if (laneMode_ == LaneMode::Velocity)
    {
        const auto& idx = timeline_.noteIndexFor (p, track);
        const auto [first, last] = idx.candidateRange (fromTick, toTick);
        for (std::size_t i = first; i < last; ++i)
        {
            const auto& n = track->notes[i];
            if (n.start < fromTick || n.start >= toTick)
                continue;
            int vel = n.vel;
            const bool selected = selectedIds_.contains (n.id);
            if (dragKind_ == DragKind::VelocityBar && (n.id == dragLeadNoteId_ || (selected && dragOrigSelection_.contains (dragLeadNoteId_))))
                vel = std::clamp (vel + dragDeltaVel_, 1, 127);
            else if (dragKind_ == DragKind::VelocityLine)
            {
                const Tick t0 = std::min (velLineStartTick_, velLineEndTick_);
                const Tick t1 = std::max (velLineStartTick_, velLineEndTick_);
                const bool apply = selectedIds_.empty() || selected;
                if (apply && n.start >= t0 && n.start <= t1)
                {
                    const int v0 = velLineStartTick_ <= velLineEndTick_ ? velLineStartVal_ : velLineEndVal_;
                    const int v1 = velLineStartTick_ <= velLineEndTick_ ? velLineEndVal_ : velLineStartVal_;
                    const double a = t1 > t0 ? static_cast<double> (n.start - t0) / static_cast<double> (t1 - t0) : 0.0;
                    vel = std::clamp (static_cast<int> (std::llround (v0 + (v1 - v0) * a)), 1, 127);
                }
            }

            const float nx = vx0 + static_cast<float> (tickToX (static_cast<double> (n.start)));
            const float topY = static_cast<float> (velValueToY (vel));
            const float botY = vy0 + vh - 4.0f;
            const juce::Colour c = selected ? theme::col::accent : noteBaseColour (p, trackIdx, n);
            g.setColour (c.withAlpha (selected ? 0.95f : 0.78f));
            g.fillRect (nx - 1.5f, topY, 3.0f, std::max (2.0f, botY - topY));
            g.fillEllipse (nx - 3.0f, topY - 3.0f, 6.0f, 6.0f);
        }

        if (dragKind_ == DragKind::VelocityLine)
        {
            const float x1 = vx0 + static_cast<float> (tickToX (static_cast<double> (velLineStartTick_)));
            const float y1 = static_cast<float> (velValueToY (velLineStartVal_));
            const float x2 = vx0 + static_cast<float> (tickToX (static_cast<double> (velLineEndTick_)));
            const float y2 = static_cast<float> (velValueToY (velLineEndVal_));
            g.setColour (theme::col::accent);
            g.drawLine (x1, y1, x2, y2, 1.5f);
            g.fillEllipse (x1 - 3.0f, y1 - 3.0f, 6.0f, 6.0f);
            g.fillEllipse (x2 - 3.0f, y2 - 3.0f, 6.0f, 6.0f);
        }
    }
    else
    {
        // Read-only CC / PitchBend lane.
        const int targetKind = (laneMode_ == LaneMode::PitchBend) ? ControlEvent::kPitchBend
                             : (laneMode_ == LaneMode::Expression ? 11 : 64);
        const bool bipolar = (targetKind == ControlEvent::kPitchBend);
        const bool isSustain = (targetKind == 64);

        const auto mapVal = [&] (int v) -> float
        {
            const double top = vy0 + 8.0f;
            const double bot = vy0 + vh - 8.0f;
            const double norm = bipolar
                ? (static_cast<double> (v + 8192) / 16383.0)
                : (static_cast<double> (std::clamp (v, 0, 127)) / 127.0);
            return static_cast<float> (bot - std::clamp (norm, 0.0, 1.0) * (bot - top));
        };

        const juce::Colour lineCol = theme::track (trackColor (p, trackIdx)).withAlpha (0.85f);
        const auto& ctrls = track->controls;
        std::size_t idx = lowerBoundControl (ctrls, fromTick);
        int lastVal = bipolar ? 0 : (targetKind == 11 ? 100 : 0);
        bool hasAny = false;
        for (std::size_t i = idx; i-- > 0;)
        {
            if (ctrls[i].kind == targetKind)
            {
                lastVal = ctrls[i].value;
                hasAny = true;
                break;
            }
        }

        juce::Path curve;
        const float startY = mapVal (lastVal);
        curve.startNewSubPath (vx0, startY);
        float prevY = startY;
        float prevX = vx0;
        for (std::size_t i = idx; i < ctrls.size() && ctrls[i].tick <= toTick; ++i)
        {
            if (ctrls[i].kind != targetKind)
                continue;
            hasAny = true;
            const float cx = vx0 + static_cast<float> (tickToX (static_cast<double> (ctrls[i].tick)));
            const float cy = mapVal (ctrls[i].value);
            if (isSustain && lastVal >= 64)
            {
                g.setColour (lineCol.withAlpha (0.20f));
                g.fillRect (prevX, vy0 + 8.0f, std::max (1.0f, cx - prevX), vh - 16.0f);
            }
            curve.lineTo (cx, prevY);
            curve.lineTo (cx, cy);
            prevX = cx;
            prevY = cy;
            lastVal = ctrls[i].value;
        }
        curve.lineTo (vx0 + vw, prevY);
        if (isSustain && lastVal >= 64)
        {
            g.setColour (lineCol.withAlpha (0.20f));
            g.fillRect (prevX, vy0 + 8.0f, std::max (1.0f, vx0 + vw - prevX), vh - 16.0f);
        }

        if (bipolar)
        {
            g.setColour (theme::col::line);
            g.fillRect (vx0, mapVal (0), vw, px);
        }
        if (hasAny)
        {
            g.setColour (lineCol);
            g.strokePath (curve, juce::PathStrokeType (1.5f));
        }
        else
        {
            measureTextAndFit (g, juce::String::fromUTF8 ("只读 · 当前轨无此控制数据"), velBounds_,
                               juce::Justification::centred, theme::col::textDim, 11.0f);
        }
    }

    // Playhead continuation in velocity lane.
    const float phX = theme::snapEdge (vx0 + tickToX (ctx_.playback.positionTicks()), scale);
    if (phX >= vx0 && phX <= static_cast<float> (velBounds_.getRight()))
    {
        g.setColour (theme::col::playhead.withAlpha (0.75f));
        g.fillRect (phX, vy0, px, vh);
    }
    g.restoreState();

    // Velocity scale reference labels at the bottom of the velocity header when tall enough.
    if (velHeaderBounds_.getHeight() >= 84)
    {
        g.setColour (theme::col::textDim.withAlpha (0.75f));
        g.setFont (theme::digits (9.0f));
        g.drawText ("127", velHeaderBounds_.getX() + 4, velHeaderBounds_.getBottom() - 28, velHeaderBounds_.getWidth() - 8, 12,
                    juce::Justification::centredLeft, false);
        g.drawText ("64", velHeaderBounds_.getX() + 4, velHeaderBounds_.getBottom() - 28, velHeaderBounds_.getWidth() - 8, 12,
                    juce::Justification::centred, false);
        g.drawText ("1", velHeaderBounds_.getX() + 4, velHeaderBounds_.getBottom() - 28, velHeaderBounds_.getWidth() - 8, 12,
                    juce::Justification::centredRight, false);
        g.setColour (theme::col::textDim);
        g.setFont (theme::ui (9.5f));
        g.drawText (juce::String::fromUTF8 (laneMode_ == LaneMode::Velocity ? "力度范围"
                                            : (laneMode_ == LaneMode::PitchBend ? "只读弯音"
                                            : (laneMode_ == LaneMode::Expression ? "只读表情" : "只读延音"))),
                    velHeaderBounds_.getX() + 4, velHeaderBounds_.getBottom() - 15, velHeaderBounds_.getWidth() - 8, 12,
                    juce::Justification::centred, false);
    }

    // Corner block bottom-left and bottom-right.
    g.setColour (theme::col::bar);
    g.fillRect (0, getHeight() - kScrollBarThickness, keyWidth(), kScrollBarThickness);
    g.fillRect (getWidth() - kScrollBarThickness, velBounds_.getY() - kSplitterHeight,
                kScrollBarThickness, getHeight() - (velBounds_.getY() - kSplitterHeight));
}

void PianoRoll::paint (juce::Graphics& g)
{
    const auto t0 = std::chrono::steady_clock::now();
    const double scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    g.fillAll (theme::col::window);

    paintToolbarArea (g);
    const auto p = ctx_.shown();
    if (! p)
    {
        measureTextAndFit (g, juce::String::fromUTF8 ("尚未加载工程"),
                           getLocalBounds().withTrimmedTop (kToolbarHeight),
                           juce::Justification::centred, theme::col::textDim, 13.0f);
        return;
    }

    const auto tr = focusTrack (p);
    const int idx = focusTrackIndex (p);
    paintRuler (g, *p, scale);
    paintChordStrip (g, *p, scale);
    paintKeys (g, *p, tr, scale);
    paintGrid (g, *p, tr, idx, scale);
    paintVelocityLane (g, *p, tr, idx, scale);

    lastPaintMs_ = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
}

// ---------------------------------------------------------------- mouse handling
void PianoRoll::mouseMove (const juce::MouseEvent& e)
{
    const auto pos = e.getPosition();
    if (velSplitterBounds_.contains (pos))
    {
        setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
        return;
    }
    if (keysBounds_.contains (pos))
    {
        hoverPitch_ = yToPitch (static_cast<double> (pos.y - keysBounds_.getY()));
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        repaint (keysBounds_);
        repaint (gridBounds_);
        return;
    }
    if (gridBounds_.contains (pos))
    {
        const double gx = static_cast<double> (pos.x - gridBounds_.getX());
        const double gy = static_cast<double> (pos.y - gridBounds_.getY());
        const int nextHover = yToPitch (gy);
        if (nextHover != hoverPitch_)
        {
            hoverPitch_ = nextHover;
            repaint();
        }
        if (tool_ == RollTool::Select)
        {
            if (const auto tr = focusTrack (ctx_.shown()))
            {
                bool leftE = false, rightE = false;
                if (hitTestNote (*tr, gx, gy, &leftE, &rightE).has_value())
                    setMouseCursor ((leftE || rightE) ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::DraggingHandCursor);
                else
                    setMouseCursor (juce::MouseCursor::NormalCursor);
            }
        }
        else if (tool_ == RollTool::Draw)
            setMouseCursor (juce::MouseCursor::CrosshairCursor);
        else if (tool_ == RollTool::Erase)
            setMouseCursor (juce::MouseCursor::PointingHandCursor);
        else
            setMouseCursor (juce::MouseCursor::IBeamCursor);
        return;
    }
    if (hoverPitch_ != -1)
    {
        hoverPitch_ = -1;
        repaint();
    }
    setMouseCursor (juce::MouseCursor::NormalCursor);
}

void PianoRoll::mouseExit (const juce::MouseEvent&)
{
    if (hoverPitch_ != -1)
    {
        hoverPitch_ = -1;
        repaint();
    }
}

void PianoRoll::mouseDown (const juce::MouseEvent& e)
{
    grabKeyboardFocus();
    const auto pos = e.getPosition();
    dragStartX_ = pos.x;
    dragStartY_ = pos.y;
    dragMoved_ = false;
    axisLock_ = AxisLock::None;
    dragDeltaTick_ = 0;
    dragDeltaPitch_ = 0;
    dragDeltaVel_ = 0;
    dragCopyMode_ = false;
    dragLastPreviewPitch_ = -1;

    const auto p = ctx_.shown();
    if (! p)
        return;
    const auto tr = focusTrack (p);

    if (velSplitterBounds_.contains (pos))
    {
        dragKind_ = DragKind::SplitVelLane;
        dragStartVelHeight_ = velHeight_;
        return;
    }

    if (rulerBounds_.contains (pos))
    {
        dragKind_ = DragKind::RulerSeek;
        const double raw = std::max (0.0, xToTick (static_cast<double> (pos.x - rulerBounds_.getX())));
        ctx_.playback.seek (static_cast<Tick> (std::llround (raw)));
        repaint();
        return;
    }

    if (keysBounds_.contains (pos))
    {
        const int pitch = yToPitch (static_cast<double> (pos.y - keysBounds_.getY()));
        pressedKey_ = pitch;
        dragKind_ = DragKind::KeyPress;
        previewPitch (tr, pitch, 100, 0);
        repaint (keysBounds_);
        return;
    }

    if (velBounds_.contains (pos) && tr && laneMode_ == LaneMode::Velocity)
    {
        const double gx = static_cast<double> (pos.x - velBounds_.getX());
        const int vel = velYToValue (static_cast<double> (pos.y));
        const Tick t = static_cast<Tick> (std::max (0.0, xToTick (gx)));

        if (const auto hit = hitTestVelocityBar (*tr, gx, static_cast<double> (pos.y)))
        {
            const auto& n = tr->notes[*hit];
            if (! selectedIds_.contains (n.id))
                selectedIds_ = { n.id };
            dragKind_ = DragKind::VelocityBar;
            dragLeadNoteId_ = n.id;
            dragLeadVel_ = n.vel;
            dragOrigSelection_ = selectedIds_;
        }
        else
        {
            dragKind_ = DragKind::VelocityLine;
            velLineStartTick_ = t;
            velLineEndTick_ = t;
            velLineStartVal_ = vel;
            velLineEndVal_ = vel;
        }
        repaint();
        return;
    }

    if (! gridBounds_.contains (pos))
        return;

    const double gx = static_cast<double> (pos.x - gridBounds_.getX());
    const double gy = static_cast<double> (pos.y - gridBounds_.getY());
    const Tick rawTick = static_cast<Tick> (std::max (0.0, xToTick (gx)));
    const bool noSnap = e.mods.isAltDown();
    const SnapMode effSnap = noSnap ? SnapMode::Off : snapMode_;
    const int pitch = yToPitch (gy);

    if (! tr)
        return;

    bool leftEdge = false, rightEdge = false;
    const auto hit = hitTestNote (*tr, gx, gy, &leftEdge, &rightEdge);

    // Right-click on a note deletes it; right-click on empty grid opens the context menu.
    if (e.mods.isPopupMenu())
    {
        if (hit && ! e.mods.isShiftDown())
        {
            const Id delId = tr->notes[*hit].id;
            selectedIds_.erase (delId);
            ctx_.run ("delete_notes", { { "track", tr->id }, { "ids", Json::array ({ delId }) } });
            repaint();
        }
        else
        {
            showContextMenu (e.getScreenPosition());
        }
        return;
    }

    if (tool_ == RollTool::Erase)
    {
        dragKind_ = DragKind::EraseSweep;
        dragEraseIds_.clear();
        if (hit)
            dragEraseIds_.insert (tr->notes[*hit].id);
        repaint();
        return;
    }

    if (tool_ == RollTool::Split)
    {
        if (hit)
            splitNoteAt (tr->notes[*hit].id, rawTick, noSnap);
        return;
    }

    if (tool_ == RollTool::Draw)
    {
        const Tick snapped = snapTick (*p, rawTick, effSnap, pixelsPerQuarter_);
        const Tick unit = std::max<Tick> (1, gridTicksFor (*p, snapped, snapMode_ == SnapMode::Off ? SnapMode::Sixteenth : snapMode_, pixelsPerQuarter_));
        dragKind_ = DragKind::DrawNote;
        drawStartTick_ = snapped;
        drawEndTick_ = snapped + (defaultDrawDur_ > 0 ? defaultDrawDur_ : unit);
        drawPitch_ = pitch;
        previewPitch (tr, pitch, 96, 0);
        repaint();
        return;
    }

    // Select tool.
    if (hit)
    {
        const auto& n = tr->notes[*hit];
        const bool ctrl = e.mods.isCommandDown() || e.mods.isCtrlDown();
        if (ctrl && ! leftEdge && ! rightEdge)
        {
            // Ctrl-click toggles selection unless the user drags (which copies).
            dragOrigSelection_ = selectedIds_;
            if (! selectedIds_.contains (n.id))
                selectedIds_.insert (n.id);
            dragCopyMode_ = true;
        }
        else if (e.mods.isShiftDown() && ! leftEdge && ! rightEdge)
        {
            selectedIds_.insert (n.id);
        }
        else if (! selectedIds_.contains (n.id))
        {
            selectedIds_ = { n.id };
        }

        dragLeadNoteId_ = n.id;
        dragLeadNoteOrigPitch_ = n.pitch;
        dragAnchorTick_ = rawTick;
        dragAnchorPitch_ = pitch;
        dragOrigNotes_.clear();
        for (const auto& item : tr->notes)
            if (selectedIds_.contains (item.id))
                dragOrigNotes_.push_back (item);

        if (leftEdge)
            dragKind_ = DragKind::ResizeLeft;
        else if (rightEdge)
            dragKind_ = DragKind::ResizeRight;
        else
            dragKind_ = DragKind::MoveNotes;

        previewPitch (tr, n.pitch, n.vel, n.art);
        repaint();
    }
    else
    {
        const bool ctrl = e.mods.isCommandDown() || e.mods.isCtrlDown();
        if (! ctrl)
            selectedIds_.clear();
        dragOrigSelection_ = selectedIds_;
        dragKind_ = DragKind::Marquee;
        marqueeRect_ = { pos.x, pos.y, 0, 0 };
        repaint();
    }
}

void PianoRoll::mouseDrag (const juce::MouseEvent& e)
{
    const auto p = ctx_.shown();
    if (! p)
        return;
    const auto tr = focusTrack (p);
    const auto pos = e.getPosition();
    if (std::abs (pos.x - dragStartX_) >= 3 || std::abs (pos.y - dragStartY_) >= 3)
        dragMoved_ = true;

    const bool noSnap = e.mods.isAltDown();
    const SnapMode effSnap = noSnap ? SnapMode::Off : snapMode_;

    switch (dragKind_)
    {
        case DragKind::SplitVelLane:
            setVelocityLaneHeight (dragStartVelHeight_ + (dragStartY_ - pos.y));
            break;

        case DragKind::RulerSeek:
        {
            const double raw = std::max (0.0, xToTick (static_cast<double> (pos.x - rulerBounds_.getX())));
            ctx_.playback.seek (static_cast<Tick> (std::llround (raw)));
            repaint();
            break;
        }

        case DragKind::KeyPress:
        {
            const int pitch = yToPitch (static_cast<double> (pos.y - keysBounds_.getY()));
            if (pitch != pressedKey_)
            {
                pressedKey_ = pitch;
                previewPitch (tr, pitch, 100, 0);
                repaint (keysBounds_);
            }
            break;
        }

        case DragKind::VelocityBar:
        {
            const int val = velYToValue (static_cast<double> (pos.y));
            dragDeltaVel_ = val - dragLeadVel_;
            repaint (velBounds_);
            repaint (gridBounds_);
            break;
        }

        case DragKind::VelocityLine:
        {
            const double gx = static_cast<double> (pos.x - velBounds_.getX());
            velLineEndTick_ = static_cast<Tick> (std::max (0.0, xToTick (gx)));
            velLineEndVal_ = velYToValue (static_cast<double> (pos.y));
            repaint (velBounds_);
            break;
        }

        case DragKind::EraseSweep:
        {
            if (tr && gridBounds_.contains (pos))
            {
                const double gx = static_cast<double> (pos.x - gridBounds_.getX());
                const double gy = static_cast<double> (pos.y - gridBounds_.getY());
                if (const auto hit = hitTestNote (*tr, gx, gy))
                {
                    if (dragEraseIds_.insert (tr->notes[*hit].id).second)
                        repaint (gridBounds_);
                }
            }
            break;
        }

        case DragKind::DrawNote:
        {
            const double gx = static_cast<double> (pos.x - gridBounds_.getX());
            const Tick raw = static_cast<Tick> (std::max (0.0, xToTick (gx)));
            const Tick snapped = snapTick (*p, raw, effSnap, pixelsPerQuarter_);
            drawEndTick_ = snapped == drawStartTick_
                ? drawStartTick_ + std::max<Tick> (1, gridTicksFor (*p, drawStartTick_, snapMode_ == SnapMode::Off ? SnapMode::Sixteenth : snapMode_, pixelsPerQuarter_))
                : snapped;
            repaint (gridBounds_);
            break;
        }

        case DragKind::MoveNotes:
        {
            const double gx = static_cast<double> (pos.x - gridBounds_.getX());
            const double gy = static_cast<double> (pos.y - gridBounds_.getY());
            const Tick raw = static_cast<Tick> (std::max (0.0, xToTick (gx)));
            const Tick rawDt = raw - dragAnchorTick_;
            int dtPitch = yToPitch (gy) - dragAnchorPitch_;

            Tick dtTick = rawDt;
            if (! noSnap && effSnap != SnapMode::Off)
            {
                Tick leadOrigStart = dragAnchorTick_;
                for (const auto& n : dragOrigNotes_)
                    if (n.id == dragLeadNoteId_)
                        leadOrigStart = n.start;
                const Tick target = snapTick (*p, std::max<Tick> (0, leadOrigStart + rawDt), effSnap, pixelsPerQuarter_);
                dtTick = target - leadOrigStart;
            }

            if (e.mods.isShiftDown())
            {
                if (axisLock_ == AxisLock::None && (std::abs (pos.x - dragStartX_) > 4 || std::abs (pos.y - dragStartY_) > 4))
                    axisLock_ = std::abs (pos.x - dragStartX_) >= std::abs (pos.y - dragStartY_) ? AxisLock::Horizontal : AxisLock::Vertical;
                if (axisLock_ == AxisLock::Horizontal)
                    dtPitch = 0;
                else if (axisLock_ == AxisLock::Vertical)
                    dtTick = 0;
            }
            else
            {
                axisLock_ = AxisLock::None;
            }

            dragDeltaTick_ = dtTick;
            dragDeltaPitch_ = dtPitch;
            if (tr && dtPitch != 0)
                previewPitch (tr, dragLeadNoteOrigPitch_ + dtPitch, 100, 0);
            repaint (gridBounds_);
            break;
        }

        case DragKind::ResizeLeft:
        case DragKind::ResizeRight:
        {
            const double gx = static_cast<double> (pos.x - gridBounds_.getX());
            const Tick raw = static_cast<Tick> (std::max (0.0, xToTick (gx)));
            Tick dtTick = raw - dragAnchorTick_;
            if (! noSnap && effSnap != SnapMode::Off)
            {
                Tick anchorEdge = dragAnchorTick_;
                for (const auto& n : dragOrigNotes_)
                    if (n.id == dragLeadNoteId_)
                        anchorEdge = (dragKind_ == DragKind::ResizeLeft) ? n.start : n.end();
                const Tick snappedEdge = snapTick (*p, std::max<Tick> (0, anchorEdge + dtTick), effSnap, pixelsPerQuarter_);
                dtTick = snappedEdge - anchorEdge;
            }
            dragDeltaTick_ = dtTick;
            repaint (gridBounds_);
            break;
        }

        case DragKind::Marquee:
        {
            const int x0 = std::min (dragStartX_, pos.x);
            const int y0 = std::min (dragStartY_, pos.y);
            const int x1 = std::max (dragStartX_, pos.x);
            const int y1 = std::max (dragStartY_, pos.y);
            marqueeRect_ = { x0, y0, x1 - x0, y1 - y0 };
            if (tr)
            {
                const Tick t0 = static_cast<Tick> (std::max (0.0, xToTick (static_cast<double> (x0 - gridBounds_.getX()))));
                const Tick t1 = static_cast<Tick> (std::max (0.0, xToTick (static_cast<double> (x1 - gridBounds_.getX()))));
                const int pHi = yToPitch (static_cast<double> (y0 - gridBounds_.getY()));
                const int pLo = yToPitch (static_cast<double> (y1 - gridBounds_.getY()));
                selectedIds_ = dragOrigSelection_;
                for (const auto& n : tr->notes)
                {
                    if (n.start >= t1)
                        break;
                    if (n.end() >= t0 && static_cast<int> (n.pitch) >= pLo && static_cast<int> (n.pitch) <= pHi)
                        selectedIds_.insert (n.id);
                }
            }
            repaint (gridBounds_);
            break;
        }

        case DragKind::None:
            break;
    }
}

void PianoRoll::mouseUp (const juce::MouseEvent&)
{
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    const auto kind = dragKind_;
    dragKind_ = DragKind::None;
    pressedKey_ = -1;

    switch (kind)
    {
        case DragKind::EraseSweep:
            if (tr && ! dragEraseIds_.empty())
            {
                Json idArr = Json::array();
                for (Id id : dragEraseIds_)
                    idArr.push_back (id);
                ctx_.run ("delete_notes", { { "track", tr->id }, { "ids", std::move (idArr) } });
                for (Id id : dragEraseIds_)
                    selectedIds_.erase (id);
            }
            dragEraseIds_.clear();
            break;

        case DragKind::DrawNote:
            addNoteDirect (std::min (drawStartTick_, drawEndTick_),
                           std::max<Tick> (1, std::abs (drawEndTick_ - drawStartTick_)),
                           drawPitch_, 96, 0);
            break;

        case DragKind::MoveNotes:
            if (dragMoved_)
            {
                moveSelection (dragDeltaTick_, dragDeltaPitch_, dragCopyMode_);
            }
            else if (dragCopyMode_)
            {
                // Ctrl+Click without moving toggles the clicked note inside selection.
                selectedIds_ = dragOrigSelection_;
                if (selectedIds_.contains (dragLeadNoteId_))
                    selectedIds_.erase (dragLeadNoteId_);
                else
                    selectedIds_.insert (dragLeadNoteId_);
            }
            break;

        case DragKind::ResizeLeft:
            if (dragMoved_)
                resizeSelection (true, dragDeltaTick_, resizeMode_);
            break;

        case DragKind::ResizeRight:
            if (dragMoved_)
                resizeSelection (false, dragDeltaTick_, resizeMode_);
            break;

        case DragKind::VelocityBar:
            if (tr && dragDeltaVel_ != 0)
            {
                Json idArr = Json::array();
                for (Id id : dragOrigSelection_)
                    idArr.push_back (id);
                ctx_.run ("update_notes", {
                    { "track", tr->id }, { "ids", std::move (idArr) }, { "velocity_add", dragDeltaVel_ }
                });
            }
            break;

        case DragKind::VelocityLine:
            if (dragMoved_)
                applyVelocityRamp (velLineStartTick_, velLineStartVal_, velLineEndTick_, velLineEndVal_);
            break;

        default:
            break;
    }

    dragOrigNotes_.clear();
    dragDeltaTick_ = 0;
    dragDeltaPitch_ = 0;
    dragDeltaVel_ = 0;
    marqueeRect_ = {};
    dragCopyMode_ = false;
    repaint();
}

void PianoRoll::mouseDoubleClick (const juce::MouseEvent& e)
{
    const auto p = ctx_.shown();
    const auto tr = focusTrack (p);
    if (! p || ! tr)
        return;

    const auto pos = e.getPosition();
    if (keysBounds_.contains (pos))
    {
        const int pitch = yToPitch (static_cast<double> (pos.y - keysBounds_.getY()));
        selectPitchRow (pitch, e.mods.isCommandDown() || e.mods.isShiftDown());
        emitHint (juce::String::fromUTF8 ("已选中整行音符：") + juce::String::fromUTF8 (pitchName (pitch).c_str()));
        return;
    }

    if (gridBounds_.contains (pos) && tool_ == RollTool::Select)
    {
        const double gx = static_cast<double> (pos.x - gridBounds_.getX());
        const double gy = static_cast<double> (pos.y - gridBounds_.getY());
        if (! hitTestNote (*tr, gx, gy).has_value())
        {
            const Tick raw = static_cast<Tick> (std::max (0.0, xToTick (gx)));
            const SnapMode effSnap = e.mods.isAltDown() ? SnapMode::Off : snapMode_;
            const Tick start = snapTick (*p, raw, effSnap, pixelsPerQuarter_);
            const Tick dur = defaultDrawDur_ > 0
                ? defaultDrawDur_
                : std::max<Tick> (1, gridTicksFor (*p, start, snapMode_ == SnapMode::Off ? SnapMode::Sixteenth : snapMode_, pixelsPerQuarter_));
            const int pitch = yToPitch (gy);
            previewPitch (tr, pitch, 96, 0);
            addNoteDirect (start, dur, pitch, 96, 0);
        }
    }
}

void PianoRoll::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    const double dy = std::abs (wheel.deltaY) > 1e-6 ? wheel.deltaY : 0.0;
    const double dx = std::abs (wheel.deltaX) > 1e-6 ? wheel.deltaX : 0.0;

    if (e.mods.isCommandDown() || e.mods.isCtrlDown())
    {
        const double anchorX = std::max (0.0, static_cast<double> (e.x - gridBounds_.getX()));
        const double factor = std::pow (1.22, dy > 0 ? 1.0 : -1.0);
        zoomHorizontalAt (anchorX, factor);
        return;
    }
    if (e.mods.isAltDown())
    {
        zoomVertical (std::pow (1.16, dy > 0 ? 1.0 : -1.0));
        return;
    }
    if (e.mods.isShiftDown() || std::abs (dx) > std::abs (dy))
    {
        const double delta = (std::abs (dx) > std::abs (dy) ? -dx : -dy) * 160.0;
        const double nextScroll = std::max (0.0, scrollTicks_ + delta / std::max (1e-9, pixelsPerTick()));
        setHorizontalView (nextScroll, pixelsPerQuarter_, true);
        return;
    }
    setVerticalScrollY (scrollY_ - dy * 90.0);
}

// ---------------------------------------------------------------- keyboard handling
bool PianoRoll::keyPressed (const juce::KeyPress& key)
{
    if (dialog_ != nullptr && dialog_->isOpen())
        return false;
    if (auto* focused = juce::Component::getCurrentlyFocusedComponent())
        if (dynamic_cast<juce::TextEditor*> (focused) != nullptr)
            return false;

    const auto mods = key.getModifiers();
    const bool ctrl = mods.isCommandDown() || mods.isCtrlDown();
    const bool shift = mods.isShiftDown();
    const int code = key.getKeyCode();

    if (ctrl)
    {
        if (code == 'A' || code == 'a')
        {
            selectAllNotes();
            return true;
        }
        if (code == 'C' || code == 'c')
        {
            copySelectedNotes();
            return true;
        }
        if (code == 'X' || code == 'x')
        {
            cutSelectedNotes();
            return true;
        }
        if (code == 'V' || code == 'v')
        {
            pasteAtPlayhead();
            return true;
        }
        if (code == 'D' || code == 'd')
        {
            duplicateSelectedNotes();
            return true;
        }
        // Let Ctrl+Z/Y/N/O/S/I/E bubble cleanly to MainComponent.
        return false;
    }

    if (code == '1') { setTool (RollTool::Select); return true; }
    if (code == '2') { setTool (RollTool::Draw); return true; }
    if (code == '3') { setTool (RollTool::Erase); return true; }
    if (code == '4') { setTool (RollTool::Split); return true; }

    if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey)
    {
        // Consume Delete even with empty note selection so MainComponent never deletes the whole track.
        deleteSelectedNotes();
        return true;
    }
    if (code == juce::KeyPress::upKey)
    {
        nudgeSelection (shift ? 12 : 1, 0);
        return true;
    }
    if (code == juce::KeyPress::downKey)
    {
        nudgeSelection (shift ? -12 : -1, 0);
        return true;
    }
    if (code == juce::KeyPress::leftKey)
    {
        nudgeSelection (0, -1);
        return true;
    }
    if (code == juce::KeyPress::rightKey)
    {
        nudgeSelection (0, 1);
        return true;
    }

    return false;
}

// ---------------------------------------------------------------- menus & dialogs
void PianoRoll::showSnapMenu()
{
    juce::PopupMenu m;
    auto item = [&] (int id, SnapMode mode, const char* text)
    {
        m.addItem (id, juce::String::fromUTF8 (text), true, snapMode_ == mode);
    };
    item (1, SnapMode::Auto, "自动");
    item (2, SnapMode::Quarter, "1/4 拍");
    item (3, SnapMode::Eighth, "1/8 音符");
    item (4, SnapMode::Sixteenth, "1/16 音符");
    item (5, SnapMode::ThirtySecond, "1/32 音符");
    item (6, SnapMode::EighthTriplet, "1/8 三连音");
    item (7, SnapMode::SixteenthTriplet, "1/16 三连音");
    m.addSeparator();
    item (8, SnapMode::Off, "关闭（Alt 临时关闭）");

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (snapBtn_.get()),
                     [safe = juce::Component::SafePointer<PianoRoll> (this)] (int r)
                     {
                         if (safe == nullptr || r == 0)
                             return;
                         static constexpr SnapMode modes[] = {
                             SnapMode::Auto, SnapMode::Quarter, SnapMode::Eighth, SnapMode::Sixteenth,
                             SnapMode::ThirtySecond, SnapMode::EighthTriplet, SnapMode::SixteenthTriplet, SnapMode::Off
                         };
                         if (r >= 1 && r <= 8)
                             safe->setSnapMode (modes[r - 1]);
                     });
}

void PianoRoll::showQuantizeMenu()
{
    juce::PopupMenu m;
    m.addItem (1, juce::String::fromUTF8 ("量化 1/4（100%）"));
    m.addItem (2, juce::String::fromUTF8 ("量化 1/8（100%）"));
    m.addItem (3, juce::String::fromUTF8 ("量化 1/16（100%）"));
    m.addItem (4, juce::String::fromUTF8 ("量化 1/32（100%）"));
    m.addItem (5, juce::String::fromUTF8 ("量化 1/8 三连音"));
    m.addItem (6, juce::String::fromUTF8 ("量化 1/16 三连音"));
    m.addSeparator();
    m.addItem (7, juce::String::fromUTF8 ("量化 1/16 · 强度 75%"));
    m.addItem (8, juce::String::fromUTF8 ("量化 1/16 · 摇摆 18%"));
    m.addItem (9, juce::String::fromUTF8 ("量化 1/16 · 同时对齐结尾"));
    if (dialog_ != nullptr)
    {
        m.addSeparator();
        m.addItem (10, juce::String::fromUTF8 ("自定义量化参数…"));
    }

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (quantizeBtn_.get()),
                     [safe = juce::Component::SafePointer<PianoRoll> (this)] (int r)
                     {
                         if (safe == nullptr || r == 0)
                             return;
                         switch (r)
                         {
                             case 1: safe->applyQuantize ({ "1/4", 1.0, false, 0.0 }); break;
                             case 2: safe->applyQuantize ({ "1/8", 1.0, false, 0.0 }); break;
                             case 3: safe->applyQuantize ({ "1/16", 1.0, false, 0.0 }); break;
                             case 4: safe->applyQuantize ({ "1/32", 1.0, false, 0.0 }); break;
                             case 5: safe->applyQuantize ({ "1/8T", 1.0, false, 0.0 }); break;
                             case 6: safe->applyQuantize ({ "1/16T", 1.0, false, 0.0 }); break;
                             case 7: safe->applyQuantize ({ "1/16", 0.75, false, 0.0 }); break;
                             case 8: safe->applyQuantize ({ "1/16", 1.0, false, 0.18 }); break;
                             case 9: safe->applyQuantize ({ "1/16", 1.0, true, 0.0 }); break;
                             case 10: safe->showQuantizeDialog(); break;
                             default: break;
                         }
                     });
}

void PianoRoll::showQuantizeDialog()
{
    if (dialog_ == nullptr)
        return;
    const juce::String init = juce::String::fromUTF8 (lastQuantize_.grid.c_str())
        + " " + juce::String (static_cast<int> (std::llround (lastQuantize_.strength * 100.0)))
        + " " + (lastQuantize_.ends ? "1" : "0")
        + " " + juce::String (static_cast<int> (std::llround (lastQuantize_.swing * 100.0)));
    dialog_->showTextInput (juce::String::fromUTF8 ("量化（网格 强度% 结尾0/1 摇摆%）"), init,
                            [safe = juce::Component::SafePointer<PianoRoll> (this)] (const juce::String& text)
                            {
                                if (safe == nullptr)
                                    return;
                                juce::StringArray parts;
                                parts.addTokens (text.trim(), " ,", "");
                                if (parts.isEmpty())
                                    return;
                                QuantizeOptions q;
                                q.grid = parts[0].toStdString();
                                if (parts.size() >= 2) q.strength = std::clamp (parts[1].getDoubleValue() / 100.0, 0.0, 1.0);
                                if (parts.size() >= 3) q.ends = (parts[2].getIntValue() != 0);
                                if (parts.size() >= 4) q.swing = std::clamp (parts[3].getDoubleValue() / 100.0, 0.0, 0.5);
                                safe->applyQuantize (q);
                            });
}

void PianoRoll::showTransposeMenu()
{
    juce::PopupMenu m;
    m.addItem (1, juce::String::fromUTF8 ("+1 半音"));
    m.addItem (2, juce::String::fromUTF8 ("-1 半音"));
    m.addItem (3, juce::String::fromUTF8 ("+12 半音（上八度）"));
    m.addItem (4, juce::String::fromUTF8 ("-12 半音（下八度）"));
    m.addSeparator();
    m.addItem (5, juce::String::fromUTF8 ("调内上移 1 级"));
    m.addItem (6, juce::String::fromUTF8 ("调内下移 1 级"));
    m.addItem (7, juce::String::fromUTF8 ("调内上移 2 级"));
    m.addItem (8, juce::String::fromUTF8 ("调内下移 2 级"));

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (moreBtn_.get()),
                     [safe = juce::Component::SafePointer<PianoRoll> (this)] (int r)
                     {
                         if (safe == nullptr || r == 0)
                             return;
                         switch (r)
                         {
                             case 1: safe->transposeSelectionSemitones (1); break;
                             case 2: safe->transposeSelectionSemitones (-1); break;
                             case 3: safe->transposeSelectionSemitones (12); break;
                             case 4: safe->transposeSelectionSemitones (-12); break;
                             case 5: safe->transposeSelectionDiatonic (1); break;
                             case 6: safe->transposeSelectionDiatonic (-1); break;
                             case 7: safe->transposeSelectionDiatonic (2); break;
                             case 8: safe->transposeSelectionDiatonic (-2); break;
                             default: break;
                         }
                     });
}

void PianoRoll::showVelocityMenu()
{
    juce::PopupMenu m;
    m.addItem (1, juce::String::fromUTF8 ("设定为 112（ff）"));
    m.addItem (2, juce::String::fromUTF8 ("设定为 96（f）"));
    m.addItem (3, juce::String::fromUTF8 ("设定为 72（mp）"));
    m.addItem (4, juce::String::fromUTF8 ("设定为 48（p）"));
    m.addSeparator();
    m.addItem (5, juce::String::fromUTF8 ("缩放 120%"));
    m.addItem (6, juce::String::fromUTF8 ("缩放 80%"));
    m.addSeparator();
    m.addItem (7, juce::String::fromUTF8 ("随机微调（±8）"));
    m.addItem (8, juce::String::fromUTF8 ("随机明显（±18）"));

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (moreBtn_.get()),
                     [safe = juce::Component::SafePointer<PianoRoll> (this)] (int r)
                     {
                         if (safe == nullptr || r == 0)
                             return;
                         switch (r)
                         {
                             case 1: safe->setSelectionVelocity (112); break;
                             case 2: safe->setSelectionVelocity (96); break;
                             case 3: safe->setSelectionVelocity (72); break;
                             case 4: safe->setSelectionVelocity (48); break;
                             case 5: safe->scaleSelectionVelocity (1.2); break;
                             case 6: safe->scaleSelectionVelocity (0.8); break;
                             case 7: safe->randomizeSelectionVelocity (8, 7); break;
                             case 8: safe->randomizeSelectionVelocity (18, 19); break;
                             default: break;
                         }
                     });
}

void PianoRoll::showArticulationMenu()
{
    const auto tr = focusTrack (ctx_.shown());
    if (! tr)
        return;
    juce::PopupMenu m;
    for (std::size_t i = 0; i < tr->arts.size(); ++i)
    {
        const auto name = tr->arts[i].name.empty()
            ? (juce::String::fromUTF8 ("技法 ") + juce::String (static_cast<int> (i)))
            : juce::String::fromUTF8 (tr->arts[i].name.c_str());
        m.addItem (static_cast<int> (i + 1), name);
    }
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (moreBtn_.get()),
                     [safe = juce::Component::SafePointer<PianoRoll> (this)] (int r)
                     {
                         if (safe != nullptr && r >= 1)
                             safe->setSelectionArticulation (static_cast<std::size_t> (r - 1));
                     });
}

void PianoRoll::showMoreMenu()
{
    juce::PopupMenu m;
    m.addItem (1, juce::String::fromUTF8 ("移调…"));
    m.addItem (2, juce::String::fromUTF8 ("力度…"));
    m.addItem (3, juce::String::fromUTF8 ("修改技法…"));
    m.addSeparator();
    m.addItem (4, juce::String::fromUTF8 ("连奏（延长至下一音）"));
    m.addItem (5, juce::String::fromUTF8 ("反向选择"));
    m.addItem (6, juce::String::fromUTF8 ("全选\tCtrl+A"));
    m.addSeparator();
    m.addItem (7, juce::String::fromUTF8 ("和弦识别显示"), true, showChords_);

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (moreBtn_.get()),
                     [safe = juce::Component::SafePointer<PianoRoll> (this)] (int r)
                     {
                         if (safe == nullptr || r == 0)
                             return;
                         switch (r)
                         {
                             case 1: safe->showTransposeMenu(); break;
                             case 2: safe->showVelocityMenu(); break;
                             case 3: safe->showArticulationMenu(); break;
                             case 4: safe->applyLegato(); break;
                             case 5: safe->invertSelection(); break;
                             case 6: safe->selectAllNotes(); break;
                             case 7: safe->setShowChords (! safe->showChords()); break;
                             default: break;
                         }
                     });
}

void PianoRoll::showContextMenu (juce::Point<int> screenPos)
{
    const auto tr = focusTrack (ctx_.shown());
    juce::PopupMenu m;

    juce::PopupMenu quantSub;
    quantSub.addItem (101, juce::String::fromUTF8 ("1/4 拍"));
    quantSub.addItem (102, juce::String::fromUTF8 ("1/8 音符"));
    quantSub.addItem (103, juce::String::fromUTF8 ("1/16 音符"));
    quantSub.addItem (104, juce::String::fromUTF8 ("1/32 音符"));
    quantSub.addItem (105, juce::String::fromUTF8 ("1/8 三连音"));
    quantSub.addItem (106, juce::String::fromUTF8 ("1/16 三连音"));
    quantSub.addItem (107, juce::String::fromUTF8 ("1/16 · 强度 75%"));
    quantSub.addItem (108, juce::String::fromUTF8 ("1/16 · 摇摆 18%"));
    quantSub.addItem (109, juce::String::fromUTF8 ("1/16 · 对齐结尾"));
    m.addSubMenu (juce::String::fromUTF8 ("量化"), quantSub);

    juce::PopupMenu trSub;
    trSub.addItem (201, juce::String::fromUTF8 ("+1 半音"));
    trSub.addItem (202, juce::String::fromUTF8 ("-1 半音"));
    trSub.addItem (203, juce::String::fromUTF8 ("+12 半音"));
    trSub.addItem (204, juce::String::fromUTF8 ("-12 半音"));
    trSub.addSeparator();
    trSub.addItem (205, juce::String::fromUTF8 ("调内上移 1 级"));
    trSub.addItem (206, juce::String::fromUTF8 ("调内下移 1 级"));
    m.addSubMenu (juce::String::fromUTF8 ("移调"), trSub);

    juce::PopupMenu velSub;
    velSub.addItem (301, juce::String::fromUTF8 ("设定为 112（ff）"));
    velSub.addItem (302, juce::String::fromUTF8 ("设定为 96（f）"));
    velSub.addItem (303, juce::String::fromUTF8 ("设定为 64（mf）"));
    velSub.addItem (304, juce::String::fromUTF8 ("设定为 40（p）"));
    velSub.addSeparator();
    velSub.addItem (305, juce::String::fromUTF8 ("缩放 120%"));
    velSub.addItem (306, juce::String::fromUTF8 ("缩放 80%"));
    velSub.addSeparator();
    velSub.addItem (307, juce::String::fromUTF8 ("随机微调（±10）"));
    m.addSubMenu (juce::String::fromUTF8 ("力度"), velSub);

    if (tr)
    {
        juce::PopupMenu artSub;
        for (std::size_t i = 0; i < tr->arts.size(); ++i)
        {
            const auto name = tr->arts[i].name.empty()
                ? (juce::String::fromUTF8 ("技法 ") + juce::String (static_cast<int> (i)))
                : juce::String::fromUTF8 (tr->arts[i].name.c_str());
            artSub.addItem (400 + static_cast<int> (i), name);
        }
        m.addSubMenu (juce::String::fromUTF8 ("改技法"), artSub);
    }

    m.addSeparator();
    m.addItem (501, juce::String::fromUTF8 ("连奏（延长到下一音）"));
    m.addItem (502, juce::String::fromUTF8 ("粘贴到播放头\tCtrl+V"), ! clipboard_.empty());
    m.addItem (503, juce::String::fromUTF8 ("重复\tCtrl+D"), ! selectedIds_.empty());
    m.addItem (504, juce::String::fromUTF8 ("删除所选\tDelete"), ! selectedIds_.empty());
    m.addSeparator();
    m.addItem (601, juce::String::fromUTF8 ("反向选择"));
    m.addItem (602, juce::String::fromUTF8 ("全选\tCtrl+A"));
    m.addItem (603, juce::String::fromUTF8 ("和弦识别显示"), true, showChords_);

    m.showMenuAsync (juce::PopupMenu::Options().withTargetScreenArea ({ screenPos.x, screenPos.y, 1, 1 }),
                     [safe = juce::Component::SafePointer<PianoRoll> (this)] (int r)
                     {
                         if (safe == nullptr || r == 0)
                             return;
                         if (r == 101) safe->applyQuantize ({ "1/4", 1.0, false, 0.0 });
                         else if (r == 102) safe->applyQuantize ({ "1/8", 1.0, false, 0.0 });
                         else if (r == 103) safe->applyQuantize ({ "1/16", 1.0, false, 0.0 });
                         else if (r == 104) safe->applyQuantize ({ "1/32", 1.0, false, 0.0 });
                         else if (r == 105) safe->applyQuantize ({ "1/8T", 1.0, false, 0.0 });
                         else if (r == 106) safe->applyQuantize ({ "1/16T", 1.0, false, 0.0 });
                         else if (r == 107) safe->applyQuantize ({ "1/16", 0.75, false, 0.0 });
                         else if (r == 108) safe->applyQuantize ({ "1/16", 1.0, false, 0.18 });
                         else if (r == 109) safe->applyQuantize ({ "1/16", 1.0, true, 0.0 });
                         else if (r == 201) safe->transposeSelectionSemitones (1);
                         else if (r == 202) safe->transposeSelectionSemitones (-1);
                         else if (r == 203) safe->transposeSelectionSemitones (12);
                         else if (r == 204) safe->transposeSelectionSemitones (-12);
                         else if (r == 205) safe->transposeSelectionDiatonic (1);
                         else if (r == 206) safe->transposeSelectionDiatonic (-1);
                         else if (r == 301) safe->setSelectionVelocity (112);
                         else if (r == 302) safe->setSelectionVelocity (96);
                         else if (r == 303) safe->setSelectionVelocity (64);
                         else if (r == 304) safe->setSelectionVelocity (40);
                         else if (r == 305) safe->scaleSelectionVelocity (1.2);
                         else if (r == 306) safe->scaleSelectionVelocity (0.8);
                         else if (r == 307) safe->randomizeSelectionVelocity (10, 13);
                         else if (r >= 400 && r < 500) safe->setSelectionArticulation (static_cast<std::size_t> (r - 400));
                         else if (r == 501) safe->applyLegato();
                         else if (r == 502) safe->pasteAtPlayhead();
                         else if (r == 503) safe->duplicateSelectedNotes();
                         else if (r == 504) safe->deleteSelectedNotes();
                         else if (r == 601) safe->invertSelection();
                         else if (r == 602) safe->selectAllNotes();
                         else if (r == 603) safe->setShowChords (! safe->showChords());
                     });
}

void PianoRoll::emitHint (const juce::String& text)
{
    if (onHint)
        onHint (text);
}

} // namespace bl::ui
