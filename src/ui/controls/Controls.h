// Reusable UI controls shared by the timeline and future panels (piano roll, mixer, score, sound browser, agent).
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <vector>

namespace bl::ui
{

enum class IconKind
{
    None,
    Stop,
    Play,
    Loop,
    Metronome,
    Follow,
    Score,
    Sound,
    Agent,
    Close,
    Import,
    Folder,
    NewFile
};

enum class ButtonStyle
{
    Subtle,
    Solid,
    Accent,
    Agent,
    Danger,
    Transport
};

// Flat button supporting optional vector icon, toggle state, and accessibility title.
class FlatButton : public juce::Button
{
public:
    FlatButton (const juce::String& label, IconKind icon = IconKind::None, ButtonStyle style = ButtonStyle::Subtle);

    void setIcon (IconKind icon);
    void setStyle (ButtonStyle style);
    void setActiveColour (juce::Colour col, bool alwaysTint = false);
    void setCornerRadius (float r);
    void setFontHeight (float h);

    std::function<void()> onClickAction;

protected:
    void paintButton (juce::Graphics&, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override;

private:
    IconKind icon_ = IconKind::None;
    ButtonStyle style_ = ButtonStyle::Subtle;
    std::optional<juce::Colour> activeColour_;
    bool alwaysTint_ = false;
    float radius_ = 4.0f;
    float fontHeight_ = 12.0f;
    juce::Image cache_;
    int cachedW_ = 0;
    int cachedH_ = 0;
    double cachedScale_ = 0.0;
    bool cachedToggled_ = false;
    bool cachedHighlighted_ = false;
    bool cachedDown_ = false;
    bool cachedEnabled_ = true;
    juce::String cachedText_;
    IconKind cachedIcon_ = IconKind::None;
    ButtonStyle cachedStyle_ = ButtonStyle::Subtle;
};

// Compact switch pill (used for M / S, draft A/B toggle, panel toggles).
class SwitchPill : public juce::Component
{
public:
    SwitchPill (const juce::String& label, bool initial = false);

    void setState (bool on, bool notify = false);
    bool state() const { return on_; }
    void setActiveColours (juce::Colour bg, juce::Colour fg);
    void setCornerRadius (float r);

    std::function<void (bool)> onChange;

    void paint (juce::Graphics&) override;
    void mouseEnter (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;

private:
    juce::String label_;
    bool on_ = false;
    bool hover_ = false;
    bool down_ = false;
    float radius_ = 3.0f;
    juce::Colour activeBg_;
    juce::Colour activeFg_;
};

// Numeric drag box: vertical drag adjusts the value, double-click edits directly.
class DragNumberBox : public juce::Component
{
public:
    DragNumberBox (double minVal, double maxVal, double initial, double step = 1.0,
                   const juce::String& suffix = {}, int decimals = 0);

    void setValue (double val, bool notify = false);
    double value() const { return value_; }

    std::function<void (double)> onChange;
    std::function<void (double)> onCommit;

    void paint (juce::Graphics&) override;
    void mouseEnter (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void resized() override;

private:
    void beginInlineEdit();
    void commitInlineEdit();
    juce::String formatted() const;

    double min_ = 0.0;
    double max_ = 100.0;
    double value_ = 0.0;
    double dragStartValue_ = 0.0;
    double step_ = 1.0;
    int decimals_ = 0;
    juce::String suffix_;
    bool hover_ = false;
    bool dragging_ = false;
    int dragStartY_ = 0;
    std::unique_ptr<juce::TextEditor> editor_;
};

// Non-blocking toast message overlay anchored cleanly at the top-right / bottom-center.
class ToastOverlay : public juce::Component
{
public:
    ToastOverlay();

    void showMessage (const juce::String& text, bool isError = false, double durationSeconds = 2.8);
    void clear();
    // Returns true while visible and animating (drives VBlank repaint).
    bool tick (double nowSeconds);
    bool visibleToast() const { return ! message_.isEmpty(); }

    void paint (juce::Graphics&) override;

private:
    juce::String message_;
    bool isError_ = false;
    double showStart_ = 0.0;
    double duration_ = 2.8;
    float alpha_ = 0.0f;
};

// Non-modal overlay dialogs (JUCE_MODAL_LOOPS_PERMITTED=0).
class AsyncDialogOverlay : public juce::Component
{
public:
    struct Choice
    {
        juce::String label;
        ButtonStyle style = ButtonStyle::Subtle;
        std::function<void()> action;
    };

    AsyncDialogOverlay();

    void showChoices (const juce::String& title, const juce::String& body, std::vector<Choice> choices);
    void showTextInput (const juce::String& title, const juce::String& initial,
                        std::function<void (const juce::String&)> onConfirm);
    void dismiss();
    bool isOpen() const { return open_; }

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    void layoutContent();

    bool open_ = false;
    juce::String title_;
    juce::String body_;
    std::vector<Choice> choices_;
    std::vector<std::unique_ptr<FlatButton>> buttons_;
    std::unique_ptr<juce::TextEditor> input_;
    std::function<void (const juce::String&)> onInputConfirm_;
    juce::Rectangle<int> cardBounds_;
};

void showUnsavedChangesDialog (AsyncDialogOverlay& overlay, const juce::String& actionDesc,
                               std::function<void()> onSave, std::function<void()> onDiscard,
                               std::function<void()> onCancel = {});

} // namespace bl::ui
