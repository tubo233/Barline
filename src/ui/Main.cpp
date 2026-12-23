#include "AppContext.h"
#include "MainComponent.h"
#include "MainWindow.h"
#include "SilentPlayback.h"
#include "app/Host.h"
#include "core/Paths.h"

#include <juce_graphics/juce_graphics.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <vector>

namespace
{

struct CliOptions
{
    bool smoke = false;
    bool playing = false;
    bool draft = false;
    double bar = 1.0;
    int width = 1920;
    int height = 1080;
    std::vector<int> expand;
    std::vector<std::string> panels;
    std::filesystem::path openFile;
    std::filesystem::path screenshotOut;
};

CliOptions parseArgs (const juce::StringArray& args)
{
    CliOptions opt;
    for (int i = 0; i < args.size(); ++i)
    {
        const auto a = args[i].unquoted();
        if (a == "--smoke")
        {
            opt.smoke = true;
        }
        else if (a == "--playing")
        {
            opt.playing = true;
        }
        else if (a == "--draft")
        {
            opt.draft = true;
        }
        else if (a == "--screenshot" && i + 1 < args.size())
        {
            opt.screenshotOut = bl::fromUtf8 (args[++i].unquoted().toStdString());
        }
        else if (a == "--size" && i + 1 < args.size())
        {
            const auto s = args[++i].unquoted();
            const int xPos = s.indexOfChar ('x');
            if (xPos > 0)
            {
                opt.width = std::max (640, s.substring (0, xPos).getIntValue());
                opt.height = std::max (400, s.substring (xPos + 1).getIntValue());
            }
        }
        else if (a == "--bar" && i + 1 < args.size())
        {
            opt.bar = std::max (1.0, args[++i].unquoted().getDoubleValue());
        }
        else if (a == "--expand" && i + 1 < args.size())
        {
            juce::StringArray parts;
            parts.addTokens (args[++i].unquoted(), ",", "");
            for (const auto& p : parts)
            {
                const int idx = p.trim().getIntValue();
                if (idx > 0)
                    opt.expand.push_back (idx);
            }
        }
        else if (a == "--panel" && i + 1 < args.size())
        {
            juce::StringArray parts;
            parts.addTokens (args[++i].unquoted(), ",", "");
            for (const auto& p : parts)
            {
                const auto id = p.trim().toStdString();
                if (! id.empty())
                    opt.panels.push_back (id);
            }
        }
        else if (! a.startsWith ("--") && opt.openFile.empty())
        {
            opt.openFile = bl::fromUtf8 (a.toStdString());
        }
    }
    return opt;
}

void addDemoDraft (bl::Session& session, bl::OpServices& services)
{
    const auto proj = session.project();
    if (proj->tracks.empty())
        return;

    session.setAgentMode (bl::AgentMode::Draft);
    const bl::Id firstId = proj->tracks.front()->id;
    bl::OpContext agentCtx { session, services, bl::Actor::agent ("claude-code"), {} };
    bl::runOp (agentCtx, "update_notes", {
        { "track", firstId }, { "from_bar", 1 }, { "to_bar", 59 }, { "transpose", 12 }
    });
    if (proj->tracks.size() >= 9)
    {
        const bl::Id pipaId = proj->tracks[8]->id;
        bl::runOp (agentCtx, "update_notes", {
            { "track", pipaId }, { "from_bar", 59 }, { "to_bar", 62 }, { "velocity_add", -20 }
        });
    }
}

} // namespace

