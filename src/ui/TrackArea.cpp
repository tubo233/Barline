#include "TrackArea.h"
#include "Theme.h"
#include "core/TimeMap.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

namespace bl::ui
{

namespace
{

constexpr float kGainMinDb = -60.0f;
constexpr float kGainMaxDb = 12.0f;

float gainDbToNorm (float db)
{
    const float clamped = std::clamp (db, kGainMinDb, kGainMaxDb);
    // Keep 0 dB comfortably around 0.80 so fine adjustments near unity feel natural.
    if (clamped <= 0.0f)
        return 0.80f * std::pow ((clamped - kGainMinDb) / (-kGainMinDb), 2.0f);
    return 0.80f + 0.20f * (clamped / kGainMaxDb);
}

float normToGainDb (float norm)
{
    const float n = std::clamp (norm, 0.0f, 1.0f);
    if (n <= 0.80f)
        return kGainMinDb + std::sqrt (n / 0.80f) * (-kGainMinDb);
    return (n - 0.80f) / 0.20f * kGainMaxDb;
}

std::uint64_t hashCombine (std::uint64_t h, std::uint64_t v)
{
    return h ^ (v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2));
}

bool notePresentInMain (const Track& mainTrack, const Note& n)
{
    const auto& notes = mainTrack.notes;
    const auto it = std::lower_bound (notes.begin(), notes.end(), n.start,
                                      [] (const Note& a, Tick s) { return a.start < s; });
    for (auto p = it; p != notes.end() && p->start == n.start; ++p)
        if (p->dur == n.dur && p->pitch == n.pitch && p->vel == n.vel && p->art == n.art)
            return true;
    return false;
}

// Fast pseudo-waveform envelope per column when real audio TrackPeaks are unavailable.
float envelopeFactorForFamily (Family f, double dtSec, double durSec, bool drum)
{
    if (drum || f == Family::Drums)
        return static_cast<float> (std::exp (-dtSec * 12.0));
    if (f == Family::Plucked || f == Family::Guitar)
    {
        const double decay = std::exp (-dtSec / std::max (0.09, durSec * 0.65 + 0.05));
        const double ripple = 0.86 + 0.14 * std::sin (dtSec * 39.0);
        return static_cast<float> (decay * ripple);
    }
    if (f == Family::Keys || f == Family::Bass)
    {
        if (dtSec <= durSec)
            return static_cast<float> ((0.30 + 0.70 * std::exp (-dtSec * 1.45)) * (0.90 + 0.10 * std::sin (dtSec * 29.0)));
        return static_cast<float> (0.28 * std::exp (-(dtSec - durSec) * 6.5));
    }
    if (dtSec <= durSec)
    {
        const double attack = std::min (1.0, dtSec / 0.045);
        const double body = 0.78 + 0.22 * std::sin (dtSec * 7.0);
        return static_cast<float> (attack * body);
    }
    return static_cast<float> (0.65 * std::exp (-(dtSec - durSec) * 8.0));
}

} // namespace

TrackArea::TrackArea (AppContext& ctx, TimelineView& timeline)
    : ctx_ (ctx), timeline_ (timeline)
{
    setTitle (juce::String::fromUTF8 ("轨道区"));
    setOpaque (true);
    vScroll_.setAutoHide (true);
    vScroll_.addListener (this);
    addAndMakeVisible (vScroll_);
}

TrackArea::~TrackArea()
{
    vScroll_.removeListener (this);
}

void TrackArea::invalidateAllCaches()
{
    laneCaches_.clear();
    headerCaches_.clear();
    soundNameCache_.clear();
    repaint();
}

void TrackArea::invalidateTrackCache (Id trackId)
{
    laneCaches_.erase (trackId);
    headerCaches_.erase (trackId);
    soundNameCache_.erase (trackId);
    repaint();
}

void TrackArea::refreshLayout()
{
    updateScrollBar();
    repaint();
}

void TrackArea::beginZoomFastPath()
{
    zoomFastPath_ = true;
}

void TrackArea::endZoomFastPath()
{
    if (! zoomFastPath_)
        return;
    zoomFastPath_ = false;
    repaint();
}

void TrackArea::triggerAgentGlow (const std::vector<Id>& trackIds, double nowSeconds)
{
    for (Id id : trackIds)
        agentGlowUntil_[id] = nowSeconds + 3.0;
    lastAnimNow_ = nowSeconds;
    repaint();
}

bool TrackArea::tickAnimations (double nowSeconds)
{
    lastAnimNow_ = nowSeconds;
    bool active = false;
    for (auto it = agentGlowUntil_.begin(); it != agentGlowUntil_.end();)
    {
        if (nowSeconds >= it->second)
        {
            it = agentGlowUntil_.erase (it);
            repaint();
        }
        else
        {
            active = true;
            ++it;
        }
    }
    if (active)
        repaint();
    return active;
}

void TrackArea::updatePlayhead (double playheadTick, bool forceRepaint)
{
    const auto p = ctx_.shown();
    const bool playing = ctx_.playback.playing();
    const double oldX = static_cast<double> (theme::size::laneHeader) + timeline_.tickToX (playheadTick_);
    playheadTick_ = std::max (0.0, playheadTick);
    const double newX = static_cast<double> (theme::size::laneHeader) + timeline_.tickToX (playheadTick_);

    forceRepaint = forceRepaint || playing != lastPlaying_;
    bool anyMeterChanged = forceRepaint;
    lastPlaying_ = playing;

    if (p)
    {
        const auto& rows = timeline_.layoutFor (*p);
        const int scrollY = timeline_.verticalScrollY();
        const int viewH = getHeight();
        for (const auto& row : rows)
        {
            const int drawY = row.y - scrollY;
            const bool visible = drawY + row.height >= 0 && drawY < viewH;
            const auto lv = ctx_.playback.readLevels (row.trackId);
            auto& ms = meters_[row.trackId];
            const float peak = std::clamp (std::max (lv.left, lv.right), 0.0f, 1.25f);
            const float nextSmooth = peak >= ms.smoothed ? peak : (ms.smoothed * 0.80f);
            const float clampedSmooth = nextSmooth < 0.008f ? 0.0f : nextSmooth;
            const bool prevSounding = ms.sounding;
            const float prevSmooth = ms.smoothed;
            ms.level = peak;
            ms.smoothed = clampedSmooth;
            ms.sounding = lv.sounding && playing;

            if (visible && (ms.sounding != prevSounding || std::abs (ms.smoothed - prevSmooth) > 0.015f))
            {
                anyMeterChanged = true;
                if (ms.sounding != prevSounding)
                    repaint (0, drawY, getWidth(), row.height);
                else
                    repaint (theme::size::laneHeader - 16, drawY, 16, row.height);
            }
        }
    }

    if (forceRepaint)
    {
        repaint();
        return;
    }

    if (std::abs (newX - oldX) >= 0.25)
    {
        // Only repaint the strip between old and new playhead positions plus sounding lane updates.
        const int x0 = std::max (theme::size::laneHeader, static_cast<int> (std::floor (std::min (oldX, newX))) - 4);
        const int x1 = std::min (getWidth(), static_cast<int> (std::ceil (std::max (oldX, newX))) + 4);
        if (x1 > x0)
            repaint (x0, 0, x1 - x0, getHeight());
        // If playing and sounding notes may change, repaint visible lane strips that are currently sounding.
        if (playing && p)
        {
            const auto& rows = timeline_.layoutFor (*p);
            const int scrollY = timeline_.verticalScrollY();
            for (const auto& row : rows)
            {
                const int drawY = row.y - scrollY;
                if (drawY + row.height < 0 || drawY >= getHeight())
                    continue;
                if (const auto it = meters_.find (row.trackId); it != meters_.end() && it->second.sounding)
                    repaint (theme::size::laneHeader, drawY, getWidth() - theme::size::laneHeader, row.height);
            }
        }
    }
    else if (anyMeterChanged)
    {
        repaint (0, 0, theme::size::laneHeader, getHeight());
    }
}

