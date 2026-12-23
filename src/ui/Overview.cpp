#include "Overview.h"
#include "Theme.h"

#include <optional>
#include <algorithm>
#include <cmath>

namespace bl::ui
{

Overview::Overview (AppContext& ctx, TimelineView& timeline)
    : ctx_ (ctx), timeline_ (timeline)
{
    setTitle (juce::String::fromUTF8 ("全曲总览"));
    setOpaque (true);
}

void Overview::invalidateCache()
{
    cacheDirty_ = true;
    repaint();
}

void Overview::updatePlayhead (double playheadTick)
{
    const double oldX = tickToStripX (playheadTick_);
    playheadTick_ = std::max (0.0, playheadTick);
    const double newX = tickToStripX (playheadTick_);
    const bool playing = ctx_.playback.playing();
    if (std::abs (newX - oldX) >= 0.4 || playing != lastPlaying_)
        repaint (stripBounds());
    lastPlaying_ = playing;
}

juce::Rectangle<int> Overview::stripBounds() const
{
    return getLocalBounds().withTrimmedLeft (theme::size::laneHeader);
}

double Overview::songEndTick() const
{
    const auto p = ctx_.shown();
    if (! p)
        return 1.0;
    const double end = static_cast<double> (p->endTick());
    const double minSpan = static_cast<double> (std::max (1, p->ppq)) * 16.0;
    return std::max (end, minSpan);
}

double Overview::tickToStripX (double tick) const
{
    const auto s = stripBounds();
    if (s.getWidth() <= 0)
        return static_cast<double> (s.getX());
    return static_cast<double> (s.getX()) + std::clamp (tick / songEndTick(), 0.0, 1.0) * static_cast<double> (s.getWidth());
}

double Overview::stripXToTick (double x) const
{
    const auto s = stripBounds();
    if (s.getWidth() <= 0)
        return 0.0;
    const double norm = std::clamp ((x - static_cast<double> (s.getX())) / static_cast<double> (s.getWidth()), 0.0, 1.0);
    return norm * songEndTick();
}

juce::Rectangle<float> Overview::viewportBoxRect() const
{
    const auto s = stripBounds();
    if (s.getWidth() <= 0)
        return {};
    const double end = songEndTick();
    const double startTick = std::clamp (timeline_.scrollTicks(), 0.0, end);
    const double stopTick = std::clamp (timeline_.scrollTicks() + timeline_.visibleTicks(), startTick, end);
    const float x0 = static_cast<float> (tickToStripX (startTick));
    const float x1 = static_cast<float> (tickToStripX (stopTick));
    const float w = std::max (10.0f, x1 - x0);
    return { x0, static_cast<float> (s.getY() + 1), w, static_cast<float> (s.getHeight() - 2) };
}

void Overview::rebuildCache (double scale)
{
    const auto s = stripBounds();
    const int pw = std::max (1, static_cast<int> (std::ceil (s.getWidth() * scale)));
    const int ph = std::max (1, static_cast<int> (std::ceil (s.getHeight() * scale)));
    if (cache_.getWidth() != pw || cache_.getHeight() != ph)
    {
        cache_ = juce::Image (juce::Image::RGB, pw, ph, true);
        dimCache_ = juce::Image (juce::Image::RGB, pw, ph, true);
    }
    else
    {
        cache_.clear (cache_.getBounds(), theme::col::well);
    }

    const auto p = ctx_.shown();
    cachedProject_ = p;
    cachedW_ = s.getWidth();
    cachedH_ = s.getHeight();
    cachedScale_ = scale;
    cacheDirty_ = false;

    // Drawing reaches the image only when its Graphics is gone, so `painter` must end before cache_ is copied.
    std::optional<juce::Graphics> painter (std::in_place, cache_);
    auto& ig = *painter;
    ig.addTransform (juce::AffineTransform::scale (static_cast<float> (scale)));
    ig.fillAll (theme::col::well);

    // Build left summary column cache even for empty projects.
    const int lpw = std::max (1, static_cast<int> (std::ceil (theme::size::laneHeader * scale)));
    const int lph = std::max (1, static_cast<int> (std::ceil (getHeight() * scale)));
    leftCache_ = juce::Image (juce::Image::RGB, lpw, lph, false);
    {
        juce::Graphics lg (leftCache_);
        lg.addTransform (juce::AffineTransform::scale (static_cast<float> (scale)));
        const float px = theme::pixelThickness (scale);
        lg.fillAll (theme::col::panel);
        lg.setColour (theme::col::line);
        lg.fillRect (static_cast<float> (theme::size::laneHeader) - px, 0.0f, px, static_cast<float> (getHeight()));
        lg.fillRect (0.0f, static_cast<float> (getHeight()) - px, static_cast<float> (theme::size::laneHeader), px);
        lg.setColour (theme::col::textMid);
        lg.setFont (theme::ui (11.5f, true));
        lg.drawText (juce::String::fromUTF8 ("全曲总览"), 16, 15, theme::size::laneHeader - 28, 16,
                     juce::Justification::centredLeft, false);
        const int trackCountText = p ? static_cast<int> (p->tracks.size()) : 0;
        const std::size_t noteCountText = p ? p->noteCount() : 0;
        const juce::String summary = juce::String (trackCountText)
            + juce::String::fromUTF8 (" 条音轨 · ")
            + theme::formatCount (noteCountText)
            + juce::String::fromUTF8 (" 个音符");
        lg.setColour (theme::col::textDim);
        lg.setFont (theme::ui (11.0f));
        lg.drawText (summary, 16, 33, theme::size::laneHeader - 28, 16,
                     juce::Justification::centredLeft, true);
    }

    if (! p || p->tracks.empty())
    {
        painter.reset();
        dimCache_ = cache_.createCopy();
        return;
    }

    const double end = songEndTick();
    const int trackCount = static_cast<int> (p->tracks.size());
    const float padY = 4.0f;
    const float availH = static_cast<float> (s.getHeight()) - padY * 2.0f;
    const float rowStep = availH / static_cast<float> (trackCount);
    const float barH = std::max (1.2f, std::min (4.0f, rowStep - 0.6f));
    const float w = static_cast<float> (s.getWidth());

    for (int i = 0; i < trackCount; ++i)
    {
        const auto& tr = *p->tracks[static_cast<std::size_t> (i)];
        const float y = padY + static_cast<float> (i) * rowStep + (rowStep - barH) * 0.5f;
        const auto col = theme::track (trackColor (*p, i)).withAlpha (tr.mix.mute ? 0.25f : 0.88f);

        // Coalesce notes into pixel columns to keep even 100k-note songs instant.
        const int maxCols = std::max (1, s.getWidth());
        std::vector<std::uint8_t> covered (static_cast<std::size_t> (maxCols), 0);
        for (const auto& n : tr.notes)
        {
            const int c0 = std::clamp (static_cast<int> (n.start / end * w), 0, maxCols - 1);
            const int c1 = std::clamp (static_cast<int> (n.end() / end * w), c0, maxCols - 1);
            const std::uint8_t v = static_cast<std::uint8_t> (std::clamp (static_cast<int> (n.vel), 32, 127));
            for (int c = c0; c <= c1; ++c)
                if (v > covered[static_cast<std::size_t> (c)])
                    covered[static_cast<std::size_t> (c)] = v;
        }

        int runStart = -1;
        for (int c = 0; c <= maxCols; ++c)
        {
            const bool active = c < maxCols && covered[static_cast<std::size_t> (c)] > 0;
            if (active && runStart < 0)
            {
                runStart = c;
            }
            else if (! active && runStart >= 0)
            {
                ig.setColour (col);
                ig.fillRect (static_cast<float> (runStart), y, static_cast<float> (c - runStart), barH);
                runStart = -1;
            }
        }
    }

    // Build pre-dimmed opaque RGB twin so per-frame painting does zero alpha blending.
    painter.reset();
    dimCache_ = cache_.createCopy();
    {
        juce::Graphics dg (dimCache_);
        dg.setColour (theme::col::unplayedVeil);
        dg.fillRect (dimCache_.getBounds());
    }
}

void Overview::resized()
{
    cacheDirty_ = true;
}

void Overview::paint (juce::Graphics& g)
{
    const double scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    const float px = theme::pixelThickness (scale);

    const auto s = stripBounds();
    if (s.getWidth() <= 0 || s.getHeight() <= 0)
        return;

    const auto p = ctx_.shown();
    if (cacheDirty_ || cachedProject_ != p || cachedW_ != s.getWidth() || cachedH_ != s.getHeight()
        || std::abs (cachedScale_ - scale) > 0.01 || ! leftCache_.isValid())
    {
        rebuildCache (scale);
    }

    g.drawImageAt (leftCache_, 0, 0);

    // Blit opaque bright left slice and pre-dimmed opaque right slice (zero per-frame alpha blend).
    const float phX = theme::snapEdge (tickToStripX (playheadTick_), scale);
    const int phLogical = ctx_.playback.playing() ? std::clamp (static_cast<int> (std::llround (phX)) - s.getX(), 0, s.getWidth())
                                                  : s.getWidth();
    const int phPx = std::clamp (static_cast<int> (std::llround (static_cast<double> (phLogical) * scale)),
                                 0, cache_.getWidth());
    if (phPx > 0)
        g.drawImage (cache_, s.getX(), s.getY(), phLogical, s.getHeight(), 0, 0, phPx, cache_.getHeight());
    if (phPx < cache_.getWidth())
        g.drawImage (dimCache_, s.getX() + phLogical, s.getY(), s.getWidth() - phLogical, s.getHeight(),
                     phPx, 0, cache_.getWidth() - phPx, cache_.getHeight());

    // Visible range frame.
    if (p && p->endTick() > 0)
    {
        const auto box = viewportBoxRect();
        g.setColour (theme::col::white.withAlpha (0.06f));
        g.fillRect (box);
        g.setColour (theme::col::white.withAlpha (0.85f));
        g.drawRect (box, std::max (1.2f, px * 1.4f));
    }

    // Playhead line.
    g.setColour (theme::col::playhead);
    g.fillRect (phX - px * 0.5f, static_cast<float> (s.getY()), std::max (1.5f, px * 1.5f),
                static_cast<float> (s.getHeight()));

    // Bottom divider over strip.
    g.setColour (theme::col::line);
    g.fillRect (static_cast<float> (s.getX()), static_cast<float> (getHeight()) - px,
                static_cast<float> (s.getWidth()), px);
}

void Overview::mouseMove (const juce::MouseEvent& e)
{
    if (! stripBounds().contains (e.getPosition()))
    {
        setMouseCursor (juce::MouseCursor::NormalCursor);
        return;
    }
    const auto box = viewportBoxRect();
    const float edge = 6.0f;
    if (std::abs (static_cast<float> (e.x) - box.getX()) <= edge
        || std::abs (static_cast<float> (e.x) - box.getRight()) <= edge)
        setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
    else if (box.contains (e.position))
        setMouseCursor (juce::MouseCursor::DraggingHandCursor);
    else
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
}

void Overview::mouseDown (const juce::MouseEvent& e)
{
    if (! stripBounds().contains (e.getPosition()))
        return;

    const auto box = viewportBoxRect();
    const float edge = 6.0f;
    dragStartX_ = static_cast<double> (e.x);
    dragStartScroll_ = timeline_.scrollTicks();
    dragStartEnd_ = timeline_.scrollTicks() + timeline_.visibleTicks();

    if (std::abs (static_cast<float> (e.x) - box.getX()) <= edge)
    {
        dragMode_ = DragMode::ResizeLeft;
    }
    else if (std::abs (static_cast<float> (e.x) - box.getRight()) <= edge)
    {
        dragMode_ = DragMode::ResizeRight;
    }
    else if (box.contains (e.position))
    {
        dragMode_ = DragMode::MoveBox;
    }
    else
    {
        const double centerTick = stripXToTick (static_cast<double> (e.x));
        const double vis = timeline_.visibleTicks();
        timeline_.setScrollTicksFromUser (std::max (0.0, centerTick - vis * 0.5));
        dragMode_ = DragMode::MoveBox;
        dragStartScroll_ = timeline_.scrollTicks();
        dragStartEnd_ = timeline_.scrollTicks() + vis;
    }
    repaint();
}

void Overview::mouseDrag (const juce::MouseEvent& e)
{
    if (dragMode_ == DragMode::None)
        return;

    const auto s = stripBounds();
    const double deltaTicks = (static_cast<double> (e.x) - dragStartX_) / std::max (1.0, static_cast<double> (s.getWidth())) * songEndTick();
    const double minSpan = static_cast<double> (timeline_.ppq()) * 2.0;

    if (dragMode_ == DragMode::MoveBox)
    {
        timeline_.setScrollTicksFromUser (std::clamp (dragStartScroll_ + deltaTicks, 0.0,
                                                      std::max (0.0, songEndTick() - timeline_.visibleTicks() * 0.25)));
    }
    else if (dragMode_ == DragMode::ResizeLeft)
    {
        const double nextStart = std::clamp (dragStartScroll_ + deltaTicks, 0.0, dragStartEnd_ - minSpan);
        timeline_.pauseFollow();
        timeline_.zoomToRange (nextStart, dragStartEnd_);
    }
    else if (dragMode_ == DragMode::ResizeRight)
    {
        const double nextEnd = std::max (dragStartScroll_ + minSpan, dragStartEnd_ + deltaTicks);
        timeline_.pauseFollow();
        timeline_.zoomToRange (dragStartScroll_, nextEnd);
    }
    repaint();
}

void Overview::mouseUp (const juce::MouseEvent&)
{
    dragMode_ = DragMode::None;
}

} // namespace bl::ui
