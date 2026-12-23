#include "Controls.h"
#include "ui/Theme.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

namespace bl::ui
{

namespace
{

double steadyNow()
{
    using Clock = std::chrono::steady_clock;
    return std::chrono::duration<double> (Clock::now().time_since_epoch()).count();
}

void drawVectorIcon (juce::Graphics& g, IconKind icon, juce::Rectangle<float> box, juce::Colour col)
{
    g.setColour (col);
    const float cx = box.getCentreX();
    const float cy = box.getCentreY();
    const float r = std::min (box.getWidth(), box.getHeight()) * 0.36f;

    switch (icon)
    {
        case IconKind::Stop:
            g.fillRoundedRectangle (cx - r * 0.85f, cy - r * 0.85f, r * 1.7f, r * 1.7f, 1.5f);
            break;

        case IconKind::Play:
        {
            juce::Path p;
            p.addTriangle (cx - r * 0.72f, cy - r * 0.95f,
                           cx - r * 0.72f, cy + r * 0.95f,
                           cx + r * 0.98f, cy);
            g.fillPath (p);
            break;
        }

        case IconKind::Loop:
        {
            juce::Path p;
            const float w = r * 1.15f;
            const float h = r * 0.65f;
            p.startNewSubPath (cx - w + 2.0f, cy - h);
            p.lineTo (cx + w - 2.0f, cy - h);
            p.quadraticTo (cx + w, cy - h, cx + w, cy - h + 2.0f);
            p.lineTo (cx + w, cy + 1.0f);
            p.startNewSubPath (cx + w - 2.0f, cy + h);
            p.lineTo (cx - w + 2.0f, cy + h);
            p.quadraticTo (cx - w, cy + h, cx - w, cy + h - 2.0f);
            p.lineTo (cx - w, cy - 1.0f);
            g.strokePath (p, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            juce::Path a1, a2;
            a1.addTriangle (cx + w - 3.5f, cy - h - 2.8f, cx + w + 1.8f, cy - h, cx + w - 3.5f, cy - h + 2.8f);
            a2.addTriangle (cx - w + 3.5f, cy + h - 2.8f, cx - w - 1.8f, cy + h, cx - w + 3.5f, cy + h + 2.8f);
            g.fillPath (a1);
            g.fillPath (a2);
            break;
        }

        case IconKind::Metronome:
        {
            juce::Path body;
            body.startNewSubPath (cx - r * 0.35f, cy - r * 0.95f);
            body.lineTo (cx + r * 0.35f, cy - r * 0.95f);
            body.lineTo (cx + r * 0.85f, cy + r * 0.95f);
            body.lineTo (cx - r * 0.85f, cy + r * 0.95f);
            body.closeSubPath();
            g.strokePath (body, juce::PathStrokeType (1.4f, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded));
            g.drawLine (cx, cy + r * 0.55f, cx + r * 0.65f, cy - r * 0.72f, 1.5f);
            g.fillEllipse (cx + r * 0.38f - 1.8f, cy - r * 0.32f - 1.8f, 3.6f, 3.6f);
            break;
        }

        case IconKind::Follow:
        {
            g.drawLine (cx - r, cy, cx + r * 0.35f, cy, 1.5f);
            juce::Path tri;
            tri.addTriangle (cx + r * 0.1f, cy - r * 0.65f, cx + r * 0.1f, cy + r * 0.65f, cx + r, cy);
            g.fillPath (tri);
            g.drawLine (cx + r, cy - r * 0.85f, cx + r, cy + r * 0.85f, 1.4f);
            break;
        }

        case IconKind::Close:
        {
            const float d = r * 0.7f;
            g.drawLine (cx - d, cy - d, cx + d, cy + d, 1.5f);
            g.drawLine (cx + d, cy - d, cx - d, cy + d, 1.5f);
            break;
        }

        case IconKind::Score:
        {
            for (int i = -1; i <= 1; ++i)
                g.fillRect (cx - r * 0.85f, cy + static_cast<float> (i) * r * 0.48f - 0.6f, r * 1.7f, 1.2f);
            g.fillEllipse (cx - r * 0.45f, cy + r * 0.1f, r * 0.65f, r * 0.45f);
            g.fillRect (cx + r * 0.12f, cy - r * 0.85f, 1.4f, r * 1.2f);
            break;
        }

        case IconKind::Sound:
        {
            for (int i = -2; i <= 2; ++i)
            {
                const float h = (i == 0 ? 1.0f : (std::abs (i) == 1 ? 0.65f : 0.35f)) * r * 1.6f;
                g.fillRoundedRectangle (cx + static_cast<float> (i) * r * 0.42f - 0.9f, cy - h * 0.5f, 1.8f, h, 0.9f);
            }
            break;
        }

        case IconKind::Agent:
        {
            g.drawRoundedRectangle (cx - r * 0.8f, cy - r * 0.6f, r * 1.6f, r * 1.2f, 2.5f, 1.4f);
            g.fillEllipse (cx - r * 0.42f, cy - r * 0.18f, r * 0.28f, r * 0.28f);
            g.fillEllipse (cx + r * 0.14f, cy - r * 0.18f, r * 0.28f, r * 0.28f);
            g.fillRect (cx - 0.7f, cy - r * 1.0f, 1.4f, r * 0.4f);
            break;
        }

        case IconKind::Import:
        {
            g.drawLine (cx, cy - r * 0.9f, cx, cy + r * 0.3f, 1.6f);
            juce::Path arrow;
            arrow.startNewSubPath (cx - r * 0.45f, cy - r * 0.1f);
            arrow.lineTo (cx, cy + r * 0.35f);
            arrow.lineTo (cx + r * 0.45f, cy - r * 0.1f);
            g.strokePath (arrow, juce::PathStrokeType (1.6f));
            g.drawLine (cx - r * 0.85f, cy + r * 0.78f, cx + r * 0.85f, cy + r * 0.78f, 1.5f);
            break;
        }

        case IconKind::Folder:
        {
            juce::Path f;
            f.startNewSubPath (cx - r * 0.85f, cy - r * 0.55f);
            f.lineTo (cx - r * 0.2f, cy - r * 0.55f);
            f.lineTo (cx, cy - r * 0.3f);
            f.lineTo (cx + r * 0.85f, cy - r * 0.3f);
            f.lineTo (cx + r * 0.85f, cy + r * 0.7f);
            f.lineTo (cx - r * 0.85f, cy + r * 0.7f);
            f.closeSubPath();
            g.strokePath (f, juce::PathStrokeType (1.4f));
            break;
        }

        case IconKind::NewFile:
        {
            juce::Path doc;
            doc.startNewSubPath (cx - r * 0.65f, cy - r * 0.85f);
            doc.lineTo (cx + r * 0.25f, cy - r * 0.85f);
            doc.lineTo (cx + r * 0.65f, cy - r * 0.45f);
            doc.lineTo (cx + r * 0.65f, cy + r * 0.85f);
            doc.lineTo (cx - r * 0.65f, cy + r * 0.85f);
            doc.closeSubPath();
            g.strokePath (doc, juce::PathStrokeType (1.4f));
            break;
        }

        case IconKind::None:
            break;
    }
}

} // namespace

// ---------------------------------------------------------------- FlatButton
FlatButton::FlatButton (const juce::String& label, IconKind icon, ButtonStyle style)
    : juce::Button (label), icon_ (icon), style_ (style)
{
    setTitle (label);
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
    onClick = [this]
    {
        if (onClickAction)
            onClickAction();
    };
}

void FlatButton::setIcon (IconKind icon)
{
    if (icon_ != icon)
    {
        icon_ = icon;
        repaint();
    }
}

void FlatButton::setStyle (ButtonStyle style)
{
    if (style_ != style)
    {
        style_ = style;
        repaint();
    }
}

void FlatButton::setActiveColour (juce::Colour col, bool alwaysTint)
{
    activeColour_ = col;
    alwaysTint_ = alwaysTint;
    repaint();
}

void FlatButton::setCornerRadius (float r)
{
    radius_ = r;
    repaint();
}

void FlatButton::setFontHeight (float h)
{
    fontHeight_ = h;
    repaint();
}

void FlatButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    const double scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    const bool toggled = getToggleState();
    const bool enabled = isEnabled();
    const juce::String text = getButtonText();