std::optional<Id> TrackArea::hitTestTrackAt (int localY) const
{
    const auto p = ctx_.shown();
    if (! p)
        return std::nullopt;
    return timeline_.hitTestTrack (*p, localY + timeline_.verticalScrollY());
}

juce::Rectangle<int> TrackArea::laneViewport() const
{
    const int sbW = vScroll_.isVisible() ? vScroll_.getWidth() : 0;
    return juce::Rectangle<int> (theme::size::laneHeader, 0,
                                 std::max (0, getWidth() - theme::size::laneHeader - sbW),
                                 getHeight());
}

void TrackArea::updateScrollBar()
{
    const auto p = ctx_.shown();
    const int total = p ? timeline_.totalLaneHeight (*p) : 0;
    const int viewH = std::max (1, getHeight());
    const bool need = total > viewH;
    vScroll_.setVisible (need);
    vScroll_.setRangeLimits (0.0, static_cast<double> (std::max (total, viewH)));
    vScroll_.setCurrentRange (static_cast<double> (timeline_.verticalScrollY()), static_cast<double> (viewH),
                              juce::dontSendNotification);
    const int sbW = 8;
    vScroll_.setBounds (getWidth() - sbW, 0, sbW, getHeight());
    timeline_.setViewportSize (std::max (1, getWidth() - theme::size::laneHeader - (need ? sbW : 0)), viewH);
}

void TrackArea::scrollBarMoved (juce::ScrollBar*, double newRangeStart)
{
    if (const auto p = ctx_.shown())
    {
        timeline_.setVerticalScrollY (static_cast<int> (std::llround (newRangeStart)), *p);
        repaint();
    }
}

void TrackArea::resized()
{
    updateScrollBar();
}

std::uint64_t TrackArea::computeTimeSigHash (const Project& p) const
{
    std::uint64_t h = static_cast<std::uint64_t> (p.ppq);
    for (const auto& s : p.timeSigs)
    {
        h = hashCombine (h, static_cast<std::uint64_t> (s.tick));
        h = hashCombine (h, static_cast<std::uint64_t> (s.num * 64 + s.den));
    }
    for (const auto& t : p.tempos)
    {
        h = hashCombine (h, static_cast<std::uint64_t> (t.tick));
        h = hashCombine (h, static_cast<std::uint64_t> (std::llround (t.bpm * 100.0)));
    }
    return h;
}

float TrackArea::trackDisplayedGainDb (const Track& t) const
{
    if (const auto it = gainPreviews_.find (t.id); it != gainPreviews_.end())
        return it->second;
    return t.mix.gainDb;
}

bool TrackArea::trackMutedBySolo (const Project&, const Track& t, bool anySolo) const
{
    return t.mix.mute || (anySolo && ! t.mix.solo);
}

juce::String TrackArea::displaySoundName (const TrackPtr& t) const
{
    if (! t)
        return {};
    if (const auto it = soundNameCache_.find (t->id); it != soundNameCache_.end() && it->second.first == t)
        return it->second.second;

    juce::String name;
    if (t->arts.empty() || t->arts[0].sound.empty())
        name = juce::String::fromUTF8 (familyName (t->family));
    else if (ctx_.app != nullptr)
        name = juce::String::fromUTF8 (ctx_.soundName (t->arts[0].sound).c_str());
    else
        name = theme::fallbackGmName (juce::String::fromUTF8 (t->arts[0].sound.library.c_str()),
                                      juce::String::fromUTF8 (t->arts[0].sound.preset.c_str()));
    soundNameCache_[t->id] = { t, name };
    return name;
}

TrackArea::HeaderParts TrackArea::computeHeaderParts (const LaneRow& row, int drawY) const
{
    HeaderParts parts;
    const int hw = theme::size::laneHeader;
    const int h = row.height;
    parts.row = { 0, drawY, hw, h };
    parts.meter = { hw - 10, drawY + 2, 6, std::max (8, h - 4) };
    parts.resizeEdge = { 0, drawY + h - 4, hw, 4 };

    if (h >= 52)
    {
        const int blockH = h >= 80 ? 64 : 48;
        const int topY = drawY + std::max (4, (h - blockH) / 2);
        parts.nameRect = { 13, topY, hw - 30, 20 };
        parts.infoLeftRect = { 13, topY + 21, 146, 15 };
        parts.infoRightRect = { hw - 88, topY + 21, 70, 15 };
        const int ctrlY = h >= 76 ? (drawY + h - 24) : (topY + 37);
        const int btnH = h >= 76 ? 18 : 13;
        parts.muteBtn = { 13, ctrlY, 22, btnH };
        parts.soloBtn = { 39, ctrlY, 22, btnH };
        parts.volBar = { 69, ctrlY, hw - 88, btnH };
    }
    else
    {
        const int btnH = std::clamp (h - 10, 14, 18);
        const int ctrlY = drawY + (h - btnH) / 2;
        parts.nameRect = { 12, drawY, 114, h };
        parts.muteBtn = { 128, ctrlY, 18, btnH };
        parts.soloBtn = { 149, ctrlY, 18, btnH };
        parts.volBar = { 173, ctrlY, 60, btnH };
    }
    return parts;
}

