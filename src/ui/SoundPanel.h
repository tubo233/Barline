// Right-side Sound browser panel: current track articulations, installed sounds, curated free packs,
// online search (with prominent unverified-license notices), downloads/uninstalls, and drag-and-drop import.
#pragma once

#include "AppContext.h"
#include "audio/SoundBank.h"
#include "controls/Controls.h"
#include "library/Catalog.h"
#include "library/Installer.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace bl::ui
{

// Injectable backend so unit tests can drive fake transfers, fake online results, and inspect uninstall/download calls.
class SoundPanelBackend
{
public:
    virtual ~SoundPanelBackend() = default;

    virtual std::vector<SoundInfo> allSounds() const = 0;
    virtual std::vector<SoundInfo> searchSounds (const std::string& query, std::optional<Family> family) const = 0;
    virtual std::vector<SoundInfo> suggestionsFor (const Track& track) const = 0;
    virtual std::optional<SoundInfo> soundInfo (const SoundRef& ref) const = 0;
    virtual std::string soundDisplayName (const SoundRef& ref) const = 0;

    virtual const std::vector<SoundPack>& catalog() const = 0;
    virtual std::vector<InstalledPack> installedPacks() const = 0;
    virtual std::vector<Transfer> transfers() const = 0;
    virtual void startDownload (const SoundPack& pack) = 0;
    virtual void cancelDownload (const std::string& packId) = 0;
    virtual void uninstallPack (const std::string& packId) = 0;

    virtual OnlineResult searchOnlinePacks (const OnlineSearch& query, const std::atomic<bool>* cancel) = 0;
    virtual void setCallbacks (std::function<void()> onProgress,
                               std::function<void()> onInstalledChanged,
                               std::function<void()> onBankChanged) = 0;
    virtual void clearCallbacks() = 0;
};

class SoundPanel : public juce::Component,
                   public juce::FileDragAndDropTarget,
                   private juce::ChangeListener,
                   private juce::Timer
{
public:
    enum class SubTab { Installed, Free };

    explicit SoundPanel (AppContext& ctx, std::shared_ptr<SoundPanelBackend> backend = {});
    ~SoundPanel() override;

    void setBackend (std::shared_ptr<SoundPanelBackend> backend);
    void setSubTab (SubTab tab);
    SubTab subTab() const { return subTab_; }
    void refreshAll();
    void refreshTransfersOnly();
    void focusPackById (const std::string& packId);
    void triggerDownloadPack (const SoundPack& pack);

    // Callbacks wired by MainComponent.
    std::function<void (const std::vector<std::filesystem::path>& initialPaths)> onOpenAddSound;
    std::function<void (const juce::String& title, const juce::String& body,
                        std::vector<AsyncDialogOverlay::Choice> choices)> onShowChoices;
    std::function<void (const juce::String& title, const juce::String& initial,
                        std::function<void (const juce::String&)> onConfirm)> onShowTextInput;
    std::function<void (const juce::String& message, bool isError)> onNotify;
    std::function<void (const std::string& url)> onOpenUrl;

    // Test & programmatic helpers exercising real panel paths.
    int selectedArticulation() const { return selectedArt_; }
    void selectArticulation (int index);
    void setInstalledQuery (const juce::String& query);
    void setInstalledSourceFilter (const juce::String& source);
    void setInstalledFamilyFilter (std::optional<Family> family);
    int installedRowCount() const { return static_cast<int> (filteredSounds_.size()); }
    const SoundInfo& installedRowAt (int idx) const { return filteredSounds_[static_cast<std::size_t> (idx)]; }
    bool isRecommendedSound (const SoundRef& ref) const;
    void previewSoundAt (int row);
    void previewArticulationAt (int index);
    bool applySound (const SoundRef& ref);
    bool applySelectedInstalled();

    void setFreeQuery (const juce::String& query);
    int curatedRowCount() const;
    std::vector<juce::String> visibleTransferStatusTexts() const;
    void selectPack (const std::string& packId);
    std::string selectedPackId() const { return selectedPackId_; }
    void requestUninstall (const std::string& packId);
    void setOnlineQuery (const juce::String& query, const std::string& format = "sf2");
    void setShowUnclearResults (bool show);
    bool showUnclearResults() const { return showUnclear_; }
    int onlineHiddenCount() const { return onlineHidden_; }
    int onlineResultCount() const { return static_cast<int> (onlineResults_.size()); }
    const std::vector<SoundPack>& onlineResults() const { return onlineResults_; }
    void runOnlineSearch();
    void applyOnlineResultSyncForTest (const OnlineResult& result, const juce::String& error = {});
    juce::String buildUninstallMessage (const InstalledPack& pack) const;
    static juce::String transferStatusSummary (const Transfer& t);

    // juce::FileDragAndDropTarget
    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void filesDropped (const juce::StringArray& files, int x, int y) override;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    struct CuratedListItem
    {
        bool isHeader = false;
        Family family = Family::Other;
        std::string packId;
    };

    class InstalledListModel;
    class ArtListComponent;
    class FreeContentComponent;

    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override;
    void onSessionChanged (const Change&);

    void rebuildInstalledFilters();
    void rebuildInstalledList();
    void rebuildArticulations();
    void rebuildFreeSection();
    void updateActionButtons();
    void startPhrasePreview (const SoundRef& ref, int basePitch, bool drum);
    void stopPhrasePreview();
    int typicalPitchForTrack (const Track* track, const SoundInfo* info) const;

    void addArticulationPrompt();
    void renameArticulationPrompt (int index);
    void removeArticulationPrompt (int index);

    std::optional<SoundPack> findPack (const std::string& packId) const;
    std::optional<InstalledPack> findInstalled (const std::string& packId) const;
    std::optional<Transfer> findTransfer (const std::string& packId) const;
    void openPackDetailOrSelect (const std::string& packId);
    void startOnlineSearchInternal (bool bypassThrottleUi);
    void handleConfirmUninstall (const std::string& packId);

    void drawCurrentTrackCard (juce::Graphics& g, juce::Rectangle<int> area);
    void drawEmptyHint (juce::Graphics& g, juce::Rectangle<int> area, const juce::String& text);

    AppContext& ctx_;
    std::shared_ptr<SoundPanelBackend> backend_;
    int sessionToken_ = 0;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>> (true);

    SubTab subTab_ = SubTab::Installed;
    int selectedArt_ = 0;
    int selectedInstalledRow_ = -1;

    // Upper section: current track articulations.
    std::unique_ptr<FlatButton> addArtBtn_;
    std::unique_ptr<juce::Viewport> artViewport_;
    std::unique_ptr<ArtListComponent> artList_;

    // Lower section tabs + add sound button.
    std::unique_ptr<FlatButton> installedTabBtn_;
    std::unique_ptr<FlatButton> freeTabBtn_;
    std::unique_ptr<FlatButton> addSoundBtn_;

    // Installed tab controls.
    std::unique_ptr<juce::TextEditor> searchBox_;
    std::unique_ptr<juce::ComboBox> sourceFilter_;
    std::unique_ptr<juce::ComboBox> familyFilter_;
    std::unique_ptr<InstalledListModel> installedModel_;
    std::unique_ptr<juce::ListBox> installedList_;
    std::unique_ptr<FlatButton> useSoundBtn_;
    std::unique_ptr<FlatButton> previewSoundBtn_;

    std::vector<SoundInfo> allSoundsCache_;
    std::vector<SoundInfo> filteredSounds_;
    std::vector<std::string> availableSources_;
    std::set<std::string> recommendedKeys_;
    juce::String installedQuery_;
    juce::String installedSourceFilter_;
    std::optional<Family> installedFamilyFilter_;

    // Free tab controls (scrollable card list with curated packs + detail card + online search).
    std::unique_ptr<juce::TextEditor> freeSearchBox_;
    std::unique_ptr<juce::Viewport> freeViewport_;
    std::unique_ptr<FreeContentComponent> freeContent_;

    std::vector<SoundPack> catalogCache_;
    std::vector<InstalledPack> installedCache_;
    std::vector<Transfer> transfersCache_;
    std::vector<CuratedListItem> curatedItems_;
    juce::String freeQuery_;
    std::string selectedPackId_;

    // Online search state.
    std::unique_ptr<juce::TextEditor> onlineQueryBox_;
    std::unique_ptr<juce::ComboBox> onlineFormatBox_;
    std::unique_ptr<FlatButton> onlineSearchBtn_;
    std::unique_ptr<FlatButton> onlineCancelBtn_;
    std::unique_ptr<juce::ToggleButton> onlineUnclearToggle_;
    bool showUnclear_ = false;
    bool onlineSearching_ = false;
    int onlineHidden_ = 0;
    int onlineGen_ = 0;
    juce::String onlineError_;
    juce::String onlineQuery_;
    std::string onlineFormat_ { "sf2" };
    std::vector<SoundPack> onlineResults_;
    std::shared_ptr<std::atomic<bool>> onlineCancel_;
    juce::ThreadPool onlineWorker_ { juce::ThreadPoolOptions{}.withThreadName ("Barline online search").withNumberOfThreads (1) };

    // Phrase preview queue (short arpeggio / drum pattern without touching Session).
    struct PreviewNoteEvent
    {
        SoundRef ref;
        int pitch = 60;
        int velocity = 92;
        double seconds = 0.28;
    };
    std::vector<PreviewNoteEvent> previewQueue_;

    // Layout rects for painting.
    juce::Rectangle<int> trackCardBounds_;
    juce::Rectangle<int> subTabStripBounds_;
    juce::Rectangle<int> lowerBodyBounds_;
};

} // namespace bl::ui
