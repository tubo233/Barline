#include "BarlineLookAndFeel.h"
#include "ui/Theme.h"

namespace bl::ui
{

BarlineLookAndFeel::BarlineLookAndFeel()
{
    setColour (juce::ResizableWindow::backgroundColourId, theme::col::window);
    setColour (juce::DocumentWindow::textColourId, theme::col::text);
    setColour (juce::Label::textColourId, theme::col::text);
    setColour (juce::TextButton::buttonColourId, theme::col::control);
    setColour (juce::TextButton::buttonOnColourId, theme::col::controlActive);
    setColour (juce::TextButton::textColourOffId, theme::col::text);
    setColour (juce::TextButton::textColourOnId, theme::col::text);
    setColour (juce::TextEditor::backgroundColourId, theme::col::well);
    setColour (juce::TextEditor::textColourId, theme::col::text);
    setColour (juce::TextEditor::outlineColourId, theme::col::line);
    setColour (juce::TextEditor::focusedOutlineColourId, theme::col::accent);
    setColour (juce::TextEditor::highlightColourId, theme::col::accent.withAlpha (0.30f));
    setColour (juce::TextEditor::highlightedTextColourId, theme::col::text);
    setColour (juce::CaretComponent::caretColourId, theme::col::accent);
    setColour (juce::PopupMenu::backgroundColourId, theme::col::bar);
    setColour (juce::PopupMenu::textColourId, theme::col::text);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, theme::col::controlActive);
    setColour (juce::PopupMenu::highlightedTextColourId, theme::col::text);
    setColour (juce::ScrollBar::thumbColourId, theme::col::scrollThumb);
    setColour (juce::ScrollBar::backgroundColourId, theme::col::transparent);
    setColour (juce::TooltipWindow::backgroundColourId, theme::col::bar);
    setColour (juce::TooltipWindow::textColourId, theme::col::text);
    setColour (juce::TooltipWindow::outlineColourId, theme::col::line);
    setColour (juce::ComboBox::backgroundColourId, theme::col::well);
    setColour (juce::ComboBox::textColourId, theme::col::text);
    setColour (juce::ComboBox::outlineColourId, theme::col::line);
    setColour (juce::ComboBox::arrowColourId, theme::col::textMid);
    setColour (juce::ToggleButton::textColourId, theme::col::text);
    setColour (juce::ToggleButton::tickColourId, theme::col::accent);
    setColour (juce::ToggleButton::tickDisabledColourId, theme::col::textDim);
    setColour (juce::ListBox::backgroundColourId, theme::col::well);
    setColour (juce::ListBox::outlineColourId, theme::col::line);
    setColour (juce::ListBox::textColourId, theme::col::text);
    setColour (juce::Slider::backgroundColourId, theme::col::well);
    setColour (juce::Slider::trackColourId, theme::col::accent);
    setColour (juce::Slider::thumbColourId, theme::col::text);
    setColour (juce::ProgressBar::backgroundColourId, theme::col::well);
    setColour (juce::ProgressBar::foregroundColourId, theme::col::accent);
}

juce::Font BarlineLookAndFeel::getPopupMenuFont()
{
    return theme::ui (12.5f);
}

juce::Font BarlineLookAndFeel::getMenuBarFont (juce::MenuBarComponent&, int, const juce::String&)
{
    return theme::ui (12.5f);
}

juce::Font BarlineLookAndFeel::getTextButtonFont (juce::TextButton&, int)
{
    return theme::ui (12.5f);
}

juce::Font BarlineLookAndFeel::getLabelFont (juce::Label& l)
{
    return theme::ui (l.getFont().getHeight(), l.getFont().isBold());
}

void BarlineLookAndFeel::drawMenuBarBackground (juce::Graphics& g, int width, int height, bool,
                                                juce::MenuBarComponent&)
{
    g.fillAll (theme::col::bar);
    g.setColour (theme::col::lineSoft);
    g.fillRect (0, height - 1, width, 1);
}

int BarlineLookAndFeel::getMenuBarItemWidth (juce::MenuBarComponent&, int, const juce::String& itemText)
{
    juce::GlyphArrangement glyphs;
    glyphs.addLineOfText (theme::ui (12.5f), itemText, 0.0f, 0.0f);
    return static_cast<int> (std::ceil (glyphs.getBoundingBox (0, -1, true).getWidth())) + 22;
}

