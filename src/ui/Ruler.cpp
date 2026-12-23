#include "Ruler.h"
#include "Theme.h"
#include "core/TimeMap.h"

#include <algorithm>
#include <cmath>

namespace bl::ui
{

Ruler::Ruler (AppContext& ctx, TimelineView& timeline)
    : ctx_ (ctx), timeline_ (timeline)
{
    setTitle (juce::String::fromUTF8 ("小节尺"));
    setOpaque (true);

    followBtn_ = std::make_unique<FlatButton> (juce::String::fromUTF8 ("跟随"), IconKind::Follow, ButtonStyle::Subtle);
    followBtn_->setCornerRadius (3.0f);
    followBtn_->setFontHeight (11.0f);
    followBtn_->setTooltip (juce::String::fromUTF8 ("恢复播放头翻页跟随"));
    followBtn_->onClickAction = [this]
    {
        if (onResumeFollow)
            onResumeFollow();
    };
    addAndMakeVisible (*followBtn_);
    refreshFollowState();
}

void Ruler::updatePlayhead (double playheadTick)
{
    const double oldX = static_cast<double> (theme::size::laneHeader) + timeline_.tickToX (playheadTick_);
    playheadTick_ = std::max (0.0, playheadTick);
    const double newX = static_cast<double> (theme::size::laneHeader) + timeline_.tickToX (playheadTick_);
    if (std::abs (newX - oldX) >= 0.3)
    {
        const int x0 = static_cast<int> (std::floor (std::min (oldX, newX))) - 10;
        const int x1 = static_cast<int> (std::ceil (std::max (oldX, newX))) + 10;
        repaint (juce::Rectangle<int> (x0, 0, x1 - x0, getHeight()).getIntersection (rulerBounds()));
    }
}

void Ruler::refreshFollowState()
{
    const bool following = timeline_.followPlayhead();
    followBtn_->setVisible (! following);
    followBtn_->setStyle (following ? ButtonStyle::Subtle : ButtonStyle::Solid);
    followBtn_->setActiveColour (theme::col::accent);
}

juce::Rectangle<int> Ruler::rulerBounds() const
{
    return getLocalBounds().withTrimmedLeft (theme::size::laneHeader);
}

void Ruler::resized()
{
    followBtn_->setBounds (theme::size::laneHeader - 68, (getHeight() - 22) / 2, 58, 22);
}

Tick Ruler::snapTickToBeat (const TimeMap& tm, double rawTick) const
{
    const Tick t = static_cast<Tick> (std::max (0.0, rawTick));
    const int bar = tm.barAt (t);
    const Tick bs = tm.barStart (bar);
    const Tick beatLen = std::max<Tick> (1, tm.beatTicks (bar));
    const auto beatIdx = static_cast<std::int64_t> (std::llround (static_cast<double> (t - bs) / static_cast<double> (beatLen)));
    return std::max<Tick> (0, bs + beatIdx * beatLen);
}

std::optional<Marker> Ruler::hitTestMarker (juce::Point<float> pos) const
{
    for (const auto& mr : markerRects_)
        if (mr.rect.contains (pos))
            return mr.marker;
    return std::nullopt;
}

void Ruler::ensureStaticCache (const Project& p, double scale)
{
    const auto loop = ctx_.playback.loop();
    const bool valid = staticCache_.isValid()
        && cachedProject_.get() == &p
        && cachedW_ == getWidth() && cachedH_ == getHeight()
        && std::abs (cachedScale_ - scale) < 0.01
        && std::abs (cachedScrollTicks_ - timeline_.scrollTicks()) < 1e-4
        && std::abs (cachedPpqPx_ - timeline_.pixelsPerQuarter()) < 1e-4
        && cachedLoop_ == loop;
    if (valid)
        return;

    const int pw = std::max (1, static_cast<int> (std::ceil (getWidth() * scale)));
    const int ph = std::max (1, static_cast<int> (std::ceil (getHeight() * scale)));
    if (staticCache_.getWidth() != pw || staticCache_.getHeight() != ph)
        staticCache_ = juce::Image (juce::Image::RGB, pw, ph, false);

    cachedProject_ = ctx_.shown();
    cachedW_ = getWidth();
    cachedH_ = getHeight();
    cachedScale_ = scale;
    cachedScrollTicks_ = timeline_.scrollTicks();
    cachedPpqPx_ = timeline_.pixelsPerQuarter();
    cachedLoop_ = loop;
    markerRects_.clear();

    const float px = theme::pixelThickness (scale);
    juce::Graphics g (staticCache_);
    g.addTransform (juce::AffineTransform::scale (static_cast<float> (scale)));
    g.fillAll (theme::col::ruler);

    const auto left = getLocalBounds().withWidth (theme::size::laneHeader);
    g.setColour (theme::col::panel);
    g.fillRect (left);
    g.setColour (theme::col::textDim);
    g.setFont (theme::ui (11.5f));
    g.drawText (juce::String::fromUTF8 ("小节"), 16, 0, left.getWidth() - 80, getHeight(),
                juce::Justification::centredLeft, false);

    g.setColour (theme::col::line);
    g.fillRect (static_cast<float> (left.getRight()) - px, 0.0f, px, static_cast<float> (getHeight()));
    g.fillRect (0.0f, static_cast<float> (getHeight()) - px, static_cast<float> (getWidth()), px);

    const auto rb = rulerBounds();
    if (rb.getWidth() <= 0)
        return;

    g.saveState();
    g.reduceClipRegion (rb);

    const TimeMap& tm = timeline_.timeMapFor (p);
    const double leftX = static_cast<double> (rb.getX());
    const double startTick = std::max (0.0, timeline_.xToTick (0.0));
    const double endTick = std::max (startTick + 1.0, timeline_.xToTick (static_cast<double> (rb.getWidth())));

    if (loop)
    {
        const float lx0 = theme::snapEdge (leftX + timeline_.tickToX (static_cast<double> (loop->first)), scale);
        const float lx1 = theme::snapEdge (leftX + timeline_.tickToX (static_cast<double> (loop->second)), scale);
        if (lx1 > static_cast<float> (rb.getX()) && lx0 < static_cast<float> (rb.getRight()))
        {
            g.setColour (theme::col::loopFill);
            g.fillRect (lx0, 0.0f, std::max (1.0f, lx1 - lx0), static_cast<float> (getHeight()));
            g.setColour (theme::col::loopEdge);
            g.fillRect (lx0, 0.0f, std::max (1.5f, px * 1.5f), static_cast<float> (getHeight()));
            g.fillRect (lx1 - px, 0.0f, std::max (1.5f, px * 1.5f), static_cast<float> (getHeight()));
            g.fillRect (lx0, 0.0f, std::max (1.0f, lx1 - lx0), std::max (2.0f, px * 2.0f));
        }
    }

    const int firstBar = std::max (1, tm.barAt (static_cast<Tick> (startTick)));
    const int lastBar = std::max (firstBar, tm.barAt (static_cast<Tick> (endTick)) + 1);
    const double avgBarPx = std::max (1.0, static_cast<double> (tm.barLength (firstBar)) * timeline_.pixelsPerTick());
    int barStep = 1;
    if (avgBarPx < 14.0) barStep = 8;
    else if (avgBarPx < 28.0) barStep = 4;
    else if (avgBarPx < 48.0) barStep = 2;

    const bool drawBeats = avgBarPx >= 36.0;
    const float h = static_cast<float> (getHeight());

    for (int bar = firstBar; bar <= lastBar; ++bar)
    {
        const Tick bTick = tm.barStart (bar);
        const float bx = theme::snapEdge (leftX + timeline_.tickToX (static_cast<double> (bTick)), scale);
        if (bx < static_cast<float> (rb.getX()) - 60.0f || bx > static_cast<float> (rb.getRight()) + 60.0f)
            continue;

        g.setColour (theme::col::gridBar.brighter (0.15f));
        g.fillRect (bx, h - 14.0f, px, 14.0f);

        if ((bar - 1) % barStep == 0)
        {
            g.setColour (theme::col::textMid);
            g.setFont (theme::digits (12.0f));
            g.drawText (juce::String (bar), static_cast<int> (bx) + 5, 3, 46, 15,
                        juce::Justification::centredLeft, false);
        }

        if (drawBeats)
        {
            const Tick bLen = tm.barLength (bar);
            const Tick step = std::max<Tick> (1, tm.beatTicks (bar));
            g.setColour (theme::col::gridBeat.brighter (0.20f));
            for (Tick bt = bTick + step; bt < bTick + bLen; bt += step)
            {
                const float tx = theme::snapEdge (leftX + timeline_.tickToX (static_cast<double> (bt)), scale);
                g.fillRect (tx, h - 6.0f, px, 6.0f);
            }
        }
    }

    for (const auto& m : p.markers)
    {
        const float mx = theme::snapEdge (leftX + timeline_.tickToX (static_cast<double> (m.tick)), scale);
        if (mx < static_cast<float> (rb.getX()) - 140.0f || mx > static_cast<float> (rb.getRight()) + 20.0f)
            continue;

        const juce::String text = juce::String::fromUTF8 (m.text.c_str());
        juce::GlyphArrangement glyphs;
        glyphs.addLineOfText (theme::ui (10.5f, true), text, 0.0f, 0.0f);
        const float mw = std::max (28.0f, std::ceil (glyphs.getBoundingBox (0, -1, true).getWidth()) + 12.0f);
        const juce::Rectangle<float> pill (mx + 2.0f, 17.0f, mw, 15.0f);
        g.setColour (theme::col::accent);
        g.fillRoundedRectangle (pill, 2.5f);
        g.setColour (theme::col::well);
        g.setFont (theme::ui (10.5f, true));
        g.drawText (text, pill.toNearestInt(), juce::Justification::centred, true);
        markerRects_.push_back ({ m, pill });
    }

    g.restoreState();
}

void Ruler::paint (juce::Graphics& g)
{
    const double scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    const auto p = ctx_.shown();
    if (! p)
    {
        g.fillAll (theme::col::ruler);
        return;
    }

    ensureStaticCache (*p, scale);
    g.drawImageAt (staticCache_, 0, 0);

    const auto rb = rulerBounds();
    if (rb.getWidth() <= 0)
        return;

    const float h = static_cast<float> (getHeight());
    const float phX = theme::snapEdge (static_cast<double> (rb.getX()) + timeline_.tickToX (playheadTick_), scale);
    if (phX >= static_cast<float> (rb.getX()) - 8.0f && phX <= static_cast<float> (rb.getRight()) + 8.0f)
    {
        g.saveState();
        g.reduceClipRegion (rb);
        g.setColour (theme::col::playhead);
        juce::Path tri;
        tri.addTriangle (phX - 5.5f, h - 8.5f, phX + 5.5f, h - 8.5f, phX, h - 0.5f);
        g.fillPath (tri);
        g.restoreState();
    }
}

void Ruler::mouseDown (const juce::MouseEvent& e)
{
    if (! rulerBounds().contains (e.getPosition()))
        return;
    const auto p = ctx_.shown();
    if (! p)
        return;

    const double rawTick = std::max (0.0, timeline_.xToTick (static_cast<double> (e.x - theme::size::laneHeader)));
    const TimeMap& tm = timeline_.timeMapFor (*p);
    dragAnchorTick_ = e.mods.isShiftDown() ? static_cast<Tick> (std::llround (rawTick)) : snapTickToBeat (tm, rawTick);
    dragging_ = true;
    dragMoved_ = false;
}

void Ruler::mouseDrag (const juce::MouseEvent& e)
{
    if (! dragging_)
        return;
    const auto p = ctx_.shown();
    if (! p)
        return;
    if (std::abs (e.getDistanceFromDragStartX()) < 5 && ! dragMoved_)
        return;

    dragMoved_ = true;
    const double rawTick = std::max (0.0, timeline_.xToTick (static_cast<double> (e.x - theme::size::laneHeader)));
    const TimeMap& tm = timeline_.timeMapFor (*p);
    const Tick curTick = e.mods.isShiftDown() ? static_cast<Tick> (std::llround (rawTick)) : snapTickToBeat (tm, rawTick);
    const Tick lo = std::min (dragAnchorTick_, curTick);
    const Tick hi = std::max (dragAnchorTick_, curTick);
    if (hi > lo && onLoopChanged)
    {
        onLoopChanged (std::make_pair (lo, hi));
        repaint();
    }
}

void Ruler::mouseUp (const juce::MouseEvent& e)
{
    if (! dragging_)
        return;
    dragging_ = false;
    if (! dragMoved_)
    {
        const double rawTick = std::max (0.0, timeline_.xToTick (static_cast<double> (e.x - theme::size::laneHeader)));
        if (onSeek)
            onSeek (static_cast<Tick> (std::llround (rawTick)));
    }
}

void Ruler::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (! rulerBounds().contains (e.getPosition()))
        return;

    if (const auto m = hitTestMarker (e.position))
    {
        if (onRenameMarker)
            onRenameMarker (*m);
        return;
    }

    if (const auto loop = ctx_.playback.loop())
    {
        const double clickTick = timeline_.xToTick (static_cast<double> (e.x - theme::size::laneHeader));
        if (clickTick >= static_cast<double> (loop->first) && clickTick <= static_cast<double> (loop->second))
        {
            if (onLoopChanged)
                onLoopChanged (std::nullopt);
            repaint();
        }
    }
}

} // namespace bl::ui
