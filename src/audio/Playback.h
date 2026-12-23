// What the user interface and the agents need from playback. Engine implements it; tests use a silent fake.
#pragma once

#include "core/Model.h"

#include <functional>
#include <utility>

namespace bl
{

class Playback
{
public:
    struct Levels { float left = 0.0f, right = 0.0f; bool sounding = false; }; // linear peak since the previous read

    virtual ~Playback() = default;

    // ---- message thread
    // Takes a new snapshot and returns immediately; sounds are prepared on worker threads and swapped in between blocks.
    virtual void setProject (ProjectPtr) = 0;
    virtual bool loading() const = 0; // some sounds are still being prepared; loaded tracks already play
    virtual std::vector<std::pair<Id, std::string>> warnings() const = 0; // tracks whose sound could not be loaded

    virtual void play() = 0;
    virtual void stop() = 0; // keeps the position; releases and reverb ring out
    virtual bool playing() const = 0;
    virtual void seek (Tick) = 0;
    virtual double positionTicks() const = 0; // what is audible right now, smooth between audio blocks
    virtual void setLoop (std::optional<std::pair<Tick, Tick>>) = 0;
    virtual std::optional<std::pair<Tick, Tick>> loop() const = 0;
    virtual void setMetronome (bool) = 0;
    virtual bool metronome() const = 0;
    std::function<void()> onStopped; // playback ended by itself; message thread

    virtual void previewNote (Id track, int art, int pitch, int velocity, double seconds) = 0;
    virtual void previewSound (const SoundRef&, int pitch, int velocity, double seconds) = 0;

    virtual Levels readLevels (Id track) = 0;
    virtual Levels readMaster() = 0;
    virtual double cpuLoad() const = 0; // 0..1
};

} // namespace bl
