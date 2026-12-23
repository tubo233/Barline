#include "MainComponent.h"
#include "Theme.h"
#include "core/Paths.h"
#include "core/TimeMap.h"

#include <algorithm>
#include <cmath>

namespace bl::ui
{

namespace
{

enum MenuId
{
    idFileNew = 1001,
    idFileOpen,
    idFileSave,
    idFileSaveAs,
    idFileImportMidi,
    idFileAppendMidi,
    idFileExportMidi,
    idFileExportAudio,
    idFileExportScore,
    idFileSettings,
    idFileQuit,
    idFileRecentBase = 1100,

    idEditUndo = 2001,
    idEditRedo,
    idEditToggleDraftView,
    idEditAcceptDraft,
    idEditDiscardDraft,

    idTrackAdd = 3001,
    idTrackRename,
    idTrackDelete,
    idTrackMute,
    idTrackSolo,
    idTrackToggleExpand,
    idTrackResetHeights,

    idPlayToggle = 4001,
    idPlayHome,
    idPlayLoop,
    idPlayMetro,
    idPlayFollow,
    idPlayClearLoop,

    idViewZoomIn = 5001,
    idViewZoomOut,
    idViewFitSong,
    idViewBottomToggle,
    idViewPianoRoll,
    idViewMixer,
    idViewScore,
    idViewRightToggle,
    idViewSounds,
    idViewAgent,

