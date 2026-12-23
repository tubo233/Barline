// The running program without its window: document, sounds, playback, waveforms, the pipe for agents, recovery copies.
#pragma once

#include "Services.h"

#include "agent/Ipc.h"
#include "audio/Engine.h"

#include <juce_events/juce_events.h>

namespace bl
{

class Host : private juce::Timer
{
public:
    // Message thread. Loads the settings and starts listening for agents if they are allowed; a host that is not live
    // (screenshots, tests) does neither that nor anything with recovery copies.
    explicit Host (bool live = true);
    ~Host() override;

    Session session;
    Services services;
    OpServices ops; // transport is connected here; the window sets screenshot
    std::unique_ptr<Playback> playback;
    std::unique_ptr<PeakStore> peaks;
    std::filesystem::path currentFile;

    juce::String openAudio(); // error text or empty; not called in tests and for screenshots
    Engine* engine() { return dynamic_cast<Engine*> (playback.get()); }

    // Agents may connect while this is on. Stored in the settings.
    void setAgentAccess (bool);
    int agentConnections() const;
    std::string pipeError() const { return pipeError_; } // why the pipe is not available

    // A request from the pipe, on any thread but the message thread. Every caller counts as an agent, named or not:
    // a program that can start barline-cli must not be able to pass as the person at the window. Commands that are
    // reserved for the user are refused here.
    Json handleRequest (const std::string& client, const std::string& op, const Json& args);

    // What the user hears and sees: the main document, or the draft while comparing.
    void show (ProjectPtr);

    // A copy that survived a crash, if any. The window asks what to do with it.
    std::optional<std::filesystem::path> recoveryFile() const;
    void discardRecovery();
    void recoveryTaken() { foundRecovery_ = false; } // it is open now; the file stays until the next copy or a clean exit

private:
    struct Gate; // lets requests that wait for the message thread give up when the program closes
    void timerCallback() override; // recovery copies
    std::filesystem::path recoveryPath() const;

    std::shared_ptr<Gate> gate_;
    std::unique_ptr<IpcServer> server_;
    std::string pipeError_;
    std::uint64_t recoveredRevision_ = 0;
    bool foundRecovery_ = false;
    bool live_ = true;
};

} // namespace bl
