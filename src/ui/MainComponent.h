// Root UI component assembling the menu bar, top bar, overview, draft bar, ruler, track area,
// dockable bottom/right panels, status bar, toast overlay, async dialogs, shortcuts, and file drag-and-drop.
#pragma once

#include "AddSoundDialog.h"
#include "AgentPanel.h"
#include "DraftBar.h"
#include "EmptyState.h"
#include "ExportDialog.h"
#include "MixerPanel.h"
#include "Overview.h"
#include "PianoRoll.h"
#include "Ruler.h"
#include "ScorePanel.h"
#include "SettingsDialog.h"
#include "SoundPanel.h"
#include "StatusBar.h"
#include "Theme.h"
#include "TimelineView.h"
#include "TopBar.h"
#include "TrackArea.h"
#include "controls/BarlineLookAndFeel.h"
#include "controls/Controls.h"
#include "controls/PanelHost.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace bl::ui
{

class CachedMenuBar : public juce::MenuBarComponent
{
public:
    void paint (juce::Graphics& g) override;
    void mouseMove (const juce::MouseEvent& e) override;
    void mouseExit (const juce::MouseEvent& e) override;
    void mouseDown (const juce::MouseEvent& e) override;
    void resized() override;
    void invalidate() { dirty_ = true; }

private:
    juce::Image cache_;
    bool dirty_ = true;
    double cachedScale_ = 0.0;
    int lastMouseX_ = -1;
};

class MainComponent : public juce::Component,
                      public juce::MenuBarModel,
                      public juce::FileDragAndDropTarget,
                      private juce::ChangeListener,
                      private juce::KeyListener
{
public:
    explicit MainComponent (AppContext& ctx);
    ~MainComponent() override;

    // Accessors for tests and external hosts (future piano roll / mixer / score / sound / agent panels).
    TimelineView& timeline() { return timeline_; }
    TrackArea& trackArea() { return trackArea_; }
    Overview& overview() { return overview_; }
    DraftBar& draftBar() { return draftBar_; }
    Ruler& ruler() { return ruler_; }
    TopBar& topBar() { return topBar_; }
    StatusBar& statusBar() { return statusBar_; }
    PanelHost& bottomPanel() { return bottomPanel_; }
    PanelHost& rightPanel() { return rightPanel_; }
    PianoRoll& pianoRoll() { return *pianoRoll_; }
    MixerPanel& mixerPanel() { return *mixerPanel_; }
    AsyncDialogOverlay& dialogOverlay() { return dialog_; }
    ScorePanel* scorePanel() { return scorePanel_; }
    SoundPanel* soundPanel() { return soundPanel_; }
    AgentPanel* agentPanel() { return agentPanel_; }
    SettingsDialog& settingsDialog() { return settingsDialog_; }
    ExportAudioDialog& exportAudioDialog() { return exportAudioDialog_; }
    ExportScoreDialog& exportScoreDialog() { return exportScoreDialog_; }
    AddSoundDialog& addSoundDialog() { return addSoundDialog_; }

    void openSettingsDialog();
    void openExportAudioDialog();
    void openExportScoreDialog (const ScoreExport& initialOptions);
    void openAddSoundDialog (const std::vector<std::filesystem::path>& initialPaths = {});
    void addDownloadSuggestion (const DownloadSuggestion& suggestion);
    void openPanelTabs (const std::vector<std::string>& tabIds);

    void notify (const juce::String& text, bool isError = false) { showToast (text, isError); }

    // Shortcut dispatcher (also exercised directly by tests).
    bool dispatchShortcut (const juce::KeyPress& key);

    // File operations routed through ctx_.run() with unsaved-changes confirmation when needed.
    void requestNewProject();
    void requestOpenProject (const std::filesystem::path& path);
    void requestImportMidi (const std::filesystem::path& path, bool append = false);
    void requestSave (std::function<void()> onSaved = {});
    void requestSaveAs (std::function<void()> onSaved = {});
    void requestCloseWithPrompt (std::function<void()> onConfirmedClose);
    void openFileDirect (const std::filesystem::path& path);

    // Draft actions.
    void switchDraftView (bool showDraft);
    void acceptDraft();
    void discardDraft();

    // Panel visibility & tab switching.
    void setBottomPanelOpen (bool open, const std::string& tab = {});
    void setRightPanelOpen (bool open, const std::string& tab = {});
    bool isBottomPanelOpen() const { return bottomOpen_; }
    bool isRightPanelOpen() const { return rightOpen_; }

    // Settings persistence (no-op when ctx_.app == nullptr).
    void loadPanelSettings();
    void savePanelSettings();

    // Offscreen render used by `--screenshot`.
    juce::Image renderScreenshot (int width, int height, double bar,
                                  const std::vector<int>& expandOneBased,
                                  bool playing, bool showDraft);

    // A picture of what the user sees, for the `screenshot` op: PNG as base64 with its size.
    Json captureForAgent (const std::string& view);

    // Forces one synchronous frame refresh (used by tests & screenshot).
    void tickFrame (double nowSeconds);

    std::function<void()> onTitleChanged;
    std::function<void()> onQuitRequested;
    // Hooks wired by the application shell once bl_app / bl_audio implementations are linked.
    std::function<void()> onSaveSettings;
    std::function<void (const std::filesystem::path&)> onAddSoundFile;
    std::function<void (bool)> onSetAgentAccess;
    std::function<int()> onGetAgentConnections;
    std::function<std::string()> onGetAgentPipeError;
    std::function<juce::AudioDeviceManager*()> onGetAudioDeviceManager;
    // Optional intercept used by automated tests so shortcuts don't spawn native file pickers.
    std::function<void (const std::string& action)> onFileDialogOverride;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;

    // juce::MenuBarModel
    juce::StringArray getMenuBarNames() override;
    juce::PopupMenu getMenuForIndex (int topLevelMenuIndex, const juce::String& menuName) override;
    void menuItemSelected (int menuItemID, int topLevelMenuIndex) override;

    // juce::FileDragAndDropTarget
    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void filesDropped (const juce::StringArray& files, int x, int y) override;

private:
    enum class SplitDrag { None, Bottom, Right };

    double drawnPosition_ = -1.0;
    bool drawnPlaying_ = false;

    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    bool keyPressed (const juce::KeyPress&, juce::Component*) override;
    void onSessionChanged (const Change&);
    void refreshAll (bool invalidateCaches);
    void updatePanelToggleStates();
    void syncPlaybackProject();
    void pruneSelection();
    void showHint (const juce::String& text);
    void showToast (const juce::String& text, bool isError = false);
    void confirmUnsaved (const juce::String& actionDesc, std::function<void()> proceed);

    void togglePlay();
    void stopPlayback();
    void toggleLoop();
    void toggleMetronome();
    void toggleMuteSelected();
    void toggleSoloSelected();
    void deleteSelectedTracks();
    void renameTrackPrompt (Id trackId);
    void renameMarkerPrompt (const Marker& marker);
    void addNewTrack();
    void chooseFileToOpen();
    void chooseMidiToImport (bool append);
    void chooseMidiToExport();
    void showShortcutHelp();
    void showAboutDialog();
    void handleDroppedSoundFile (const std::filesystem::path& path);

    void wireOpServices();
    void onVBlank();

    AppContext& ctx_;
    int sessionToken_ = 0;
    BarlineLookAndFeel lnf_;
    TimelineView timeline_;

    CachedMenuBar menuBar_;
    TopBar topBar_;
    Overview overview_;
    DraftBar draftBar_;
    Ruler ruler_;
    TrackArea trackArea_;
    EmptyState emptyState_;
    PanelHost bottomPanel_;
    PanelHost rightPanel_;
    PianoRoll* pianoRoll_ = nullptr;
    MixerPanel* mixerPanel_ = nullptr;
    StatusBar statusBar_;
    ToastOverlay toast_;
    AsyncDialogOverlay dialog_;
    SettingsDialog settingsDialog_;
    ExportAudioDialog exportAudioDialog_;
    ExportScoreDialog exportScoreDialog_;
    AddSoundDialog addSoundDialog_;

    ScorePanel* scorePanel_ = nullptr;
    SoundPanel* soundPanel_ = nullptr;
    AgentPanel* agentPanel_ = nullptr;

    bool bottomOpen_ = false;
    bool rightOpen_ = false;
    int bottomHeight_ = 400;
    int rightWidth_ = theme::size::sidePanel;
    juce::Rectangle<int> bottomSplitterBounds_;
    juce::Rectangle<int> rightSplitterBounds_;
    SplitDrag splitDrag_ = SplitDrag::None;
    int splitStartPos_ = 0;
    int splitStartSize_ = 0;

    std::optional<std::pair<Tick, Tick>> lastLoop_;
    std::unique_ptr<juce::FileChooser> activeChooser_;
    std::unique_ptr<juce::VBlankAttachment> vblank_;
    std::string lastStatusText_;
};

} // namespace bl::ui
