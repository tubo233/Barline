// Dockable tab container used for the bottom panel (piano roll, mixer, score) and right panel (sounds, agent).
#pragma once

#include "Controls.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace bl::ui
{

class PlaceholderPanel : public juce::Component
{
public:
    explicit PlaceholderPanel (const juce::String& label);
    void paint (juce::Graphics&) override;

private:
    juce::String label_;
};

class PanelHost : public juce::Component
{
public:
    explicit PanelHost (const juce::String& title);

    void addTab (const std::string& id, const juce::String& label, std::unique_ptr<juce::Component> content);
    bool setActiveTab (const std::string& id, bool notify = true);
    const std::string& activeTab() const { return activeId_; }

    std::function<void (const std::string& tabId)> onTabChanged;
    std::function<void()> onCloseRequested;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    struct TabEntry
    {
        std::string id;
        juce::String label;
        std::unique_ptr<FlatButton> button;
        std::unique_ptr<juce::Component> content;
    };

    std::vector<TabEntry> tabs_;
    std::string activeId_;
    std::unique_ptr<FlatButton> closeBtn_;
};

} // namespace bl::ui
