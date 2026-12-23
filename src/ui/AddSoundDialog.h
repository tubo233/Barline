// Overlay dialog for adding user sound files (SF2, SF3, SFZ, WAV, FLAC, or folders) with background pitch/key detection.
#pragma once

#include "AppContext.h"
#include "audio/InstrumentDef.h"
#include "controls/Controls.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

namespace bl::ui
{

class AddSoundDialog : public juce::Component,
                       public juce::FileDragAndDropTarget,
                       public juce::ListBoxModel
{
public:
    explicit AddSoundDialog (AppContext& ctx);
    ~AddSoundDialog() override;

    void openWithPaths (const std::vector<std::filesystem::path>& initialPaths = {});
    void dismiss();
    bool isOpen() const { return open_; }

    // Invoked after a sound is added so the host can refresh views and persist settings.
    std::function<void (const juce::String& message, bool isError)> onFinished;

    // juce::FileDragAndDropTarget
    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void filesDropped (const juce::StringArray& files, int x, int y) override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    struct RegionRow
    {
        juce::String file;
        juce::String mapping;
        juce::String velocity;
    };

    int getNumRows() override;
    void paintListBoxItem (int row, juce::Graphics&, int width, int height, bool selected) override;

    void chooseFiles();
    void chooseFolder();
    void startInspect();
    void applyInspectionResult (int gen, InstrumentPtr def, bool isSoundFont,
                                const juce::String& summary, const juce::String& error);
    void saveInstrument();
    void layoutCard();

    AppContext& ctx_;
    bool open_ = false;
    std::vector<std::filesystem::path> paths_;
    std::vector<RegionRow> rows_;
    std::vector<juce::String> warnings_;
    bool isSoundFont_ = false;
    bool inspecting_ = false;
    bool saving_ = false;
    int inspectGen_ = 0;
    juce::String statusText_;
    juce::String errorText_;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>> (true);
    juce::ThreadPool worker_ { juce::ThreadPoolOptions{}.withThreadName ("Barline sound inspect").withNumberOfThreads (1) };

    juce::Rectangle<int> cardBounds_;
    std::unique_ptr<FlatButton> pickFilesBtn_;
    std::unique_ptr<FlatButton> pickFolderBtn_;
    std::unique_ptr<juce::TextEditor> nameEditor_;
    std::unique_ptr<juce::ComboBox> familyBox_;
    std::unique_ptr<juce::ToggleButton> drumToggle_;
    std::unique_ptr<juce::ListBox> previewList_;
    std::unique_ptr<FlatButton> saveBtn_;
    std::unique_ptr<FlatButton> cancelBtn_;
    std::unique_ptr<juce::FileChooser> chooser_;
};

} // namespace bl::ui