    const bool valid = cache_.isValid()
        && cachedW_ == getWidth() && cachedH_ == getHeight()
        && std::abs (cachedScale_ - scale) < 0.01
        && cachedToggled_ == toggled && cachedHighlighted_ == highlighted
        && cachedDown_ == down && cachedEnabled_ == enabled
        && cachedText_ == text && cachedIcon_ == icon_ && cachedStyle_ == style_;
    if (valid)
    {
        g.drawImageAt (cache_, 0, 0);
        return;
    }

    const int pw = std::max (1, static_cast<int> (std::ceil (getWidth() * scale)));
    const int ph = std::max (1, static_cast<int> (std::ceil (getHeight() * scale)));
    if (cache_.getWidth() != pw || cache_.getHeight() != ph || cache_.getFormat() != juce::Image::ARGB)
        cache_ = juce::Image (juce::Image::ARGB, pw, ph, true);
    else
        cache_.clear (cache_.getBounds());

    cachedW_ = getWidth();
    cachedH_ = getHeight();
    cachedScale_ = scale;
    cachedToggled_ = toggled;
    cachedHighlighted_ = highlighted;
    cachedDown_ = down;
    cachedEnabled_ = enabled;
    cachedText_ = text;
    cachedIcon_ = icon_;
    cachedStyle_ = style_;

