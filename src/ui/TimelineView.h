// Single source of truth for time/pixel conversion, scrolling, zooming, page-turn follow, and lane vertical layout.
// Shared between the timeline and subsequent views (such as the piano roll).
#pragma once

#include "AppContext.h"
#include "NoteIndex.h"

#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

namespace bl
{

struct LaneRow
{
    Id trackId = 0;
    int trackIndex = 0;
    int y = 0; // relative to TrackArea content top (unscrolled)
    int height = 0;
    bool gapBefore = false;
};

class TimelineView
{
public:
    static constexpr double kMinPixelsPerQuarter = 2.0;
    static constexpr double kMaxPixelsPerQuarter = 480.0;
    static constexpr double kMinHeightScale = 0.55;
    static constexpr double kMaxHeightScale = 4.0;
    static constexpr double kPageTurnSeconds = 0.30;

    explicit TimelineView (AppContext& ctx);

    // ---- horizontal time <-> pixel conversion (x=0 is the left edge of the lane canvas)
    int ppq() const;
    double pixelsPerQuarter() const { return ctx_.view.pixelsPerQuarter; }
    double pixelsPerTick() const;
    double scrollTicks() const { return ctx_.view.scrollTicks; }
    double visibleTicks() const;
    double tickToX (double tick) const;
    double xToTick (double x) const;

    // ---- viewport metrics
    int viewportWidth() const { return viewportWidth_; }
    int viewportHeight() const { return viewportHeight_; }
    int verticalScrollY() const { return verticalScrollY_; }
    void setViewportSize (int width, int height);

    // ---- horizontal navigation & zoom (broadcasts via ctx_)
    void setScrollTicksFromUser (double ticks);
    void scrollByPixels (double deltaPx);
    void zoomAt (double anchorX, double factor);
    void zoomToRange (double startTick, double endTick);
    void fitToProject (const Project&);
    void resetForProject (const Project&);

    // ---- vertical scrolling & lane sizing
    double laneHeightScale() const { return laneHeightScale_; }
    void adjustHeightScale (double factor, const Project&);
    void setTrackHeightOverride (Id trackId, int heightPx); // 0 removes override
    int trackHeightOverride (Id trackId) const;
    bool isTrackExpanded (Id trackId) const;
    void toggleTrackExpanded (const Track& track, int expandedHeight = 160);
    void clearHeightOverrides();

    int laneHeightFor (const Track&) const;
    std::vector<LaneRow> buildLayout (const Project&) const;
    int totalLaneHeight (const Project&) const;
    void setVerticalScrollY (int y, const Project&);
    void scrollByY (int deltaY, const Project&);
    void ensureTrackVisible (Id trackId, const Project&);

    // ---- exact hit-testing using the same layout as painting
    std::optional<Id> hitTestTrack (const Project&, int contentY) const;
    std::optional<LaneRow> rowForTrack (const Project&, Id trackId) const;
    int dropIndexForY (const Project&, int contentY) const;

    // ---- page-turn playhead follow (0.3 s smooth ease-out cubic)
    bool followPlayhead() const { return ctx_.view.followPlayhead; }
    void pauseFollow();
    void resumeFollow (double playheadTick, bool animate = true, double nowSeconds = -1.0);
    bool updateFollow (double playheadTick, double nowSeconds, bool isPlaying);
    bool isAnimatingFollow() const { return animActive_; }

    // ---- shared caches (TimeMap, lane layout, note indices)
    const TimeMap& timeMapFor (const Project&);
    const std::vector<LaneRow>& layoutFor (const Project&);
    const TrackNoteIndex& noteIndexFor (const Project&, const TrackPtr&);
    std::size_t playedNotesCount (const Project&, Tick tick);

    static double currentSeconds();

    // Optional callback fired when vertical layout or scroll changes (horizontal changes broadcast on AppContext).
    std::function<void()> onLayoutChanged;

private:
    double maxScrollTicks (const Project&) const;
    void notifyView();
    void notifyLayout();
    void startPageAnimation (double targetScroll, double nowSeconds);
    void ensureTimeSigKey (const Project&);

    AppContext& ctx_;
    int viewportWidth_ = 1000;
    int viewportHeight_ = 500;
    int verticalScrollY_ = 0;
    double laneHeightScale_ = 1.0;
    std::map<Id, int> heightOverrides_;

    bool animActive_ = false;
    double animStartTime_ = 0.0;
    double animStartScroll_ = 0.0;
    double animTargetScroll_ = 0.0;

    std::vector<TimeSigEvent> cachedTimeSigs_;
    int cachedPpq_ = 0;
    std::unordered_map<Id, TrackNoteIndex> noteIndices_;

    mutable ProjectPtr cachedTimeMapProject_;
    mutable std::unique_ptr<TimeMap> cachedTimeMap_;
    mutable ProjectPtr cachedLayoutProject_;
    mutable std::uint64_t layoutVersion_ = 1;
    mutable std::uint64_t cachedLayoutVersion_ = 0;
    mutable std::vector<LaneRow> cachedLayout_;
};

} // namespace bl
