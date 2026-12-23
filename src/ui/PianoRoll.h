// Full-featured piano roll editor for ctx.view.focusTrack with independent or timeline-synced zoom/scroll,
// scale highlighting, ghost notes, tools (select/draw/erase/split), velocity & read-only CC lanes,
// chord readout, quantize/transpose/velocity/articulation/legato actions, and cached high-FPS rendering.
#pragma once

#include "AppContext.h"
#include "NoteIndex.h"
#include "TimelineView.h"
#include "controls/Controls.h"
#include "core/Analysis.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bl::ui
{

enum class RollTool : int
{
    Select = 1,
    Draw = 2,
    Erase = 3,
    Split = 4
};

enum class SnapMode : int
{
    Auto = 0,
    Quarter,
    Eighth,
    Sixteenth,
    ThirtySecond,
    EighthTriplet,
    SixteenthTriplet,
    Off
};

enum class LaneMode : int
{
    Velocity = 0,
    PitchBend,
    Expression,
    Sustain
};

enum class ResizeMode : int
{
    Equal = 0,
    Proportional
};

struct PianoRollNoteEdit
{
    Id id = 0;
    Tick start = 0;
    Tick dur = 1;
    std::uint8_t pitch = 60;
    std::uint8_t vel = 96;
    std::uint8_t offVel = 64;
    std::uint8_t art = 0;
};

struct QuantizeOptions
{
    std::string grid = "1/16";
    double strength = 1.0; // 0..1
    bool ends = false;
    double swing = 0.0; // 0..0.5
};

class PianoRoll : public juce::Component,
                  private juce::ChangeListener,
                  private juce::ScrollBar::Listener
{
public:
    static constexpr int kToolbarHeight = 34;
    static constexpr int kRulerHeight = 34;
    static constexpr int kChordStripHeight = 20;
    static constexpr int kDefaultKeyWidth = 76;
    static constexpr int kDrumKeyWidth = 116;
    static constexpr int kMinRowHeight = 8;
    static constexpr int kMaxRowHeight = 30;
    static constexpr int kDefaultRowHeight = 15;
    static constexpr int kDefaultVelHeight = 96;
    static constexpr int kMinVelHeight = 48;
    static constexpr int kMaxVelHeight = 260;
    static constexpr int kSplitterHeight = 5;
    static constexpr int kScrollBarThickness = 8;
    static constexpr double kMinPixelsPerQuarter = 12.0;
    static constexpr double kMaxPixelsPerQuarter = 640.0;

    PianoRoll (AppContext& ctx, TimelineView& timeline);
    ~PianoRoll() override;

    // ---- Pure musical & snapping helpers (shared with unit tests)
    static Tick gridTicksFor (const Project& project, Tick refTick, SnapMode mode, double pixelsPerQuarter);
    static Tick snapTick (const Project& project, Tick tick, SnapMode mode, double pixelsPerQuarter);
    static bool isPitchInScale (int pitch, int fifths, bool minor, bool* outIsTonic = nullptr);
    static int transposeDiatonic (int pitch, int steps, int fifths, bool minor);
    static juce::String gmDrumName (int pitch);
    static std::string formatNoteTextLine (const TimeMap& tm, const Track& track, const Note& note);
    static std::vector<Note> computeQuantizedNotes (const Project& project, const std::vector<Note>& notes,
                                                    const QuantizeOptions& opts);
    static std::vector<Note> computeLegatoNotes (const std::vector<Note>& trackNotes,
                                                 const std::unordered_set<Id>& selectedIds);
    static std::vector<Note> applyVelocityLine (const std::vector<Note>& notes,
                                                const std::unordered_set<Id>& selectedIds,
                                                Tick startTick, int startVel,
                                                Tick endTick, int endVel,
                                                bool* outAnyChanged = nullptr);

    // ---- Coordinate conversion (grid canvas origin = (0, 0), pitch 127 at top, pitch 0 at bottom)
    double pixelsPerQuarter() const { return pixelsPerQuarter_; }
    double pixelsPerTick() const;
    double scrollTicks() const { return scrollTicks_; }
    double scrollY() const { return scrollY_; }
    double rowHeight() const { return rowHeight_; }
    int keyWidth() const;

    double tickToX (double tick) const;
    double xToTick (double x) const;
    double pitchToY (int pitch) const;
    int yToPitch (double y) const;

    void setHorizontalView (double scrollTicks, double pixelsPerQuarter, bool pushToTimeline = true);
    void setVerticalScrollY (double y);
    void zoomHorizontalAt (double anchorX, double factor);
    void zoomVertical (double factor);
    void frameAroundTick (double tick, double barsToShow = 4.0);
    void centerOnTrackPitches();

    // ---- Tool & view state
    RollTool tool() const { return tool_; }
    void setTool (RollTool t);
    SnapMode snapMode() const { return snapMode_; }
    void setSnapMode (SnapMode m);
    LaneMode laneMode() const { return laneMode_; }
    void setLaneMode (LaneMode m);
    ResizeMode resizeMode() const { return resizeMode_; }
    void setResizeMode (ResizeMode m);
    bool syncWithTimeline() const { return syncWithTimeline_; }
    void setSyncWithTimeline (bool sync);
    bool showGhostNotes() const { return showGhostNotes_; }
    void setShowGhostNotes (bool show);
    bool showScaleHighlight() const { return showScaleHighlight_; }
    void setShowScaleHighlight (bool show);
    bool showChords() const { return showChords_; }
    void setShowChords (bool show);
    int velocityLaneHeight() const { return velHeight_; }
    void setVelocityLaneHeight (int h);

    // ---- Selection & note editing operations (all document mutations go through ctx.run)
    const std::unordered_set<Id>& selectedNoteIds() const { return selectedIds_; }
    void setSelectedNoteIds (const std::unordered_set<Id>& ids);
    void selectAllNotes();
    void invertSelection();
    void selectPitchRow (int pitch, bool additive = false);
    void clearSelection();

    bool deleteSelectedNotes();
    bool copySelectedNotes();
    bool cutSelectedNotes();
    bool pasteAtPlayhead();
    bool duplicateSelectedNotes();
    bool nudgeSelection (int deltaSemitones, int gridSteps);
    bool applyQuantize (const QuantizeOptions& opts);
    bool transposeSelectionSemitones (int semitones);
    bool transposeSelectionDiatonic (int steps);
    bool setSelectionVelocity (int vel);
    bool scaleSelectionVelocity (double factor);
    bool randomizeSelectionVelocity (int maxDelta, std::uint64_t seed = 1);
    bool setSelectionArticulation (std::size_t artIndex);
    bool applyLegato();
    bool splitNoteAt (Id noteId, Tick rawTick, bool disableSnap = false);
    bool addNoteDirect (Tick start, Tick dur, int pitch, int vel = 96, int art = 0);
    bool applyVelocityRamp (Tick startTick, int startVel, Tick endTick, int endVel);
    bool resizeSelection (bool leftEdge, Tick deltaTick, ResizeMode mode);
    bool moveSelection (Tick deltaTick, int deltaPitch, bool copy);

    // ---- Lifecycle & animation hooks called by MainComponent
    void onSessionChanged (const Change& ch);
    void tickFrame (double nowSeconds);
    void setDialogOverlay (AsyncDialogOverlay* overlay) { dialog_ = overlay; }
    std::function<void (const juce::String&)> onHint;
    std::function<void (const juce::String&, bool)> onNotify;

    // ---- Geometry accessors for deterministic UI testing
    juce::Rectangle<int> rulerBounds() const { return rulerBounds_; }
    juce::Rectangle<int> keysBounds() const { return keysBounds_; }
    juce::Rectangle<int> gridBounds() const { return gridBounds_; }
    juce::Rectangle<int> velocityBounds() const { return velBounds_; }

    // ---- juce::Component
    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    bool keyPressed (const juce::KeyPress&) override;

    double lastPaintMillis() const { return lastPaintMs_; }
    std::size_t clipboardCount() const { return clipboard_.size(); }

private:
    enum class DragKind
    {
        None,
        RulerSeek,
        KeyPress,
        Marquee,
        MoveNotes,
        ResizeLeft,
        ResizeRight,
        DrawNote,
        EraseSweep,
        VelocityBar,
        VelocityLine,
        SplitVelLane
    };

    enum class AxisLock { None, Horizontal, Vertical };

    struct ClipboardNote
    {
        Tick relStart = 0;
        Tick dur = 1;
        std::uint8_t pitch = 60;
        std::uint8_t vel = 96;
        std::uint8_t offVel = 64;
        std::uint8_t art = 0;
    };

    struct LayoutCache
    {
        TrackPtr track;
        std::vector<Note> notes;
        std::unordered_set<Id> ids;
    };

    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void scrollBarMoved (juce::ScrollBar*, double newRangeStart) override;

    void buildToolbar();
    void updateToolbarState();
    void updateScrollBars();
    void computeSubBounds();
    void syncFromTimeline();
    void pruneSelectionAndSyncTrack();
    TrackPtr focusTrack (const ProjectPtr&) const;
    int focusTrackIndex (const ProjectPtr&) const;
    std::pair<int, bool> activeKeyAt (const Project& project, Tick tick) const;
    juce::Colour noteBaseColour (const Project& project, int trackIdx, const Note& n) const;
    juce::String drumLabelFor (const TrackPtr& track, int pitch) const;
    void previewPitch (const TrackPtr& track, int pitch, int vel = 100, int art = 0);

    bool commitBatchReplace (const std::string& label, const Track& track,
                             const std::vector<Id>& deleteIds,
                             const std::vector<Note>& addNotes,
                             bool reselectAdded);
    std::vector<Note> targetNotesForTransform (const Track& track) const;

    std::optional<std::size_t> hitTestNote (const Track& track, double gx, double gy,
                                            bool* outLeftEdge = nullptr, bool* outRightEdge = nullptr) const;
    std::optional<std::size_t> hitTestVelocityBar (const Track& track, double gx, double gy) const;
    int velYToValue (double localY) const;
    double velValueToY (int vel) const;

    void ensureGridCache (const Project& p, const TrackPtr& track, double scale);
    void ensureChordCache (const Project& p, Tick fromTick, Tick toTick);
    void paintToolbarArea (juce::Graphics&);
    void paintRuler (juce::Graphics&, const Project&, double scale);
    void paintChordStrip (juce::Graphics&, const Project&, double scale);
    void paintKeys (juce::Graphics&, const Project&, const TrackPtr&, double scale);
    void paintGrid (juce::Graphics&, const Project&, const TrackPtr&, int trackIdx, double scale);
    void paintVelocityLane (juce::Graphics&, const Project&, const TrackPtr&, int trackIdx, double scale);

    void showContextMenu (juce::Point<int> screenPos);
    void showQuantizeMenu();
    void showQuantizeDialog();
    void showTransposeMenu();
    void showVelocityMenu();
    void showArticulationMenu();
    void showSnapMenu();
    void showMoreMenu();
    void emitHint (const juce::String& text);

    AppContext& ctx_;
    TimelineView& timeline_;
    AsyncDialogOverlay* dialog_ = nullptr;

    // Toolbar buttons.
    std::unique_ptr<FlatButton> toolSelectBtn_, toolDrawBtn_, toolEraseBtn_, toolSplitBtn_;
    std::unique_ptr<FlatButton> snapBtn_, syncBtn_, ghostBtn_, scaleBtn_, chordBtn_, resizeModeBtn_;
    std::unique_ptr<FlatButton> velModeBtn_, pbModeBtn_, exprModeBtn_, susModeBtn_;
    std::unique_ptr<FlatButton> quantizeBtn_, moreBtn_;

    juce::ScrollBar hScroll_ { false };
    juce::ScrollBar vScroll_ { true };

    // Layout rects.
    juce::Rectangle<int> toolbarBounds_;
    juce::Rectangle<int> rulerBounds_;
    juce::Rectangle<int> chordBounds_;
    juce::Rectangle<int> keysBounds_;
    juce::Rectangle<int> gridBounds_;
    juce::Rectangle<int> velSplitterBounds_;
    juce::Rectangle<int> velHeaderBounds_;
    juce::Rectangle<int> velBounds_;

    // View state.
    RollTool tool_ = RollTool::Select;
    SnapMode snapMode_ = SnapMode::Auto;
    LaneMode laneMode_ = LaneMode::Velocity;
    ResizeMode resizeMode_ = ResizeMode::Equal;
    bool syncWithTimeline_ = false;
    bool showGhostNotes_ = true;
    bool showScaleHighlight_ = true;
    bool showChords_ = false;
    double pixelsPerQuarter_ = 120.0;
    double scrollTicks_ = 0.0;
    double rowHeight_ = kDefaultRowHeight;
    double scrollY_ = 0.0;
    int velHeight_ = kDefaultVelHeight;
    bool updatingFromTimeline_ = false;

    // Track & selection state.
    Id lastFocusTrackId_ = 0;
    TrackPtr lastFocusTrackPtr_;
    std::unordered_set<Id> selectedIds_;
    std::vector<ClipboardNote> clipboard_;
    int clipboardPpq_ = kDefaultPpq;
    Tick defaultDrawDur_ = 0;

    // Caches.
    juce::Image gridCache_;
    int gridCacheW_ = 0, gridCacheH_ = 0;
    double gridCacheScale_ = 0.0;
    double gridCacheScrollTicks_ = -1.0;
    double gridCachePpqPx_ = -1.0;
    double gridCacheScrollY_ = -1.0;
    double gridCacheRowH_ = -1.0;
    bool gridCacheDrum_ = false;
    bool gridCacheScaleOn_ = false;
    int gridCacheKeyFifths_ = 99;
    bool gridCacheKeyMinor_ = false;
    int gridCachePpq_ = 0;
    std::vector<TimeSigEvent> gridCacheTimeSigs_;
    SnapMode gridCacheSnap_ = SnapMode::Auto;

    mutable ProjectPtr keyCacheProject_;
    mutable KeyEstimate keyCacheEstimate_;

    mutable ProjectPtr chordCacheProject_;
    mutable Tick chordCacheFrom_ = -1;
    mutable Tick chordCacheTo_ = -1;
    mutable std::vector<ChordSpan> cachedChords_;

    mutable TrackPtr drumMapTrack_;
    mutable std::unordered_map<int, juce::String> drumNameCache_;
    mutable SoundRef drumMapRef_;

    std::unordered_map<Id, double> agentNoteGlowUntil_;
    double lastAnimNow_ = 0.0;
    double lastPlayheadTick_ = 0.0;
    double lastPaintMs_ = 0.0;

    // Interaction state.
    DragKind dragKind_ = DragKind::None;
    AxisLock axisLock_ = AxisLock::None;
    bool dragMoved_ = false;
    bool dragCopyMode_ = false;
    int dragStartX_ = 0, dragStartY_ = 0;
    double dragStartScrollTicks_ = 0.0;
    int dragStartVelHeight_ = kDefaultVelHeight;
    Tick dragAnchorTick_ = 0;
    int dragAnchorPitch_ = 60;
    int dragLeadNoteOrigPitch_ = 60;
    int dragLastPreviewPitch_ = -1;
    Id dragLeadNoteId_ = 0;
    int dragLeadVel_ = 96;
    Tick dragDeltaTick_ = 0;
    int dragDeltaPitch_ = 0;
    int dragDeltaVel_ = 0;
    int hoverPitch_ = -1;
    int pressedKey_ = -1;
    std::optional<Id> hoverNoteId_;
    std::vector<Note> dragOrigNotes_;
    std::unordered_set<Id> dragOrigSelection_;
    std::unordered_set<Id> dragEraseIds_;
    juce::Rectangle<int> marqueeRect_;
    Tick drawStartTick_ = 0;
    Tick drawEndTick_ = 0;
    int drawPitch_ = 60;
    Tick velLineStartTick_ = 0, velLineEndTick_ = 0;
    int velLineStartVal_ = 96, velLineEndVal_ = 96;
    QuantizeOptions lastQuantize_;
};

} // namespace bl::ui
