#include "Host.h"

#include "core/Paths.h"

#include <condition_variable>
#include <mutex>

namespace bl
{

struct Host::Gate
{
    std::mutex mutex;
    std::condition_variable changed;
    bool closing = false;
    int active = 0; // requests inside handleRequest

    struct Use // counts a request for as long as it may touch the host
    {
        Gate& gate;
        bool admitted;
        explicit Use (Gate& g) : gate (g)
        {
            const std::lock_guard lock (gate.mutex);
            admitted = ! gate.closing;
            if (admitted)
                ++gate.active;
        }
        ~Use()
        {
            if (admitted)
            {
                const std::lock_guard lock (gate.mutex);
                --gate.active;
            }
            gate.changed.notify_all();
        }
    };
};

namespace
{

Json failure (const std::string& message)
{
    return { { "ok", false }, { "error", message } };
}

constexpr const char* kClosing = "Barline 正在关闭";

} // namespace

Host::Host (bool live) : services (Settings::load()), gate_ (std::make_shared<Gate>()), live_ (live)
{
    session.setAgentMode (services.settings.agentMode);

    playback = std::make_unique<Engine> (services.bank());
    peaks = std::make_unique<PeakStore> (services.bank());
    ops = services.ops();

    ops.transport = [this] (const Json& args)
    {
        // The audio thread takes commands at its next block, so the answer is what will be true then, not the state now.
        const auto action = args.at ("action").get<std::string>();
        const TimeMap map (*session.project());
        auto playing = playback->playing();
        auto position = static_cast<Tick> (playback->positionTicks());
        if (const auto bar = args.find ("bar"); bar != args.end())
        {
            const double value = bar->get<double>();
            const int whole = static_cast<int> (value);
            const Tick start = map.barStart (whole);
            position = start + static_cast<Tick> ((value - whole) * static_cast<double> (map.barStart (whole + 1) - start));
            playback->seek (position);
        }
        else if (action == "seek")
        {
            throw EditError ("seek 需要参数 bar");
        }

        if (action == "play" || (action == "toggle" && ! playing))
        {
            playback->play();
            playing = true;
        }
        else if (action == "stop" || action == "toggle")
        {
            playback->stop();
            playing = false;
        }

        const auto at = map.toBarBeat (position);
        return Json { { "playing", playing }, { "bar", at.bar }, { "beat", at.beat } };
    };

    session.addListener ([this] (const Change& change)
    {
        if (change.what == Change::What::Settings)
        {
            services.settings.agentMode = session.agentMode();
            services.settings.save();
        }
    });

    if (! live_)
        return;
    std::error_code ec;
    foundRecovery_ = std::filesystem::exists (recoveryPath(), ec);
    recoveredRevision_ = session.revision();
    setAgentAccess (services.settings.agentAccess);
    startTimer (120 * 1000);
}

Host::~Host()
{
    stopTimer();
    {
        const std::lock_guard lock (gate_->mutex);
        gate_->closing = true;
    }
    gate_->changed.notify_all();
    services.cancelRendering();
    server_.reset();
    {
        // The server lets go of a connection that takes too long to finish. Such a thread may still be rendering with our
        // sounds, so wait until the last one is out.
        std::unique_lock lock (gate_->mutex);
        gate_->changed.wait (lock, [this] { return gate_->active == 0; });
    }

    if (live_ && ! foundRecovery_) // an unanswered recovery question is asked again next time
        discardRecovery();
}

juce::String Host::openAudio()
{
    auto* e = engine();
    if (e == nullptr)
        return {};
    const auto& saved = services.settings.audioDevice;
    if (saved.is_string())
        if (const auto xml = juce::parseXML (juce::String::fromUTF8 (saved.get<std::string>().c_str())))
            if (e->deviceManager().initialise (0, 2, xml.get(), true).isEmpty())
                return {};
    return e->openDefaultDevice();
}

void Host::show (ProjectPtr project)
{
    playback->setProject (project);
    peaks->request (std::move (project));
}

void Host::setAgentAccess (bool on)
{
    if (services.settings.agentAccess != on)
    {
        services.settings.agentAccess = on;
        services.settings.save();
    }

    pipeError_.clear();
    if (! on)
    {
        server_.reset();
        return;
    }
    if (server_ != nullptr)
        return;
    try
    {
        // The gate outlives the host, so a late request finds out that the program is closing instead of touching `this`.
        server_ = std::make_unique<IpcServer> (defaultPipeName(), [this, gate = gate_] (const std::string& client, const std::string& op, const Json& args)
        {
            const Gate::Use use (*gate);
            return use.admitted ? handleRequest (client, op, args) : failure (kClosing);
        });
    }
    catch (const EditError& e)
    {
        pipeError_ = e.what();
    }
}

int Host::agentConnections() const
{
    return server_ != nullptr ? server_->connections() : 0;
}

Json Host::handleRequest (const std::string& client, const std::string& name, const Json& args)
{
    const auto* op = findOp (name);
    if (op == nullptr)
        return failure ("未知命令：" + name);
    if (op->userOnly)
        return failure ("命令 " + name + " 只能由用户在 Barline 窗口里操作");

    const auto actor = Actor::agent (client.empty() ? "命令行" : client);

    struct Reply
    {
        bool ready = false;
        Json result;
        ProjectPtr project;
        std::uint64_t revision = 0;
    };
    const auto reply = std::make_shared<Reply>();
    const auto gate = gate_;

    // Rendering takes seconds. It only needs a snapshot, so it runs here and the window stays responsive.
    const bool detached = op->writesFiles;

    const bool posted = juce::MessageManager::callAsync ([this, gate, reply, actor, name, args, detached]
    {
        // The host is destroyed on this same thread after `closing` has been set, so `this` is alive if it is not.
        {
            const std::lock_guard lock (gate->mutex);
            if (gate->closing)
                return;
        }
        Json result;
        ProjectPtr project;
        std::uint64_t revision = 0;
        if (detached)
        {
            project = session.projectFor (actor);
            revision = session.revisionFor (actor);
        }
        else
        {
            OpContext context { session, ops, actor, currentFile };
            result = runOp (context, name, args);
            currentFile = context.currentFile;
        }
        {
            const std::lock_guard lock (gate->mutex);
            reply->result = std::move (result);
            reply->project = std::move (project);
            reply->revision = revision;
            reply->ready = true;
        }
        gate->changed.notify_all();
    });
    if (! posted)
        return failure (kClosing);

    {
        std::unique_lock lock (gate->mutex);
        gate->changed.wait (lock, [&] { return reply->ready || gate->closing; });
        if (! reply->ready)
            return failure (kClosing);
    }
    if (! detached)
        return std::move (reply->result);

    Session copy;
    copy.replace (reply->project, {});
    OpServices own = services.ops();
    OpContext context { copy, own, actor, {} };
    auto result = runOp (context, name, args);
    if (result.contains ("revision"))
        result["revision"] = reply->revision;
    return result;
}

std::filesystem::path Host::recoveryPath() const
{
    return Settings::home() / "recovery" / "unsaved.barline";
}

std::optional<std::filesystem::path> Host::recoveryFile() const
{
    return foundRecovery_ ? std::optional (recoveryPath()) : std::nullopt;
}

void Host::discardRecovery()
{
    std::error_code ec;
    std::filesystem::remove (recoveryPath(), ec);
    foundRecovery_ = false;
}

void Host::timerCallback()
{
    if (! services.settings.autosave || foundRecovery_ || ! session.dirty() || session.revision() == recoveredRevision_)
        return;
    try
    {
        std::filesystem::create_directories (recoveryPath().parent_path());
        saveProject (*session.project(), recoveryPath());
        recoveredRevision_ = session.revision();
    }
    catch (const std::exception&)
    {
        // A failed recovery copy must not interrupt work; saving the project itself reports its own errors.
    }
}

} // namespace bl
