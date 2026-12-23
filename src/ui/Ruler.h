// 36 px bar/beat ruler with markers, loop selection, seek/loop drag, follow button, and playhead triangle.
#pragma once

#include "TimelineView.h"
#include "controls/Controls.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace bl::ui
{

class Ruler : public juce::Component
{
public:
    Ruler (AppContext& ctx, TimelineView& timeline);

    void updatePlayhead (double playheadTick);
    void refreshFollowState();

    std::function<void (Tick)> onSeek;
    std::function<void (std::optional<std::pair<Tick, Tick>>)> onLoopChanged;
    std::function<void()> onResumeFollow;
    std::function<void (const Marker&)> onRenameMarker;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;

private:
    struct MarkerRect { Marker marker; juce::Rectangle<float> rect; };

    juce::Rectangle<int> rulerBounds() const;
    Tick snapTickToBeat (const TimeMap& tm, double rawTick) const;
    std::optional<Marker> hitTestMarker (juce::Point<float> pos) const;
    void ensureStaticCache (const Project& p, double scale);

    AppContext& ctx_;
    TimelineView& timeline_;
    std::unique_ptr<FlatButton> followBtn_;

    juce::Image staticCache_;
    ProjectPtr cachedProject_;
    double cachedScrollTicks_ = -1.0;
    double cachedPpqPx_ = -1.0;
    double cachedScale_ = 0.0;
    std::optional<std::pair<Tick, Tick>> cachedLoop_;
    int cachedW_ = 0;
    int cachedH_ = 0;

    double playheadTick_ = 0.0;
    bool dragging_ = false;
    bool dragMoved_ = false;
    Tick dragAnchorTick_ = 0;
    mutable std::vector<MarkerRect> markerRects_;
};

} // namespace bl::ui
