// 64 px song overview strip with cached per-track lanes, draggable/resizable viewport frame, and playhead.
#pragma once

#include "TimelineView.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace bl::ui
{

class Overview : public juce::Component
{
public:
    Overview (AppContext& ctx, TimelineView& timeline);

    void invalidateCache();
    void updatePlayhead (double playheadTick);

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;

private:
    enum class DragMode { None, MoveBox, ResizeLeft, ResizeRight };

    juce::Rectangle<int> stripBounds() const;
    double songEndTick() const;
    double tickToStripX (double tick) const;
    double stripXToTick (double x) const;
    juce::Rectangle<float> viewportBoxRect() const;
    void rebuildCache (double scale);

    AppContext& ctx_;
    TimelineView& timeline_;

    juce::Image cache_;
    juce::Image dimCache_;
    juce::Image leftCache_;
    ProjectPtr cachedProject_;
    int cachedW_ = 0;
    int cachedH_ = 0;
    double cachedScale_ = 0.0;
    bool cacheDirty_ = true;

    double playheadTick_ = 0.0;
    bool lastPlaying_ = false;
    DragMode dragMode_ = DragMode::None;
    double dragStartX_ = 0.0;
    double dragStartScroll_ = 0.0;
    double dragStartEnd_ = 0.0;
};

} // namespace bl::ui