class BarlineApplication : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override { return "Barline"; }
    const juce::String getApplicationVersion() override { return "0.1.0"; }

    // A second start hands its file to the window that is already open. Screenshots and the smoke test run beside it.
    bool moreThanOneInstanceAllowed() override
    {
        const auto opts = parseArgs (getCommandLineParameterArray());
        return opts.smoke || ! opts.screenshotOut.empty();
    }

    void anotherInstanceStarted (const juce::String& commandLine) override
    {
        if (window_ == nullptr)
            return;
        window_->toFront (true);
        const auto opts = parseArgs (juce::StringArray::fromTokens (commandLine, true));
        if (! opts.openFile.empty())
            window_->mainComponent().openFileDirect (opts.openFile);
    }

    void initialise (const juce::String&) override
    {
        const auto opts = parseArgs (getCommandLineParameterArray());
        const bool screenshot = ! opts.screenshotOut.empty();
        host_ = std::make_unique<bl::Host> (! screenshot && ! opts.smoke);
        if (screenshot)
            host_->playback = std::make_unique<bl::SilentPlayback>();

        ctx_ = std::make_unique<bl::AppContext> (host_->session, *host_->playback, host_->ops, &host_->currentFile);
        ctx_->app = &host_->services;
        ctx_->peaks = [this] (const bl::Project& p, const bl::TrackPtr& t) { return host_->peaks->find (p, t); };
        ctx_->soundName = [this] (const bl::SoundRef& ref) { return host_->services.bank().displayName (ref); };
        ctx_->show = [this] (bl::ProjectPtr p) { host_->show (std::move (p)); };

        if (screenshot)
        {
            takeScreenshot (opts);
            quit();
            return;
        }

        window_ = std::make_unique<bl::ui::MainWindow> (*ctx_, true);
        connectWindow();
        if (! opts.smoke)
        {
            const auto error = host_->openAudio();
            auto* device = host_->engine()->deviceManager().getCurrentAudioDevice();
            ctx_->audioStatus = device != nullptr
                ? device->getName().toStdString() + " " + std::to_string (static_cast<int> (device->getCurrentSampleRate())) + " Hz"
                : "没有声音设备";
            if (error.isNotEmpty())
                window_->mainComponent().notify (juce::String::fromUTF8 ("打不开声音设备：") + error, true);
        }

        if (! opts.openFile.empty())
            window_->mainComponent().openFileDirect (opts.openFile);
        else
            offerRecovery();

        if (opts.smoke)
            juce::Timer::callAfterDelay (800, [this] { quit(); });
    }

    void systemRequestedQuit() override
    {
        if (window_ != nullptr)
            window_->closeButtonPressed();
        else
            quit();
    }

    void shutdown() override
    {
        if (host_ != nullptr)
        {
            workers_.removeAllJobs (true, 30000);
            host_->ops.screenshot = {};
            host_->peaks->setCallback ({});
        }
        window_.reset();
        ctx_.reset();
        host_.reset();
    }

