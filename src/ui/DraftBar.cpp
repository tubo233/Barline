#include "DraftBar.h"
#include "Theme.h"

namespace bl::ui
{

DraftBar::DraftBar (AppContext& ctx) : ctx_ (ctx)
{
    setTitle (juce::String::fromUTF8 ("草稿审核栏"));

    mainBtn_ = std::make_unique<FlatButton> (juce::String::fromUTF8 ("原版"), IconKind::None, ButtonStyle::Subtle);
    mainBtn_->setCornerRadius (3.0f);
    mainBtn_->setActiveColour (theme::col::controlActive);
    mainBtn_->onClickAction = [this]
    {
        if (onSwitchDraft)
            onSwitchDraft (false);
    };
    addAndMakeVisible (*mainBtn_);

    draftBtn_ = std::make_unique<FlatButton> (juce::String::fromUTF8 ("草稿"), IconKind::None, ButtonStyle::Agent);
    draftBtn_->setCornerRadius (3.0f);
    draftBtn_->onClickAction = [this]
    {
        if (onSwitchDraft)
            onSwitchDraft (true);
    };
    addAndMakeVisible (*draftBtn_);

    acceptBtn_ = std::make_unique<FlatButton> (juce::String::fromUTF8 ("采用"), IconKind::None, ButtonStyle::Agent);
    acceptBtn_->setCornerRadius (3.0f);
    acceptBtn_->onClickAction = [this]
    {
        if (onAccept)
            onAccept();
    };
    addAndMakeVisible (*acceptBtn_);

    discardBtn_ = std::make_unique<FlatButton> (juce::String::fromUTF8 ("放弃"), IconKind::None, ButtonStyle::Danger);
    discardBtn_->setCornerRadius (3.0f);
    discardBtn_->onClickAction = [this]
    {
        if (onDiscard)
            onDiscard();
    };
    addAndMakeVisible (*discardBtn_);

    refreshState();
}

void DraftBar::setActorName (const std::string& name)
{
    if (! name.empty())
        actorName_ = name;
    refreshState();
}

void DraftBar::refreshState()
{
    const auto steps = ctx_.session.draftSteps();
    const auto count = steps.size();
    summaryText_ = juce::String::fromUTF8 ("草稿：")
        + juce::String::fromUTF8 (actorName_.c_str())
        + juce::String::fromUTF8 ("，")
        + juce::String (static_cast<int> (count))
        + juce::String::fromUTF8 (" 处修改");

    const bool viewingDraft = ctx_.view.showDraft && ctx_.session.hasDraft();
    mainBtn_->setToggleState (! viewingDraft, juce::dontSendNotification);
    draftBtn_->setToggleState (viewingDraft, juce::dontSendNotification);
    repaint();
}

void DraftBar::resized()
{
    const int btnH = 22;
    const int y = (getHeight() - btnH) / 2;
    int rx = getWidth() - 12;

    discardBtn_->setBounds (rx - 54, y, 54, btnH);
    rx -= 60;
    acceptBtn_->setBounds (rx - 54, y, 54, btnH);
    rx -= 76;
    draftBtn_->setBounds (rx - 54, y, 54, btnH);
    rx -= 56;
    mainBtn_->setBounds (rx - 54, y, 54, btnH);
}

void DraftBar::paint (juce::Graphics& g)
{
    g.fillAll (theme::col::draftBg);
    g.setColour (theme::col::agent);
    g.fillRect (0, 0, 4, getHeight());
    g.setColour (theme::col::draftLine);
    g.fillRect (0, getHeight() - 1, getWidth(), 1);

    g.setColour (theme::col::agent);
    g.setFont (theme::ui (12.0f, true));
    g.drawText (summaryText_, 16, 0, std::max (80, mainBtn_->getX() - 28), getHeight(),
                juce::Justification::centredLeft, true);
}

} // namespace bl::ui