void TrackArea::ensureLaneCache (LaneCacheEntry& entry, const Project& p, const TrackPtr& track, int trackIdx,
                                 int logicalW, int logicalH, double scale, bool showDraft, const TrackPtr& mainTrack)
{
    const auto peaks = ctx_.peaks (p, track);
    const std::uint64_t tsHash = computeTimeSigHash (p);
    const bool sizeSame = entry.logicalW == logicalW && entry.logicalH == logicalH && std::abs (entry.scale - scale) < 0.01;
    const bool contentSame = entry.track == track && entry.peaks == peaks && entry.timeSigHash == tsHash
        && entry.showDraft == showDraft && entry.diffMainTrack == mainTrack;
    const bool viewSame = std::abs (entry.scrollTicks - timeline_.scrollTicks()) < 1e-4
        && std::abs (entry.pixelsPerQuarter - timeline_.pixelsPerQuarter()) < 1e-4;

    if (entry.image.isValid() && sizeSame && contentSame && viewSame)
        return;

    // During active zoom drag, stretch the cached bitmap instead of rasterizing on every wheel tick.
    if (zoomFastPath_ && entry.image.isValid() && contentSame && entry.logicalH == logicalH)
        return;

    const int pw = std::max (1, static_cast<int> (std::ceil (logicalW * scale)));
    const int ph = std::max (1, static_cast<int> (std::ceil (logicalH * scale)));
    if (entry.image.getWidth() != pw || entry.image.getHeight() != ph || entry.image.getFormat() != juce::Image::RGB)
    {
        entry.image = juce::Image (juce::Image::RGB, pw, ph, false);
        entry.dimImage = juce::Image (juce::Image::RGB, pw, ph, false);
    }

    {
        juce::Graphics ig (entry.image);
        ig.addTransform (juce::AffineTransform::scale (static_cast<float> (scale)));
        paintLaneContent (ig, p, track, trackIdx, logicalW, logicalH, scale, showDraft, mainTrack);
    }

    // Pre-bake the unplayed dimmed RGB twin once per cache rebuild so playback does zero per-frame alpha blending.
    entry.dimImage = entry.image.createCopy();
    {
        juce::Graphics dg (entry.dimImage);
        dg.setColour (theme::col::unplayedVeil);
        dg.fillRect (entry.dimImage.getBounds());
    }

    entry.track = track;
    entry.diffMainTrack = mainTrack;
    entry.peaks = peaks;
    entry.scrollTicks = timeline_.scrollTicks();
    entry.pixelsPerQuarter = timeline_.pixelsPerQuarter();
    entry.scale = scale;
    entry.logicalW = logicalW;
    entry.logicalH = logicalH;
    entry.showDraft = showDraft;
    entry.timeSigHash = tsHash;
}

