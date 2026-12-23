// Right-side Agent collaboration panel: connection toggle & mode switch, CLI/MCP setup snippets,
// download suggestion cards (strictly opt-in), draft review with per-unit conflict resolution, and history log.
#pragma once

#include "AppContext.h"
#include "controls/Controls.h"
#include "library/Catalog.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace bl::ui
{

class AgentPanel : public juce::Component,
                   private juce::ChangeListener,
                   private juce::Timer
{
public:
    struct SuggestionItem
    {
        std::uint64_t id = 0;
        DownloadSuggestion suggestion;
        std::vector<SoundPack> matches;
        bool handled = false;
    };

    explicit AgentPanel (AppContext& ctx);
    ~AgentPanel() override;

    // Host hooks wired by MainComponent / Main.cpp.
    std::function<void (bool enabled)> onSetAgentAccess;
    std::function<int()> onGetConnectionCount;
    std::function<std::string()> onGetPipeError;
    std::function<void (bool showDraft)> onSwitchDraftView;
    std::function<void()> onDraftResolved;
    std::function<void (const HistoryEntry& entry)> onJumpToHistory;
    std::function<void (const SoundPack& pack)> onDownloadPack;
    std::function<void (const juce::String& message, bool isError)> onNotify;
    std::function<void (const juce::String& text)> onCopyText; // optional override for tests

    // Adds an agent download suggestion card. Never triggers a download automatically.
    void addSuggestion (const DownloadSuggestion& suggestion, const std::vector<SoundPack>* catalogOverride = nullptr);
    void refreshAll();
    void scrollToDraftSection();

    // Snippet builders using the actual barline-cli.exe path.
    static std::filesystem::path cliExecutablePath();
    static juce::String claudeCodeCommand (const std::filesystem::path& cliPath = cliExecutablePath());
    static juce::String codexConfigToml (const std::filesystem::path& cliPath = cliExecutablePath());

    // Test & programmatic accessors exercising real panel logic.
    bool agentAccessEnabled() const { return accessEnabled_; }
    void setAgentAccessEnabled (bool enabled, bool notify = true);
    void setAgentMode (AgentMode mode);
    void setConflictChoice (Id unitId, bool takeDraft);
    bool allConflictsResolved() const;
    bool acceptDraftWithChoices();
    void discardDraft();
    int suggestionCount() const { return static_cast<int> (suggestions_.size()); }
    const std::vector<SuggestionItem>& suggestions() const { return suggestions_; }
    bool approveSuggestion (std::uint64_t suggestionId, std::size_t matchIndex = 0);
    bool dismissSuggestion (std::uint64_t suggestionId);
    bool restoreHistoryAt (std::size_t historyIndex);

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    class ContentComponent;

    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override;
    void onSessionChanged (const Change&);
    void syncConflictMap();
    void copySnippet (const juce::String& text, const juce::String& what);

    AppContext& ctx_;
    int sessionToken_ = 0;

    bool accessEnabled_ = true;
    int connections_ = 0;
    std::string pipeError_;
    bool guideExpanded_ = true;
    std::uint64_t nextSuggestionId_ = 1;
    std::vector<SuggestionItem> suggestions_;
    // Missing key = unresolved conflict; true = take draft, false = keep main.
    std::map<Id, bool> conflictChoices_;
    int draftScrollY_ = 0;

    std::unique_ptr<juce::Viewport> viewport_;
    std::unique_ptr<ContentComponent> content_;
};

} // namespace bl::ui