void BarlineLookAndFeel::drawMenuBarItem (juce::Graphics& g, int width, int height, int,
                                          const juce::String& itemText, bool isMouseOverItem, bool isMenuOpen,
                                          bool, juce::MenuBarComponent&)
{
    const bool active = isMouseOverItem || isMenuOpen;
    if (active)
    {
        g.setColour (theme::col::controlHover);
        g.fillRoundedRectangle (juce::Rectangle<float> (2.0f, 3.0f, static_cast<float> (width - 4),
                                                        static_cast<float> (height - 6)), 3.0f);
    }
    g.setColour (active ? theme::col::text : theme::col::textMid);
    g.setFont (theme::ui (12.5f));
    g.drawText (itemText, 0, 0, width, height - 1, juce::Justification::centred, false);
}

void BarlineLookAndFeel::drawPopupMenuBackground (juce::Graphics& g, int width, int height)
{
    g.fillAll (theme::col::bar);
    g.setColour (theme::col::line);
    g.drawRect (0, 0, width, height, 1);
}

void BarlineLookAndFeel::getIdealPopupMenuItemSize (const juce::String& text, bool isSeparator, int,
                                                    int& idealWidth, int& idealHeight)
{
    if (isSeparator)
    {
        idealWidth = 80;
        idealHeight = 9;
        return;
    }
    juce::GlyphArrangement glyphs;
    glyphs.addLineOfText (theme::ui (12.5f), text, 0.0f, 0.0f);
    idealWidth = std::max (140, static_cast<int> (std::ceil (glyphs.getBoundingBox (0, -1, true).getWidth())) + 72);
    idealHeight = 26;
}

void BarlineLookAndFeel::drawPopupMenuItem (juce::Graphics& g, const juce::Rectangle<int>& area,
                                            bool isSeparator, bool isActive, bool isHighlighted,
                                            bool isTicked, bool hasSubMenu, const juce::String& text,
                                            const juce::String& shortcutKeyText, const juce::Drawable*,
                                            const juce::Colour* textColour)
{
    if (isSeparator)
    {
        g.setColour (theme::col::lineSoft);
        g.fillRect (area.getX() + 8, area.getCentreY(), area.getWidth() - 16, 1);
        return;
    }

    auto r = area.reduced (4, 1);
    if (isHighlighted && isActive)
    {
        g.setColour (theme::col::controlActive);
        g.fillRoundedRectangle (r.toFloat(), 3.0f);
    }

    const auto col = textColour != nullptr
        ? *textColour
        : (isActive ? theme::col::text : theme::col::textDim);
    g.setColour (col);

    if (isTicked)
    {
        juce::Path check;
        const float cx = static_cast<float> (area.getX() + 13);
        const float cy = static_cast<float> (area.getCentreY());
        check.startNewSubPath (cx - 4.0f, cy);
        check.lineTo (cx - 1.0f, cy + 3.0f);
        check.lineTo (cx + 4.0f, cy - 3.0f);
        g.strokePath (check, juce::PathStrokeType (1.6f));
    }

    g.setFont (theme::ui (12.5f));
    auto textArea = area.withTrimmedLeft (26).withTrimmedRight (hasSubMenu ? 22 : 12);
    g.drawText (text, textArea, juce::Justification::centredLeft, true);

    if (shortcutKeyText.isNotEmpty())
    {
        g.setColour (isActive ? theme::col::textDim : theme::col::textDim.withAlpha (0.5f));
        g.setFont (theme::ui (11.0f));
        g.drawText (shortcutKeyText, textArea, juce::Justification::centredRight, false);
    }

    if (hasSubMenu)
    {
        const float ax = static_cast<float> (area.getRight() - 13);
        const float ay = static_cast<float> (area.getCentreY());
        juce::Path arrow;
        arrow.addTriangle (ax - 2.5f, ay - 4.0f, ax + 2.5f, ay, ax - 2.5f, ay + 4.0f);
        g.setColour (isActive ? theme::col::textMid : theme::col::textDim);
        g.fillPath (arrow);
    }
}

void BarlineLookAndFeel::drawScrollbar (juce::Graphics& g, juce::ScrollBar&, int x, int y, int width, int height,
                                        bool isScrollbarVertical, int thumbStartPosition, int thumbSize,
                                        bool isMouseOver, bool isMouseDown)
{
    if (thumbSize <= 0)
        return;
    g.setColour ((isMouseOver || isMouseDown) ? theme::col::scrollThumbHover : theme::col::scrollThumb);
    if (isScrollbarVertical)
    {
        const int pad = 2;
        const auto r = juce::Rectangle<float> (static_cast<float> (x + pad),
                                               static_cast<float> (y + thumbStartPosition + 1),
                                               static_cast<float> (std::max (2, width - pad * 2)),
                                               static_cast<float> (std::max (14, thumbSize - 2)));
        g.fillRoundedRectangle (r, r.getWidth() * 0.5f);
    }
    else
    {
        const int pad = 2;
        const auto r = juce::Rectangle<float> (static_cast<float> (x + thumbStartPosition + 1),
                                               static_cast<float> (y + pad),
                                               static_cast<float> (std::max (14, thumbSize - 2)),
                                               static_cast<float> (std::max (2, height - pad * 2)));
        g.fillRoundedRectangle (r, r.getHeight() * 0.5f);
    }
}