void TrackArea::paintLaneContent (juce::Graphics& g, const Project& p, const TrackPtr& track, int trackIdx,
                                  int logicalW, int logicalH, double scale, bool showDraft, const TrackPtr& mainTrack)
{
    const float px = theme::pixelThickness (scale);
    const float fw = static_cast<float> (logicalW);
    const float fh = static_cast<float> (logicalH);
    const float midY = fh * 0.5f;
    const auto baseCol = theme::track (trackColor (p, trackIdx));

    // Alternating lane base background.
    g.fillAll ((trackIdx & 1) == 0 ? theme::col::laneA : theme::col::laneB);

    const TimeMap& tm = timeline_.timeMapFor (p);
    const double visStart = std::max (0.0, timeline_.xToTick (0.0));
    const double visEnd = std::max (visStart + 1.0, timeline_.xToTick (static_cast<double> (logicalW)));
    const double ppt = timeline_.pixelsPerTick();
    const auto& idx = timeline_.noteIndexFor (p, track);

    // Clips (clustered active bars) with faint track tint and crisp top accent line.
    const bool expanded = logicalH >= 80;
    for (const auto& [c0, c1] : idx.clipSpans)
    {
        if (static_cast<double> (c1) <= visStart || static_cast<double> (c0) >= visEnd)
            continue;
        const float x0 = std::max (0.0f, static_cast<float> (timeline_.tickToX (static_cast<double> (c0))));
        const float x1 = std::min (fw, static_cast<float> (timeline_.tickToX (static_cast<double> (c1))));
        if (x1 <= x0)
            continue;
        g.setColour (baseCol.withAlpha (expanded ? 0.09f : 0.065f));
        g.fillRect (x0, 0.0f, x1 - x0, fh);
        g.setColour (baseCol.withAlpha (expanded ? 0.72f : 0.52f));
        g.fillRect (x0, 0.0f, x1 - x0, expanded ? 1.8f : 1.1f);
        g.setColour (baseCol.withAlpha (0.20f));
        g.fillRect (theme::snapEdge (x0, scale), 0.0f, px, fh);
        g.fillRect (theme::snapEdge (x1, scale), 0.0f, px, fh);
    }

    // Bar / beat / subdivision gridlines snapped to physical pixels.
    const int firstBar = std::max (1, tm.barAt (static_cast<Tick> (visStart)));
    const int lastBar = std::max (firstBar, tm.barAt (static_cast<Tick> (visEnd)) + 1);
    const double avgBarPx = std::max (1.0, static_cast<double> (tm.barLength (firstBar)) * ppt);
    const bool drawBeats = avgBarPx >= 36.0;
    const bool drawSub = avgBarPx >= 180.0;

    for (int bar = firstBar; bar <= lastBar; ++bar)
    {
        const Tick bTick = tm.barStart (bar);
        const float bx = theme::snapEdge (timeline_.tickToX (static_cast<double> (bTick)), scale);
        if (bx >= 0.0f && bx <= fw)
        {
            g.setColour (theme::col::gridBar);
            g.fillRect (bx, 0.0f, px, fh);
        }
        if (drawBeats)
        {
            const Tick bLen = tm.barLength (bar);
            const Tick beatStep = std::max<Tick> (1, tm.beatTicks (bar));
            for (Tick bt = bTick + beatStep; bt < bTick + bLen; bt += beatStep)
            {
                const float tx = theme::snapEdge (timeline_.tickToX (static_cast<double> (bt)), scale);
                if (tx >= 0.0f && tx <= fw)
                {
                    g.setColour (theme::col::gridBeat);
                    g.fillRect (tx, 0.0f, px, fh);
                }
            }
            if (drawSub)
            {
                const Tick subStep = std::max<Tick> (1, beatStep / 2);
                g.setColour (theme::col::gridSub);
                for (Tick st = bTick + subStep; st < bTick + bLen; st += beatStep)
                {
                    const float sx = theme::snapEdge (timeline_.tickToX (static_cast<double> (st)), scale);
                    if (sx >= 0.0f && sx <= fw)
                        g.fillRect (sx, 0.0f, px, fh);
                }
            }
        }
    }

    // Symmetric waveform behind notes (real TrackPeaks when present, velocity envelope fallback otherwise).
    const auto realPeaks = ctx_.peaks (p, track);
    const float maxWaveHalf = fh * (expanded ? 0.38f : 0.40f);
    if (realPeaks && ! realPeaks->peaks.empty() && realPeaks->reference > 1e-6f)
    {
        const double invRef = 1.0 / static_cast<double> (realPeaks->reference);
        g.setColour (baseCol.withAlpha (0.21f));
        const int maxCol = logicalW;
        for (int col = 0; col < maxCol; ++col)
        {
            const double t0 = tm.tickToSeconds (std::max (0.0, timeline_.xToTick (static_cast<double> (col))));
            const double t1 = tm.tickToSeconds (std::max (0.0, timeline_.xToTick (static_cast<double> (col + 1))));
            const int i0 = std::clamp (static_cast<int> (t0 * TrackPeaks::kColumnsPerSecond),
                                       0, static_cast<int> (realPeaks->peaks.size()) - 1);
            const int i1 = std::clamp (static_cast<int> (t1 * TrackPeaks::kColumnsPerSecond),
                                       i0, static_cast<int> (realPeaks->peaks.size()) - 1);
            float peak = 0.0f;
            for (int i = i0; i <= i1; ++i)
                peak = std::max (peak, realPeaks->peaks[static_cast<std::size_t> (i)]);
            const float norm = std::clamp (static_cast<float> (peak * invRef), 0.0f, 1.0f);
            if (norm > 0.015f)
            {
                const float half = std::max (1.0f, norm * maxWaveHalf);
                g.fillRect (static_cast<float> (col), midY - half, 1.0f, half * 2.0f);
            }
        }
    }
    else if (! track->notes.empty())
    {
        const double lookbackSec = track->drum ? 0.4 : 1.6;
        const double visStartSec = tm.tickToSeconds (visStart);
        const Tick envFromTick = static_cast<Tick> (std::max (0.0, tm.secondsToTick (std::max (0.0, visStartSec - lookbackSec))));
        const auto [efirst, elast] = idx.candidateRange (envFromTick, static_cast<Tick> (visEnd) + 1);
        const int numCols = std::max (1, logicalW);
        std::vector<float> colAmp (static_cast<std::size_t> (numCols), 0.0f);
        const double tailPadSec = (track->drum || track->family == Family::Drums) ? 0.28 : 0.45;
        const double visEndSec = tm.tickToSeconds (visEnd);

        for (std::size_t i = efirst; i < elast; ++i)
        {
            const auto& n = track->notes[i];
            const double ns = tm.tickToSeconds (static_cast<double> (n.start));
            const double ne = tm.tickToSeconds (static_cast<double> (n.end()));
            if (ne + tailPadSec < visStartSec || ns > visEndSec)
                continue;
            const double durSec = std::max (0.02, ne - ns);
            const double endSec = ne + tailPadSec;
            const int c0 = std::clamp (static_cast<int> (std::floor (timeline_.tickToX (static_cast<double> (n.start)))), 0, numCols - 1);
            const int c1 = std::clamp (static_cast<int> (std::ceil (timeline_.tickToX (tm.secondsToTick (endSec)))), c0, numCols - 1);
            const float vel = static_cast<float> (n.vel) / 127.0f;
            for (int c = c0; c <= c1; ++c)
            {
                const double colSec = tm.tickToSeconds (std::max (0.0, timeline_.xToTick (static_cast<double> (c) + 0.5)));
                const double dt = colSec - ns;
                if (dt < 0.0)
                    continue;
                const float amp = vel * envelopeFactorForFamily (track->family, dt, durSec, track->drum);
                const float prev = colAmp[static_cast<std::size_t> (c)];
                // Soft energy blend mimics polyphonic waveform thickening without clipping to a solid block.
                colAmp[static_cast<std::size_t> (c)] = std::min (1.0f, std::sqrt (prev * prev * 0.55f + amp * amp));
            }
        }

        // Draw smooth symmetric waveform (with subtle 2-band body sheen like the reference).
        g.setColour (baseCol.withAlpha (0.20f));
        for (int c = 0; c < numCols; ++c)
        {
            const float a = colAmp[static_cast<std::size_t> (c)];
            if (a > 0.015f)
            {
                const float half = std::max (1.0f, a * maxWaveHalf);
                g.fillRect (static_cast<float> (c), midY - half, 1.0f, half * 2.0f);
            }
        }
    }

    // Notes inside [visStart, visEnd) using binary search that also catches long sustained notes.
    const auto [first, last] = idx.candidateRange (static_cast<Tick> (std::floor (visStart)),
                                                   static_cast<Tick> (std::ceil (visEnd)) + 1);
    const int pitchSpan = std::max (12, idx.maxPitch - idx.minPitch);
    const float padY = expanded ? 18.0f : std::clamp (fh * 0.14f, 3.0f, 8.0f);
    const float usableH = std::max (2.0f, fh - padY * 2.0f);
    const float noteH = expanded ? std::clamp (fh * 0.038f, 4.5f, 7.5f)
                                 : std::clamp (fh * 0.12f, 2.0f, 6.0f);
    const float noteRadius = std::min (1.5f, noteH * 0.35f);

    for (std::size_t i = first; i < last; ++i)
    {
        const auto& n = track->notes[i];
        if (static_cast<double> (n.end()) <= visStart || static_cast<double> (n.start) >= visEnd)
            continue;

        const float nx0 = static_cast<float> (timeline_.tickToX (static_cast<double> (n.start)));
        const float nx1 = static_cast<float> (timeline_.tickToX (static_cast<double> (n.end())));
        const float nw = std::max (track->drum ? 2.0f : 2.2f, nx1 - nx0);
        const float velNorm = std::clamp (static_cast<float> (n.vel) / 127.0f, 0.25f, 1.0f);
        const auto noteCol = baseCol.withMultipliedBrightness (0.78f + velNorm * 0.32f);

        juce::Rectangle<float> rect;
        if (track->drum)
        {
            const float dw = std::clamp (velNorm * 3.4f, 2.0f, std::min (3.4f, nw));
            const float half = std::max (2.0f, velNorm * fh * 0.38f);
            rect = { nx0, midY - half, dw, half * 2.0f };
        }
        else
        {
            const float normP = idx.maxPitch > idx.minPitch
                ? static_cast<float> (n.pitch - idx.minPitch) / static_cast<float> (pitchSpan)
                : 0.5f;
            const float cy = padY + (1.0f - normP) * usableH;
            rect = { nx0, std::clamp (cy - noteH * 0.5f, 2.0f, std::max (2.0f, fh - noteH - 2.0f)), nw, noteH };
        }

        if (showDraft && mainTrack && ! notePresentInMain (*mainTrack, n))
        {
            g.setColour (theme::col::agent.withAlpha (0.85f));
            g.drawRoundedRectangle (rect.expanded (1.5f), noteRadius + 1.0f, 1.4f);
        }

        g.setColour (noteCol);
        g.fillRoundedRectangle (rect, noteRadius);
        if (noteH >= 5.0f && ! track->drum)
        {
            g.setColour (theme::col::white.withAlpha (0.10f));
            g.fillRect (rect.getX() + 0.5f, rect.getY() + 0.4f, std::max (0.0f, rect.getWidth() - 1.0f), 0.9f);
        }
    }

    // Track title stamp inside top-left of expanded lanes (mirrors the reference layout).
    if (expanded && ! track->notes.empty())
    {
        g.setColour (theme::col::textMid.withAlpha (0.75f));
        g.setFont (theme::ui (11.0f));
        g.drawText (juce::String::fromUTF8 (track->name.c_str()), 10, 4, 220, 15,
                    juce::Justification::centredLeft, true);
    }

    // Subtle horizontal separator along bottom of lane.
    g.setColour (theme::col::lineSoft);
    g.fillRect (0.0f, fh - px, fw, px);
}