    idHelpShortcuts = 6001,
    idHelpAbout
};

bool hasExtension (const std::filesystem::path& p, std::initializer_list<const char*> exts)
{
    auto ext = juce::String::fromUTF8 (toUtf8 (p.extension()).c_str()).toLowerCase();
    for (const char* e : exts)
        if (ext == e)
            return true;
    return false;
}

bool textEditorHasFocus()
{
    if (auto* focused = juce::Component::getCurrentlyFocusedComponent())
        return dynamic_cast<juce::TextEditor*> (focused) != nullptr;
    return false;
}

} // namespace

void CachedMenuBar::paint (juce::Graphics& g)
{
    const double scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    const int pw = std::max (1, static_cast<int> (std::ceil (getWidth() * scale)));
    const int ph = std::max (1, static_cast<int> (std::ceil (getHeight() * scale)));
    if (dirty_ || ! cache_.isValid() || cache_.getWidth() != pw || cache_.getHeight() != ph
        || std::abs (cachedScale_ - scale) > 0.01)
    {
        if (cache_.getWidth() != pw || cache_.getHeight() != ph)
            cache_ = juce::Image (juce::Image::RGB, pw, ph, false);
        cachedScale_ = scale;
        dirty_ = false;
        juce::Graphics cg (cache_);
        cg.addTransform (juce::AffineTransform::scale (static_cast<float> (scale)));
        juce::MenuBarComponent::paint (cg);
    }
    g.drawImageAt (cache_, 0, 0);
}

void CachedMenuBar::mouseMove (const juce::MouseEvent& e)
{
    if (e.x != lastMouseX_)
    {
        lastMouseX_ = e.x;
        dirty_ = true;
    }
    juce::MenuBarComponent::mouseMove (e);
}

void CachedMenuBar::mouseExit (const juce::MouseEvent& e)
{
    lastMouseX_ = -1;
    dirty_ = true;
    juce::MenuBarComponent::mouseExit (e);
}

void CachedMenuBar::mouseDown (const juce::MouseEvent& e)
{
    dirty_ = true;
    juce::MenuBarComponent::mouseDown (e);
}

void CachedMenuBar::resized()
{
    dirty_ = true;
    juce::MenuBarComponent::resized();
}

MainComponent::MainComponent (AppContext& ctx)
    : ctx_ (ctx)
    , timeline_ (ctx)
    , topBar_ (ctx, timeline_)
    , overview_ (ctx, timeline_)
    , draftBar_ (ctx)
    , ruler_ (ctx, timeline_)
    , trackArea_ (ctx, timeline_)
    , bottomPanel_ (juce::String::fromUTF8 ("下方面板"))
    , rightPanel_ (juce::String::fromUTF8 ("右侧面板"))
    , statusBar_ (ctx)
    , settingsDialog_ (ctx)
    , exportAudioDialog_ (ctx)
    , exportScoreDialog_ (ctx)
    , addSoundDialog_ (ctx)
{
    setLookAndFeel (&lnf_);
    setOpaque (true);
    setWantsKeyboardFocus (true);
    addKeyListener (this);

    ctx_.onError = [this] (const std::string& msg)
    {
        showToast (juce::String::fromUTF8 (msg.c_str()), true);
        showHint (juce::String::fromUTF8 (msg.c_str()));
    };

    // Menu bar.
    menuBar_.setModel (this);
    menuBar_.setOpaque (true);
    addAndMakeVisible (menuBar_);

    // Top bar callbacks.
    topBar_.onStop = [this] { stopPlayback(); };
    topBar_.onTogglePlay = [this] { togglePlay(); };
    topBar_.onToggleLoop = [this] { toggleLoop(); };
    topBar_.onToggleMetronome = [this] { toggleMetronome(); };
    topBar_.onToggleScore = [this]
    {
        const bool sameActive = bottomOpen_ && bottomPanel_.activeTab() == "score";
        setBottomPanelOpen (! sameActive, "score");
    };
    topBar_.onToggleSound = [this]
    {
        const bool sameActive = rightOpen_ && rightPanel_.activeTab() == "sounds";
        setRightPanelOpen (! sameActive, "sounds");
    };
    topBar_.onToggleAgent = [this]
    {
        const bool sameActive = rightOpen_ && rightPanel_.activeTab() == "agent";
        setRightPanelOpen (! sameActive, "agent");
    };
    addAndMakeVisible (topBar_);

    addAndMakeVisible (overview_);

    // Draft bar.
    draftBar_.onSwitchDraft = [this] (bool show) { switchDraftView (show); };
    draftBar_.onAccept = [this] { acceptDraft(); };
    draftBar_.onDiscard = [this] { discardDraft(); };
    addChildComponent (draftBar_);

    // Ruler.
    ruler_.onSeek = [this] (Tick t)
    {
        ctx_.playback.seek (t);
        tickFrame (TimelineView::currentSeconds());
        overview_.repaint();
        ruler_.repaint();
        trackArea_.updatePlayhead (static_cast<double> (t), true);
    };
    ruler_.onLoopChanged = [this] (std::optional<std::pair<Tick, Tick>> range)
    {
        if (range)
            lastLoop_ = range;
        ctx_.playback.setLoop (range);
        showHint (range ? juce::String::fromUTF8 ("已设置循环区间") : juce::String::fromUTF8 ("已取消循环区间"));
        ruler_.repaint();
        trackArea_.repaint();
    };
    ruler_.onResumeFollow = [this]
    {
        timeline_.resumeFollow (ctx_.playback.positionTicks(), true);
        ruler_.refreshFollowState();
    };
    ruler_.onRenameMarker = [this] (const Marker& m) { renameMarkerPrompt (m); };
    addAndMakeVisible (ruler_);

    // Track area.
    trackArea_.onToggleMute = [this] (Id id, bool mute)
    {
        ctx_.run ("set_mix", { { "track", id }, { "mute", mute } });
    };
    trackArea_.onToggleSolo = [this] (Id id, bool solo)
    {
        ctx_.run ("set_mix", { { "track", id }, { "solo", solo } });
    };
    trackArea_.onCommitGain = [this] (Id id, float db)
    {
        ctx_.run ("set_mix", { { "track", id }, { "gain_db", static_cast<double> (std::clamp (db, -60.0f, 12.0f)) } });
    };
    trackArea_.onMoveTrack = [this] (Id id, int targetIdx)
    {
        ctx_.run ("move_track", { { "track", id }, { "index", targetIdx } });
    };
    trackArea_.onRenameTrack = [this] (Id id) { renameTrackPrompt (id); };
    trackArea_.onOpenPianoRoll = [this] (Id id, Tick)
    {
        ctx_.view.focusTrack = id;
        ctx_.view.selectedTracks = { id };
        setBottomPanelOpen (true, "piano_roll");
        showHint (juce::String::fromUTF8 ("已在卷帘面板中定位"));
    };
    trackArea_.onSelectionChanged = [this] { showHint (juce::String::fromUTF8 ("已选择轨道")); };
    trackArea_.onHint = [this] (const juce::String& h) { showHint (h); };
    addAndMakeVisible (trackArea_);

    // Empty state.
    emptyState_.onImportMidi = [this] { chooseMidiToImport (false); };
    emptyState_.onOpenProject = [this] { chooseFileToOpen(); };
    emptyState_.onNewProject = [this] { requestNewProject(); };
    addChildComponent (emptyState_);

    // Dockable bottom panel (piano roll, mixer, score).
    {
        auto pr = std::make_unique<PianoRoll> (ctx_, timeline_);
        pianoRoll_ = pr.get();
        pianoRoll_->setDialogOverlay (&dialog_);
        pianoRoll_->onHint = [this] (const juce::String& h) { showHint (h); };
        pianoRoll_->onNotify = [this] (const juce::String& msg, bool err) { showToast (msg, err); };
        bottomPanel_.addTab ("piano_roll", juce::String::fromUTF8 ("卷帘"), std::move (pr));

        auto mx = std::make_unique<MixerPanel> (ctx_);
        mixerPanel_ = mx.get();
        mixerPanel_->onHint = [this] (const juce::String& h) { showHint (h); };
        bottomPanel_.addTab ("mixer", juce::String::fromUTF8 ("混音"), std::move (mx));
    }
    auto score = std::make_unique<ScorePanel> (ctx_);
    scorePanel_ = score.get();
    scorePanel_->onOpenExportScore = [this] (const ScoreExport& opt) { openExportScoreDialog (opt); };
    scorePanel_->onNoteClicked = [this] (Id, Tick tick, const std::vector<Id>& noteIds)
    {
        ctx_.playback.seek (tick);
        tickFrame (TimelineView::currentSeconds());
        setBottomPanelOpen (true, "piano_roll");
        pianoRoll_->setSelectedNoteIds ({ noteIds.begin(), noteIds.end() });
        pianoRoll_->frameAroundTick (static_cast<double> (tick), 4.0);
        showHint (juce::String::fromUTF8 ("已在卷帘中选中 ")
                  + juce::String (static_cast<int> (noteIds.size()))
                  + juce::String::fromUTF8 (" 个音符"));
    };
    bottomPanel_.addTab ("score", juce::String::fromUTF8 ("乐谱"), std::move (score));
    bottomPanel_.onTabChanged = [this] (const std::string&)
    {
        updatePanelToggleStates();
        savePanelSettings();
    };
    bottomPanel_.onCloseRequested = [this] { setBottomPanelOpen (false); };
    addChildComponent (bottomPanel_);

    // Dockable right panel (sounds, agent).
    auto sounds = std::make_unique<SoundPanel> (ctx_);
    soundPanel_ = sounds.get();
    soundPanel_->onOpenAddSound = [this] (const std::vector<std::filesystem::path>& paths) { openAddSoundDialog (paths); };
    soundPanel_->onShowChoices = [this] (const juce::String& title, const juce::String& body,
                                         std::vector<AsyncDialogOverlay::Choice> choices)
    {
        dialog_.showChoices (title, body, std::move (choices));
    };
    soundPanel_->onShowTextInput = [this] (const juce::String& title, const juce::String& initial,
                                           std::function<void (const juce::String&)> onConfirm)
    {
        dialog_.showTextInput (title, initial, std::move (onConfirm));
    };
    soundPanel_->onNotify = [this] (const juce::String& msg, bool err) { showToast (msg, err); };
    rightPanel_.addTab ("sounds", juce::String::fromUTF8 ("音色"), std::move (sounds));

    auto agent = std::make_unique<AgentPanel> (ctx_);
    agentPanel_ = agent.get();
    agentPanel_->onSetAgentAccess = [this] (bool on)
    {
        if (onSetAgentAccess)
            onSetAgentAccess (on);
        else if (onSaveSettings)
            onSaveSettings();
    };
    agentPanel_->onGetConnectionCount = [this] { return onGetAgentConnections ? onGetAgentConnections() : 0; };
    agentPanel_->onGetPipeError = [this] { return onGetAgentPipeError ? onGetAgentPipeError() : std::string(); };
    agentPanel_->onSwitchDraftView = [this] (bool show) { switchDraftView (show); };
    agentPanel_->onJumpToHistory = [this] (const HistoryEntry& entry)
    {
        const auto p = entry.after ? entry.after : ctx_.shown();
        if (p && ! entry.tracks.empty())
        {
            const Id tid = entry.tracks.front();
            if (const auto tr = p->findTrack (tid))
            {
                ctx_.view.focusTrack = tid;
                ctx_.view.selectedTracks = { tid };
                if (! tr->notes.empty())
                    ctx_.playback.seek (tr->notes.front().start);
                timeline_.ensureTrackVisible (tid, *p);
                ctx_.sendChangeMessage();
                showHint (juce::String::fromUTF8 ("已跳到历史记录对应位置"));
            }
        }
    };
    agentPanel_->onDownloadPack = [this] (const SoundPack& pack)
    {
        setRightPanelOpen (true, "sounds");
        if (soundPanel_ != nullptr)
        {
            soundPanel_->focusPackById (pack.id);
            soundPanel_->triggerDownloadPack (pack);
        }
    };
    agentPanel_->onNotify = [this] (const juce::String& msg, bool err) { showToast (msg, err); };
    rightPanel_.addTab ("agent", juce::String::fromUTF8 ("Agent"), std::move (agent));
    rightPanel_.onTabChanged = [this] (const std::string&)
    {
        updatePanelToggleStates();
        savePanelSettings();
    };
    rightPanel_.onCloseRequested = [this] { setRightPanelOpen (false); };
    addChildComponent (rightPanel_);

    addAndMakeVisible (statusBar_);
    addAndMakeVisible (toast_);
    addChildComponent (dialog_);

    settingsDialog_.onNotify = [this] (const juce::String& msg, bool err) { showToast (msg, err); };
    settingsDialog_.onSaved = [this]
    {
        if (soundPanel_ != nullptr)
            soundPanel_->refreshAll();
        trackArea_.invalidateAllCaches();
        refreshAll (false);
    };
    addChildComponent (settingsDialog_);

    exportAudioDialog_.onNotify = [this] (const juce::String& msg, bool err) { showToast (msg, err); };
    addChildComponent (exportAudioDialog_);

    exportScoreDialog_.onNotify = [this] (const juce::String& msg, bool err) { showToast (msg, err); };
    addChildComponent (exportScoreDialog_);

    addSoundDialog_.onFinished = [this] (const juce::String& msg, bool err)
    {
        if (soundPanel_ != nullptr)
            soundPanel_->refreshAll();
        trackArea_.invalidateAllCaches();
        showToast (msg, err);
    };
    addChildComponent (addSoundDialog_);

    ctx_.addChangeListener (this);
    timeline_.onLayoutChanged = [this]
    {
        trackArea_.refreshLayout();
    };

    sessionToken_ = ctx_.session.addListener ([this] (const Change& ch) { onSessionChanged (ch); });

    ctx_.playback.onStopped = [this]
    {
        tickFrame (TimelineView::currentSeconds());
        topBar_.updateFrame (ctx_.playback.positionTicks(), true);
        statusBar_.refresh();
    };

    wireOpServices();
    loadPanelSettings();
    syncPlaybackProject();
    refreshAll (true);

    vblank_ = std::make_unique<juce::VBlankAttachment> (this, [this] { onVBlank(); });
}

MainComponent::~MainComponent()
{
    vblank_.reset();
    ctx_.session.removeListener (sessionToken_);
    ctx_.removeChangeListener (this);
    ctx_.onError = {};
    removeKeyListener (this);
    menuBar_.setModel (nullptr);
    setLookAndFeel (nullptr);
}

void MainComponent::wireOpServices()
{
    if (! ctx_.services.transport)
    {
        ctx_.services.transport = [this] (const Json& args) -> Json
        {
            const std::string action = args.value ("action", std::string ("toggle"));
            if (args.contains ("bar"))
            {
                if (const auto p = ctx_.shown())
                {
                    const TimeMap tm (*p);
                    const double rawBar = std::max (1.0, args["bar"].get<double>());
                    const int bar = static_cast<int> (std::floor (rawBar));
                    const double frac = rawBar - static_cast<double> (bar);
                    const auto sig = tm.timeSigAt (tm.barStart (bar));
                    const Tick t = tm.fromBarBeat (bar, 1.0 + frac * static_cast<double> (sig.num));
                    ctx_.playback.seek (t);
                }
            }
            if (action == "play")
            {
                ctx_.playback.play();
                timeline_.resumeFollow (ctx_.playback.positionTicks(), false);
            }
            else if (action == "stop")
            {
                ctx_.playback.stop();
            }
            else if (action == "toggle")
            {
                togglePlay();
            }
            tickFrame (TimelineView::currentSeconds());
            return { { "playing", ctx_.playback.playing() }, { "position_ticks", ctx_.playback.positionTicks() } };
        };
    }
}

void MainComponent::onVBlank()
{
    tickFrame (TimelineView::currentSeconds());
}

void MainComponent::tickFrame (double nowSeconds)
{
    const double pos = ctx_.playback.positionTicks();
    const bool playing = ctx_.playback.playing();
    const bool moved = pos != drawnPosition_ || playing != drawnPlaying_;
    // Playing music turns the pages; so does a jump while it stands still.
    const bool followChanged = timeline_.updateFollow (pos, nowSeconds, playing || moved);
    const bool glowActive = trackArea_.tickAnimations (nowSeconds);
    const bool toastActive = toast_.tick (nowSeconds);
    if (toast_.isVisible() != toast_.visibleToast())
        toast_.setVisible (toast_.visibleToast());

    // An agent can move the playhead or stop the music as well, so compare with what is on the screen.
    drawnPosition_ = pos;
    drawnPlaying_ = playing;

    if (playing || moved || followChanged || glowActive || toastActive)
    {
        topBar_.updateFrame (pos, false);
        overview_.updatePlayhead (pos);
        ruler_.updatePlayhead (pos);
        trackArea_.updatePlayhead (pos, followChanged);
        statusBar_.refresh();
    }
    else
    {
        statusBar_.refresh();
    }

    if (pianoRoll_ != nullptr)
        pianoRoll_->tickFrame (nowSeconds);
    if (mixerPanel_ != nullptr)
        mixerPanel_->updateMeters (nowSeconds);
}

void MainComponent::changeListenerCallback (juce::ChangeBroadcaster*)
{
    overview_.repaint();
    ruler_.refreshFollowState();
    ruler_.repaint();
    trackArea_.repaint();
}

void MainComponent::onSessionChanged (const Change& ch)
{
    if (ch.what == Change::What::Replaced)
    {
        ctx_.playback.stop();
        ctx_.playback.seek (0);
        ctx_.playback.setLoop (std::nullopt);
        lastLoop_.reset();
        ctx_.view.selectedTracks.clear();
        ctx_.view.focusTrack = 0;
        ctx_.view.showDraft = false;
        syncPlaybackProject();
        if (const auto p = ctx_.shown())
            timeline_.resetForProject (*p);
        refreshAll (true);
        showHint (juce::String::fromUTF8 ("已加载工程"));
    }
    else if (ch.what == Change::What::Document)
    {
        pruneSelection();
        syncPlaybackProject();
        if (ch.actor.kind == Actor::Kind::Agent && ! ch.tracks.empty())
            trackArea_.triggerAgentGlow (ch.tracks, TimelineView::currentSeconds());
        refreshAll (false);
        for (Id id : ch.tracks)
            trackArea_.invalidateTrackCache (id);
        if (ch.tracks.empty())
            trackArea_.invalidateAllCaches();
    }
    else if (ch.what == Change::What::Drafts)
    {
        if (! ch.actor.name.empty())
            draftBar_.setActorName (ch.actor.name);
        if (! ctx_.session.hasDraft())
            ctx_.view.showDraft = false;
        pruneSelection();
        syncPlaybackProject();
        refreshAll (true);
    }
    else if (ch.what == Change::What::Settings)
    {
        draftBar_.refreshState();
        statusBar_.refresh();
    }

    if (pianoRoll_ != nullptr)
        pianoRoll_->onSessionChanged (ch);
    if (mixerPanel_ != nullptr)
        mixerPanel_->onSessionChanged (ch);

    if (onTitleChanged)
        onTitleChanged();
}

void MainComponent::syncPlaybackProject()
{
    ctx_.show (ctx_.shown());
}

void MainComponent::pruneSelection()
{
    const auto p = ctx_.shown();
    if (! p)
    {
        ctx_.view.selectedTracks.clear();
        ctx_.view.focusTrack = 0;
        return;
    }
    std::erase_if (ctx_.view.selectedTracks, [&] (Id id) { return p->trackIndex (id) < 0; });
    if (ctx_.view.focusTrack != 0 && p->trackIndex (ctx_.view.focusTrack) < 0)
        ctx_.view.focusTrack = ctx_.view.selectedTracks.empty() ? 0 : ctx_.view.selectedTracks.front();
}

void MainComponent::refreshAll (bool invalidateCaches)
{
    const auto p = ctx_.shown();
    const bool empty = ! p || p->tracks.empty();
    const bool hasDraft = ctx_.session.hasDraft();

    draftBar_.setVisible (hasDraft);
    if (hasDraft)
        draftBar_.refreshState();

    emptyState_.setVisible (empty);
    trackArea_.setVisible (! empty);

    topBar_.refreshProjectMeta();
    overview_.invalidateCache();
    ruler_.refreshFollowState();
    ruler_.repaint();
    if (invalidateCaches)
        trackArea_.invalidateAllCaches();
    trackArea_.refreshLayout();
    statusBar_.refresh();
    updatePanelToggleStates();
    resized();
    repaint();
}

void MainComponent::updatePanelToggleStates()
{
    const bool scoreOpen = bottomOpen_ && bottomPanel_.activeTab() == "score";
    const bool soundOpen = rightOpen_ && rightPanel_.activeTab() == "sounds";
    const bool agentOpen = rightOpen_ && rightPanel_.activeTab() == "agent";
    topBar_.setPanelStates (scoreOpen, soundOpen, agentOpen);
}

void MainComponent::setBottomPanelOpen (bool open, const std::string& tab)
{
    bottomOpen_ = open;
    if (! tab.empty())
        bottomPanel_.setActiveTab (tab, false);
    bottomPanel_.setVisible (bottomOpen_);
    updatePanelToggleStates();
    savePanelSettings();
    resized();
    repaint();
}

void MainComponent::setRightPanelOpen (bool open, const std::string& tab)
{
    rightOpen_ = open;
    if (! tab.empty())
        rightPanel_.setActiveTab (tab, false);
    rightPanel_.setVisible (rightOpen_);
    updatePanelToggleStates();
    savePanelSettings();
    resized();
    repaint();
}

void MainComponent::loadPanelSettings()
{
    if (ctx_.app == nullptr)
        return;
    const auto& w = ctx_.app->settings.window;
    if (! w.is_object())
        return;
    bottomOpen_ = w.value ("bottomOpen", false);
    bottomHeight_ = std::clamp (w.value ("bottomHeight", 400), 120, 700);
    if (w.contains ("bottomTab") && w["bottomTab"].is_string())
        bottomPanel_.setActiveTab (w["bottomTab"].get<std::string>(), false);

    rightOpen_ = w.value ("rightOpen", false);
    rightWidth_ = std::clamp (w.value ("rightWidth", theme::size::sidePanel), 240, 620);
    if (w.contains ("rightTab") && w["rightTab"].is_string())
        rightPanel_.setActiveTab (w["rightTab"].get<std::string>(), false);

    bottomPanel_.setVisible (bottomOpen_);
    rightPanel_.setVisible (rightOpen_);
}

void MainComponent::savePanelSettings()
{
    if (ctx_.app == nullptr)
        return;
    auto& w = ctx_.app->settings.window;
    if (! w.is_object())
        w = Json::object();
    w["bottomOpen"] = bottomOpen_;
    w["bottomTab"] = bottomPanel_.activeTab();
    w["bottomHeight"] = bottomHeight_;
    w["rightOpen"] = rightOpen_;
    w["rightTab"] = rightPanel_.activeTab();
    w["rightWidth"] = rightWidth_;
}

void MainComponent::showHint (const juce::String& text)
{
    statusBar_.setHint (text);
}

void MainComponent::showToast (const juce::String& text, bool isError)
{
    toast_.showMessage (text, isError);
    toast_.setVisible (toast_.visibleToast());
    repaint();
}

void MainComponent::paint (juce::Graphics& g)
{
    if (bottomOpen_ || rightOpen_)
        g.fillAll (theme::col::window);

    if (bottomOpen_ && ! bottomSplitterBounds_.isEmpty())
    {
        g.setColour (splitDrag_ == SplitDrag::Bottom ? theme::col::accent : theme::col::splitter);
        g.fillRect (bottomSplitterBounds_);
        g.setColour (theme::col::line);
        g.fillRect (bottomSplitterBounds_.getX(), bottomSplitterBounds_.getY(),
                    bottomSplitterBounds_.getWidth(), 1);
    }

    if (rightOpen_ && ! rightSplitterBounds_.isEmpty())
    {
        g.setColour (splitDrag_ == SplitDrag::Right ? theme::col::accent : theme::col::splitter);
        g.fillRect (rightSplitterBounds_);
        g.setColour (theme::col::line);
        g.fillRect (rightSplitterBounds_.getX(), rightSplitterBounds_.getY(),
                    1, rightSplitterBounds_.getHeight());
    }
}

void MainComponent::resized()
{
    const int w = getWidth();
    const int h = getHeight();
    int y = 0;

    menuBar_.setBounds (0, y, w, theme::size::menuBar);
    y += theme::size::menuBar;

    topBar_.setBounds (0, y, w, theme::size::topBar);
    y += theme::size::topBar;

    overview_.setBounds (0, y, w, theme::size::overview);
    y += theme::size::overview;

    if (draftBar_.isVisible())
    {
        draftBar_.setBounds (0, y, w, theme::size::draftBar);
        y += theme::size::draftBar;
    }

    const int statusY = std::max (y, h - theme::size::statusBar);
    statusBar_.setBounds (0, statusY, w, theme::size::statusBar);

    const int bodyH = std::max (0, statusY - y);
    int mainW = w;

    rightSplitterBounds_ = {};
    if (rightOpen_)
    {
        const int rw = std::clamp (rightWidth_, 220, std::max (220, w - 420));
        const int sw = theme::size::splitter;
        mainW = std::max (220, w - rw - sw);
        rightSplitterBounds_ = { mainW, y, sw, bodyH };
        rightPanel_.setBounds (mainW + sw, y, rw, bodyH);
        rightPanel_.setVisible (true);
    }
    else
    {
        rightPanel_.setVisible (false);
    }

    ruler_.setBounds (0, y, mainW, theme::size::ruler);
    int trackY = y + theme::size::ruler;
    int trackH = std::max (0, statusY - trackY);

    bottomSplitterBounds_ = {};
    if (bottomOpen_)
    {
        const int bh = std::clamp (bottomHeight_, 110, std::max (110, trackH - 120));
        const int sh = theme::size::splitter;
        trackH = std::max (80, trackH - bh - sh);
        bottomSplitterBounds_ = { 0, trackY + trackH, mainW, sh };
        bottomPanel_.setBounds (0, trackY + trackH + sh, mainW, bh);
        bottomPanel_.setVisible (true);
    }
    else
    {
        bottomPanel_.setVisible (false);
    }

    trackArea_.setBounds (0, trackY, mainW, trackH);
    emptyState_.setBounds (0, trackY, mainW, trackH);

    toast_.setBounds (0, y, mainW, statusY - y);
    toast_.setVisible (toast_.visibleToast());
    dialog_.setBounds (getLocalBounds());
    settingsDialog_.setBounds (getLocalBounds());
    exportAudioDialog_.setBounds (getLocalBounds());
    exportScoreDialog_.setBounds (getLocalBounds());
    addSoundDialog_.setBounds (getLocalBounds());
}

void MainComponent::mouseMove (const juce::MouseEvent& e)
{
    if (bottomOpen_ && bottomSplitterBounds_.contains (e.getPosition()))
        setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
    else if (rightOpen_ && rightSplitterBounds_.contains (e.getPosition()))
        setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
    else
        setMouseCursor (juce::MouseCursor::NormalCursor);
}

void MainComponent::mouseDown (const juce::MouseEvent& e)
{
    if (bottomOpen_ && bottomSplitterBounds_.contains (e.getPosition()))
    {
        splitDrag_ = SplitDrag::Bottom;
        splitStartPos_ = e.y;
        splitStartSize_ = bottomHeight_;
    }
    else if (rightOpen_ && rightSplitterBounds_.contains (e.getPosition()))
    {
        splitDrag_ = SplitDrag::Right;
        splitStartPos_ = e.x;
        splitStartSize_ = rightWidth_;
    }
}

void MainComponent::mouseDrag (const juce::MouseEvent& e)
{
    if (splitDrag_ == SplitDrag::Bottom)
    {
        bottomHeight_ = std::clamp (splitStartSize_ + (splitStartPos_ - e.y), 110, 700);
        resized();
        repaint();
    }
    else if (splitDrag_ == SplitDrag::Right)
    {
        rightWidth_ = std::clamp (splitStartSize_ + (splitStartPos_ - e.x), 220, 660);
        resized();
        repaint();
    }
}

void MainComponent::mouseUp (const juce::MouseEvent&)
{
    if (splitDrag_ != SplitDrag::None)
    {
        splitDrag_ = SplitDrag::None;
        savePanelSettings();
        repaint();
    }
}

// ---------------------------------------------------------------- transport & editing
void MainComponent::togglePlay()
{
    if (ctx_.playback.playing())
    {
        ctx_.playback.stop();
        showHint (juce::String::fromUTF8 ("已停止"));
    }
    else
    {
        ctx_.playback.play();
        timeline_.resumeFollow (ctx_.playback.positionTicks(), true);
        showHint (juce::String::fromUTF8 ("正在播放"));
    }
    tickFrame (TimelineView::currentSeconds());
    topBar_.updateFrame (ctx_.playback.positionTicks(), true);
    ruler_.refreshFollowState();
}

void MainComponent::stopPlayback()
{
    ctx_.playback.stop();
    showHint (juce::String::fromUTF8 ("已停止"));
    topBar_.updateFrame (ctx_.playback.positionTicks(), true);
    trackArea_.updatePlayhead (ctx_.playback.positionTicks(), true);
}

void MainComponent::toggleLoop()
{
    if (ctx_.playback.loop().has_value())
    {
        lastLoop_ = ctx_.playback.loop();
        ctx_.playback.setLoop (std::nullopt);
        showHint (juce::String::fromUTF8 ("循环已关闭"));
    }
    else
    {
        if (! lastLoop_)
        {
            if (const auto p = ctx_.shown())
            {
                const TimeMap tm (*p);
                const int bar = tm.barAt (static_cast<Tick> (std::max (0.0, ctx_.playback.positionTicks())));
                lastLoop_ = std::make_pair (tm.barStart (bar), tm.barStart (bar + 4));
            }
        }
        if (lastLoop_)
            ctx_.playback.setLoop (lastLoop_);
        showHint (juce::String::fromUTF8 ("循环已开启"));
    }
    topBar_.updateFrame (ctx_.playback.positionTicks(), true);
    ruler_.repaint();
    trackArea_.repaint();
}

void MainComponent::toggleMetronome()
{
    const bool next = ! ctx_.playback.metronome();
    ctx_.playback.setMetronome (next);
    showHint (next ? juce::String::fromUTF8 ("节拍器已开启") : juce::String::fromUTF8 ("节拍器已关闭"));
    topBar_.updateFrame (ctx_.playback.positionTicks(), true);
}

void MainComponent::toggleMuteSelected()
{
    const auto p = ctx_.shown();
    if (! p || ctx_.view.selectedTracks.empty())
        return;

    if (ctx_.view.selectedTracks.size() == 1)
    {
        const Id id = ctx_.view.selectedTracks.front();
        if (const auto tr = p->findTrack (id))
            ctx_.run ("set_mix", { { "track", id }, { "mute", ! tr->mix.mute } });
        return;
    }

    bool allMuted = true;
    for (Id id : ctx_.view.selectedTracks)
        if (const auto tr = p->findTrack (id); tr && ! tr->mix.mute)
            allMuted = false;

    Json steps = Json::array();
    for (Id id : ctx_.view.selectedTracks)
        steps.push_back ({ { "op", "set_mix" }, { "args", { { "track", id }, { "mute", ! allMuted } } } });
    ctx_.run ("batch", { { "label", allMuted ? "取消静音" : "静音所选轨" }, { "steps", std::move (steps) } });
}

void MainComponent::toggleSoloSelected()
{
    const auto p = ctx_.shown();
    if (! p || ctx_.view.selectedTracks.empty())
        return;

    if (ctx_.view.selectedTracks.size() == 1)
    {
        const Id id = ctx_.view.selectedTracks.front();
        if (const auto tr = p->findTrack (id))
            ctx_.run ("set_mix", { { "track", id }, { "solo", ! tr->mix.solo } });
        return;
    }

    bool allSolo = true;
    for (Id id : ctx_.view.selectedTracks)
        if (const auto tr = p->findTrack (id); tr && ! tr->mix.solo)
            allSolo = false;

    Json steps = Json::array();
    for (Id id : ctx_.view.selectedTracks)
        steps.push_back ({ { "op", "set_mix" }, { "args", { { "track", id }, { "solo", ! allSolo } } } });
    ctx_.run ("batch", { { "label", allSolo ? "取消独奏" : "独奏所选轨" }, { "steps", std::move (steps) } });
}

void MainComponent::deleteSelectedTracks()
{
    if (ctx_.view.selectedTracks.empty())
        return;

    if (ctx_.view.selectedTracks.size() == 1)
    {
        ctx_.run ("remove_track", { { "track", ctx_.view.selectedTracks.front() } });
        return;
    }

    Json steps = Json::array();
    for (Id id : ctx_.view.selectedTracks)
        steps.push_back ({ { "op", "remove_track" }, { "args", { { "track", id } } } });
    ctx_.run ("batch", { { "label", "删除所选轨道" }, { "steps", std::move (steps) } });
}

void MainComponent::renameTrackPrompt (Id trackId)
{
    const auto p = ctx_.shown();
    if (! p)
        return;
    const auto tr = p->findTrack (trackId);
    if (! tr)
        return;
    dialog_.showTextInput (juce::String::fromUTF8 ("重命名轨道"),
                           juce::String::fromUTF8 (tr->name.c_str()),
                           [this, trackId] (const juce::String& name)
                           {
                               ctx_.run ("update_track", { { "track", trackId }, { "name", name.toStdString() } });
                           });
}

void MainComponent::renameMarkerPrompt (const Marker& marker)
{
    const auto p = ctx_.shown();
    if (! p)
        return;
    const TimeMap tm (*p);
    const auto bb = tm.toBarBeat (marker.tick);
    dialog_.showTextInput (juce::String::fromUTF8 ("重命名标记"),
                           juce::String::fromUTF8 (marker.text.c_str()),
                           [this, markerId = marker.id, bb] (const juce::String& text)
                           {
                               Json steps = Json::array ({
                                   { { "op", "remove_marker" }, { "args", { { "marker", markerId } } } },
                                   { { "op", "add_marker" }, { "args", { { "bar", bb.bar }, { "beat", bb.beat }, { "text", text.toStdString() } } } }
                               });
                               ctx_.run ("batch", { { "label", "重命名标记" }, { "steps", std::move (steps) } });
                           });
}

void MainComponent::addNewTrack()
{
    const auto p = ctx_.shown();
    const int n = p ? static_cast<int> (p->tracks.size()) + 1 : 1;
    const std::string name = "轨道 " + std::to_string (n);
    const auto res = ctx_.run ("add_track", { { "name", name } });
    if (res.value ("ok", false) && res.contains ("track_id"))
    {
        const Id newId = res["track_id"].get<Id>();
        ctx_.view.selectedTracks = { newId };
        ctx_.view.focusTrack = newId;
        repaint();
    }
}

// ---------------------------------------------------------------- shortcuts
bool MainComponent::keyPressed (const juce::KeyPress& key, juce::Component*)
{
    if (dialog_.isOpen() || settingsDialog_.isOpen() || exportAudioDialog_.isOpen()
        || exportScoreDialog_.isOpen() || addSoundDialog_.isOpen())
        return false;
    return dispatchShortcut (key);
}

bool MainComponent::dispatchShortcut (const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    const bool ctrl = mods.isCommandDown() || mods.isCtrlDown();
    const bool shift = mods.isShiftDown();
    const int code = key.getKeyCode();

    if (ctrl)
    {
        if (code == 'Z' || code == 'z')
        {
            if (shift)
                ctx_.run ("redo");
            else
                ctx_.run ("undo");
            return true;
        }
        if (code == 'Y' || code == 'y')
        {
            ctx_.run ("redo");
            return true;
        }
        if (code == 'N' || code == 'n')
        {
            requestNewProject();
            return true;
        }
        if (code == 'O' || code == 'o')
        {
            chooseFileToOpen();
            return true;
        }
        if (code == 'S' || code == 's')
        {
            if (shift)
                requestSaveAs();
            else
                requestSave();
            return true;
        }
        if (code == 'I' || code == 'i')
        {
            chooseMidiToImport (false);
            return true;
        }
        if (code == 'E' || code == 'e')
        {
            chooseMidiToExport();
            return true;
        }
        return false;
    }

    // Single-key shortcuts never hijack typing inside editable text boxes.
    if (textEditorHasFocus())
        return false;

    if (code == juce::KeyPress::spaceKey)
    {
        togglePlay();
        return true;
    }
    if (code == juce::KeyPress::homeKey)
    {
        ctx_.playback.seek (0);
        timeline_.resumeFollow (0.0, false);
        tickFrame (TimelineView::currentSeconds());
        overview_.repaint();
        ruler_.repaint();
        trackArea_.updatePlayhead (0.0, true);
        showHint (juce::String::fromUTF8 ("已回到开头"));
        return true;
    }
    if (code == 'L' || code == 'l')
    {
        toggleLoop();
        return true;
    }
    if (code == 'K' || code == 'k')
    {
        toggleMetronome();
        return true;
    }
    if (code == 'M' || code == 'm')
    {
        toggleMuteSelected();
        return true;
    }
    if (code == 'S' || code == 's')
    {
        toggleSoloSelected();
        return true;
    }
    if (code == juce::KeyPress::F2Key)
    {
        const Id target = ctx_.view.focusTrack != 0
            ? ctx_.view.focusTrack
            : (ctx_.view.selectedTracks.empty() ? 0 : ctx_.view.selectedTracks.front());
        if (target != 0)
            renameTrackPrompt (target);
        return true;
    }
    if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey)
    {
        deleteSelectedTracks();
        return true;
    }

