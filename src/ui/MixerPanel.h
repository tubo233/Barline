// Vertical channel-strip mixer panel with pinned master strip, stereo peak-hold meters,
// clip LEDs (click to clear), reverb/pan rotary knobs, mute/solo, -60..+12 dB faders with 0 dB snap
// and direct numeric entry, narrow/wide width toggle, horizontal scrolling, and timeline selection sync.
#pragma once

#include "AppContext.h"
#include "controls/Controls.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <optional>
#include <unordered_map>

namespace bl::ui
{

class MixerPanel : public juce::Component,
                   private juce::ChangeListener,
                   private juce::ScrollBar::Listener
{
public:
    static constexpr int kHeaderHeight = 28;
    static constexpr int kNarrowStripWidth = 72;
    static constexpr int kWideStripWidth = 104;
    static constexpr int kMasterStripWidth = 108;
    static constexpr int kScrollBarHeight = 8;
    static constexpr float kGainMinDb = -60.0f;
    static constexpr float kGainMaxDb = 12.0f;
    static constexpr float kZeroSnapThresholdDb = 0.50f;
    static constexpr double kPeakHoldSeconds = 1.5;

    explicit MixerPanel (AppContext& ctx);
    ~MixerPanel() override;

    // ---- Pure scaling helpers (matches TrackArea fader taper)
    static float gainDbToNorm (float db);
    static float normToGainDb (float norm);
    static float snapGainToZero (float db, bool bypassSnap = false);
    static juce::String formatGainDb (float db);
    static juce::String formatPan (float pan);

    // ---- View state
    bool isWideMode() const { return wideMode_; }
    void setWideMode (bool wide);
    int stripWidth() const { return wideMode_ ? kWideStripWidth : kNarrowStripWidth; }
    int scrollX() const { return scrollX_; }
    void setScrollX (int x);
    void ensureTrackVisible (Id trackId);

    // ---- Frame & meter updates (called by MainComponent::tickFrame and tests)
    void onSessionChanged (const Change& ch);
    void updateMeters (double nowSeconds);
    void clearClip (Id trackId, bool master = false);
    bool isClipped (Id trackId, bool master = false) const;
    float peakHoldLeft (Id trackId, bool master = false) const;
    float peakHoldRight (Id trackId, bool master = false) const;

    // ---- Programmatic commit helpers (also exercised by UI tests)
    void commitTrackGain (Id trackId, float db);
    void commitTrackPan (Id trackId, float pan);
    void commitTrackReverb (Id trackId, float reverb);
    void commitMasterGain (float db);

    std::function<void (const juce::String&)> onHint;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

    // Exposed geometry helpers for tests.
    juce::Rectangle<int> stripBoundsForTrack (Id trackId) const;
    juce::Rectangle<int> masterStripBounds() const { return masterBounds_; }

private:
    struct StripParts
    {
        juce::Rectangle<int> strip;
        juce::Rectangle<int> colorBar;
        juce::Rectangle<int> nameRect;
        juce::Rectangle<int> soundRect;
        juce::Rectangle<int> reverbKnob;
        juce::Rectangle<int> panKnob;
        juce::Rectangle<int> muteBtn;
        juce::Rectangle<int> soloBtn;
        juce::Rectangle<int> faderArea;
        juce::Rectangle<int> faderSlot;
        juce::Rectangle<int> meterArea;
        juce::Rectangle<int> clipLed;
        juce::Rectangle<int> dbBox;
    };

    struct MeterState
    {
        float levelL = 0.0f;
        float levelR = 0.0f;
        float peakL = 0.0f;
        float peakR = 0.0f;
        double holdUntilL = 0.0;
        double holdUntilR = 0.0;
        bool clipL = false;
        bool clipR = false;
        bool sounding = false;
    };

    enum class DragTarget
    {
        None,
        TrackFader,
        TrackReverb,
        TrackPan,
        MasterFader
    };

    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void scrollBarMoved (juce::ScrollBar*, double newRangeStart) override;

    void updateScrollBar();
    void ensureMeterGradient (int height);
    StripParts computeStripParts (juce::Rectangle<int> stripRect, bool isMaster) const;
    juce::String displaySoundName (const TrackPtr& t) const;
    float displayedGainDb (const Track& t) const;
    float displayedPan (const Track& t) const;
    float displayedReverb (const Track& t) const;
    float displayedMasterGainDb (const Project& p) const;

    void selectTrackFromStrip (Id trackId, const juce::ModifierKeys& mods);
    void beginInlineDbEdit (Id trackId, bool isMaster, juce::Rectangle<int> box, float initialDb);
    void commitInlineDbEdit();
    void emitHint (const juce::String& text);

    void paintStrip (juce::Graphics& g, const Project& p, const TrackPtr& track, int trackIdx,
                     const StripParts& parts, bool isMaster, bool anySolo, double scale);
    void paintKnob (juce::Graphics& g, juce::Rectangle<int> bounds, float norm, bool bipolar,
                    const juce::String& label, bool active, juce::Colour accentCol);

    AppContext& ctx_;
    std::unique_ptr<FlatButton> widthBtn_;
    juce::ScrollBar hScroll_ { false };
    std::unique_ptr<juce::TextEditor> dbEditor_;
    Id editingTrackId_ = 0;
    bool editingMaster_ = false;

    bool wideMode_ = true;
    int scrollX_ = 0;
    Id lastSyncedFocus_ = 0;
    juce::Rectangle<int> tracksViewport_;
    juce::Rectangle<int> masterBounds_;

    juce::Image meterStrip_;
    int meterStripH_ = 0;

    std::unordered_map<Id, MeterState> meters_;
    MeterState masterMeter_;
    mutable std::unordered_map<Id, std::pair<TrackPtr, juce::String>> soundNameCache_;

    // Continuous drag preview state (committed once on mouseUp).
    DragTarget dragTarget_ = DragTarget::None;
    Id dragTrackId_ = 0;
    int dragStartY_ = 0;
    float dragStartVal_ = 0.0f;
    float dragCurrentVal_ = 0.0f;
    bool dragMoved_ = false;
    std::optional<Id> hoverTrackId_;
    bool hoverMaster_ = false;
    double lastNow_ = 0.0;
};

} // namespace bl::ui