void TrackArea::paintHeader (juce::Graphics& g, const Project& p, const LaneRow& row, int drawY,
                             bool anySolo, double scale, float px)
{
    const auto& trackPtr = p.tracks[static_cast<std::size_t> (row.trackIndex)];
    const auto& track = *trackPtr;
    const auto baseCol = theme::track (trackColor (p, row.trackIndex));
    const auto parts = computeHeaderParts (row, drawY);
    const bool muted = trackMutedBySolo (p, track, anySolo);

    bool selected = false;
    for (Id sid : ctx_.view.selectedTracks)
        if (sid == track.id)
            selected = true;

    const auto meterIt = meters_.find (track.id);
    const bool sounding = meterIt != meters_.end() && meterIt->second.sounding && ! muted;
    const float meterLevel = meterIt != meters_.end() ? meterIt->second.smoothed : 0.0f;
    const bool hoverRow = hoverTrack_ == track.id;
    const bool hoverMute = hoverMute_ == track.id;
    const bool hoverSolo = hoverSolo_ == track.id;
    const bool draggingVol = dragKind_ == DragKind::Volume && dragTrackId_ == track.id;
    const float db = trackDisplayedGainDb (track);

    auto& hc = headerCaches_[track.id];
    const bool valid = hc.image.isValid()
        && hc.track == trackPtr && hc.height == row.height && std::abs (hc.scale - scale) < 0.01
        && hc.sounding == sounding && hc.selected == selected && hc.muted == muted
        && hc.hoverRow == hoverRow && hc.hoverMute == hoverMute && hc.hoverSolo == hoverSolo
        && hc.draggingVol == draggingVol && std::abs (hc.gainDb - db) < 0.01f;

    if (! valid)
    {
        const int hw = theme::size::laneHeader;
        const int pw = std::max (1, static_cast<int> (std::ceil (hw * scale)));
        const int ph = std::max (1, static_cast<int> (std::ceil (row.height * scale)));
        if (hc.image.getWidth() != pw || hc.image.getHeight() != ph)
            hc.image = juce::Image (juce::Image::RGB, pw, ph, false);
        hc.track = trackPtr;
        hc.height = row.height;
        hc.scale = scale;
        hc.sounding = sounding;
        hc.selected = selected;
        hc.muted = muted;
        hc.hoverRow = hoverRow;
        hc.hoverMute = hoverMute;
        hc.hoverSolo = hoverSolo;
        hc.draggingVol = draggingVol;
        hc.gainDb = db;

        juce::Graphics hg (hc.image);
        hg.addTransform (juce::AffineTransform::scale (static_cast<float> (scale)));
        const auto localParts = computeHeaderParts (row, 0);

        juce::Colour bg = theme::col::panel;
        if (sounding)
            bg = bg.interpolatedWith (baseCol, 0.22f);
        else if (selected)
            bg = bg.interpolatedWith (theme::col::accent, 0.09f);
        else if (hoverRow)
            bg = theme::col::bar;

        hg.fillAll (bg);
        hg.setColour (muted ? baseCol.withAlpha (0.30f) : baseCol);
        hg.fillRect (0, 0, 5, row.height);

        if (selected)
        {
            hg.setColour (theme::col::accent);
            hg.fillRect (5, 0, 2, row.height);
        }

        const juce::Colour nameCol = muted ? theme::col::textDim.withAlpha (0.55f)
                                           : (sounding ? theme::col::text : theme::col::textMid);
        hg.setColour (nameCol);
        hg.setFont (theme::ui (row.height >= 52 ? 14.0f : 12.0f, sounding || row.height >= 52));
        hg.drawText (juce::String::fromUTF8 (track.name.c_str()), localParts.nameRect, juce::Justification::centredLeft, true);

        if (row.height >= 52)
        {
            hg.setColour (muted ? theme::col::textDim.withAlpha (0.45f) : theme::col::textDim);
            hg.setFont (theme::ui (10.5f));
            hg.drawText (displaySoundName (trackPtr), localParts.infoLeftRect, juce::Justification::centredLeft, true);
            hg.drawText (theme::formatCount (track.notes.size()) + juce::String::fromUTF8 (" 音符"),
                         localParts.infoRightRect, juce::Justification::centredRight, false);
        }

        const auto drawMiniBtn = [&] (juce::Rectangle<int> r, const char* txt, bool on, bool hover, juce::Colour activeBg)
        {
            const auto rf = r.toFloat().reduced (0.5f);
            hg.setColour (on ? activeBg : (hover ? theme::col::controlHover : theme::col::control));
            hg.fillRoundedRectangle (rf, 2.5f);
            hg.setColour (on ? activeBg.brighter (0.25f) : theme::col::line);
            hg.drawRoundedRectangle (rf, 2.5f, 1.0f);
            hg.setColour (on ? theme::col::text : (hover ? theme::col::text : theme::col::textDim));
            hg.setFont (theme::ui (std::min (10.5f, static_cast<float> (r.getHeight()) * 0.65f), on));
            hg.drawText (txt, r, juce::Justification::centred, false);
        };
        drawMiniBtn (localParts.muteBtn, "M", track.mix.mute, hoverMute, theme::col::muteActive);
        drawMiniBtn (localParts.soloBtn, "S", track.mix.solo, hoverSolo, theme::col::soloActive);

        const float norm = gainDbToNorm (db);
        const float barH = 4.0f;
        const float barY = static_cast<float> (localParts.volBar.getCentreY()) - barH * 0.5f;
        const auto barRect = juce::Rectangle<float> (static_cast<float> (localParts.volBar.getX()), barY,
                                                     static_cast<float> (localParts.volBar.getWidth()), barH);
        hg.setColour (theme::col::meterBg);
        hg.fillRoundedRectangle (barRect, 2.0f);
        hg.setColour (muted ? theme::col::textDim.withAlpha (0.35f) : baseCol.withAlpha (0.85f));
        hg.fillRoundedRectangle (barRect.withWidth (barRect.getWidth() * norm), 2.0f);
        const float thumbX = barRect.getX() + barRect.getWidth() * norm;
        const float thumbR = draggingVol ? 3.5f : 2.6f;
        hg.setColour (draggingVol ? theme::col::accent : (hoverRow ? theme::col::text : theme::col::textMid.withAlpha (0.75f)));
        hg.fillEllipse (thumbX - thumbR, barRect.getCentreY() - thumbR, thumbR * 2.0f, thumbR * 2.0f);

        hg.setColour (theme::col::meterBg);
        hg.fillRoundedRectangle (localParts.meter.toFloat(), 1.5f);

        hg.setColour (theme::col::lineSoft);
        hg.fillRect (0.0f, static_cast<float> (row.height) - px, static_cast<float> (hw), px);
        hg.setColour (theme::col::line);
        hg.fillRect (static_cast<float> (hw) - px, 0.0f, px, static_cast<float> (row.height));
    }

    g.drawImageAt (hc.image, 0, drawY);

    // Overlay only live vertical meter and transient agent glow.
    if (! muted && meterLevel > 0.01f)
    {
        const auto mf = parts.meter.toFloat();
        const float fillH = mf.getHeight() * std::clamp (meterLevel / 1.05f, 0.0f, 1.0f);
        g.setColour (meterLevel > 1.0f ? theme::col::meterClip : baseCol);
        g.fillRoundedRectangle (mf.getX(), mf.getBottom() - fillH, mf.getWidth(), fillH, 1.5f);
    }

    if (const auto ait = agentGlowUntil_.find (track.id); ait != agentGlowUntil_.end() && lastAnimNow_ < ait->second)
    {
        const float a = static_cast<float> (std::clamp ((ait->second - lastAnimNow_) / 3.0, 0.0, 1.0));
        g.setColour (theme::col::agent.withAlpha (0.65f * a));
        g.drawRect (parts.row.toFloat().reduced (0.5f), 1.5f);
    }
}