juce::Rectangle<int> BarlineLookAndFeel::getTooltipBounds (const juce::String& tipText, juce::Point<int> screenPos,
                                                           juce::Rectangle<int> parentArea)
{
    juce::GlyphArrangement glyphs;
    glyphs.addLineOfText (theme::ui (12.0f), tipText, 0.0f, 0.0f);
    const int w = std::min (parentArea.getWidth() - 16,
                            static_cast<int> (std::ceil (glyphs.getBoundingBox (0, -1, true).getWidth())) + 18);
    const int h = 24;
    return juce::Rectangle<int> (screenPos.x, screenPos.y + 18, w, h).constrainedWithin (parentArea);
}

void BarlineLookAndFeel::drawTooltip (juce::Graphics& g, const juce::String& text, int width, int height)
{
    g.fillAll (theme::col::bar);
    g.setColour (theme::col::line);
    g.drawRect (0, 0, width, height, 1);
    g.setColour (theme::col::text);
    g.setFont (theme::ui (12.0f));
    g.drawText (text, 8, 0, width - 16, height, juce::Justification::centredLeft, true);
}

void BarlineLookAndFeel::drawButtonBackground (juce::Graphics& g, juce::Button& button,
                                               const juce::Colour& backgroundColour,
                                               bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown)
{
    auto bounds = button.getLocalBounds().toFloat().reduced (0.5f);
    auto col = backgroundColour;
    if (shouldDrawButtonAsDown)
        col = theme::col::controlDown;
    else if (shouldDrawButtonAsHighlighted)
        col = col.brighter (0.14f);
    g.setColour (col);
    g.fillRoundedRectangle (bounds, 4.0f);
    g.setColour (button.getToggleState() ? theme::col::accent.withAlpha (0.7f) : theme::col::line);
    g.drawRoundedRectangle (bounds, 4.0f, 1.0f);
}

void BarlineLookAndFeel::fillTextEditorBackground (juce::Graphics& g, int width, int height, juce::TextEditor&)
{
    g.setColour (theme::col::well);
    g.fillRoundedRectangle (0.0f, 0.0f, static_cast<float> (width), static_cast<float> (height), 3.0f);
}

void BarlineLookAndFeel::drawTextEditorOutline (juce::Graphics& g, int width, int height, juce::TextEditor& ed)
{
    g.setColour (ed.hasKeyboardFocus (true) ? theme::col::accent : theme::col::line);
    g.drawRoundedRectangle (0.5f, 0.5f, static_cast<float> (width) - 1.0f, static_cast<float> (height) - 1.0f,
                            3.0f, 1.0f);
}

juce::Font BarlineLookAndFeel::getComboBoxFont (juce::ComboBox&)
{
    return theme::ui (12.0f);
}

void BarlineLookAndFeel::drawComboBox (juce::Graphics& g, int width, int height, bool isButtonDown,
                                       int buttonX, int buttonY, int buttonW, int buttonH, juce::ComboBox& box)
{
    (void) buttonX;
    (void) buttonY;
    (void) buttonW;
    (void) buttonH;
    const auto r = juce::Rectangle<float> (0.5f, 0.5f, static_cast<float> (width) - 1.0f,
                                           static_cast<float> (height) - 1.0f);
    g.setColour (isButtonDown ? theme::col::controlDown
                              : (box.isMouseOver() ? theme::col::controlHover : theme::col::well));
    g.fillRoundedRectangle (r, 3.0f);
    g.setColour (box.hasKeyboardFocus (true) ? theme::col::accent : theme::col::line);
    g.drawRoundedRectangle (r, 3.0f, 1.0f);

    const float ax = static_cast<float> (width - 13);
    const float ay = static_cast<float> (height) * 0.5f;
    juce::Path arrow;
    arrow.startNewSubPath (ax - 3.5f, ay - 1.8f);
    arrow.lineTo (ax, ay + 2.2f);
    arrow.lineTo (ax + 3.5f, ay - 1.8f);
    g.setColour (box.isEnabled() ? theme::col::textMid : theme::col::textDim);
    g.strokePath (arrow, juce::PathStrokeType (1.4f, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded));
}

