#include "StatusBar.h"
#include "Theme.h"

#include <cstdio>

namespace bl::ui
{

StatusBar::StatusBar (AppContext& ctx) : ctx_ (ctx)
{
    setTitle (juce::String::fromUTF8 ("状态栏"));
    setOpaque (true);
    refresh();
}

void StatusBar::setHint (const juce::String& text)
{
    const auto next = text.isEmpty() ? juce::String::fromUTF8 ("就绪") : text;
    if (next != hint_)
    {
        hint_ = next;
        cacheDirty_ = true;
        repaint();
    }
}

void StatusBar::refresh()
{
    const bool loading = ctx_.playback.loading();
    const bool dirty = ctx_.session.dirty();
    const auto audio = "CPU " + juce::String (juce::roundToInt (ctx_.playback.cpuLoad() * 100.0)) + "%"
                     + juce::String::fromUTF8 (" · ") + juce::String::fromUTF8 (ctx_.audioStatus.c_str());

    if (loading != loading_ || dirty != dirty_ || audio != audioText_)
    {
        loading_ = loading;
        dirty_ = dirty;
        audioText_ = audio;
        cacheDirty_ = true;
        repaint();
    }
}

void StatusBar::paint (juce::Graphics& g)
{
    const double scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    const int pw = std::max (1, static_cast<int> (std::ceil (getWidth() * scale)));
    const int ph = std::max (1, static_cast<int> (std::ceil (getHeight() * scale)));

    if (cacheDirty_ || ! cache_.isValid() || cache_.getWidth() != pw || cache_.getHeight() != ph
        || std::abs (cachedScale_ - scale) > 0.01)
    {
        if (cache_.getWidth() != pw || cache_.getHeight() != ph)
            cache_ = juce::Image (juce::Image::RGB, pw, ph, false);
        cachedScale_ = scale;
        cacheDirty_ = false;

        juce::Graphics sg (cache_);
        sg.addTransform (juce::AffineTransform::scale (static_cast<float> (scale)));
        const float px = theme::pixelThickness (scale);

        sg.fillAll (theme::col::bar);
        sg.setColour (theme::col::lineSoft);
        sg.fillRect (0.0f, 0.0f, static_cast<float> (getWidth()), px);

        int rx = getWidth() - 12;

        const juce::String saveText = dirty_ ? juce::String::fromUTF8 ("未保存 *") : juce::String::fromUTF8 ("已保存");
        sg.setColour (dirty_ ? theme::col::accent : theme::col::textDim);
        sg.setFont (theme::ui (11.0f, dirty_));
        sg.drawText (saveText, rx - 62, 0, 62, getHeight(), juce::Justification::centredRight, false);
        rx -= 74;

        sg.setColour (theme::col::textDim);
        sg.setFont (theme::ui (11.0f));
        sg.drawText (audioText_, rx - 260, 0, 260, getHeight(), juce::Justification::centredRight, true);
        rx -= 270;

        if (loading_)
        {
            sg.setColour (theme::col::agent);
            sg.drawText (juce::String::fromUTF8 ("正在加载音色…"), rx - 104, 0, 104, getHeight(),
                         juce::Justification::centredRight, false);
            rx -= 114;
        }

        sg.setColour (theme::col::textMid);
        sg.setFont (theme::ui (11.0f));
        sg.drawText (hint_, 12, 0, std::max (80, rx - 24), getHeight(), juce::Justification::centredLeft, true);
    }

    g.drawImageAt (cache_, 0, 0);
}

} // namespace bl::ui