void TrackArea::paint (juce::Graphics& g)
{
    const auto t0 = std::chrono::steady_clock::now();
    const double scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    const float px = theme::pixelThickness (scale);

    g.fillAll (theme::col::window);
    const auto p = ctx_.shown();
    if (! p || p->tracks.empty())
        return;

    const bool showDraft = ctx_.view.showDraft && ctx_.session.hasDraft();
    const auto mainProj = ctx_.session.project();
    const auto clip = g.getClipBounds();
    const auto& rows = timeline_.layoutFor (*p);
    const int scrollY = timeline_.verticalScrollY();
    const auto lv = laneViewport();

    bool anySolo = false;
    for (const auto& t : p->tracks)
        if (t->mix.solo)
            anySolo = true;

    // 1. Paint visible TrackHeaders (when clip touches header column).
    if (clip.getX() < theme::size::laneHeader)
    {
        for (const auto& row : rows)
        {
            const int drawY = row.y - scrollY;
            if (drawY + row.height <= clip.getY() || drawY >= clip.getBottom())
                continue;
            paintHeader (g, *p, row, drawY, anySolo, scale, px);
        }
        g.setColour (theme::col::line);
        g.fillRect (static_cast<float> (theme::size::laneHeader) - px, 0.0f, px, static_cast<float> (getHeight()));
    }

    // 2. Paint visible cached Lane images.
    if (lv.getWidth() > 0 && clip.getRight() > lv.getX())
    {
        g.saveState();
        g.reduceClipRegion (lv);

        const bool playing = ctx_.playback.playing();
        const Tick posTick = static_cast<Tick> (std::max (0.0, playheadTick_));
        const float phX = theme::snapEdge (static_cast<float> (lv.getX()) + timeline_.tickToX (playheadTick_), scale);
        // What is still to come is dimmed while the music runs. When it stands still everything is shown at full strength.
        const int phLogical = playing ? std::clamp (static_cast<int> (std::llround (phX)) - lv.getX(), 0, lv.getWidth())
                                      : lv.getWidth();

        for (const auto& row : rows)
        {
            const int drawY = row.y - scrollY;
            if (drawY + row.height <= clip.getY() || drawY >= clip.getBottom())
                continue;

            const auto& track = p->tracks[static_cast<std::size_t> (row.trackIndex)];
            TrackPtr mainTrack = (showDraft && mainProj) ? mainProj->findTrack (track->id) : nullptr;
            auto& entry = laneCaches_[track->id];
            ensureLaneCache (entry, *p, track, row.trackIndex, lv.getWidth(), row.height, scale, showDraft, mainTrack);

            if (entry.image.isValid())
            {
                const bool stretch = zoomFastPath_ && entry.pixelsPerQuarter != timeline_.pixelsPerQuarter();
                if (stretch)
                {
                    g.drawImage (entry.image, lv.getX(), drawY, lv.getWidth(), row.height,
                                 0, 0, entry.image.getWidth(), entry.image.getHeight());
                    if (phLogical < lv.getWidth())
                    {
                        g.setColour (theme::col::unplayedVeil);
                        g.fillRect (lv.getX() + phLogical, drawY, lv.getWidth() - phLogical, row.height);
                    }
                }
                else
                {
                    const int phPx = std::clamp (static_cast<int> (std::llround (static_cast<double> (phLogical) * scale)),
                                                 0, entry.image.getWidth());
                    if (phPx > 0)
                        g.drawImage (entry.image, lv.getX(), drawY, phLogical, row.height,
                                     0, 0, phPx, entry.image.getHeight());
                    if (phPx < entry.image.getWidth())
                        g.drawImage (entry.dimImage, lv.getX() + phLogical, drawY, lv.getWidth() - phLogical, row.height,
                                     phPx, 0, entry.image.getWidth() - phPx, entry.image.getHeight());
                }
            }

            // Mute/solo dim overlay applied dynamically without invalidating cache.
            const bool muted = trackMutedBySolo (*p, *track, anySolo);
            if (muted)
            {
                g.setColour (theme::col::window.withAlpha (0.58f));
                g.fillRect (lv.getX(), drawY, lv.getWidth(), row.height);
            }

            // Live highlight for notes sounding at the playhead.
            if (playing && ! muted)
            {
                const auto& idx = timeline_.noteIndexFor (*p, track);
                const auto [s0, s1] = idx.candidateRange (posTick, posTick + 1);
                const int pitchSpan = std::max (12, idx.maxPitch - idx.minPitch);
                const bool expanded = row.height >= 80;
                const float padY = expanded ? 18.0f : std::clamp (row.height * 0.14f, 3.0f, 8.0f);
                const float usableH = std::max (2.0f, static_cast<float> (row.height) - padY * 2.0f);
                const float noteH = expanded ? std::clamp (row.height * 0.038f, 4.5f, 7.5f)
                                             : std::clamp (row.height * 0.12f, 2.0f, 6.0f);
                const float midY = static_cast<float> (drawY) + static_cast<float> (row.height) * 0.5f;
                const auto baseCol = theme::track (trackColor (*p, row.trackIndex));

                for (std::size_t i = s0; i < s1; ++i)
                {
                    const auto& n = track->notes[i];
                    if (n.start <= posTick && n.end() > posTick)
                    {
                        const float nx0 = static_cast<float> (lv.getX()) + static_cast<float> (timeline_.tickToX (static_cast<double> (n.start)));
                        const float nx1 = static_cast<float> (lv.getX()) + static_cast<float> (timeline_.tickToX (static_cast<double> (n.end())));
                        const float nw = std::max (2.5f, nx1 - nx0);
                        juce::Rectangle<float> rect;
                        if (track->drum)
                        {
                            const float half = std::max (2.0f, (static_cast<float> (n.vel) / 127.0f) * row.height * 0.40f);
                            rect = { nx0, midY - half, std::min (5.5f, nw), half * 2.0f };
                        }
                        else
                        {
                            const float normP = idx.maxPitch > idx.minPitch
                                ? static_cast<float> (n.pitch - idx.minPitch) / static_cast<float> (pitchSpan)
                                : 0.5f;
                            const float cy = static_cast<float> (drawY) + padY + (1.0f - normP) * usableH;
                            rect = { nx0, std::clamp (cy - noteH * 0.5f, static_cast<float> (drawY + 2),
                                                      static_cast<float> (drawY + row.height) - noteH - 2.0f), nw, noteH };
                        }
                        g.setColour (baseCol.brighter (0.55f));
                        g.fillRoundedRectangle (rect.expanded (0.5f), 1.5f);
                    }
                }
            }

            // Agent recently-modified lane glow.
            if (const auto ait = agentGlowUntil_.find (track->id); ait != agentGlowUntil_.end() && lastAnimNow_ < ait->second)
            {
                const float a = static_cast<float> (std::clamp ((ait->second - lastAnimNow_) / 3.0, 0.0, 1.0));
                g.setColour (theme::col::agent.withAlpha (0.55f * a));
                g.drawRect (static_cast<float> (lv.getX()), static_cast<float> (drawY),
                            static_cast<float> (lv.getWidth()), static_cast<float> (row.height), 1.5f);
            }
        }

        // Loop boundary lines across the lanes.
        if (const auto loop = ctx_.playback.loop())
        {
            const float lx0 = theme::snapEdge (static_cast<float> (lv.getX()) + timeline_.tickToX (static_cast<double> (loop->first)), scale);
            const float lx1 = theme::snapEdge (static_cast<float> (lv.getX()) + timeline_.tickToX (static_cast<double> (loop->second)), scale);
            g.setColour (theme::col::loopEdge.withAlpha (0.45f));
            if (lx0 >= static_cast<float> (lv.getX()) && lx0 <= static_cast<float> (lv.getRight()))
                g.fillRect (lx0, 0.0f, px, static_cast<float> (getHeight()));
            if (lx1 >= static_cast<float> (lv.getX()) && lx1 <= static_cast<float> (lv.getRight()))
                g.fillRect (lx1, 0.0f, px, static_cast<float> (getHeight()));
        }

        // Playhead crisp vertical red line.
        if (phX >= static_cast<float> (lv.getX()) - 2.0f && phX <= static_cast<float> (lv.getRight()) + 2.0f)
        {
            g.setColour (theme::col::playhead);
            g.fillRect (phX - px * 0.5f, 0.0f, std::max (1.5f, px * 1.5f), static_cast<float> (getHeight()));
        }

        g.restoreState();
    }

    // 3. Drag-reorder drop indicator line across both headers and lanes.
    if (dragKind_ == DragKind::ReorderTrack && dragDropIndex_ >= 0)
    {
        int lineY = 0;
        if (dragDropIndex_ < static_cast<int> (rows.size()))
            lineY = rows[static_cast<std::size_t> (dragDropIndex_)].y - scrollY;
        else if (! rows.empty())
            lineY = rows.back().y + rows.back().height - scrollY;
        g.setColour (theme::col::accent);
        g.fillRect (0, lineY - 1, getWidth(), 2);
    }

    const auto t1 = std::chrono::steady_clock::now();
    lastPaintMs_ = std::chrono::duration<double, std::milli> (t1 - t0).count();
}