private:
    void connectWindow()
    {
        auto& main = window_->mainComponent();
        const juce::Component::SafePointer<bl::ui::MainComponent> safe (&main);

        host_->peaks->setCallback ([safe] (bl::Id track)
        {
            juce::MessageManager::callAsync ([safe, track]
            {
                if (safe != nullptr)
                    safe->trackArea().invalidateTrackCache (track);
            });
        });

        main.onSaveSettings = [this] { host_->services.settings.save(); };
        main.onAddSoundFile = [this, safe] (const std::filesystem::path& path) { addSoundFile (path, safe); };
        main.onSetAgentAccess = [this] (bool on) { host_->setAgentAccess (on); };
        main.onGetAgentConnections = [this] { return host_->agentConnections(); };
        main.onGetAgentPipeError = [this] { return host_->pipeError(); };
        main.onGetAudioDeviceManager = [this] () -> juce::AudioDeviceManager*
        {
            auto* e = host_->engine();
            return e != nullptr ? &e->deviceManager() : nullptr;
        };
        host_->services.onSuggestion = [safe] (const bl::DownloadSuggestion& suggestion)
        {
            juce::MessageManager::callAsync ([safe, suggestion]
            {
                if (safe != nullptr)
                    safe->addDownloadSuggestion (suggestion);
            });
        };

        host_->ops.screenshot = [safe] (const bl::Json& args)
        {
            if (safe == nullptr)
                throw bl::EditError ("窗口已经关闭");
            return safe->captureForAgent (args.value ("view", std::string ("window")));
        };
    }

    void addSoundFile (const std::filesystem::path& path, juce::Component::SafePointer<bl::ui::MainComponent> safe)
    {
        const auto extension = juce::String (path.extension().string()).toLowerCase();
        const auto name = juce::String::fromUTF8 (bl::toUtf8 (path.stem()).c_str());
        auto& services = host_->services;
        if (extension == ".sf2" || extension == ".sf3")
        {
            auto& fonts = services.settings.soundFonts;
            if (std::find (fonts.begin(), fonts.end(), path) == fonts.end())
                fonts.push_back (path);
            services.apply();
            if (safe != nullptr)
                safe->notify (juce::String::fromUTF8 ("已添加音色：") + name);
            return;
        }

        if (safe != nullptr)
            safe->notify (juce::String::fromUTF8 ("正在识别音色：") + name);
        workers_.addJob ([&services, path, name, safe]
        {
            juce::String error;
            try
            {
                services.bank().addInstrument ({ path }, name.toStdString(), bl::Family::Other);
            }
            catch (const std::exception& e)
            {
                error = juce::String::fromUTF8 (e.what());
            }
            juce::MessageManager::callAsync ([safe, name, error]
            {
                if (safe != nullptr)
                    safe->notify (error.isEmpty() ? juce::String::fromUTF8 ("已添加音色：") + name : error, error.isNotEmpty());
            });
        });
    }

    void offerRecovery()
    {
        const auto file = host_->recoveryFile();
        if (! file)
            return;
        window_->mainComponent().dialogOverlay().showChoices (
            juce::String::fromUTF8 ("恢复上次的工程？"),
            juce::String::fromUTF8 ("上次 Barline 没有正常退出，留下了一份自动保存的副本。"),
            { { juce::String::fromUTF8 ("恢复"), bl::ui::ButtonStyle::Accent, [this, file = *file]
                {
                    if (! ctx_->run ("open_project", { { "path", bl::toUtf8 (file) } }).value ("ok", false))
                        return;
                    ctx_->currentFile.clear();
                    ctx_->session.markUnsaved();
                    host_->recoveryTaken();
                    window_->mainComponent().notify (juce::String::fromUTF8 ("已恢复，请另存为工程文件"));
                } },
              { juce::String::fromUTF8 ("不用"), bl::ui::ButtonStyle::Subtle, [this] { host_->discardRecovery(); } } });
    }

    void takeScreenshot (const CliOptions& opts)
    {
        bl::ui::MainComponent main (*ctx_);
        if (! opts.openFile.empty())
            main.openFileDirect (opts.openFile);
        if (opts.draft)
            addDemoDraft (host_->session, host_->ops);
        if (! opts.panels.empty())
            main.openPanelTabs (opts.panels);

        // Real waveforms need a few seconds; without a sound library there is nothing to wait for.
        const auto project = ctx_->shown();
        const auto deadline = juce::Time::getMillisecondCounter() + 40000;
        const auto ready = [&]
        {
            return std::all_of (project->tracks.begin(), project->tracks.end(),
                                [&] (const bl::TrackPtr& t) { return t->notes.empty() || host_->peaks->find (*project, t) != nullptr; });
        };
        while (! ready() && juce::Time::getMillisecondCounter() < deadline)
            juce::Thread::sleep (50);

        const auto image = main.renderScreenshot (opts.width, opts.height, opts.bar, opts.expand, opts.playing, opts.draft);
        const auto file = juce::File (juce::String::fromUTF8 (bl::toUtf8 (opts.screenshotOut).c_str()));
        file.getParentDirectory().createDirectory();
        file.deleteFile();
        juce::FileOutputStream stream (file);
        if (! stream.openedOk() || ! juce::PNGImageFormat().writeImageToStream (image, stream))
            setApplicationReturnValue (1);
    }

    std::unique_ptr<bl::Host> host_;
    std::unique_ptr<bl::AppContext> ctx_;
    std::unique_ptr<bl::ui::MainWindow> window_;
    juce::ThreadPool workers_ { juce::ThreadPoolOptions{}.withThreadName ("Barline sounds").withNumberOfThreads (1) };
};

START_JUCE_APPLICATION (BarlineApplication)
