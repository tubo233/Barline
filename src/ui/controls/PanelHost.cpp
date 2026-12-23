#include "PanelHost.h"
#include "ui/Theme.h"

#include <cmath>

namespace bl::ui
{

PlaceholderPanel::PlaceholderPanel (const juce::String& label) : label_ (label)
{
    setTitle (label);
}

void PlaceholderPanel::paint (juce::Graphics& g)
{
    g.fillAll (theme::col::panel);
    g.setColour (theme::col::textDim);
    g.setFont (theme::ui (13.0f));
    g.drawText (juce::String::fromUTF8 ("（后续版本加入）"), getLocalBounds(), juce::Justification::centred, false);
}

PanelHost::PanelHost (const juce::String& title)
{
    setTitle (title);
    closeBtn_ = std::make_unique<FlatButton> ("", IconKind::Close, ButtonStyle::Subtle);
    closeBtn_->setTitle (juce::String::fromUTF8 ("收起面板"));
    closeBtn_->setTooltip (juce::String::fromUTF8 ("收起面板"));
    closeBtn_->onClickAction = [this]
    {
        if (onCloseRequested)
            onCloseRequested();
    };
    addAndMakeVisible (*closeBtn_);
}

void PanelHost::addTab (const std::string& id, const juce::String& label, std::unique_ptr<juce::Component> content)
{
    auto btn = std::make_unique<FlatButton> (label, IconKind::None, ButtonStyle::Subtle);
    btn->setCornerRadius (3.0f);
    btn->onClickAction = [this, id] { setActiveTab (id, true); };
    addAndMakeVisible (*btn);

    if (content)
        addChildComponent (*content);

    tabs_.push_back ({ id, label, std::move (btn), std::move (content) });
    if (activeId_.empty())
        setActiveTab (id, false);
    else
        resized();
}

bool PanelHost::setActiveTab (const std::string& id, bool notify)
{
    bool found = false;
    for (const auto& t : tabs_)
        if (t.id == id)
            found = true;
    if (! found)
        return false;

    activeId_ = id;
    for (auto& t : tabs_)
    {
        const bool isActive = t.id == activeId_;
        t.button->setToggleState (isActive, juce::dontSendNotification);
        if (t.content)
            t.content->setVisible (isActive);
    }
    repaint();
    resized();
    if (notify && onTabChanged)
        onTabChanged (activeId_);
    return true;
}

void PanelHost::paint (juce::Graphics& g)
{
    g.fillAll (theme::col::panel);
    g.setColour (theme::col::bar);
    g.fillRect (0, 0, getWidth(), theme::size::tabStrip);
    g.setColour (theme::col::line);
    g.fillRect (0, theme::size::tabStrip - 1, getWidth(), 1);

    for (const auto& t : tabs_)
    {
        if (t.id == activeId_)
        {
            const auto b = t.button->getBounds();
            g.setColour (theme::col::accent);
            g.fillRect (b.getX() + 4, theme::size::tabStrip - 2, b.getWidth() - 8, 2);
        }
    }
}

void PanelHost::resized()
{
    const int stripH = theme::size::tabStrip;
    int x = 6;
    for (auto& t : tabs_)
    {
        juce::GlyphArrangement glyphs;
        glyphs.addLineOfText (theme::ui (12.0f, true), t.label, 0.0f, 0.0f);
        const int w = std::max (52, static_cast<int> (std::ceil (glyphs.getBoundingBox (0, -1, true).getWidth())) + 22);
        t.button->setBounds (x, 3, w, stripH - 6);
        x += w + 4;
    }
    closeBtn_->setBounds (getWidth() - 26, 3, 22, stripH - 6);

    const auto contentBounds = getLocalBounds().withTrimmedTop (stripH);
    for (auto& t : tabs_)
        if (t.content)
            t.content->setBounds (contentBounds);
}

} // namespace bl::ui