void TrackArea::mouseMove (const juce::MouseEvent& e)
{
    const auto p = ctx_.shown();
    if (! p)
        return;

    const std::optional<Id> oldMute = hoverMute_;
    const std::optional<Id> oldSolo = hoverSolo_;
    const std::optional<Id> oldHover = hoverTrack_;
    hoverMute_.reset();
    hoverSolo_.reset();
    hoverTrack_.reset();
    juce::String tip;
    auto cursor = juce::MouseCursor::NormalCursor;

    if (e.x < theme::size::laneHeader)
    {
        const int contentY = e.y + timeline_.verticalScrollY();
        const auto& rows = timeline_.layoutFor (*p);
        for (const auto& row : rows)
        {
            if (contentY >= row.y && contentY < row.y + row.height)
            {
                const int drawY = row.y - timeline_.verticalScrollY();
                const auto parts = computeHeaderParts (row, drawY);
                hoverTrack_ = row.trackId;
                const auto& tr = *p->tracks[static_cast<std::size_t> (row.trackIndex)];
                if (parts.resizeEdge.contains (e.getPosition()))
                    cursor = juce::MouseCursor::UpDownResizeCursor;
                else if (parts.muteBtn.contains (e.getPosition()))
                {
                    hoverMute_ = row.trackId;
                    cursor = juce::MouseCursor::PointingHandCursor;
                    tip = juce::String::fromUTF8 ("静音（M）");
                }
                else if (parts.soloBtn.contains (e.getPosition()))
                {
                    hoverSolo_ = row.trackId;
                    cursor = juce::MouseCursor::PointingHandCursor;
                    tip = juce::String::fromUTF8 ("独奏（S）");
                }
                else if (parts.volBar.contains (e.getPosition()))
                {
                    cursor = juce::MouseCursor::LeftRightResizeCursor;
                    char buf[32] {};
                    std::snprintf (buf, sizeof (buf), "音量 %.1f dB（双击归零）", trackDisplayedGainDb (tr));
                    tip = juce::String::fromUTF8 (buf);
                }
                else if (parts.nameRect.contains (e.getPosition()))
                {
                    tip = juce::String::fromUTF8 (tr.name.c_str());
                }
                break;
            }
        }
    }

    setMouseCursor (cursor);
    if (tip != currentTooltip_)
    {
        currentTooltip_ = tip;
        if (onHint)
            onHint (tip);
    }
    if (oldMute != hoverMute_ || oldSolo != hoverSolo_ || oldHover != hoverTrack_)
        repaint (0, 0, theme::size::laneHeader, getHeight());
}

void TrackArea::mouseExit (const juce::MouseEvent&)
{
    hoverMute_.reset();
    hoverSolo_.reset();
    hoverTrack_.reset();
    repaint (0, 0, theme::size::laneHeader, getHeight());
}

void TrackArea::mouseDown (const juce::MouseEvent& e)
{
    const auto p = ctx_.shown();
    if (! p || p->tracks.empty())
        return;

    const int contentY = e.y + timeline_.verticalScrollY();
    const auto hitId = timeline_.hitTestTrack (*p, contentY);
    if (! hitId)
        return;

    const auto rowOpt = timeline_.rowForTrack (*p, *hitId);
    if (! rowOpt)
        return;

    const int drawY = rowOpt->y - timeline_.verticalScrollY();
    const auto& tr = *p->tracks[static_cast<std::size_t> (rowOpt->trackIndex)];

    if (e.x < theme::size::laneHeader)
    {
        const auto parts = computeHeaderParts (*rowOpt, drawY);
        if (parts.muteBtn.contains (e.getPosition()))
        {
            if (onToggleMute)
                onToggleMute (tr.id, ! tr.mix.mute);
            return;
        }
        if (parts.soloBtn.contains (e.getPosition()))
        {
            if (onToggleSolo)
                onToggleSolo (tr.id, ! tr.mix.solo);
            return;
        }
        if (parts.volBar.contains (e.getPosition()))
        {
            dragKind_ = DragKind::Volume;
            dragTrackId_ = tr.id;
            const float norm = (static_cast<float> (e.x - parts.volBar.getX()))
                / static_cast<float> (std::max (1, parts.volBar.getWidth()));
            dragGainDb_ = normToGainDb (norm);
            gainPreviews_[tr.id] = dragGainDb_;
            if (onHint)
            {
                char buf[48] {};
                std::snprintf (buf, sizeof (buf), "音量：%.1f dB", dragGainDb_);
                onHint (juce::String::fromUTF8 (buf));
            }
            repaint (0, drawY, theme::size::laneHeader, rowOpt->height);
            return;
        }
        if (parts.resizeEdge.contains (e.getPosition()))
        {
            dragKind_ = DragKind::ResizeTrack;
            dragTrackId_ = tr.id;
            dragStartY_ = e.y;
            dragStartHeight_ = rowOpt->height;
            return;
        }

        // Track selection (plain click, Ctrl toggle, Shift range).
        auto& sel = ctx_.view.selectedTracks;
        if (e.mods.isCtrlDown())
        {
            auto it = std::find (sel.begin(), sel.end(), tr.id);
            if (it != sel.end())
                sel.erase (it);
            else
                sel.push_back (tr.id);
            ctx_.view.focusTrack = tr.id;
        }
        else if (e.mods.isShiftDown() && ctx_.view.focusTrack != 0)
        {
            const int a = p->trackIndex (ctx_.view.focusTrack);
            const int b = rowOpt->trackIndex;
            sel.clear();
            if (a >= 0 && b >= 0)
            {
                const int lo = std::min (a, b);
                const int hi = std::max (a, b);
                for (int i = lo; i <= hi; ++i)
                    sel.push_back (p->tracks[static_cast<std::size_t> (i)]->id);
            }
        }
        else
        {
            sel = { tr.id };
            ctx_.view.focusTrack = tr.id;
        }
        if (onSelectionChanged)
            onSelectionChanged();
        repaint();

        // Prepare drag-reorder if pointer keeps moving.
        dragKind_ = DragKind::ReorderTrack;
        dragTrackId_ = tr.id;
        dragStartY_ = e.y;
        dragDropIndex_ = -1;
    }
    else
    {
        ctx_.view.selectedTracks = { tr.id };
        ctx_.view.focusTrack = tr.id;
        if (onSelectionChanged)
            onSelectionChanged();
        repaint();
    }
}