    return false;
}

// ---------------------------------------------------------------- drafts
void MainComponent::switchDraftView (bool showDraft)
{
    ctx_.view.showDraft = showDraft && ctx_.session.hasDraft();
    pruneSelection();
    syncPlaybackProject();
    refreshAll (true);
    showHint (ctx_.view.showDraft ? juce::String::fromUTF8 ("正在预览草稿")
                                  : juce::String::fromUTF8 ("正在查看原版"));
}

void MainComponent::acceptDraft()
{
    if (! ctx_.session.hasDraft())
        return;
    const auto conflicts = ctx_.session.draftConflicts();
    if (conflicts.empty())
    {
        const auto res = ctx_.run ("accept_draft");
        if (res.value ("ok", false))
            showToast (juce::String::fromUTF8 ("已采用草稿修改"));
        return;
    }

    setRightPanelOpen (true, "agent");
    if (agentPanel_ != nullptr)
        agentPanel_->scrollToDraftSection();
    showToast (juce::String::fromUTF8 ("草稿存在冲突，请在右侧 Agent 面板逐条选择保留版本"), true);
}

void MainComponent::discardDraft()
{
    if (! ctx_.session.hasDraft())
        return;
    const auto res = ctx_.run ("discard_draft");
    if (res.value ("ok", false))
        showToast (juce::String::fromUTF8 ("已放弃草稿"));
}