    juce::Graphics cg (cache_);
    cg.addTransform (juce::AffineTransform::scale (static_cast<float> (scale)));

    auto bounds = getLocalBounds().toFloat().reduced (0.5f);

    juce::Colour bg = theme::col::transparent;
    juce::Colour border = theme::col::transparent;
    juce::Colour fg = theme::col::textMid;

    switch (style_)
    {
        case ButtonStyle::Subtle:
            bg = toggled ? (activeColour_.value_or (theme::col::controlActive))
                         : (down ? theme::col::controlDown : (highlighted ? theme::col::controlHover : theme::col::transparent));
            border = toggled ? theme::col::line.brighter (0.18f)
                             : (highlighted ? theme::col::line : theme::col::transparent);
            fg = toggled ? theme::col::text : (highlighted ? theme::col::text : theme::col::textMid);
            break;

        case ButtonStyle::Solid:
            bg = toggled ? activeColour_.value_or (theme::col::controlActive)
                         : (down ? theme::col::controlDown : (highlighted ? theme::col::controlHover : theme::col::control));
            border = toggled ? activeColour_.value_or (theme::col::accent).withAlpha (0.75f) : theme::col::line;
            fg = theme::col::text;
            break;

        case ButtonStyle::Accent:
            bg = down ? theme::col::accent.darker (0.15f)
                      : (highlighted ? theme::col::accent.brighter (0.10f) : theme::col::accent);
            border = theme::col::accent;
            fg = theme::col::well;
            break;

        case ButtonStyle::Agent:
            bg = toggled ? theme::col::agent.withAlpha (0.28f)
                         : (down ? theme::col::agent.withAlpha (0.22f)
                                 : (highlighted ? theme::col::agent.withAlpha (0.20f) : theme::col::agent.withAlpha (0.12f)));
            border = theme::col::agent.withAlpha (toggled ? 0.90f : 0.55f);
            fg = theme::col::agent;
            break;

        case ButtonStyle::Danger:
            bg = down ? theme::col::danger.darker (0.18f)
                      : (highlighted ? theme::col::danger.withAlpha (0.24f) : theme::col::danger.withAlpha (0.12f));
            border = theme::col::danger.withAlpha (0.55f);
            fg = theme::col::danger;
            break;

        case ButtonStyle::Transport:
            bg = toggled ? activeColour_.value_or (theme::col::controlActive).withAlpha (0.22f)
                         : (down ? theme::col::controlDown : (highlighted ? theme::col::controlHover : theme::col::transparent));
            border = toggled ? activeColour_.value_or (theme::col::accent).withAlpha (0.65f) : theme::col::transparent;
            fg = toggled ? activeColour_.value_or (theme::col::play)
                         : ((alwaysTint_ && activeColour_.has_value())
                                ? activeColour_->withAlpha (highlighted ? 1.0f : 0.85f)
                                : (highlighted ? theme::col::text : theme::col::textMid));
            break;
    }

    if (! enabled)
    {
        if (style_ == ButtonStyle::Subtle || style_ == ButtonStyle::Transport)
        {
            bg = theme::col::transparent;
            border = theme::col::transparent;
        }
        else
        {
            bg = theme::col::control;
            border = theme::col::line;
        }
        fg = theme::col::textDim.withAlpha (0.75f);
    }

