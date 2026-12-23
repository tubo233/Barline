// Empty project landing view centered in the track area with Import MIDI, Open Project, and New Project actions.
#pragma once

#include "controls/Controls.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace bl::ui
{

class EmptyState : public juce::Component
{
public:
    EmptyState();

    std::function<void()> onImportMidi;
    std::function<void()> onOpenProject;
    std::function<void()> onNewProject;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    std::unique_ptr<FlatButton> importBtn_;
    std::unique_ptr<FlatButton> openBtn_;
    std::unique_ptr<FlatButton> newBtn_;
};

} // namespace bl::ui