// ---------------------------------------------------------------- file operations
void MainComponent::confirmUnsaved (const juce::String& actionDesc, std::function<void()> proceed)
{
    if (! ctx_.session.dirty())
    {
        if (proceed)
            proceed();
        return;
    }
    showUnsavedChangesDialog (
        dialog_,
        actionDesc,
        [this, proceed] { requestSave (proceed); },
        proceed);
}

void MainComponent::requestNewProject()
{
    confirmUnsaved (juce::String::fromUTF8 ("新建工程"), [this]
    {
        topBar_.setFallbackTitle ({});
        ctx_.run ("new_project");
        showToast (juce::String::fromUTF8 ("已新建空白工程"));
    });
}

void MainComponent::requestOpenProject (const std::filesystem::path& path)
{
    confirmUnsaved (juce::String::fromUTF8 ("打开其他工程"), [this, path]
    {
        topBar_.setFallbackTitle (juce::String::fromUTF8 (toUtf8 (path.stem()).c_str()));
        const auto res = ctx_.run ("open_project", { { "path", toUtf8 (path) } });
        if (res.value ("ok", false))
        {
            if (ctx_.app != nullptr)
            {
                auto& rec = ctx_.app->settings.recentFiles;
                std::erase (rec, path);
                rec.insert (rec.begin(), path);
                if (rec.size() > 12)
                    rec.resize (12);
                if (onSaveSettings)
                    onSaveSettings();
            }
            showToast (juce::String::fromUTF8 ("已打开工程"));
        }
    });
}

