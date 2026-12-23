#include "TimelineView.h"
#include "Theme.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace bl
{

TimelineView::TimelineView (AppContext& ctx) : ctx_ (ctx)
{
}

double TimelineView::currentSeconds()
{
    using Clock = std::chrono::steady_clock;
    return std::chrono::duration<double> (Clock::now().time_since_epoch()).count();
}

int TimelineView::ppq() const
{
    const auto p = ctx_.shown();
    return p && p->ppq > 0 ? p->ppq : kDefaultPpq;
}

double TimelineView::pixelsPerTick() const
{
    return ctx_.view.pixelsPerQuarter / static_cast<double> (std::max (1, ppq()));
}

double TimelineView::visibleTicks() const
{
    const double ppt = pixelsPerTick();
    if (ppt <= 1e-9 || viewportWidth_ <= 0)
        return 0.0;
    return static_cast<double> (viewportWidth_) / ppt;
}

double TimelineView::tickToX (double tick) const
{
    return (tick - ctx_.view.scrollTicks) * pixelsPerTick();
}

double TimelineView::xToTick (double x) const
{
    const double ppt = pixelsPerTick();
    if (ppt <= 1e-9)
        return ctx_.view.scrollTicks;
    return ctx_.view.scrollTicks + x / ppt;
}

void TimelineView::setViewportSize (int width, int height)
{
    const int w = std::max (1, width);
    const int h = std::max (1, height);
    if (w == viewportWidth_ && h == viewportHeight_)
        return;
    viewportWidth_ = w;
    viewportHeight_ = h;
    if (const auto p = ctx_.shown())
        setVerticalScrollY (verticalScrollY_, *p);
}

double TimelineView::maxScrollTicks (const Project& project) const
{
    const double endTick = static_cast<double> (project.endTick());
    const double padTicks = static_cast<double> (std::max (1, project.ppq)) * 16.0;
    return std::max (0.0, endTick + padTicks - visibleTicks() * 0.25);
}

void TimelineView::setScrollTicksFromUser (double ticks)
{
    animActive_ = false;
    ctx_.view.followPlayhead = false;
    const double clamped = std::max (0.0, ticks);
    if (std::abs (clamped - ctx_.view.scrollTicks) > 1e-6)
    {
        ctx_.view.scrollTicks = clamped;
        notifyView();
    }
    else
    {
        notifyView();
    }
}

void TimelineView::scrollByPixels (double deltaPx)
{
    const double ppt = pixelsPerTick();
    if (ppt <= 1e-9)
        return;
    setScrollTicksFromUser (ctx_.view.scrollTicks + deltaPx / ppt);
}

void TimelineView::zoomAt (double anchorX, double factor)
{
    if (! std::isfinite (factor) || factor <= 0.0)
        return;
    const double anchorTick = xToTick (anchorX);
    const double nextPpq = std::clamp (ctx_.view.pixelsPerQuarter * factor, kMinPixelsPerQuarter, kMaxPixelsPerQuarter);
    if (std::abs (nextPpq - ctx_.view.pixelsPerQuarter) < 1e-9)
        return;

    ctx_.view.pixelsPerQuarter = nextPpq;
    const double ppt = pixelsPerTick();
    if (ppt > 1e-9)
        ctx_.view.scrollTicks = std::max (0.0, anchorTick - anchorX / ppt);
    animActive_ = false;
    notifyView();
}

void TimelineView::zoomToRange (double startTick, double endTick)
{
    const double span = std::max (static_cast<double> (ppq()) * 0.5, endTick - startTick);
    const double nextPpq = std::clamp (static_cast<double> (viewportWidth_) * static_cast<double> (ppq()) / span,
                                       kMinPixelsPerQuarter, kMaxPixelsPerQuarter);
    ctx_.view.pixelsPerQuarter = nextPpq;
    ctx_.view.scrollTicks = std::max (0.0, startTick);
    animActive_ = false;
    notifyView();
}

void TimelineView::fitToProject (const Project& project)
{
    const Tick end = project.endTick();
    const double targetTicks = end > 0 ? static_cast<double> (end) * 1.03 : static_cast<double> (project.ppq * 32);
    zoomToRange (0.0, std::max (targetTicks, static_cast<double> (project.ppq * 8)));
}

void TimelineView::resetForProject (const Project& project)
{
    animActive_ = false;
    heightOverrides_.clear();
    laneHeightScale_ = 1.0;
    verticalScrollY_ = 0;
    ctx_.view.scrollTicks = 0.0;
    ctx_.view.followPlayhead = true;
    ctx_.view.showDraft = false;

    const Tick end = project.endTick();
    if (end > 0 && viewportWidth_ > 0)
    {
        // Show roughly 8–10 bars by default (like the reference timeline) when the song is long enough.
        const double quartersToShow = std::clamp (static_cast<double> (end) / static_cast<double> (std::max (1, project.ppq)),
                                                  16.0, 36.0);
        ctx_.view.pixelsPerQuarter = std::clamp (static_cast<double> (viewportWidth_) / quartersToShow,
                                                 kMinPixelsPerQuarter, kMaxPixelsPerQuarter);
    }
    else
    {
        ctx_.view.pixelsPerQuarter = 40.0;
    }

    noteIndices_.clear();
    cachedPpq_ = 0;
    cachedTimeSigs_.clear();
    cachedTimeMapProject_.reset();
    cachedTimeMap_.reset();
    ++layoutVersion_;
    notifyView();
    notifyLayout();
}

void TimelineView::adjustHeightScale (double factor, const Project& project)
{
    if (! std::isfinite (factor) || factor <= 0.0)
        return;
    const double next = std::clamp (laneHeightScale_ * factor, kMinHeightScale, kMaxHeightScale);
    if (std::abs (next - laneHeightScale_) < 1e-6)
        return;
    laneHeightScale_ = next;
    ++layoutVersion_;
    setVerticalScrollY (verticalScrollY_, project);
    notifyLayout();
}

void TimelineView::setTrackHeightOverride (Id trackId, int heightPx)
{
    if (heightPx <= 0)
        heightOverrides_.erase (trackId);
    else
        heightOverrides_[trackId] = std::clamp (heightPx, theme::size::laneMin, theme::size::laneMax);
    ++layoutVersion_;
    notifyLayout();
}

int TimelineView::trackHeightOverride (Id trackId) const
{
    const auto it = heightOverrides_.find (trackId);
    return it != heightOverrides_.end() ? it->second : 0;
}

bool TimelineView::isTrackExpanded (Id trackId) const
{
    return trackHeightOverride (trackId) >= 80;
}

void TimelineView::toggleTrackExpanded (const Track& track, int expandedHeight)
{
    if (isTrackExpanded (track.id))
        heightOverrides_.erase (track.id);
    else
        heightOverrides_[track.id] = std::clamp (expandedHeight, theme::size::laneMin, theme::size::laneMax);
    ++layoutVersion_;
    notifyLayout();
}

void TimelineView::clearHeightOverrides()
{
    if (heightOverrides_.empty() && std::abs (laneHeightScale_ - 1.0) < 1e-6)
        return;
    heightOverrides_.clear();
    laneHeightScale_ = 1.0;
    ++layoutVersion_;
    notifyLayout();
}

int TimelineView::laneHeightFor (const Track& track) const
{
    if (const auto it = heightOverrides_.find (track.id); it != heightOverrides_.end())
        return std::clamp (it->second, theme::size::laneMin, theme::size::laneMax);

    const int base = track.laneHeight > 0 ? track.laneHeight : theme::size::laneDefault;
    return std::clamp (static_cast<int> (std::llround (static_cast<double> (base) * laneHeightScale_)),
                       theme::size::laneMin, theme::size::laneMax);
}

std::vector<LaneRow> TimelineView::buildLayout (const Project& project) const
{
    std::vector<LaneRow> rows;
    rows.reserve (project.tracks.size());
    int y = 0;
    for (std::size_t i = 0; i < project.tracks.size(); ++i)
    {
        const bool gap = i > 0 && project.tracks[i]->family != project.tracks[i - 1]->family;
        if (gap)
            y += theme::size::groupGap;
        const int h = laneHeightFor (*project.tracks[i]);
        rows.push_back ({ project.tracks[i]->id, static_cast<int> (i), y, h, gap });
        y += h;
    }
    return rows;
}

int TimelineView::totalLaneHeight (const Project& project) const
{
    int y = 0;
    for (std::size_t i = 0; i < project.tracks.size(); ++i)
    {
        if (i > 0 && project.tracks[i]->family != project.tracks[i - 1]->family)
            y += theme::size::groupGap;
        y += laneHeightFor (*project.tracks[i]);
    }
    return y;
}

void TimelineView::setVerticalScrollY (int y, const Project& project)
{
    const int total = totalLaneHeight (project);
    const int maxScroll = std::max (0, total - viewportHeight_);
    const int clamped = std::clamp (y, 0, maxScroll);
    if (clamped != verticalScrollY_)
    {
        verticalScrollY_ = clamped;
        notifyLayout();
    }
}

void TimelineView::scrollByY (int deltaY, const Project& project)
{
    setVerticalScrollY (verticalScrollY_ + deltaY, project);
}

void TimelineView::ensureTrackVisible (Id trackId, const Project& project)
{
    const auto row = rowForTrack (project, trackId);
    if (! row)
        return;
    if (row->y < verticalScrollY_)
        setVerticalScrollY (row->y, project);
    else if (row->y + row->height > verticalScrollY_ + viewportHeight_)
        setVerticalScrollY (row->y + row->height - viewportHeight_, project);
}

std::optional<Id> TimelineView::hitTestTrack (const Project& project, int contentY) const
{
    if (contentY < 0)
        return std::nullopt;
    const auto rows = buildLayout (project);
    for (const auto& r : rows)
    {
        if (contentY >= r.y && contentY < r.y + r.height)
            return r.trackId;
    }
    return std::nullopt;
}

std::optional<LaneRow> TimelineView::rowForTrack (const Project& project, Id trackId) const
{
    const auto rows = buildLayout (project);
    for (const auto& r : rows)
    {
        if (r.trackId == trackId)
            return r;
    }
    return std::nullopt;
}

int TimelineView::dropIndexForY (const Project& project, int contentY) const
{
    const auto rows = buildLayout (project);
    if (rows.empty())
        return 0;
    for (const auto& r : rows)
    {
        if (contentY < r.y + r.height / 2)
            return r.trackIndex;
    }
    return static_cast<int> (rows.size());
}

void TimelineView::pauseFollow()
{
    animActive_ = false;
    if (ctx_.view.followPlayhead)
    {
        ctx_.view.followPlayhead = false;
        notifyView();
    }
}

void TimelineView::startPageAnimation (double targetScroll, double nowSeconds)
{
    const double clamped = std::max (0.0, targetScroll);
    if (std::abs (clamped - ctx_.view.scrollTicks) < 1.0)
    {
        ctx_.view.scrollTicks = clamped;
        animActive_ = false;
        return;
    }
    animStartTime_ = nowSeconds >= 0.0 ? nowSeconds : currentSeconds();
    animStartScroll_ = ctx_.view.scrollTicks;
    animTargetScroll_ = clamped;
    animActive_ = true;
}

void TimelineView::resumeFollow (double playheadTick, bool animate, double nowSeconds)
{
    ctx_.view.followPlayhead = true;
    const double vis = visibleTicks();
    if (vis > 0.0)
    {
        if (playheadTick < ctx_.view.scrollTicks || playheadTick >= ctx_.view.scrollTicks + vis)
        {
            const double target = std::max (0.0, std::floor (playheadTick / vis) * vis);
            if (animate)
                startPageAnimation (target, nowSeconds);
            else
            {
                animActive_ = false;
                ctx_.view.scrollTicks = target;
            }
        }
    }
    notifyView();
}

bool TimelineView::updateFollow (double playheadTick, double nowSeconds, bool isPlaying)
{
    bool changed = false;
    const double vis = visibleTicks();

    if (ctx_.view.followPlayhead && isPlaying && vis > 0.0)
    {
        if (! animActive_)
        {
            if (playheadTick >= ctx_.view.scrollTicks + vis)
            {
                // Flip forward one page cleanly when reaching the right edge.
                startPageAnimation (std::max (0.0, playheadTick), nowSeconds);
            }
            else if (playheadTick < ctx_.view.scrollTicks)
            {
                // Seek/loop jumped backward: turn directly to the page containing playhead.
                const double target = std::max (0.0, std::floor (playheadTick / vis) * vis);
                startPageAnimation (target, nowSeconds);
            }
        }
    }

    if (animActive_)
    {
        const double elapsed = std::max (0.0, nowSeconds - animStartTime_);
        const double u = std::clamp (elapsed / kPageTurnSeconds, 0.0, 1.0);
        const double eased = 1.0 - std::pow (1.0 - u, 3.0); // ease-out cubic
        const double next = animStartScroll_ + (animTargetScroll_ - animStartScroll_) * eased;
        if (std::abs (next - ctx_.view.scrollTicks) > 1e-6)
        {
            ctx_.view.scrollTicks = std::max (0.0, next);
            changed = true;
        }
        if (u >= 1.0)
        {
            ctx_.view.scrollTicks = animTargetScroll_;
            animActive_ = false;
            changed = true;
        }
        if (changed)
            notifyView();
    }

    return changed;
}

void TimelineView::ensureTimeSigKey (const Project& project)
{
    if (cachedPpq_ != project.ppq || cachedTimeSigs_ != project.timeSigs)
    {
        cachedPpq_ = project.ppq;
        cachedTimeSigs_ = project.timeSigs;
        noteIndices_.clear();
    }
}

const TimeMap& TimelineView::timeMapFor (const Project& project)
{
    if (! cachedTimeMap_ || cachedTimeMapProject_.get() != &project)
    {
        cachedTimeMap_ = std::make_unique<TimeMap> (project);
        cachedTimeMapProject_ = ctx_.shown();
    }
    return *cachedTimeMap_;
}

const std::vector<LaneRow>& TimelineView::layoutFor (const Project& project)
{
    if (cachedLayoutProject_.get() != &project || cachedLayoutVersion_ != layoutVersion_)
    {
        cachedLayout_ = buildLayout (project);
        cachedLayoutProject_ = ctx_.shown();
        cachedLayoutVersion_ = layoutVersion_;
    }
    return cachedLayout_;
}

const TrackNoteIndex& TimelineView::noteIndexFor (const Project& project, const TrackPtr& track)
{
    ensureTimeSigKey (project);
    auto it = noteIndices_.find (track->id);
    if (it == noteIndices_.end() || it->second.track != track)
    {
        TrackNoteIndex idx;
        idx.rebuild (project, track);
        it = noteIndices_.insert_or_assign (track->id, std::move (idx)).first;
    }
    return it->second;
}

std::size_t TimelineView::playedNotesCount (const Project& project, Tick tick)
{
    ensureTimeSigKey (project);
    std::size_t total = 0;
    for (const auto& t : project.tracks)
        total += noteIndexFor (project, t).playedCount (tick);
    return total;
}

void TimelineView::notifyView()
{
    ctx_.sendChangeMessage();
}

void TimelineView::notifyLayout()
{
    if (onLayoutChanged)
        onLayoutChanged();
}

} // namespace bl