void TrackArea::mouseDrag (const juce::MouseEvent& e)
{
    const auto p = ctx_.shown();
    if (! p || dragKind_ == DragKind::None)
        return;

    if (dragKind_ == DragKind::Volume)
    {
        if (const auto rowOpt = timeline_.rowForTrack (*p, dragTrackId_))
        {
            const int drawY = rowOpt->y - timeline_.verticalScrollY();
            const auto parts = computeHeaderParts (*rowOpt, drawY);
            const float norm = (static_cast<float> (e.x - parts.volBar.getX()))
                / static_cast<float> (std::max (1, parts.volBar.getWidth()));
            dragGainDb_ = normToGainDb (norm);
            gainPreviews_[dragTrackId_] = dragGainDb_;
            if (onHint)
            {
                char buf[48] {};
                std::snprintf (buf, sizeof (buf), "音量：%.1f dB", dragGainDb_);
                onHint (juce::String::fromUTF8 (buf));
            }
            repaint (0, drawY, theme::size::laneHeader, rowOpt->height);
        }
    }
    else if (dragKind_ == DragKind::ResizeTrack)
    {
        const int nextH = std::clamp (dragStartHeight_ + (e.y - dragStartY_),
                                      theme::size::laneMin, theme::size::laneMax);
        timeline_.setTrackHeightOverride (dragTrackId_, nextH);
        updateScrollBar();
        repaint();
    }
    else if (dragKind_ == DragKind::ReorderTrack)
    {
        if (std::abs (e.y - dragStartY_) < 6)
            return;
        dragDropIndex_ = timeline_.dropIndexForY (*p, e.y + timeline_.verticalScrollY());
        repaint();
    }
}

void TrackArea::mouseUp (const juce::MouseEvent&)
{
    const auto p = ctx_.shown();
    if (dragKind_ == DragKind::Volume)
    {
        const Id id = dragTrackId_;
        const float finalDb = dragGainDb_;
        gainPreviews_.erase (id);
        if (onCommitGain)
            onCommitGain (id, finalDb);
    }
    else if (dragKind_ == DragKind::ReorderTrack && dragDropIndex_ >= 0 && p)
    {
        const int srcIdx = p->trackIndex (dragTrackId_);
        if (srcIdx >= 0)
        {
            int dstIdx = dragDropIndex_;
            if (dstIdx > srcIdx)
                --dstIdx;
            dstIdx = std::clamp (dstIdx, 0, static_cast<int> (p->tracks.size()) - 1);
            if (dstIdx != srcIdx && onMoveTrack)
                onMoveTrack (dragTrackId_, dstIdx);
        }
    }

    dragKind_ = DragKind::None;
    dragTrackId_ = 0;
    dragDropIndex_ = -1;
    repaint();
}

void TrackArea::mouseDoubleClick (const juce::MouseEvent& e)
{
    const auto p = ctx_.shown();
    if (! p)
        return;

    const int contentY = e.y + timeline_.verticalScrollY();
    const auto hitId = timeline_.hitTestTrack (*p, contentY);
    if (! hitId)
        return;
    const auto rowOpt = timeline_.rowForTrack (*p, *hitId);
    if (! rowOpt)
        return;
    const auto& tr = *p->tracks[static_cast<std::size_t> (rowOpt->trackIndex)];

    if (e.x < theme::size::laneHeader)
    {
        const int drawY = rowOpt->y - timeline_.verticalScrollY();
        const auto parts = computeHeaderParts (*rowOpt, drawY);
        if (parts.volBar.contains (e.getPosition()))
        {
            if (onCommitGain)
                onCommitGain (tr.id, 0.0f);
            return;
        }
        if (parts.resizeEdge.contains (e.getPosition()))
        {
            timeline_.toggleTrackExpanded (tr, 160);
            updateScrollBar();
            repaint();
            return;
        }
        if (parts.nameRect.contains (e.getPosition()))
        {
            if (onRenameTrack)
                onRenameTrack (tr.id);
        }
    }
    else
    {
        const double rawTick = std::max (0.0, timeline_.xToTick (static_cast<double> (e.x - theme::size::laneHeader)));
        if (onOpenPianoRoll)
            onOpenPianoRoll (tr.id, static_cast<Tick> (std::llround (rawTick)));
    }
}

void TrackArea::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    const auto p = ctx_.shown();
    if (! p)
        return;

    if (e.mods.isCtrlDown())
    {
        // Ctrl + wheel: horizontal zoom anchored at mouse position.
        const double anchorX = std::max (0.0, static_cast<double> (e.x - theme::size::laneHeader));
        const double factor = std::pow (1.20, wheel.deltaY * 4.0);
        beginZoomFastPath();
        timeline_.zoomAt (anchorX, factor);
        juce::Component::SafePointer<TrackArea> safe (this);
        juce::Timer::callAfterDelay (90, [safe]
        {
            if (safe != nullptr)
                safe->endZoomFastPath();
        });
    }
    else if (e.mods.isAltDown())
    {
        // Alt + wheel: adjust track height scale.
        const double factor = std::pow (1.12, wheel.deltaY * 4.0);
        timeline_.adjustHeightScale (factor, *p);
        updateScrollBar();
        repaint();
    }
    else if (e.mods.isShiftDown() || std::abs (wheel.deltaX) > std::abs (wheel.deltaY))
    {
        // Shift + wheel (or horizontal wheel): horizontal scroll (pauses follow).
        const double delta = (e.mods.isShiftDown() ? wheel.deltaY : wheel.deltaX) * -180.0;
        timeline_.scrollByPixels (delta);
    }
    else
    {
        // Plain wheel: vertical track scroll.
        timeline_.scrollByY (static_cast<int> (std::llround (-wheel.deltaY * 140.0)), *p);
        updateScrollBar();
        repaint();
    }
}

} // namespace bl::ui