void MainComponent::requestImportMidi (const std::filesystem::path& path, bool append)
{
    auto exec = [this, path, append]
    {
        const auto res = ctx_.run ("import_midi", { { "path", toUtf8 (path) }, { "mode", append ? "append" : "new" } });
        if (res.value ("ok", false))
        {
            if (! append)
            {
                topBar_.setFallbackTitle (juce::String::fromUTF8 (toUtf8 (path.stem()).c_str()));
                topBar_.refreshProjectMeta();
            }
            showToast (append ? juce::String::fromUTF8 ("已追加导入 MIDI 轨道")
                              : juce::String::fromUTF8 ("已导入 MIDI"));
        }
    };
    if (append)
        exec();
    else
        confirmUnsaved (juce::String::fromUTF8 ("导入新 MIDI"), exec);
}

void MainComponent::openFileDirect (const std::filesystem::path& path)
{
    if (hasExtension (path, { ".mid", ".midi" }))
        requestImportMidi (path, false);
    else if (hasExtension (path, { ".barline" }))
        requestOpenProject (path);
    else
        showToast (juce::String::fromUTF8 ("不支持的文件格式"), true);
}

void MainComponent::requestSave (std::function<void()> onSaved)
{
    if (ctx_.currentFile.empty())
    {
        requestSaveAs (std::move (onSaved));
        return;
    }
    const auto res = ctx_.run ("save_project");
    if (res.value ("ok", false))
    {
        statusBar_.refresh();
        if (onTitleChanged)
            onTitleChanged();
        showToast (juce::String::fromUTF8 ("工程已保存"));
        if (onSaved)
            onSaved();
    }
}

