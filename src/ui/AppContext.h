// What every component receives. Components change the document only through run(), so that a click, a CLI call and an
// agent's tool call are the same operation with the same undo step.
#pragma once

#include "app/Services.h"
#include "audio/Playback.h"
#include "core/Ops.h"

#include <juce_events/juce_events.h>

namespace bl
{

// Selection and view state shared between the timeline, the piano roll and the side panels.
struct ViewState
{
    std::vector<Id> selectedTracks;
    Id focusTrack = 0; // the one shown in the piano roll and the sound panel
    double pixelsPerQuarter = 40.0;
    double scrollTicks = 0.0;
    bool followPlayhead = true;
    bool showDraft = false; // A/B: look at and listen to the draft instead of the main document
};

struct AppContext : juce::ChangeBroadcaster // broadcasts when `view` changes
{
    Session& session;
    Playback& playback;
    OpServices& services;
    ViewState view;
    Services* app = nullptr; // sounds, downloads, settings; null in component tests

    std::function<PeaksPtr (const Project&, const TrackPtr&)> peaks = [] (const Project&, const TrackPtr&) { return PeaksPtr(); };
    std::function<std::string (const SoundRef&)> soundName = [] (const SoundRef& r) { return r.preset; };
    std::string audioStatus = "静音预览"; // shown in the status bar
    std::function<void (ProjectPtr)> show = [this] (ProjectPtr p) { playback.setProject (std::move (p)); }; // hear and see it

private:
    std::filesystem::path ownFile_;

public:
    std::filesystem::path& currentFile; // shared with agents, who can open and save as well

    AppContext (Session& s, Playback& p, OpServices& o, std::filesystem::path* file = nullptr)
        : session (s), playback (p), services (o), currentFile (file != nullptr ? *file : ownFile_) {}

    // The document that is displayed and heard.
    ProjectPtr shown() const { return view.showDraft && session.hasDraft() ? session.draftProject() : session.project(); }

    // Runs an op as the user; failures are reported through onError and returned.
    Json run (const std::string& op, const Json& args = Json::object())
    {
        OpContext c { session, services, Actor::user(), currentFile };
        auto result = runOp (c, op, args);
        currentFile = c.currentFile;
        if (! result.value ("ok", false) && onError)
            onError (result.value ("error", std::string()));
        return result;
    }
    std::function<void (const std::string&)> onError;
};

} // namespace bl
