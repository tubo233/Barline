// 22 px bottom status bar: operation hint, sound loading indicator, audio/CPU readout, and save state.
#pragma once

#include "AppContext.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace bl::ui
{

class StatusBar : public juce::Component
{
public:
    explicit StatusBar (AppContext& ctx);

    void setHint (const juce::String& text);
    void refresh();

    void paint (juce::Graphics&) override;

private:
    AppContext& ctx_;
    juce::String hint_ { juce::String::fromUTF8 ("就绪") };
    juce::String audioText_;
    bool loading_ = false;
    bool dirty_ = false;
    juce::Image cache_;
    bool cacheDirty_ = true;
    double cachedScale_ = 0.0;
};

} // namespace bl::ui