void BarlineLookAndFeel::positionComboBoxText (juce::ComboBox& box, juce::Label& label)
{
    label.setBounds (6, 1, std::max (10, box.getWidth() - 26), std::max (10, box.getHeight() - 2));
    label.setFont (getComboBoxFont (box));
}

void BarlineLookAndFeel::drawToggleButton (juce::Graphics& g, juce::ToggleButton& button,
                                           bool highlighted, bool down)
{
    const float boxSize = 15.0f;
    const float cy = static_cast<float> (button.getHeight()) * 0.5f;
    const auto box = juce::Rectangle<float> (2.0f, cy - boxSize * 0.5f, boxSize, boxSize);
    const bool on = button.getToggleState();

    g.setColour (on ? theme::col::accent
                    : (down ? theme::col::controlDown : (highlighted ? theme::col::controlHover : theme::col::well)));
    g.fillRoundedRectangle (box, 3.0f);
    g.setColour (on ? theme::col::accent : theme::col::line);
    g.drawRoundedRectangle (box, 3.0f, 1.0f);

    if (on)
    {
        juce::Path check;
        check.startNewSubPath (box.getX() + 3.2f, box.getCentreY());
        check.lineTo (box.getX() + 6.4f, box.getCentreY() + 3.2f);
        check.lineTo (box.getRight() - 3.0f, box.getCentreY() - 3.2f);
        g.setColour (theme::col::well);
        g.strokePath (check, juce::PathStrokeType (1.8f, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded));
    }

    g.setColour (button.isEnabled() ? theme::col::text : theme::col::textDim);
    g.setFont (theme::ui (12.0f));
    g.drawText (button.getButtonText(), 23, 0, std::max (10, button.getWidth() - 25), button.getHeight(),
                juce::Justification::centredLeft, true);
}

void BarlineLookAndFeel::drawLinearSlider (juce::Graphics& g, int x, int y, int width, int height,
                                           float sliderPos, float, float,
                                           juce::Slider::SliderStyle style, juce::Slider& slider)
{
    if (style != juce::Slider::LinearHorizontal && style != juce::Slider::LinearBar)
    {
        LookAndFeel_V4::drawLinearSlider (g, x, y, width, height, sliderPos, 0.0f, 0.0f, style, slider);
        return;
    }

    const float cy = static_cast<float> (y) + static_cast<float> (height) * 0.5f;
    const float trackH = 4.0f;
    const auto track = juce::Rectangle<float> (static_cast<float> (x), cy - trackH * 0.5f,
                                               static_cast<float> (width), trackH);
    g.setColour (theme::col::well);
    g.fillRoundedRectangle (track, 2.0f);

    const float clamped = std::clamp (sliderPos, static_cast<float> (x), static_cast<float> (x + width));
    g.setColour (slider.isEnabled() ? theme::col::accent : theme::col::textDim);
    g.fillRoundedRectangle (track.withWidth (std::max (0.0f, clamped - static_cast<float> (x))), 2.0f);

    g.setColour (theme::col::text);
    g.fillEllipse (clamped - 5.5f, cy - 5.5f, 11.0f, 11.0f);
    g.setColour (theme::col::line);
    g.drawEllipse (clamped - 5.5f, cy - 5.5f, 11.0f, 11.0f, 1.0f);
}

void BarlineLookAndFeel::drawProgressBar (juce::Graphics& g, juce::ProgressBar&, int width, int height,
                                          double progress, const juce::String& textToShow)
{
    const auto r = juce::Rectangle<float> (0.0f, 0.0f, static_cast<float> (width), static_cast<float> (height));
    g.setColour (theme::col::well);
    g.fillRoundedRectangle (r, 3.0f);
    g.setColour (theme::col::line);
    g.drawRoundedRectangle (r.reduced (0.5f), 3.0f, 1.0f);

    if (progress >= 0.0)
    {
        const float fillW = static_cast<float> (std::clamp (progress, 0.0, 1.0)) * static_cast<float> (width);
        if (fillW > 1.0f)
        {
            g.setColour (theme::col::accent);
            g.fillRoundedRectangle (r.withWidth (fillW), 3.0f);
        }
    }
    if (textToShow.isNotEmpty())
    {
        g.setColour (theme::col::text);
        g.setFont (theme::ui (11.0f));
        g.drawText (textToShow, 0, 0, width, height, juce::Justification::centred, false);
    }
}

} // namespace bl::ui
