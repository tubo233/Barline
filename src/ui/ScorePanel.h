// Bottom-panel Score preview: five-line staff / jianpu toggle, full score / part selector, bar range,
// movable/fixed do, paper size, zoom (Ctrl+wheel), empty-staff hiding, 0.6 s debounced background engraving,
// playback note highlight + auto page turn, and click-to-seek/select into the piano roll.
#pragma once

#include "AppContext.h"
#include "controls/Controls.h"
#include "notation/Canvas.h"
#include "notation/ScoreRender.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bl::ui
{

class ScorePanel : public juce::Component,
                   private juce::ChangeListener,
                   private juce::Timer
{
public:
    struct NoteTiming
    {
        Id trackId = 0;
        Tick start = 0;
        Tick end = 0;
    };

    struct RenderJob
    {
        std::uint64_t generation = 0;
        ProjectPtr project;
        NotationKind kind = NotationKind::Staff;
        JianpuOptions jianpu;
        ScoreOptions score;
        PageSetup page;
    };

    struct RenderResult
    {
        std::uint64_t generation = 0;
        std::vector<RecordedPage> pages;
        std::unordered_map<Id, NoteTiming> timings;
        juce::String error;
    };

    using EngraveFn = std::function<RenderResult (const RenderJob&, const std::atomic<bool>& cancel)>;

    explicit ScorePanel (AppContext& ctx);
    ~ScorePanel() override;

    // Trigger export dialog pre-filled with the current score preview options.
    std::function<void (const ScoreExport& currentOptions)> onOpenExportScore;
    // Invoked when the user clicks a note in the score preview.
    std::function<void (Id trackId, Tick tick, const std::vector<Id>& noteIds)> onNoteClicked;

    ScoreExport currentExportOptions() const;
    void setNotation (NotationKind kind);
    NotationKind notation() const { return notation_; }
    void setFixedDo (bool fixed);
    bool fixedDo() const { return fixedDo_; }
    void setPartTrack (Id trackId); // 0 = full score
    void setBarRange (int fromBar, int toBar); // toBar <= 0 means end of song
    void setPaperSize (int index);
    void setZoom (double zoom);
    double zoom() const { return zoom_; }
    void setHideEmptyStaves (bool hide);
    bool hideEmptyStaves() const { return hideEmpty_; }

    void refreshPlayhead (double playheadTick, bool allowAutoPageTurn = true);
    void forceEngraveNow();
    bool isEngraving() const { return engraving_; }
    bool waitForEngraving (int timeoutMs); // pumps nothing; waits for worker idle (for screenshot/tests)
    void applyCompletedResultForTest (RenderResult result);

    int pageCount() const { return static_cast<int> (currentPages_.size()); }
    std::uint64_t appliedGeneration() const { return appliedGen_; }
    std::uint64_t requestedGeneration() const { return requestedGen_; }
    const std::vector<RecordedPage>& recordedPages() const { return currentPages_; }
    const std::vector<Id>& selectedNoteIds() const { return selectedNoteIds_; }
    const std::unordered_set<Id>& activeNoteIds() const { return activeNoteIds_; }

    void setEngraveFnForTest (EngraveFn fn);
    void setDebounceMsForTest (int ms) { debounceMs_ = std::max (0, ms); }
    std::vector<Id> hitTestNoteAtPageMm (int pageIndex, double xMm, double yMm) const;
    bool clickNoteIds (const std::vector<Id>& noteIds);

    void paint (juce::Graphics&) override;
    void resized() override;
    void parentHierarchyChanged() override;
    void visibilityChanged() override;

private:
    class ScoreCanvasView;
    struct CompiledItem;
    struct CompiledPage;

    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override;
    void onSessionChanged (const Change&);

    bool isActuallyVisible() const;
    void checkPendingWhenShown();
    void rebuildPartSelector();
    void scheduleEngrave (bool immediate = false);
    void launchEngraveWorker();
    void applyRenderResult (RenderResult result);
    void updateStatusText();
    void updateToolbarVisibility();
    void syncPaperZoomToViewport();
    void autoTurnToActiveNote();
    void handleNoteBoxClicked (const std::vector<std::uint32_t>& rawIds);

    struct ResultSlot;

    AppContext& ctx_;
    int sessionToken_ = 0;
    EngraveFn engraveFn_;
    ProjectPtr engravedProject_; // what the pages show, or will show when the layout is done
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>> (true);
    std::shared_ptr<std::atomic<bool>> activeCancel_;
    std::shared_ptr<ResultSlot> resultSlot_;
    juce::ThreadPool worker_ { juce::ThreadPoolOptions{}.withThreadName ("Barline score").withNumberOfThreads (1) };

    // Options.
    NotationKind notation_ = NotationKind::Staff;
    bool fixedDo_ = false;
    Id partTrackId_ = 0; // 0 = full score
    int fromBar_ = 1;
    int toBar_ = 0; // 0 = whole song
    int paperIndex_ = 0;
    double zoom_ = 1.0;
    bool hideEmpty_ = false;
    int debounceMs_ = 600;

    // Debounce & generation tracking (latest-wins).
    bool debouncePending_ = false;
    bool staleWhileHidden_ = false;
    double debounceDeadlineMs_ = 0.0;
    bool engraving_ = false;
    std::uint64_t requestedGen_ = 0;
    std::uint64_t submittedGen_ = 0;
    std::uint64_t appliedGen_ = 0;

    // Current displayed score (kept intact while background re-engraving runs).
    std::vector<RecordedPage> currentPages_;
    std::unordered_map<Id, NoteTiming> noteTimings_;
    std::unordered_set<Id> activeNoteIds_;
    std::vector<Id> selectedNoteIds_;
    juce::String errorText_;
    int lastActivePage_ = -1;
    Tick lastPlayTick_ = -1;

    // Toolbar controls.
    std::unique_ptr<FlatButton> staffBtn_;
    std::unique_ptr<FlatButton> jianpuBtn_;
    std::unique_ptr<FlatButton> movableDoBtn_;
    std::unique_ptr<FlatButton> fixedDoBtn_;
    std::unique_ptr<juce::ComboBox> partBox_;
    std::unique_ptr<juce::TextEditor> fromBarEdit_;
    std::unique_ptr<juce::TextEditor> toBarEdit_;
    std::unique_ptr<juce::ComboBox> paperBox_;
    std::unique_ptr<FlatButton> zoomOutBtn_;
    std::unique_ptr<FlatButton> zoomLabelBtn_;
    std::unique_ptr<FlatButton> zoomInBtn_;
    std::unique_ptr<SwitchPill> hideEmptyPill_;
    std::unique_ptr<FlatButton> exportBtn_;

    std::unique_ptr<juce::Viewport> viewport_;
    std::unique_ptr<ScoreCanvasView> canvasView_;
    std::vector<Id> partTrackIds_;

    juce::Rectangle<int> toolbarBounds_;
    juce::String statusLabel_;
};

} // namespace bl::ui
