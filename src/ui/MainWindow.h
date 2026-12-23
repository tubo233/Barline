// Top-level application window hosting MainComponent, dynamic dirty title, tooltip window, and close guard.
#pragma once

#include "MainComponent.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace bl::ui
{

class MainWindow : public juce::DocumentWindow
{
public:
    explicit MainWindow (AppContext& ctx, bool showWindow = true);
    ~MainWindow() override;

    MainComponent& mainComponent() { return *content_; }
    void updateWindowTitle();
    void saveWindowGeometry();

    void closeButtonPressed() override;
    void resized() override;
    void moved() override;

private:
    void restoreWindowGeometry();

    AppContext& ctx_;
    MainComponent* content_ = nullptr;
    std::unique_ptr<juce::TooltipWindow> tooltips_;
    bool geometryRestored_ = false;
    bool quitting_ = false;
};

} // namespace bl::ui
