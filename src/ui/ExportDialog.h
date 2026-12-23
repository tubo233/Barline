// Non-modal ExportAudioDialog and ExportScoreDialog overlays with background progress, cancel,
// loudness/peak summary, warnings, and "open containing folder".
#pragma once

#include "AppContext.h"
#include "audio/Render.h"
#include "controls/Controls.h"
#include "notation/ScoreRender.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

namespace bl::ui
{

// ---------------------------------------------------------------- ExportAudioDialog
class ExportAudioDialog : public juce::Component,
                          private juce::Timer
{
public:
    explicit ExportAudioDialog (AppContext& ctx);
    ~ExportAudioDialog() override;

    void open();
    void dismiss();
    bool isOpen() const { return open_; }

    std::function<void (const juce::String& message, bool isError)> onNotify;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    enum class State { Ready, Running, Done, Failed, Cancelled };

    void layoutCard();
    void choosePath();
    void syncExtension();
    void startExport();
    bool confirmOverwrite (const Project&, const std::filesystem::path& target, bool extras);
    void forgetOverwrite();
    void cancelExport();
    void timerCallback() override;

    AppContext& ctx_;
    bool open_ = false;
    State state_ = State::Ready;
    std::atomic<double> progress_ { 0.0 };
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>> (true);
    std::shared_ptr<std::atomic<bool>> cancelFlag_;
    juce::ThreadPool worker_ { juce::ThreadPoolOptions{}.withThreadName ("Barline audio export").withNumberOfThreads (1) };

    std::filesystem::path lastOutput_;
    std::filesystem::path overwriteAgreed_;
    juce::String summaryText_;
    juce::String warningsText_;
    juce::String errorText_;

    juce::Rectangle<int> cardBounds_;
    std::unique_ptr<juce::TextEditor> pathEdit_;
    std::unique_ptr<FlatButton> browseBtn_;
    std::unique_ptr<juce::ComboBox> formatBox_;
    std::unique_ptr<juce::ComboBox> rateBox_;
    std::unique_ptr<juce::ToggleButton> rangeToggle_;
    std::unique_ptr<juce::TextEditor> fromBarEdit_;
    std::unique_ptr<juce::TextEditor> toBarEdit_;
    std::unique_ptr<juce::ToggleButton> stemsToggle_;
    std::unique_ptr<juce::ToggleButton> normToggle_;
    std::unique_ptr<juce::TextEditor> normDbEdit_;
    std::unique_ptr<FlatButton> openFolderBtn_;
    std::unique_ptr<FlatButton> actionBtn_;
    std::unique_ptr<FlatButton> closeBtn_;
    std::unique_ptr<juce::FileChooser> chooser_;
};

// ---------------------------------------------------------------- ExportScoreDialog
class ExportScoreDialog : public juce::Component
{
public:
    explicit ExportScoreDialog (AppContext& ctx);
    ~ExportScoreDialog() override;

    void open (const ScoreExport& initialOptions);
    void dismiss();
    bool isOpen() const { return open_; }

    std::function<void (const juce::String& message, bool isError)> onNotify;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    enum class State { Ready, Running, Done, Failed };

    void layoutCard();
    void choosePath();
    void syncFormatOptions();
    void syncExtension();
    void startExport();
    bool confirmOverwrite (const Project&, const std::filesystem::path& target, bool extras);
    void forgetOverwrite();

    AppContext& ctx_;
    bool open_ = false;
    State state_ = State::Ready;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>> (true);
    juce::ThreadPool worker_ { juce::ThreadPoolOptions{}.withThreadName ("Barline score export").withNumberOfThreads (1) };

    std::filesystem::path lastOutput_;
    std::filesystem::path overwriteAgreed_;
    std::vector<Id> partTrackIds_;
    juce::String summaryText_;
    juce::String errorText_;

    juce::Rectangle<int> cardBounds_;
    std::unique_ptr<juce::TextEditor> pathEdit_;
    std::unique_ptr<FlatButton> browseBtn_;
    std::unique_ptr<juce::ComboBox> notationBox_;
    std::unique_ptr<juce::ComboBox> formatBox_;
    std::unique_ptr<juce::ComboBox> scopeBox_;
    std::unique_ptr<juce::ToggleButton> partsToggle_;
    std::unique_ptr<juce::ToggleButton> rangeToggle_;
    std::unique_ptr<juce::TextEditor> fromBarEdit_;
    std::unique_ptr<juce::TextEditor> toBarEdit_;
    std::unique_ptr<juce::ComboBox> paperBox_;
    std::unique_ptr<juce::ToggleButton> fixedDoToggle_;
    std::unique_ptr<juce::ToggleButton> hideEmptyToggle_;
    std::unique_ptr<juce::ToggleButton> chordsToggle_;
    std::unique_ptr<FlatButton> openFolderBtn_;
    std::unique_ptr<FlatButton> exportBtn_;
    std::unique_ptr<FlatButton> closeBtn_;
    std::unique_ptr<juce::FileChooser> chooser_;
};

} // namespace bl::ui
