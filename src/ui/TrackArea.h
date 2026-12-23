// TrackArea: vertically scrollable list of TrackHeaders (left 250 px) and cached Lanes (right),
// with sounding glow, levels, mute/solo/volume, drag-reorder, per-track resize, draft diff and agent glow.
#pragma once

#include "Theme.h"
#include "TimelineView.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <map>
#include <unordered_map>
#include <unordered_set>

namespace bl::ui
{

class TrackArea : public juce::Component,
                  private juce::ScrollBar::Listener
{
public:
    TrackArea (AppContext& ctx, TimelineView& timeline);
    ~TrackArea() override;

    void invalidateAllCaches();
    void invalidateTrackCache (Id trackId);
    void refreshLayout();
    void updatePlayhead (double playheadTick, bool forceRepaint = false);
    void triggerAgentGlow (const std::vector<Id>& trackIds, double nowSeconds);
    bool tickAnimations (double nowSeconds); // returns true if still animating
    void beginZoomFastPath();
    void endZoomFastPath();

    // Renders the entire TrackArea directly at current state (also used by perf benchmark).
    double lastPaintMillis() const { return lastPaintMs_; }

    // Hit-test helpers exposed for UI tests.
    std::optional<Id> hitTestTrackAt (int localY) const;
    int headerWidth() const { return theme::size::laneHeader; }

    // Callbacks wired by MainComponent (all document changes go through ctx.run).
    std::function<void (Id trackId, bool mute)> onToggleMute;
    std::function<void (Id trackId, bool solo)> onToggleSolo;
    std::function<void (Id trackId, float gainDb)> onCommitGain;
    std::function<void (Id trackId, int targetIndex)> onMoveTrack;
    std::function<void (Id trackId)> onRenameTrack;
    std::function<void (Id trackId, Tick tick)> onOpenPianoRoll;
    std::function<void()> onSelectionChanged;
    std::function<void (const juce::String&)> onHint;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

private:
    struct HeaderParts
    {
        juce::Rectangle<int> row;
        juce::Rectangle<int> nameRect;
        juce::Rectangle<int> infoLeftRect;
        juce::Rectangle<int> infoRightRect;
        juce::Rectangle<int> muteBtn;
        juce::Rectangle<int> soloBtn;
        juce::Rectangle<int> volBar;
        juce::Rectangle<int> meter;
        juce::Rectangle<int> resizeEdge;
    };

    struct TrackMeterState
    {
        float level = 0.0f;
        float smoothed = 0.0f;
        bool sounding = false;
    };

    struct LaneCacheEntry
    {
        TrackPtr track;
        TrackPtr diffMainTrack;
        PeaksPtr peaks;
        double scrollTicks = -1.0;
        double pixelsPerQuarter = -1.0;
        double scale = 0.0;
        int logicalW = 0;
        int logicalH = 0;
        bool showDraft = false;
        std::uint64_t timeSigHash = 0;
        juce::Image image;
        juce::Image dimImage;
    };

    struct HeaderCacheEntry
    {
        TrackPtr track;
        int height = 0;
        double scale = 0.0;
        bool sounding = false;
        bool selected = false;
        bool muted = false;
        bool hoverRow = false;
        bool hoverMute = false;
        bool hoverSolo = false;
        bool draggingVol = false;
        float gainDb = 0.0f;
        juce::Image image;
    };

    enum class DragKind { None, Volume, ResizeTrack, ReorderTrack };

    void scrollBarMoved (juce::ScrollBar*, double newRangeStart) override;
    void updateScrollBar();
    HeaderParts computeHeaderParts (const LaneRow& row, int drawY) const;
    juce::Rectangle<int> laneViewport() const;
    std::uint64_t computeTimeSigHash (const Project&) const;
    float trackDisplayedGainDb (const Track& t) const;
    bool trackMutedBySolo (const Project& p, const Track& t, bool anySolo) const;
    juce::String displaySoundName (const TrackPtr& t) const;

    void ensureLaneCache (LaneCacheEntry& entry, const Project& p, const TrackPtr& track, int trackIdx,
                          int logicalW, int logicalH, double scale, bool showDraft, const TrackPtr& mainTrack);
    void paintLaneContent (juce::Graphics& g, const Project& p, const TrackPtr& track, int trackIdx,
                           int logicalW, int logicalH, double scale, bool showDraft, const TrackPtr& mainTrack);
    void paintHeader (juce::Graphics& g, const Project& p, const LaneRow& row, int drawY,
                      bool anySolo, double scale, float px);

    AppContext& ctx_;
    TimelineView& timeline_;
    juce::ScrollBar vScroll_ { true };

    double playheadTick_ = 0.0;
    double lastPaintMs_ = 0.0;
    bool zoomFastPath_ = false;
    bool lastPlaying_ = false;

    std::unordered_map<Id, TrackMeterState> meters_;
    std::unordered_map<Id, LaneCacheEntry> laneCaches_;
    std::unordered_map<Id, HeaderCacheEntry> headerCaches_;
    mutable std::unordered_map<Id, std::pair<TrackPtr, juce::String>> soundNameCache_;
    std::unordered_map<Id, double> agentGlowUntil_;
    double lastAnimNow_ = 0.0;

    // Interaction state.
    DragKind dragKind_ = DragKind::None;
    Id dragTrackId_ = 0;
    int dragStartY_ = 0;
    int dragStartHeight_ = 0;
    int dragDropIndex_ = -1;
    float dragGainDb_ = 0.0f;
    std::optional<Id> hoverMute_;
    std::optional<Id> hoverSolo_;
    std::optional<Id> hoverTrack_;
    std::unordered_map<Id, float> gainPreviews_;
    juce::String currentTooltip_;
};

} // namespace bl::ui