void MainComponent::requestSaveAs (std::function<void()> onSaved)
{
    if (onFileDialogOverride)
    {
        onFileDialogOverride ("save_as");
        return;
    }
    activeChooser_ = std::make_unique<juce::FileChooser> (
        juce::String::fromUTF8 ("另存为工程"), juce::File(), "*.barline");
    activeChooser_->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting,
                                 [this, onSaved] (const juce::FileChooser& fc)
                                 {
                                     const auto f = fc.getResult();
                                     if (f == juce::File())
                                         return;
                                     auto path = fromUtf8 (f.getFullPathName().toStdString());
                                     if (! hasExtension (path, { ".barline" }))
                                         path += ".barline";
                                     const auto res = ctx_.run ("save_project", { { "path", toUtf8 (path) }, { "overwrite", true } });
                                     if (res.value ("ok", false))
                                     {
                                         if (ctx_.app != nullptr)
                                         {
                                             auto& rec = ctx_.app->settings.recentFiles;
                                             std::erase (rec, path);
                                             rec.insert (rec.begin(), path);
                                             if (rec.size() > 12)
                                                 rec.resize (12);
                                             if (onSaveSettings)
                                                 onSaveSettings();
                                         }
                                         statusBar_.refresh();
                                         if (onTitleChanged)
                                             onTitleChanged();
                                         showToast (juce::String::fromUTF8 ("工程已保存"));
                                         if (onSaved)
                                             onSaved();
                                     }
                                 });
}

void MainComponent::requestCloseWithPrompt (std::function<void()> onConfirmedClose)
{
    confirmUnsaved (juce::String::fromUTF8 ("退出程序"), std::move (onConfirmedClose));
}

void MainComponent::chooseFileToOpen()
{
    if (onFileDialogOverride)
    {
        onFileDialogOverride ("open");
        return;
    }
    activeChooser_ = std::make_unique<juce::FileChooser> (
        juce::String::fromUTF8 ("打开工程或 MIDI"), juce::File(), "*.barline;*.mid;*.midi");
    activeChooser_->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                 [this] (const juce::FileChooser& fc)
                                 {
                                     const auto f = fc.getResult();
                                     if (f == juce::File())
                                         return;
                                     openFileDirect (fromUtf8 (f.getFullPathName().toStdString()));
                                 });
}

void MainComponent::chooseMidiToImport (bool append)
{
    if (onFileDialogOverride)
    {
        onFileDialogOverride (append ? "append_midi" : "import_midi");
        return;
    }
    activeChooser_ = std::make_unique<juce::FileChooser> (
        juce::String::fromUTF8 (append ? "追加导入 MIDI" : "导入 MIDI"), juce::File(), "*.mid;*.midi");
    activeChooser_->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                 [this, append] (const juce::FileChooser& fc)
                                 {
                                     const auto f = fc.getResult();
                                     if (f == juce::File())
                                         return;
                                     requestImportMidi (fromUtf8 (f.getFullPathName().toStdString()), append);
                                 });
}

void MainComponent::chooseMidiToExport()
{
    if (onFileDialogOverride)
    {
        onFileDialogOverride ("export_midi");
        return;
    }
    activeChooser_ = std::make_unique<juce::FileChooser> (
        juce::String::fromUTF8 ("导出 MIDI"), juce::File(), "*.mid");
    activeChooser_->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting,
                                 [this] (const juce::FileChooser& fc)
                                 {
                                     const auto f = fc.getResult();
                                     if (f == juce::File())
                                         return;
                                     auto path = fromUtf8 (f.getFullPathName().toStdString());
                                     if (! hasExtension (path, { ".mid", ".midi" }))
                                         path += ".mid";
                                     const auto res = ctx_.run ("export_midi", { { "path", toUtf8 (path) }, { "overwrite", true } });
                                     if (res.value ("ok", false))
                                         showToast (juce::String::fromUTF8 ("已导出 MIDI"));
                                 });
}

void MainComponent::openSettingsDialog()
{
    settingsDialog_.open (onGetAudioDeviceManager ? onGetAudioDeviceManager() : nullptr);
}

void MainComponent::openExportAudioDialog()
{
    exportAudioDialog_.open();
}

void MainComponent::openExportScoreDialog (const ScoreExport& initialOptions)
{
    exportScoreDialog_.open (initialOptions);
}

void MainComponent::openAddSoundDialog (const std::vector<std::filesystem::path>& initialPaths)
{
    addSoundDialog_.openWithPaths (initialPaths);
}

void MainComponent::addDownloadSuggestion (const DownloadSuggestion& suggestion)
{
    setRightPanelOpen (true, "agent");
    if (agentPanel_ != nullptr)
        agentPanel_->addSuggestion (suggestion);
    showToast (juce::String::fromUTF8 ("Agent 建议下载音源：") + juce::String::fromUTF8 (suggestion.query.c_str()));
}

void MainComponent::openPanelTabs (const std::vector<std::string>& tabIds)
{
    for (const auto& id : tabIds)
    {
        if (id == "piano_roll" || id == "mixer" || id == "score")
            setBottomPanelOpen (true, id);
        else if (id == "sounds" || id == "agent")
            setRightPanelOpen (true, id);
    }
}

void MainComponent::handleDroppedSoundFile (const std::filesystem::path& path)
{
    if (ctx_.app != nullptr)
    {
        openAddSoundDialog ({ path });
        return;
    }
    if (onAddSoundFile)
    {
        onAddSoundFile (path); // reports the result itself: recognising pitches takes a moment
        return;
    }
    showToast (juce::String::fromUTF8 ("音色库尚未接入，暂不支持导入该文件"), true);
}

// ---------------------------------------------------------------- drag & drop
bool MainComponent::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (const auto& f : files)
    {
        const auto path = fromUtf8 (f.toStdString());
        if (hasExtension (path, { ".mid", ".midi", ".barline", ".sf2", ".sf3", ".sfz", ".wav", ".flac" }))
            return true;
    }
    return false;
}

void MainComponent::filesDropped (const juce::StringArray& files, int, int)
{
    std::vector<std::filesystem::path> soundFiles;
    for (const auto& f : files)
    {
        const auto path = fromUtf8 (f.toStdString());
        if (hasExtension (path, { ".mid", ".midi", ".barline" }))
        {
            openFileDirect (path);
            return;
        }
        if (hasExtension (path, { ".sf2", ".sf3", ".sfz", ".wav", ".flac" }))
            soundFiles.push_back (path);
    }
    if (! soundFiles.empty())
    {
        if (ctx_.app != nullptr)
            openAddSoundDialog (soundFiles);
        else
            handleDroppedSoundFile (soundFiles.front());
    }
}

// ---------------------------------------------------------------- menus
juce::StringArray MainComponent::getMenuBarNames()
{
    return {
        juce::String::fromUTF8 ("文件"),
        juce::String::fromUTF8 ("编辑"),
        juce::String::fromUTF8 ("轨道"),
        juce::String::fromUTF8 ("播放"),
        juce::String::fromUTF8 ("视图"),
        juce::String::fromUTF8 ("帮助")
    };
}

