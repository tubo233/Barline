// 58 px top bar: title/author, transport, time/bar display well, tempo/sig/key, stats, master meters, panel toggles.
#pragma once

#include "TimelineView.h"
#include "controls/Controls.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace bl::ui
{

class TopBar : public juce::Component
{
public:
    TopBar (AppContext& ctx, TimelineView& timeline);

    void setPanelStates (bool scoreOpen, bool soundOpen, bool agentOpen);
    void setFallbackTitle (const juce::String& title);
    void updateFrame (double playheadTick, bool forceRepaint = false);
    void refreshProjectMeta();

    std::function<void()> onStop;
    std::function<void()> onTogglePlay;
    std::function<void()> onToggleLoop;
    std::function<void()> onToggleMetronome;
    std::function<void()> onToggleScore;
    std::function<void()> onToggleSound;
    std::function<void()> onToggleAgent;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void layoutControls();
    void drawMeterBar (juce::Graphics& g, juce::Rectangle<float> bounds, float level) const;

    AppContext& ctx_;
    TimelineView& timeline_;

    std::unique_ptr<FlatButton> stopBtn_;
    std::unique_ptr<FlatButton> playBtn_;
    std::unique_ptr<FlatButton> loopBtn_;
    std::unique_ptr<FlatButton> metronomeBtn_;
    std::unique_ptr<FlatButton> scoreBtn_;
    std::unique_ptr<FlatButton> soundBtn_;
    std::unique_ptr<FlatButton> agentBtn_;

    juce::Rectangle<int> titleBounds_;
    juce::Rectangle<int> displayBounds_;
    juce::Rectangle<int> tempoBounds_;
    juce::Rectangle<int> statsTracksBounds_;
    juce::Rectangle<int> statsNotesBounds_;
    juce::Rectangle<int> meterBounds_;

    bool showAuthor_ = true;
    bool showStats_ = true;

    juce::String titleText_;
    juce::String fallbackTitle_;
    juce::String authorText_;
    juce::String keyText_;
    juce::String timeText_ { "00:00.000" };
    juce::String barText_ { "001.1.1" };
    juce::String bpmText_ { "120 BPM" };
    juce::String sigText_ { "4/4" };
    juce::String playedNotesStr_ { "0" };
    juce::String totalNotesStr_ { "0" };
    int playedNotesWidth_ = 62;
    Tick lastPosTick_ = -1;
    int soundingTracks_ = 0;
    int totalTracks_ = 0;
    std::size_t playedNotes_ = 0;
    std::size_t totalNotes_ = 0;
    float masterL_ = 0.0f;
    float masterR_ = 0.0f;
    float masterPeakL_ = 0.0f;
    float masterPeakR_ = 0.0f;
    bool lastPlaying_ = false;
    bool lastLoop_ = false;
    bool lastMetro_ = false;

    struct DigitAtlas
    {
        double scale = 0.0;
        float height = 0.0f;
        juce::Colour fg;
        juce::Colour bg;
        int cellW = 0;
        int cellH = 0;
        int punctW = 0;
        juce::Image glyphs[13]; // '0'..'9', ':', '.', ','

        void build (float fontHeight, juce::Colour fgCol, juce::Colour bgCol, double pixelScale);
        int drawString (juce::Graphics& g, const juce::String& s, int x, int y, bool rightAlign, int boxW) const;
        int measureString (const juce::String& s) const;
    };

    juce::Image staticCache_;
    juce::Image meterStrip_;
    DigitAtlas timeAtlas_;
    DigitAtlas barAtlas_;
    DigitAtlas statAtlas_;
    bool staticDirty_ = true;
    double cachedScale_ = 0.0;
};

} // namespace bl::ui