    if (! bg.isTransparent())
    {
        cg.setColour (bg);
        cg.fillRoundedRectangle (bounds, radius_);
    }
    if (! border.isTransparent())
    {
        cg.setColour (border);
        cg.drawRoundedRectangle (bounds, radius_, 1.0f);
    }

    if (icon_ != IconKind::None && text.isEmpty())
    {
        drawVectorIcon (cg, icon_, bounds.reduced (3.0f), fg);
    }
    else if (icon_ != IconKind::None)
    {
        const float iconBoxW = std::min (18.0f, bounds.getHeight() * 0.72f);
        juce::GlyphArrangement glyphs;
        glyphs.addLineOfText (theme::ui (fontHeight_, style_ == ButtonStyle::Accent), text, 0.0f, 0.0f);
        const float textW = glyphs.getBoundingBox (0, -1, true).getWidth();
        const float gap = 5.0f;
        const float totalW = iconBoxW + gap + textW;
        const float startX = bounds.getCentreX() - totalW * 0.5f;
        drawVectorIcon (cg, icon_, { startX, bounds.getCentreY() - iconBoxW * 0.5f, iconBoxW, iconBoxW }, fg);
        cg.setColour (fg);
        cg.setFont (theme::ui (fontHeight_, style_ == ButtonStyle::Accent));
        cg.drawText (text, static_cast<int> (startX + iconBoxW + gap), static_cast<int> (bounds.getY()),
                     static_cast<int> (std::ceil (textW + 4.0f)), static_cast<int> (bounds.getHeight()),
                     juce::Justification::centredLeft, false);
    }
    else
    {
        cg.setColour (fg);
        cg.setFont (theme::ui (fontHeight_, style_ == ButtonStyle::Accent || toggled));
        cg.drawText (text, getLocalBounds(), juce::Justification::centred, true);
    }