juce::PopupMenu MainComponent::getMenuForIndex (int topLevelMenuIndex, const juce::String&)
{
    juce::PopupMenu menu;
    const bool hasSelection = ! ctx_.view.selectedTracks.empty();
    const bool hasDraft = ctx_.session.hasDraft();

    switch (topLevelMenuIndex)
    {
        case 0: // 文件
            menu.addItem (idFileNew, juce::String::fromUTF8 ("新建工程\tCtrl+N"));
            menu.addItem (idFileOpen, juce::String::fromUTF8 ("打开工程…\tCtrl+O"));
            if (ctx_.app != nullptr && ! ctx_.app->settings.recentFiles.empty())
            {
                juce::PopupMenu recent;
                const auto& list = ctx_.app->settings.recentFiles;
                for (std::size_t i = 0; i < list.size() && i < 12; ++i)
                    recent.addItem (idFileRecentBase + static_cast<int> (i),
                                    juce::String::fromUTF8 (toUtf8 (list[i].filename()).c_str()));
                menu.addSubMenu (juce::String::fromUTF8 ("打开最近"), recent);
            }
            menu.addSeparator();
            menu.addItem (idFileSave, juce::String::fromUTF8 ("保存\tCtrl+S"));
            menu.addItem (idFileSaveAs, juce::String::fromUTF8 ("另存为…\tCtrl+Shift+S"));
            menu.addSeparator();
            menu.addItem (idFileImportMidi, juce::String::fromUTF8 ("导入 MIDI…\tCtrl+I"));
            menu.addItem (idFileAppendMidi, juce::String::fromUTF8 ("追加导入 MIDI…"));
            menu.addItem (idFileExportMidi, juce::String::fromUTF8 ("导出 MIDI…\tCtrl+E"));
            menu.addItem (idFileExportAudio, juce::String::fromUTF8 ("导出音频…"));
            menu.addItem (idFileExportScore, juce::String::fromUTF8 ("导出乐谱…"));
            menu.addSeparator();
            menu.addItem (idFileSettings, juce::String::fromUTF8 ("设置…"));
            menu.addSeparator();
            menu.addItem (idFileQuit, juce::String::fromUTF8 ("退出"));
            break;

        case 1: // 编辑
            menu.addItem (idEditUndo, juce::String::fromUTF8 ("撤销\tCtrl+Z"), ctx_.session.canUndo());
            menu.addItem (idEditRedo, juce::String::fromUTF8 ("重做\tCtrl+Y"), ctx_.session.canRedo());
            menu.addSeparator();
            menu.addItem (idEditToggleDraftView, juce::String::fromUTF8 ("预览草稿"), hasDraft, ctx_.view.showDraft);
            menu.addItem (idEditAcceptDraft, juce::String::fromUTF8 ("采用草稿"), hasDraft);
            menu.addItem (idEditDiscardDraft, juce::String::fromUTF8 ("放弃草稿"), hasDraft);
            break;

        case 2: // 轨道
            menu.addItem (idTrackAdd, juce::String::fromUTF8 ("新建轨道"));
            menu.addItem (idTrackRename, juce::String::fromUTF8 ("重命名所选轨\tF2"), hasSelection);
            menu.addItem (idTrackDelete, juce::String::fromUTF8 ("删除所选轨\tDelete"), hasSelection);
            menu.addSeparator();
            menu.addItem (idTrackMute, juce::String::fromUTF8 ("静音 / 取消静音\tM"), hasSelection);
            menu.addItem (idTrackSolo, juce::String::fromUTF8 ("独奏 / 取消独奏\tS"), hasSelection);
            menu.addSeparator();
            menu.addItem (idTrackToggleExpand, juce::String::fromUTF8 ("展开 / 收起所选轨"), hasSelection);
            menu.addItem (idTrackResetHeights, juce::String::fromUTF8 ("全部恢复默认高度"));
            break;

        case 3: // 播放
            menu.addItem (idPlayToggle, juce::String::fromUTF8 (ctx_.playback.playing() ? "停止\tSpace" : "播放\tSpace"));
            menu.addItem (idPlayHome, juce::String::fromUTF8 ("回到开头\tHome"));
            menu.addSeparator();
            menu.addItem (idPlayLoop, juce::String::fromUTF8 ("循环\tL"), true, ctx_.playback.loop().has_value());
            menu.addItem (idPlayMetro, juce::String::fromUTF8 ("节拍器\tK"), true, ctx_.playback.metronome());
            menu.addItem (idPlayFollow, juce::String::fromUTF8 ("跟随播放头"), true, timeline_.followPlayhead());
            menu.addItem (idPlayClearLoop, juce::String::fromUTF8 ("取消循环区间"), ctx_.playback.loop().has_value());
            break;

        case 4: // 视图
            menu.addItem (idViewZoomIn, juce::String::fromUTF8 ("横向放大\tCtrl+滚轮"));
            menu.addItem (idViewZoomOut, juce::String::fromUTF8 ("横向缩小\tCtrl+滚轮"));
            menu.addItem (idViewFitSong, juce::String::fromUTF8 ("适应全曲"));
            menu.addSeparator();
            menu.addItem (idViewBottomToggle, juce::String::fromUTF8 ("下方面板"), true, bottomOpen_);
            menu.addItem (idViewPianoRoll, juce::String::fromUTF8 ("卷帘"), true, bottomOpen_ && bottomPanel_.activeTab() == "piano_roll");
            menu.addItem (idViewMixer, juce::String::fromUTF8 ("混音"), true, bottomOpen_ && bottomPanel_.activeTab() == "mixer");
            menu.addItem (idViewScore, juce::String::fromUTF8 ("乐谱"), true, bottomOpen_ && bottomPanel_.activeTab() == "score");
            menu.addSeparator();
            menu.addItem (idViewRightToggle, juce::String::fromUTF8 ("右侧面板"), true, rightOpen_);
            menu.addItem (idViewSounds, juce::String::fromUTF8 ("音色"), true, rightOpen_ && rightPanel_.activeTab() == "sounds");
            menu.addItem (idViewAgent, juce::String::fromUTF8 ("Agent"), true, rightOpen_ && rightPanel_.activeTab() == "agent");
            break;

        case 5: // 帮助
            menu.addItem (idHelpShortcuts, juce::String::fromUTF8 ("快捷键一览"));
            menu.addItem (idHelpAbout, juce::String::fromUTF8 ("关于 Barline"));
            break;

        default:
            break;
    }

    return menu;
}

void MainComponent::menuItemSelected (int menuItemID, int)
{
    menuBar_.invalidate();
    if (menuItemID >= idFileRecentBase && menuItemID < idFileRecentBase + 12)
    {
        if (ctx_.app != nullptr)
        {
            const auto idx = static_cast<std::size_t> (menuItemID - idFileRecentBase);
            if (idx < ctx_.app->settings.recentFiles.size())
                openFileDirect (ctx_.app->settings.recentFiles[idx]);
        }
        return;
    }

    switch (menuItemID)
    {
        case idFileNew: requestNewProject(); break;
        case idFileOpen: chooseFileToOpen(); break;
        case idFileSave: requestSave(); break;
        case idFileSaveAs: requestSaveAs(); break;
        case idFileImportMidi: chooseMidiToImport (false); break;
        case idFileAppendMidi: chooseMidiToImport (true); break;
        case idFileExportMidi: chooseMidiToExport(); break;
        case idFileExportAudio: openExportAudioDialog(); break;
        case idFileExportScore:
            openExportScoreDialog (scorePanel_ != nullptr ? scorePanel_->currentExportOptions() : ScoreExport {});
            break;
        case idFileSettings: openSettingsDialog(); break;
        case idFileQuit:
            if (onQuitRequested)
                onQuitRequested();
            break;

        case idEditUndo: ctx_.run ("undo"); break;
        case idEditRedo: ctx_.run ("redo"); break;
        case idEditToggleDraftView: switchDraftView (! ctx_.view.showDraft); break;
        case idEditAcceptDraft: acceptDraft(); break;
        case idEditDiscardDraft: discardDraft(); break;

        case idTrackAdd: addNewTrack(); break;
        case idTrackRename:
            if (ctx_.view.focusTrack != 0)
                renameTrackPrompt (ctx_.view.focusTrack);
            break;
        case idTrackDelete: deleteSelectedTracks(); break;
        case idTrackMute: toggleMuteSelected(); break;
        case idTrackSolo: toggleSoloSelected(); break;
        case idTrackToggleExpand:
            if (const auto p = ctx_.shown())
                if (const auto tr = p->findTrack (ctx_.view.focusTrack))
                {
                    timeline_.toggleTrackExpanded (*tr, 160);
                    trackArea_.refreshLayout();
                }
            break;
        case idTrackResetHeights:
            timeline_.clearHeightOverrides();
            trackArea_.refreshLayout();
            break;

        case idPlayToggle: togglePlay(); break;
        case idPlayHome: dispatchShortcut (juce::KeyPress (juce::KeyPress::homeKey)); break;
        case idPlayLoop: toggleLoop(); break;
        case idPlayMetro: toggleMetronome(); break;
        case idPlayFollow:
            timeline_.resumeFollow (ctx_.playback.positionTicks(), true);
            ruler_.refreshFollowState();
            break;
        case idPlayClearLoop:
            ctx_.playback.setLoop (std::nullopt);
            ruler_.repaint();
            trackArea_.repaint();
            break;

        case idViewZoomIn: timeline_.zoomAt (timeline_.viewportWidth() * 0.5, 1.35); break;
        case idViewZoomOut: timeline_.zoomAt (timeline_.viewportWidth() * 0.5, 1.0 / 1.35); break;
        case idViewFitSong:
            if (const auto p = ctx_.shown())
                timeline_.fitToProject (*p);
            break;
        case idViewBottomToggle: setBottomPanelOpen (! bottomOpen_); break;
        case idViewPianoRoll: setBottomPanelOpen (true, "piano_roll"); break;
        case idViewMixer: setBottomPanelOpen (true, "mixer"); break;
        case idViewScore: setBottomPanelOpen (true, "score"); break;
        case idViewRightToggle: setRightPanelOpen (! rightOpen_); break;
        case idViewSounds: setRightPanelOpen (true, "sounds"); break;
        case idViewAgent: setRightPanelOpen (true, "agent"); break;

        case idHelpShortcuts: showShortcutHelp(); break;
        case idHelpAbout: showAboutDialog(); break;
        default: break;
    }
}

