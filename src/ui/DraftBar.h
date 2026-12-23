// 32 px teal draft review strip shown above the ruler whenever Session::hasDraft() is true.
#pragma once

#include "AppContext.h"
#include "controls/Controls.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace bl::ui
{

class DraftBar : public juce::Component
{
public:
    explicit DraftBar (AppContext& ctx);

    void setActorName (const std::string& name);
    void refreshState();

    std::function<void (bool showDraft)> onSwitchDraft;
    std::function<void()> onAccept;
    std::function<void()> onDiscard;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    AppContext& ctx_;
    std::string actorName_ { "Agent" };
    juce::String summaryText_;

    std::unique_ptr<FlatButton> mainBtn_;
    std::unique_ptr<FlatButton> draftBtn_;
    std::unique_ptr<FlatButton> acceptBtn_;
    std::unique_ptr<FlatButton> discardBtn_;
};

} // namespace bl::ui