    g.drawImageAt (cache_, 0, 0);
}

// ---------------------------------------------------------------- SwitchPill
SwitchPill::SwitchPill (const juce::String& label, bool initial)
    : label_ (label), on_ (initial), activeBg_ (theme::col::controlActive), activeFg_ (theme::col::text)
{
    setTitle (label);
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
}

void SwitchPill::setState (bool on, bool notify)
{
    if (on_ == on)
        return;
    on_ = on;
    repaint();
    if (notify && onChange)
        onChange (on_);
}

void SwitchPill::setActiveColours (juce::Colour bg, juce::Colour fg)
{
    activeBg_ = bg;
    activeFg_ = fg;
    repaint();
}

void SwitchPill::setCornerRadius (float r)
{
    radius_ = r;
    repaint();
}

void SwitchPill::paint (juce::Graphics& g)
{
    const auto r = getLocalBounds().toFloat().reduced (0.5f);
    const juce::Colour bg = on_ ? activeBg_
                                : (down_ ? theme::col::controlDown
                                         : (hover_ ? theme::col::controlHover : theme::col::control));
    g.setColour (bg);
    g.fillRoundedRectangle (r, radius_);
    g.setColour (on_ ? activeBg_.brighter (0.20f) : theme::col::line);
    g.drawRoundedRectangle (r, radius_, 1.0f);
    g.setColour (on_ ? activeFg_ : theme::col::textMid);
    g.setFont (theme::ui (std::min (11.5f, static_cast<float> (getHeight()) * 0.62f), on_));
    g.drawText (label_, getLocalBounds(), juce::Justification::centred, false);
}

void SwitchPill::mouseEnter (const juce::MouseEvent&)
{
    hover_ = true;
    repaint();
}

void SwitchPill::mouseExit (const juce::MouseEvent&)
{
    hover_ = false;
    down_ = false;
    repaint();
}

void SwitchPill::mouseDown (const juce::MouseEvent&)
{
    down_ = true;
    repaint();
}

void SwitchPill::mouseUp (const juce::MouseEvent& e)
{
    const bool wasDown = down_;
    down_ = false;
    if (wasDown && getLocalBounds().contains (e.getPosition()))
        setState (! on_, true);
    else
        repaint();
}

// ---------------------------------------------------------------- DragNumberBox
DragNumberBox::DragNumberBox (double minVal, double maxVal, double initial, double step,
                              const juce::String& suffix, int decimals)
    : min_ (minVal), max_ (maxVal), value_ (std::clamp (initial, minVal, maxVal)),
      step_ (step), decimals_ (decimals), suffix_ (suffix)
{
    setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
}

void DragNumberBox::setValue (double val, bool notify)
{
    const double clamped = std::clamp (val, min_, max_);
    if (std::abs (clamped - value_) < 1e-9)
        return;
    value_ = clamped;
    repaint();
    if (notify && onChange)
        onChange (value_);
}

juce::String DragNumberBox::formatted() const
{
    char buf[64] {};
    std::snprintf (buf, sizeof (buf), "%.*f", decimals_, value_);
    return juce::String (buf) + suffix_;
}

void DragNumberBox::paint (juce::Graphics& g)
{
    if (editor_)
        return;
    const auto r = getLocalBounds().toFloat().reduced (0.5f);
    g.setColour (hover_ || dragging_ ? theme::col::control : theme::col::well);
    g.fillRoundedRectangle (r, 3.0f);
    g.setColour (dragging_ ? theme::col::accent : (hover_ ? theme::col::line : theme::col::wellBorder));
    g.drawRoundedRectangle (r, 3.0f, 1.0f);
    g.setColour (theme::col::text);
    g.setFont (theme::digits (13.0f));
    g.drawText (formatted(), getLocalBounds().reduced (6, 0), juce::Justification::centred, false);
}

void DragNumberBox::mouseEnter (const juce::MouseEvent&)
{
    hover_ = true;
    repaint();
}

void DragNumberBox::mouseExit (const juce::MouseEvent&)
{
    hover_ = false;
    repaint();
}

void DragNumberBox::mouseDown (const juce::MouseEvent& e)
{
    dragging_ = true;
    dragStartY_ = e.y;
    dragStartValue_ = value_;
    repaint();
}

void DragNumberBox::mouseDrag (const juce::MouseEvent& e)
{
    if (! dragging_)
        return;
    const double delta = static_cast<double> (dragStartY_ - e.y) * (e.mods.isShiftDown() ? 0.2 : 1.0);
    setValue (dragStartValue_ + delta * step_, true);
}

void DragNumberBox::mouseUp (const juce::MouseEvent&)
{
    if (! dragging_)
        return;
    dragging_ = false;
    repaint();
    if (std::abs (value_ - dragStartValue_) > 1e-9 && onCommit)
        onCommit (value_);
}

void DragNumberBox::mouseDoubleClick (const juce::MouseEvent&)
{
    beginInlineEdit();
}

void DragNumberBox::resized()
{
    if (editor_)
        editor_->setBounds (getLocalBounds());
}

void DragNumberBox::beginInlineEdit()
{
    editor_ = std::make_unique<juce::TextEditor>();
    editor_->setFont (theme::digits (13.0f));
    editor_->setJustification (juce::Justification::centred);
    editor_->setText (juce::String (value_, decimals_), false);
    editor_->selectAll();
    editor_->onReturnKey = [this] { commitInlineEdit(); };
    editor_->onFocusLost = [this] { commitInlineEdit(); };
    editor_->onEscapeKey = [this]
    {
        editor_.reset();
        repaint();
    };
    addAndMakeVisible (*editor_);
    editor_->setBounds (getLocalBounds());
    editor_->grabKeyboardFocus();
}

void DragNumberBox::commitInlineEdit()
{
    if (! editor_)
        return;
    const auto text = editor_->getText().trim();
    editor_.reset();
    if (text.isNotEmpty())
    {
        const double next = std::clamp (text.getDoubleValue(), min_, max_);
        setValue (next, true);
        if (onCommit)
            onCommit (value_);
    }
    repaint();
}

// ---------------------------------------------------------------- ToastOverlay
ToastOverlay::ToastOverlay()
{
    setInterceptsMouseClicks (false, false);
}

void ToastOverlay::showMessage (const juce::String& text, bool isError, double durationSeconds)
{
    message_ = text;
    isError_ = isError;
    duration_ = std::max (0.8, durationSeconds);
    showStart_ = steadyNow();
    alpha_ = 1.0f;
    repaint();
}

void ToastOverlay::clear()
{
    if (message_.isNotEmpty())
    {
        message_.clear();
        alpha_ = 0.0f;
        repaint();
    }
}

bool ToastOverlay::tick (double nowSeconds)
{
    if (message_.isEmpty())
        return false;
    const double elapsed = std::max (0.0, nowSeconds - showStart_);
    if (elapsed >= duration_)
    {
        message_.clear();
        alpha_ = 0.0f;
        repaint();
        return false;
    }
    const double fadeStart = std::max (0.2, duration_ - 0.35);
    const float nextAlpha = elapsed < 0.12
        ? static_cast<float> (elapsed / 0.12)
        : (elapsed > fadeStart ? static_cast<float> (1.0 - (elapsed - fadeStart) / (duration_ - fadeStart)) : 1.0f);
    if (std::abs (nextAlpha - alpha_) > 0.01f)
    {
        alpha_ = nextAlpha;
        repaint();
    }
    return true;
}

void ToastOverlay::paint (juce::Graphics& g)
{
    if (message_.isEmpty() || alpha_ <= 0.01f)
        return;

    juce::GlyphArrangement glyphs;
    glyphs.addLineOfText (theme::ui (12.5f), message_, 0.0f, 0.0f);
    const int textW = static_cast<int> (std::ceil (glyphs.getBoundingBox (0, -1, true).getWidth()));
    const int pillW = std::min (getWidth() - 32, std::max (140, textW + 30));
    const int pillH = 34;
    const auto pill = juce::Rectangle<float> (static_cast<float> ((getWidth() - pillW) / 2),
                                              static_cast<float> (getHeight() - pillH - 14),
                                              static_cast<float> (pillW),
                                              static_cast<float> (pillH));

    g.setColour (theme::col::shadow.withMultipliedAlpha (alpha_));
    g.fillRoundedRectangle (pill.translated (0.0f, 2.0f), 6.0f);
    g.setColour ((isError_ ? theme::col::danger.darker (0.65f) : theme::col::bar).withAlpha (0.96f * alpha_));
    g.fillRoundedRectangle (pill, 6.0f);
    g.setColour ((isError_ ? theme::col::danger : theme::col::line).withAlpha (alpha_));
    g.drawRoundedRectangle (pill, 6.0f, 1.0f);
    g.setColour (theme::col::text.withAlpha (alpha_));
    g.setFont (theme::ui (12.5f));
    g.drawText (message_, pill.toNearestInt().reduced (12, 0), juce::Justification::centred, true);
}

// ---------------------------------------------------------------- AsyncDialogOverlay
AsyncDialogOverlay::AsyncDialogOverlay()
{
    setVisible (false);
    setWantsKeyboardFocus (true);
}

void AsyncDialogOverlay::showChoices (const juce::String& title, const juce::String& body,
                                      std::vector<Choice> choices)
{
    dismiss();
    title_ = title;
    body_ = body;
    choices_ = std::move (choices);
    for (std::size_t i = 0; i < choices_.size(); ++i)
    {
        auto btn = std::make_unique<FlatButton> (choices_[i].label, IconKind::None, choices_[i].style);
        const auto action = choices_[i].action;
        btn->onClickAction = [this, action]
        {
            dismiss();
            if (action)
                action();
        };
        addAndMakeVisible (*btn);
        buttons_.push_back (std::move (btn));
    }
    open_ = true;
    setVisible (true);
    toFront (true);
    layoutContent();
    repaint();
}

void AsyncDialogOverlay::showTextInput (const juce::String& title, const juce::String& initial,
                                        std::function<void (const juce::String&)> onConfirm)
{
    dismiss();
    title_ = title;
    body_.clear();
    onInputConfirm_ = std::move (onConfirm);

    input_ = std::make_unique<juce::TextEditor>();
    input_->setTitle (title);
    input_->setFont (theme::ui (13.0f));
    input_->setText (initial, false);
    input_->selectAll();
    input_->onReturnKey = [this]
    {
        const auto val = input_ ? input_->getText().trim() : juce::String();
        auto cb = onInputConfirm_;
        dismiss();
        if (cb && val.isNotEmpty())
            cb (val);
    };
    input_->onEscapeKey = [this] { dismiss(); };
    addAndMakeVisible (*input_);

    auto okBtn = std::make_unique<FlatButton> (juce::String::fromUTF8 ("确定"), IconKind::None, ButtonStyle::Accent);
    okBtn->onClickAction = [this]
    {
        const auto val = input_ ? input_->getText().trim() : juce::String();
        auto cb = onInputConfirm_;
        dismiss();
        if (cb && val.isNotEmpty())
            cb (val);
    };
    addAndMakeVisible (*okBtn);
    buttons_.push_back (std::move (okBtn));

    auto cancelBtn = std::make_unique<FlatButton> (juce::String::fromUTF8 ("取消"), IconKind::None, ButtonStyle::Solid);
    cancelBtn->onClickAction = [this] { dismiss(); };
    addAndMakeVisible (*cancelBtn);
    buttons_.push_back (std::move (cancelBtn));

    open_ = true;
    setVisible (true);
    toFront (true);
    layoutContent();
    input_->grabKeyboardFocus();
    repaint();
}

void AsyncDialogOverlay::dismiss()
{
    open_ = false;
    title_.clear();
    body_.clear();
    choices_.clear();
    buttons_.clear();
    input_.reset();
    onInputConfirm_ = {};
    setVisible (false);
}

void AsyncDialogOverlay::layoutContent()
{
    const int cardW = std::min (std::max (340, getWidth() - 60), 460);
    const bool hasInput = input_ != nullptr;
    const int bodyH = body_.isEmpty() ? 0 : 48;
    const int inputH = hasInput ? 34 : 0;
    const int cardH = 22 + 26 + (bodyH > 0 ? bodyH + 10 : 0) + (inputH > 0 ? inputH + 16 : 0) + 32 + 22;
    cardBounds_ = juce::Rectangle<int> ((getWidth() - cardW) / 2, (getHeight() - cardH) / 2, cardW, cardH);

    int curY = cardBounds_.getY() + 22 + 26 + (bodyH > 0 ? bodyH + 10 : 0);
    if (input_)
    {
        input_->setBounds (cardBounds_.getX() + 22, curY, cardBounds_.getWidth() - 44, inputH);
        curY += inputH + 16;
    }

    int rightX = cardBounds_.getRight() - 22;
    for (int i = static_cast<int> (buttons_.size()) - 1; i >= 0; --i)
    {
        const int bw = 84;
        rightX -= bw;
        buttons_[static_cast<std::size_t> (i)]->setBounds (rightX, cardBounds_.getBottom() - 22 - 30, bw, 30);
        rightX -= 8;
    }
}

void AsyncDialogOverlay::resized()
{
    if (open_)
        layoutContent();
}

void AsyncDialogOverlay::paint (juce::Graphics& g)
{
    if (! open_)
        return;
    g.fillAll (theme::col::overlay);
    const auto card = cardBounds_.toFloat();
    g.setColour (theme::col::shadow);
    g.fillRoundedRectangle (card.translated (0.0f, 4.0f), 8.0f);
    g.setColour (theme::col::panel);
    g.fillRoundedRectangle (card, 8.0f);
    g.setColour (theme::col::line);
    g.drawRoundedRectangle (card, 8.0f, 1.0f);

    g.setColour (theme::col::text);
    g.setFont (theme::ui (15.0f, true));
    g.drawText (title_, cardBounds_.getX() + 22, cardBounds_.getY() + 18, cardBounds_.getWidth() - 44, 24,
                juce::Justification::centredLeft, true);

    if (body_.isNotEmpty())
    {
        g.setColour (theme::col::textMid);
        g.setFont (theme::ui (12.5f));
        g.drawFittedText (body_, cardBounds_.getX() + 22, cardBounds_.getY() + 50,
                          cardBounds_.getWidth() - 44, 46, juce::Justification::topLeft, 3);
    }
}

void AsyncDialogOverlay::mouseDown (const juce::MouseEvent& e)
{
    if (! cardBounds_.contains (e.getPosition()))
        return;
}

bool AsyncDialogOverlay::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress::escapeKey)
    {
        dismiss();
        return true;
    }
    return false;
}

void showUnsavedChangesDialog (AsyncDialogOverlay& overlay, const juce::String& actionDesc,
                               std::function<void()> onSave, std::function<void()> onDiscard,
                               std::function<void()> onCancel)
{
    const juce::String body = juce::String::fromUTF8 ("当前工程有未保存的修改。在")
        + actionDesc + juce::String::fromUTF8 ("之前，是否保存？");
    overlay.showChoices (
        juce::String::fromUTF8 ("保存修改？"),
        body,
        {
            { juce::String::fromUTF8 ("保存"), ButtonStyle::Accent, std::move (onSave) },
            { juce::String::fromUTF8 ("不保存"), ButtonStyle::Danger, std::move (onDiscard) },
            { juce::String::fromUTF8 ("取消"), ButtonStyle::Solid, std::move (onCancel) }
        });
}

} // namespace bl::ui