void MainComponent::showShortcutHelp()
{
    dialog_.showChoices (
        juce::String::fromUTF8 ("快捷键一览"),
        juce::String::fromUTF8 (
            "空格：播放 / 停止   Home：回到开头   L / K：循环 / 节拍器\n"
            "M / S：静音 / 独奏   F2 / Delete：改名 / 删除轨道\n"
            "Ctrl+Z / Y：撤销 / 重做   Ctrl+N / O / S / I / E：文件操作"),
        { { juce::String::fromUTF8 ("关闭"), ButtonStyle::Accent, {} } });
}

void MainComponent::showAboutDialog()
{
    dialog_.showChoices (
        juce::String::fromUTF8 ("关于 Barline"),
        juce::String::fromUTF8 ("Barline 0.1.0 — C++20 / JUCE 8 多轨编曲工作站。"),
        { { juce::String::fromUTF8 ("确定"), ButtonStyle::Accent, {} } });
}

// ---------------------------------------------------------------- offscreen screenshot
juce::Image MainComponent::renderScreenshot (int width, int height, double bar,
                                             const std::vector<int>& expandOneBased,
                                             bool playing, bool showDraft)
{
    setSize (width, height);
    resized();

    if (showDraft && ctx_.session.hasDraft())
    {
        ctx_.view.showDraft = true;
        syncPlaybackProject();
    }

    const auto p = ctx_.shown();
    timeline_.clearHeightOverrides();
    if (p && ! p->tracks.empty())
    {
        const TimeMap tm (*p);
        const int barInt = std::max (1, static_cast<int> (std::floor (bar)));
        const double frac = std::max (0.0, bar - static_cast<double> (barInt));
        const auto sig = tm.timeSigAt (tm.barStart (barInt));
        const Tick targetTick = tm.fromBarBeat (barInt, 1.0 + frac * static_cast<double> (sig.num));

        // Expand requested tracks (1-based indices).
        for (int idx1 : expandOneBased)
        {
            const int idx0 = idx1 - 1;
            if (idx0 >= 0 && idx0 < static_cast<int> (p->tracks.size()))
            {
                const auto& tr = *p->tracks[static_cast<std::size_t> (idx0)];
                timeline_.setTrackHeightOverride (tr.id, 178);
            }
        }

        // Frame ~9 bars across the lane canvas, with the playhead around 60% across like the reference composition.
        const double barLen = static_cast<double> (std::max<Tick> (1, tm.barLength (barInt)));
        const double spanTicks = barLen * 8.6;
        const double startTick = std::max (0.0, static_cast<double> (targetTick) - spanTicks * 0.62);
        timeline_.zoomToRange (startTick, startTick + spanTicks);

        // Select the first expanded track when none is selected so subtle selection cues are coherent.
        if (ctx_.view.selectedTracks.empty() && ! expandOneBased.empty())
        {
            const int first0 = expandOneBased.front() - 1;
            if (first0 >= 0 && first0 < static_cast<int> (p->tracks.size()))
            {
                const Id id = p->tracks[static_cast<std::size_t> (first0)]->id;
                ctx_.view.selectedTracks = { id };
                ctx_.view.focusTrack = id;
            }
        }

        // Ensure expanded tracks sit comfortably visible near the middle of the viewport.
        if (! expandOneBased.empty())
        {
            const int first0 = std::clamp (expandOneBased.front() - 1, 0, static_cast<int> (p->tracks.size()) - 1);
            if (const auto row = timeline_.rowForTrack (*p, p->tracks[static_cast<std::size_t> (first0)]->id))
            {
                const int targetScroll = row->y - (trackArea_.getHeight() - row->height) / 3;
                timeline_.setVerticalScrollY (targetScroll, *p);
            }
        }

        ctx_.playback.seek (targetTick);
        if (playing)
            ctx_.playback.play();
        else
            ctx_.playback.stop();
    }

    if ((bottomOpen_ || rightOpen_) && p && ! p->tracks.empty() && ctx_.view.focusTrack == 0)
    {
        Id pick = p->tracks.front()->id;
        for (const auto& t : p->tracks)
            if (! t->drum && ! t->notes.empty()) { pick = t->id; break; }
        ctx_.view.focusTrack = pick;
        if (ctx_.view.selectedTracks.empty())
            ctx_.view.selectedTracks = { pick };
    }
    refreshAll (true);
    if (rightOpen_ && soundPanel_ != nullptr)
        soundPanel_->refreshAll();
    if (rightOpen_ && agentPanel_ != nullptr)
        agentPanel_->refreshAll();
    if (bottomOpen_ && bottomPanel_.activeTab() == "score" && scorePanel_ != nullptr)
    {
        scorePanel_->forceEngraveNow();
        scorePanel_->waitForEngraving (25000);
        scorePanel_->refreshPlayhead (ctx_.playback.positionTicks(), true);
    }
    toast_.clear();
    if (bottomOpen_ && p && ! p->tracks.empty())
    {
        if (bottomPanel_.activeTab() == "piano_roll" && pianoRoll_ != nullptr)
        {
            bottomHeight_ = std::max (bottomHeight_, 460);
            resized();
            pianoRoll_->frameAroundTick (ctx_.playback.positionTicks(), 4.0);
            pianoRoll_->centerOnTrackPitches();
            pianoRoll_->tickFrame (TimelineView::currentSeconds());
        }
        else if (bottomPanel_.activeTab() == "mixer" && mixerPanel_ != nullptr)
        {
            bottomHeight_ = std::max (bottomHeight_, 400);
            resized();
            mixerPanel_->updateMeters (TimelineView::currentSeconds());
        }
    }
    topBar_.updateFrame (ctx_.playback.positionTicks(), true);
    overview_.updatePlayhead (ctx_.playback.positionTicks());
    ruler_.updatePlayhead (ctx_.playback.positionTicks());
    trackArea_.updatePlayhead (ctx_.playback.positionTicks(), true);
    statusBar_.refresh();

    juce::Image img (juce::Image::RGB, width, height, true);
    {
        juce::Graphics g (img);
        paintEntireComponent (g, true);
    }

    if (playing)
        ctx_.playback.stop();
    return img;
}

Json MainComponent::captureForAgent (const std::string& view)
{
    auto area = getLocalBounds();
    if (view == "timeline")
    {
        area = overview_.getBounds().getUnion (trackArea_.getBounds());
    }
    else if (view != "window")
    {
        if (! bottomOpen_ || bottomPanel_.activeTab() != view)
            throw EditError ("这个面板现在没有打开。可以请用户打开它，或者用 view=window 截取整个窗口。");
        area = bottomPanel_.getBounds();
    }

    // Wider pictures cost an agent more without showing more.
    const float scale = std::min (1.0f, 1600.0f / static_cast<float> (std::max (1, area.getWidth())));
    const auto image = createComponentSnapshot (area, true, scale);
    juce::MemoryOutputStream png;
    if (! image.isValid() || ! juce::PNGImageFormat().writeImageToStream (image, png))
        throw EditError ("截图失败");
    return { { "mime_type", "image/png" }, { "width", image.getWidth() }, { "height", image.getHeight() },
             { "png_base64", juce::Base64::toBase64 (png.getData(), png.getDataSize()).toStdString() } };
}

} // namespace bl::ui
