#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "app/Services.h"
#include "app/Settings.h"
#include "core/Ops.h"
#include "core/Paths.h"
#include "library/Catalog.h"
#include "library/Installer.h"
#include "ui/AgentPanel.h"
#include "ui/AppContext.h"
#include "ui/ExportDialog.h"
#include "ui/MainComponent.h"
#include "ui/ScorePanel.h"
#include "ui/SettingsDialog.h"
#include "ui/SilentPlayback.h"
#include "ui/SoundPanel.h"
#include "ui/Theme.h"
#include "ui/UiHelpers.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace
{

struct GuiInit
{
    juce::ScopedJuceInitialiser_GUI init;
};

struct RecordingPlayback final : bl::Playback
{
    struct Call
    {
        bl::SoundRef ref;
        int pitch = 0;
        int velocity = 0;
        double seconds = 0.0;
    };
    bl::SilentPlayback inner;
    std::vector<Call> previewCalls;

    void setProject (bl::ProjectPtr p) override { inner.setProject (std::move (p)); }
    bool loading() const override { return inner.loading(); }
    std::vector<std::pair<bl::Id, std::string>> warnings() const override { return inner.warnings(); }
    void play() override { inner.play(); }
    void stop() override { inner.stop(); }
    bool playing() const override { return inner.playing(); }
    void seek (bl::Tick t) override { inner.seek (t); }
    double positionTicks() const override { return inner.positionTicks(); }
    void setLoop (std::optional<std::pair<bl::Tick, bl::Tick>> r) override { inner.setLoop (r); }
    std::optional<std::pair<bl::Tick, bl::Tick>> loop() const override { return inner.loop(); }
    void setMetronome (bool on) override { inner.setMetronome (on); }
    bool metronome() const override { return inner.metronome(); }
    void previewNote (bl::Id tr, int art, int pitch, int vel, double sec) override { inner.previewNote (tr, art, pitch, vel, sec); }
    void previewSound (const bl::SoundRef& ref, int pitch, int velocity, double seconds) override
    {
        previewCalls.push_back ({ ref, pitch, velocity, seconds });
    }
    Levels readLevels (bl::Id track) override { return inner.readLevels (track); }
    Levels readMaster() override { return inner.readMaster(); }
    double cpuLoad() const override { return inner.cpuLoad(); }
};

struct PanelHarness
{
    GuiInit gui;
    bl::Session session;
    RecordingPlayback playback;
    bl::OpServices services;
    bl::AppContext ctx { session, playback, services };

    bl::Id addTrackWithNotes (const std::string& name, bl::Family family, bool drum = false,
                              const std::string& noteText = "1:1 C4 1 v90\n1:2 E4 1 v90\n1:3 G4 1 v90\n1:4 C5 1 v90\n")
    {
        const auto res = ctx.run ("add_track", {
            { "name", name },
            { "family", bl::familyName (family) },
            { "drum", drum },
            { "notes", noteText }
        });
        REQUIRE (res.value ("ok", false));
        return res["track_id"].get<bl::Id>();
    }
};

class FakeSoundBackend final : public bl::ui::SoundPanelBackend
{
public:
    std::vector<bl::SoundInfo> sounds;
    std::vector<bl::SoundInfo> recommended;
    std::vector<bl::SoundPack> packs;
    std::vector<bl::InstalledPack> installed;
    std::vector<bl::Transfer> activeTransfers;
    std::vector<bl::SoundPack> startedDownloads;
    std::vector<std::string> cancelledDownloads;
    std::vector<std::string> uninstalledPacks;
    bl::OnlineResult nextOnlineResult;
    int onlineSearchCalls = 0;
    std::function<void()> progressCb;
    std::function<void()> installedCb;
    std::function<void()> bankCb;

    std::vector<bl::SoundInfo> allSounds() const override { return sounds; }

    std::vector<bl::SoundInfo> searchSounds (const std::string& query, std::optional<bl::Family> family) const override
    {
        std::vector<bl::SoundInfo> out;
        auto qLower = juce::String::fromUTF8 (query.c_str()).toLowerCase();
        for (const auto& s : sounds)
        {
            if (family && s.family != *family)
                continue;
            if (qLower.isEmpty()
                || juce::String::fromUTF8 (s.name.c_str()).toLowerCase().contains (qLower)
                || juce::String::fromUTF8 (s.source.c_str()).toLowerCase().contains (qLower)
                || juce::String::fromUTF8 (s.articulation.c_str()).toLowerCase().contains (qLower))
            {
                out.push_back (s);
            }
        }
        return out;
    }

    std::vector<bl::SoundInfo> suggestionsFor (const bl::Track&) const override { return recommended; }

    std::optional<bl::SoundInfo> soundInfo (const bl::SoundRef& ref) const override
    {
        for (const auto& s : sounds)
            if (s.ref == ref)
                return s;
        return std::nullopt;
    }

    std::string soundDisplayName (const bl::SoundRef& ref) const override
    {
        if (const auto info = soundInfo (ref))
            return info->name;
        return ref.preset;
    }

    const std::vector<bl::SoundPack>& catalog() const override { return packs; }
    std::vector<bl::InstalledPack> installedPacks() const override { return installed; }
    std::vector<bl::Transfer> transfers() const override { return activeTransfers; }

    void startDownload (const bl::SoundPack& pack) override
    {
        startedDownloads.push_back (pack);
    }

    void cancelDownload (const std::string& packId) override
    {
        cancelledDownloads.push_back (packId);
    }

    void uninstallPack (const std::string& packId) override
    {
        uninstalledPacks.push_back (packId);
        std::erase_if (installed, [&] (const bl::InstalledPack& p) { return p.pack.id == packId; });
        if (installedCb)
            installedCb();
    }

    bl::OnlineResult searchOnlinePacks (const bl::OnlineSearch&, const std::atomic<bool>*) override
    {
        ++onlineSearchCalls;
        return nextOnlineResult;
    }

    void setCallbacks (std::function<void()> onProgress,
                       std::function<void()> onInstalledChanged,
                       std::function<void()> onBankChanged) override
    {
        progressCb = std::move (onProgress);
        installedCb = std::move (onInstalledChanged);
        bankCb = std::move (onBankChanged);
    }

    void clearCallbacks() override
    {
        progressCb = {};
        installedCb = {};
        bankCb = {};
    }
};

std::shared_ptr<FakeSoundBackend> makeSampleBackend()
{
    auto b = std::make_shared<FakeSoundBackend>();
    b->sounds = {
        { { "sf2:default", "0:0" }, "Grand Piano", "MS Basic", bl::Family::Keys, "", 21, 108, false, {} },
        { { "sf2:default", "0:73" }, "Flute", "MS Basic", bl::Family::Winds, "长音", 60, 96, false, {} },
        { { "kong", "erhu-sus" }, "二胡·长音", "Kong Audio", bl::Family::Bowed, "长音", 50, 88, false, {} },
        { { "user", "pipa-1" }, "自制琵琶", "我的音色", bl::Family::Plucked, "弹拨", 45, 86, false, {} }
    };
    b->recommended = { b->sounds[1] };

    bl::SoundPack p1;
    p1.id = "flute-pack";
    p1.name = "长笛独奏包";
    p1.collection = "VSCO";
    p1.author = "Versilian";
    p1.license = "CC0";
    p1.terms = "可自由商用";
    p1.page = "https://example.org/flute";
    p1.family = bl::Family::Winds;
    p1.kind = bl::SoundPack::Kind::Sfz;
    p1.totalSize = 18 * 1024 * 1024;
    p1.files = { { "flute.sfz", "https://example.org/flute.sfz", 1024, "", "" } };
    p1.curated = true;

    bl::SoundPack p2 = p1;
    p2.id = "piano-pack";
    p2.name = "三角钢琴包";
    p2.family = bl::Family::Keys;
    p2.totalSize = 42 * 1024 * 1024;

    bl::SoundPack p3 = p1;
    p3.id = "harp-pack";
    p3.name = "竖琴包";
    p3.family = bl::Family::Plucked;
    p3.totalSize = 12 * 1024 * 1024;

    b->packs = { p1, p2, p3 };
    b->installed = {
        { p2, std::filesystem::path ("D:/Sounds/Packs/piano-pack"), 42LL * 1024 * 1024 }
    };
    return b;
}

bl::RecordedPage makeSingleNotePage (bl::Id noteId, double x0, double y0, double x1, double y1)
{
    bl::RecordedPage page;
    page.width = 210.0;
    page.height = 297.0;
    page.notes.push_back ({ { static_cast<std::uint32_t> (noteId) }, x0, y0, x1, y1 });
    bl::VPath rect = bl::VPath::rect (x0, y0, x1 - x0, y1 - y0);
    page.items.push_back ({ bl::RecordedPage::Item::Kind::Fill, rect, nullptr, {}, 0.0, bl::LineCap::Butt, 0xFF000000, 0 });
    return page;
}

} // namespace

TEST_CASE ("SoundPanel search, source/family filter, and recommendation ordering", "[ui][sound]")
{
    PanelHarness h;
    const auto fluteId = h.addTrackWithNotes ("Flute", bl::Family::Winds);
    h.ctx.view.focusTrack = fluteId;
    h.ctx.view.selectedTracks = { fluteId };

    auto backend = makeSampleBackend();
    bl::ui::SoundPanel panel (h.ctx, backend);
    panel.setSize (340, 680);
    panel.resized();

    CHECK (panel.installedRowCount() == 4);
    // Recommended sound floats to the top when query is empty.
    CHECK (panel.isRecommendedSound (panel.installedRowAt (0).ref));
    CHECK (panel.installedRowAt (0).name == "Flute");

    // Search filter.
    panel.setInstalledQuery (bl::ui::utf8 ("二胡"));
    REQUIRE (panel.installedRowCount() == 1);
    CHECK (panel.installedRowAt (0).ref.library == "kong");

    // Source filter.
    panel.setInstalledQuery ({});
    panel.setInstalledSourceFilter ("MS Basic");
    CHECK (panel.installedRowCount() == 2);

    // Family filter combined with source.
    panel.setInstalledFamilyFilter (bl::Family::Winds);
    CHECK (panel.installedRowCount() == 1);
    CHECK (panel.installedRowAt (0).name == "Flute");
}

TEST_CASE ("SoundPanel apply creates one undo step and preview never modifies document", "[ui][sound]")
{
    PanelHarness h;
    const auto tid = h.addTrackWithNotes ("Lead", bl::Family::Winds);
    h.ctx.view.focusTrack = tid;
    h.ctx.view.selectedTracks = { tid };
    h.session.markSaved();

    auto backend = makeSampleBackend();
    bl::ui::SoundPanel panel (h.ctx, backend);
    panel.setSize (340, 680);
    panel.resized();

    const std::size_t baseHist = h.session.historyIndex();
    const std::uint64_t baseRev = h.session.revision();

    // Previewing a sound triggers playback without changing the session or dirty flag.
    panel.previewSoundAt (0);
    CHECK (h.playback.previewCalls.size() >= 1);
    CHECK (h.session.historyIndex() == baseHist);
    CHECK (h.session.revision() == baseRev);
    CHECK_FALSE (h.session.dirty());

    // Applying a sound creates exactly one undo step and undo restores the prior sound.
    const bl::SoundRef target { "kong", "erhu-sus" };
    REQUIRE (panel.applySound (target));
    CHECK (h.session.historyIndex() == baseHist + 1);
    CHECK (h.ctx.shown()->findTrack (tid)->arts[0].sound == target);

    REQUIRE (h.ctx.run ("undo").value ("ok", false));
    CHECK (h.session.historyIndex() == baseHist);
    CHECK (h.ctx.shown()->findTrack (tid)->arts[0].sound.empty());
}

TEST_CASE ("SoundPanel displays every download transfer state", "[ui][sound]")
{
    PanelHarness h;
    auto backend = makeSampleBackend();
    bl::ui::SoundPanel panel (h.ctx, backend);
    panel.setSize (340, 720);
    panel.resized();
    panel.setSubTab (bl::ui::SoundPanel::SubTab::Free);

    const std::vector<std::pair<bl::Transfer::State, juce::String>> cases {
        { bl::Transfer::State::Queued,    juce::String::fromUTF8 ("排队") },
        { bl::Transfer::State::Running,   juce::String::fromUTF8 ("下载中") },
        { bl::Transfer::State::Verifying, juce::String::fromUTF8 ("校验") },
        { bl::Transfer::State::Done,      juce::String::fromUTF8 ("已安装") },
        { bl::Transfer::State::Failed,    juce::String::fromUTF8 ("失败：网络超时") },
        { bl::Transfer::State::Cancelled, juce::String::fromUTF8 ("已取消") }
    };

    for (const auto& [st, expected] : cases)
    {
        bl::Transfer t;
        t.packId = "flute-pack";
        t.name = "长笛独奏包";
        t.state = st;
        t.received = 9 * 1024 * 1024;
        t.total = 18 * 1024 * 1024;
        t.bytesPerSecond = 2.5 * 1024 * 1024;
        t.filesDone = 1;
        t.filesTotal = 2;
        if (st == bl::Transfer::State::Failed)
            t.error = "网络超时";

        const auto summary = bl::ui::SoundPanel::transferStatusSummary (t);
        CHECK (summary.contains (expected));

        backend->activeTransfers = { t };
        panel.refreshTransfersOnly();
        const auto texts = panel.visibleTransferStatusTexts();
        REQUIRE (texts.size() == 1);
        CHECK (texts.front().contains (expected));
        if (st == bl::Transfer::State::Running)
        {
            CHECK (texts.front().contains ("50%"));
            CHECK (texts.front().contains ("MB/s"));
        }

        // Render one frame to guarantee no crash or deferred-commit glitch.
        juce::Image img (juce::Image::RGB, 340, 720, true);
        {
            juce::Graphics g (img);
            panel.paintEntireComponent (g, true);
        }
    }
}

TEST_CASE ("SoundPanel online search shows unverified license notice, unclear toggle, and external-only items", "[ui][sound]")
{
    PanelHarness h;
    auto backend = makeSampleBackend();
    bl::ui::SoundPanel panel (h.ctx, backend);
    panel.setSize (340, 860);
    panel.resized();
    panel.setSubTab (bl::ui::SoundPanel::SubTab::Free);

    bl::SoundPack directItem;
    directItem.id = "ma-101";
    directItem.name = "Online Flute";
    directItem.curated = false;
    directItem.statedLicense = "CC0";
    directItem.totalSize = 5 * 1024 * 1024;
    directItem.files = { { "flute.sf2", "https://example.org/flute.sf2", 5 * 1024 * 1024, "", "" } };

    bl::SoundPack externalOnlyItem;
    externalOnlyItem.id = "ma-202";
    externalOnlyItem.name = "External Synth";
    externalOnlyItem.curated = false;
    externalOnlyItem.statedLicense = "CC BY";
    externalOnlyItem.externalPage = "https://example.org/synth-page";

    bl::OnlineResult res;
    res.packs = { directItem, externalOnlyItem };
    res.hidden = 3;
    panel.applyOnlineResultSyncForTest (res);

    CHECK (panel.onlineResultCount() == 2);
    CHECK (panel.onlineHiddenCount() == 3);
    CHECK_FALSE (panel.showUnclearResults());

    // Every online result is explicitly marked unverified.
    for (const auto& p : panel.onlineResults())
        CHECK_FALSE (p.curated);
    CHECK (panel.onlineResults()[1].files.empty());
    CHECK_FALSE (panel.onlineResults()[1].externalPage.empty());

    // Toggle unclear results switch.
    panel.setShowUnclearResults (true);
    CHECK (panel.showUnclearResults());

    // Paint the entire free tab to exercise unverified license pill rendering for both items.
    juce::Image img (juce::Image::RGB, 340, 860, true);
    {
        juce::Graphics g (img);
        panel.paintEntireComponent (g, true);
    }
}

TEST_CASE ("SoundPanel uninstall confirmation shows folder and size and respects cancel", "[ui][sound]")
{
    PanelHarness h;
    auto backend = makeSampleBackend();
    bl::ui::SoundPanel panel (h.ctx, backend);
    panel.setSize (340, 720);
    panel.resized();
    panel.setSubTab (bl::ui::SoundPanel::SubTab::Free);

    juce::String capturedTitle;
    juce::String capturedBody;
    std::vector<bl::ui::AsyncDialogOverlay::Choice> capturedChoices;
    panel.onShowChoices = [&] (const juce::String& title, const juce::String& body,
                               std::vector<bl::ui::AsyncDialogOverlay::Choice> choices)
    {
        capturedTitle = title;
        capturedBody = body;
        capturedChoices = std::move (choices);
    };

    panel.requestUninstall ("piano-pack");
    REQUIRE (capturedChoices.size() == 2);
    CHECK (capturedBody.contains ("D:/Sounds/Packs/piano-pack"));
    CHECK (capturedBody.contains ("42.0 MB"));

    // Cancel keeps pack installed.
    if (capturedChoices[1].action)
        capturedChoices[1].action();
    CHECK (backend->uninstalledPacks.empty());

    // Confirm removes pack.
    panel.requestUninstall ("piano-pack");
    REQUIRE (capturedChoices.size() == 2);
    REQUIRE (capturedChoices[0].action);
    capturedChoices[0].action();
    REQUIRE (backend->uninstalledPacks.size() == 1);
    CHECK (backend->uninstalledPacks.front() == "piano-pack");
}

TEST_CASE ("ScorePanel keeps old view during rapid edits and only displays the latest result", "[ui][score]")
{
    PanelHarness h;
    const auto tid = h.addTrackWithNotes ("Melody", bl::Family::Winds);

    bl::ui::ScorePanel panel (h.ctx);
    panel.setDebounceMsForTest (40);
    panel.setEngraveFnForTest ([] (const bl::ui::ScorePanel::RenderJob& job, const std::atomic<bool>&)
    {
        bl::ui::ScorePanel::RenderResult r;
        r.generation = job.generation;
        r.pages.push_back (makeSingleNotePage (static_cast<bl::Id> (job.generation), 20, 20, 30, 30));
        return r;
    });
    panel.setSize (1000, 360);
    panel.resized();

    // Seed initial generation cleanly.
    panel.forceEngraveNow();
    REQUIRE (panel.waitForEngraving (2000));
    const auto initialGen = panel.appliedGeneration();
    REQUIRE (panel.pageCount() == 1);
    CHECK (panel.recordedPages().front().notes.front().ids.front() == static_cast<std::uint32_t> (initialGen));

    // Rapid edits bump requestedGeneration without immediately wiping old pages.
    REQUIRE (h.ctx.run ("write_notes", { { "track", tid }, { "text", "2:1 D4 1 v90\n" }, { "mode", "add" } }).value ("ok", false));
    const auto staleGen = panel.requestedGeneration();
    REQUIRE (h.ctx.run ("write_notes", { { "track", tid }, { "text", "2:2 E4 1 v90\n" }, { "mode", "add" } }).value ("ok", false));
    REQUIRE (h.ctx.run ("write_notes", { { "track", tid }, { "text", "2:3 F4 1 v90\n" }, { "mode", "add" } }).value ("ok", false));
    const auto latestGen = panel.requestedGeneration();
    CHECK (latestGen > staleGen);

    // Old page stays visible while waiting for latest result.
    CHECK (panel.pageCount() == 1);
    CHECK (panel.appliedGeneration() == initialGen);

    // Delivering a stale intermediate result is ignored!
    bl::ui::ScorePanel::RenderResult staleRes;
    staleRes.generation = staleGen;
    staleRes.pages.push_back (makeSingleNotePage (9999, 10, 10, 15, 15));
    panel.applyCompletedResultForTest (staleRes);
    CHECK (panel.appliedGeneration() == initialGen);

    // Delivering the latest generation updates the screen!
    bl::ui::ScorePanel::RenderResult freshRes;
    freshRes.generation = latestGen;
    freshRes.pages.push_back (makeSingleNotePage (7777, 40, 40, 50, 50));
    panel.applyCompletedResultForTest (freshRes);
    CHECK (panel.appliedGeneration() == latestGen);
    CHECK (panel.recordedPages().front().notes.front().ids.front() == 7777u);
}

TEST_CASE ("ScorePanel hit-tests note boxes and seeks/selects in piano roll callback", "[ui][score]")
{
    PanelHarness h;
    const auto tid = h.addTrackWithNotes ("Violin", bl::Family::Strings, false, "1:1 C4 1 v90\n2:1 G4 1 v90\n");
    const auto notes = h.ctx.shown()->findTrack (tid)->notes;
    REQUIRE (notes.size() == 2);

    bl::ui::ScorePanel panel (h.ctx);
    panel.setSize (1000, 360);
    panel.resized();

    bl::ui::ScorePanel::RenderResult rr;
    rr.generation = panel.requestedGeneration();
    bl::RecordedPage page;
    page.width = 210.0;
    page.height = 297.0;
    page.notes.push_back ({ { static_cast<std::uint32_t> (notes[0].id) }, 20.0, 40.0, 26.0, 46.0 });
    page.notes.push_back ({ { static_cast<std::uint32_t> (notes[1].id) }, 60.0, 40.0, 66.0, 46.0 });
    rr.pages.push_back (page);
    rr.timings[notes[0].id] = { tid, notes[0].start, notes[0].end() };
    rr.timings[notes[1].id] = { tid, notes[1].start, notes[1].end() };
    panel.applyCompletedResultForTest (rr);

    // Exact hit & miss checks.
    CHECK (panel.hitTestNoteAtPageMm (0, 23.0, 43.0) == std::vector<bl::Id> { notes[0].id });
    CHECK (panel.hitTestNoteAtPageMm (0, 63.0, 43.0) == std::vector<bl::Id> { notes[1].id });
    CHECK (panel.hitTestNoteAtPageMm (0, 120.0, 120.0).empty());

    bl::Id clickedTrack = 0;
    bl::Tick clickedTick = -1;
    std::vector<bl::Id> clickedIds;
    panel.onNoteClicked = [&] (bl::Id tr, bl::Tick tk, const std::vector<bl::Id>& ids)
    {
        clickedTrack = tr;
        clickedTick = tk;
        clickedIds = ids;
    };

    REQUIRE (panel.clickNoteIds (panel.hitTestNoteAtPageMm (0, 63.0, 43.0)));
    CHECK (clickedTrack == tid);
    CHECK (clickedTick == notes[1].start);
    CHECK (clickedIds == std::vector<bl::Id> { notes[1].id });
    CHECK (h.playback.positionTicks() == Catch::Approx (static_cast<double> (notes[1].start)).margin (1.0));
    CHECK (h.ctx.view.focusTrack == tid);
}

TEST_CASE ("AgentPanel draft accept, discard, and per-conflict resolution paths", "[ui][agent]")
{
    PanelHarness h;
    const auto t1 = h.addTrackWithNotes ("Track A", bl::Family::Keys);
    const auto t2 = h.addTrackWithNotes ("Track B", bl::Family::Winds);

    bl::ui::AgentPanel panel (h.ctx);
    panel.setSize (340, 720);
    panel.resized();

    // Snippet builders include actual exe name.
    const auto fakeCli = std::filesystem::path ("C:\\Program Files\\Barline\\barline-cli.exe");
    CHECK (bl::ui::AgentPanel::claudeCodeCommand (fakeCli).contains ("C:\\Program Files\\Barline\\barline-cli.exe"));
    CHECK (bl::ui::AgentPanel::codexConfigToml (fakeCli).contains ("C:\\\\Program Files\\\\Barline\\\\barline-cli.exe"));

    // 1. Draft mode -> clean accept.
    panel.setAgentMode (bl::AgentMode::Draft);
    CHECK (h.session.agentMode() == bl::AgentMode::Draft);
    bl::OpContext agentCtx { h.session, h.services, bl::Actor::agent ("claude-code"), {} };
    REQUIRE (bl::runOp (agentCtx, "update_track", { { "track", t1 }, { "name", "Piano Draft" } }).value ("ok", false));
    REQUIRE (h.session.hasDraft());
    REQUIRE (panel.acceptDraftWithChoices());
    CHECK_FALSE (h.session.hasDraft());
    CHECK (h.ctx.session.project()->findTrack (t1)->name == "Piano Draft");

    // 2. Draft mode -> discard.
    REQUIRE (bl::runOp (agentCtx, "update_track", { { "track", t1 }, { "name", "Should Discard" } }).value ("ok", false));
    REQUIRE (h.session.hasDraft());
    panel.discardDraft();
    CHECK_FALSE (h.session.hasDraft());
    CHECK (h.ctx.session.project()->findTrack (t1)->name == "Piano Draft");

    // 3. Conflicts on t1, t2, AND song-level metadata (id 0).
    REQUIRE (bl::runOp (agentCtx, "update_track", { { "track", t1 }, { "name", "T1 Draft" } }).value ("ok", false));
    REQUIRE (bl::runOp (agentCtx, "update_track", { { "track", t2 }, { "name", "T2 Draft" } }).value ("ok", false));
    REQUIRE (bl::runOp (agentCtx, "set_song", { { "title", "Draft Song" } }).value ("ok", false));

    // User modifies the same three units on main.
    REQUIRE (h.ctx.run ("update_track", { { "track", t1 }, { "name", "T1 Main" } }).value ("ok", false));
    REQUIRE (h.ctx.run ("update_track", { { "track", t2 }, { "name", "T2 Main" } }).value ("ok", false));
    REQUIRE (h.ctx.run ("set_song", { { "title", "Main Song" } }).value ("ok", false));

    const auto conflicts = h.session.draftConflicts();
    REQUIRE (conflicts.size() == 3);
    CHECK_FALSE (panel.allConflictsResolved());
    // Refuses to accept while conflicts remain unresolved.
    CHECK_FALSE (panel.acceptDraftWithChoices());
    CHECK (h.session.hasDraft());

    // Pick draft for t1, main for t2, draft for song metadata (id 0).
    panel.setConflictChoice (t1, true);
    CHECK_FALSE (panel.allConflictsResolved());
    panel.setConflictChoice (t2, false);
    CHECK_FALSE (panel.allConflictsResolved());
    panel.setConflictChoice (0, true);
    CHECK (panel.allConflictsResolved());

    REQUIRE (panel.acceptDraftWithChoices());
    CHECK_FALSE (h.session.hasDraft());
    CHECK (h.ctx.session.project()->findTrack (t1)->name == "T1 Draft");
    CHECK (h.ctx.session.project()->findTrack (t2)->name == "T2 Main");
    CHECK (h.ctx.session.project()->title == "Draft Song");
}

TEST_CASE ("AgentPanel download suggestion never downloads without user click", "[ui][agent]")
{
    PanelHarness h;
    bl::ui::AgentPanel panel (h.ctx);
    panel.setSize (340, 720);
    panel.resized();

    auto backend = makeSampleBackend();
    std::vector<bl::SoundPack> downloaded;
    panel.onDownloadPack = [&] (const bl::SoundPack& pack) { downloaded.push_back (pack); };

    // Adding suggestion #1 must NEVER start a download.
    panel.addSuggestion ({ "harp-pack", "harp", "第 9 小节需要竖琴分解和弦", "claude-code" }, &backend->packs);
    CHECK (panel.suggestionCount() == 1);
    CHECK (downloaded.empty());

    // Dismissing suggestion #1 removes it without downloading.
    const auto id1 = panel.suggestions().front().id;
    REQUIRE (panel.dismissSuggestion (id1));
    CHECK (panel.suggestionCount() == 0);
    CHECK (downloaded.empty());

    // Adding suggestion #2 still does not download until explicitly approved.
    panel.addSuggestion ({ "flute-pack", "flute", "副旋律建议用长笛独奏", "claude-code" }, &backend->packs);
    CHECK (panel.suggestionCount() == 1);
    CHECK (downloaded.empty());

    const auto id2 = panel.suggestions().front().id;
    REQUIRE (panel.approveSuggestion (id2, 0));
    CHECK (panel.suggestionCount() == 0);
    REQUIRE (downloaded.size() == 1);
    CHECK (downloaded.front().id == "flute-pack");
}

TEST_CASE ("SettingsDialog round-trips all fields and validates Kong Audio directory", "[ui][settings]")
{
    const auto tempHome = std::filesystem::temp_directory_path() / "barline_ui_settings_test";
    std::error_code ec;
    std::filesystem::remove_all (tempHome, ec);
    std::filesystem::create_directories (tempHome, ec);

    // Build a valid-looking Kong folder (Chinee PiPa with one .ncw file).
    const auto kongValidDir = tempHome / "KongValid";
    const auto kongPatchDir = kongValidDir / "Chinee PiPa" / "01Test Samples";
    std::filesystem::create_directories (kongPatchDir, ec);
    {
        std::ofstream f (kongPatchDir / "take-01.ncw", std::ios::binary);
        f << "ncw";
    }
    const auto kongInvalidDir = tempHome / "KongInvalid";
    std::filesystem::create_directories (kongInvalidDir, ec);

    const char* prevEnv = std::getenv ("BARLINE_HOME");
    // Check real SettingsDialog Kong validation and JSON persistence.
    const std::string savedEnv = prevEnv ? std::string (prevEnv) : std::string();
    _putenv_s ("BARLINE_HOME", bl::toUtf8 (tempHome).c_str());

    {
        PanelHarness h;
        bl::ui::SettingsDialog dlg (h.ctx);
        dlg.setSize (1024, 768);
        dlg.open (nullptr);

        bl::Settings want;
        want.soundDir = tempHome / "MySounds";
        want.kongRoot = kongInvalidDir;
        want.defaultSoundFont = tempHome / "default.sf2";
        want.proxy = "http://127.0.0.1:1080";
        want.autosave = false;

        dlg.setValues (want);
        CHECK_FALSE (dlg.kongValid());
        CHECK (dlg.kongStatusText().contains (juce::String::fromUTF8 ("未检测到")));

        want.kongRoot = kongValidDir;
        dlg.setValues (want);
        CHECK (dlg.kongValid());
        CHECK (dlg.kongStatusText().contains (juce::String::fromUTF8 ("有效")));

        dlg.proxyProbeOverride = [] (const std::string& proxy) -> std::pair<bool, std::string>
        {
            return { proxy == "http://127.0.0.1:1080", "ok" };
        };
        dlg.testProxyConnection();
        CHECK (dlg.proxyTestResult() == "ok");

        REQUIRE (dlg.saveNow());

        const auto loaded = bl::Settings::load();
        CHECK (loaded.soundDir == want.soundDir);
        CHECK (loaded.kongRoot == want.kongRoot);
        CHECK (loaded.defaultSoundFont == want.defaultSoundFont);
        CHECK (loaded.proxy == want.proxy);
        CHECK (loaded.autosave == want.autosave);
    }

    _putenv_s ("BARLINE_HOME", savedEnv.c_str());
    std::filesystem::remove_all (tempHome, ec);
}

TEST_CASE ("Export dialogs open and close cleanly", "[ui][export]")
{
    PanelHarness h;
    h.addTrackWithNotes ("Piano", bl::Family::Keys);

    bl::ui::ExportAudioDialog audioDlg (h.ctx);
    audioDlg.setSize (1024, 768);
    audioDlg.open();
    CHECK (audioDlg.isOpen());
    audioDlg.dismiss();
    CHECK_FALSE (audioDlg.isOpen());

    bl::ui::ExportScoreDialog scoreDlg (h.ctx);
    scoreDlg.setSize (1024, 768);
    bl::ScoreExport opt;
    opt.kind = bl::NotationKind::Jianpu;
    scoreDlg.open (opt);
    CHECK (scoreDlg.isOpen());
    scoreDlg.dismiss();
    CHECK_FALSE (scoreDlg.isOpen());
}

TEST_CASE ("Generate component screenshots for manual inspection", "[.shots]")
{
    const char* outEnv = std::getenv ("BARLINE_SHOT_DIR");
    if (outEnv == nullptr || *outEnv == '\0')
        SKIP ("BARLINE_SHOT_DIR not set");
    const std::filesystem::path outDir = bl::fromUtf8 (outEnv);
    std::filesystem::create_directories (outDir);

    auto savePng = [&] (juce::Component& comp, const std::string& filename)
    {
        juce::Image img (juce::Image::RGB, comp.getWidth(), comp.getHeight(), true);
        {
            juce::Graphics g (img);
            comp.paintEntireComponent (g, true);
        }
        const auto target = juce::File (bl::ui::utf8 (bl::toUtf8 (outDir / filename)));
        target.deleteFile();
        juce::FileOutputStream os (target);
        REQUIRE (os.openedOk());
        REQUIRE (juce::PNGImageFormat().writeImageToStream (img, os));
    };

    PanelHarness h;
    const auto t1 = h.addTrackWithNotes ("长笛", bl::Family::Winds);
    const auto t2 = h.addTrackWithNotes ("琵琶", bl::Family::Plucked);
    h.ctx.view.focusTrack = t1;
    h.ctx.view.selectedTracks = { t1 };

    bl::ui::BarlineLookAndFeel lnf;
    auto backend = makeSampleBackend();

    // 1. SoundPanel - Installed
    {
        bl::ui::SoundPanel p (h.ctx, backend);
        p.setLookAndFeel (&lnf);
        p.setSize (340, 720);
        p.resized();
        savePng (p, "sound_installed.png");
        p.setLookAndFeel (nullptr);
    }

    // 2. SoundPanel - Free + downloads + online unverified notice
    {
        bl::ui::SoundPanel p (h.ctx, backend);
        p.setLookAndFeel (&lnf);
        p.setSize (340, 820);
        bl::Transfer running;
        running.packId = "flute-pack";
        running.name = "长笛独奏包";
        running.state = bl::Transfer::State::Running;
        running.received = 9 * 1024 * 1024;
        running.total = 18 * 1024 * 1024;
        running.bytesPerSecond = 2.4 * 1024 * 1024;
        running.filesDone = 1;
        running.filesTotal = 2;

        bl::Transfer failed;
        failed.packId = "harp-pack";
        failed.name = "竖琴包";
        failed.state = bl::Transfer::State::Failed;
        failed.error = "连接超时，请检查代理或重试";
        backend->activeTransfers = { running, failed };
        p.refreshTransfersOnly();
        p.setSubTab (bl::ui::SoundPanel::SubTab::Free);
        p.selectPack ("flute-pack");

        bl::SoundPack ma1;
        ma1.id = "ma-1";
        ma1.name = "Bamboo Flute SF2";
        ma1.curated = false;
        ma1.statedLicense = "CC0";
        ma1.totalSize = 6 * 1024 * 1024;
        ma1.files = { { "bamboo.sf2", "https://example.org/b.sf2", 6 * 1024 * 1024, "", "" } };
        bl::OnlineResult oRes;
        oRes.packs = { ma1 };
        oRes.hidden = 2;
        p.applyOnlineResultSyncForTest (oRes);
        p.resized();
        savePng (p, "sound_free.png");
        p.setLookAndFeel (nullptr);
    }

    // 2b. SoundPanel - Free tab scrolled to online search results (unverified notice + external-only)
    {
        bl::ui::SoundPanel p (h.ctx, backend);
        p.setLookAndFeel (&lnf);
        p.setSize (340, 820);
        p.setSubTab (bl::ui::SoundPanel::SubTab::Free);

        bl::SoundPack ma1;
        ma1.id = "ma-1";
        ma1.name = "Bamboo Flute SF2";
        ma1.curated = false;
        ma1.statedLicense = "CC0";
        ma1.totalSize = 6 * 1024 * 1024;
        ma1.files = { { "bamboo.sf2", "https://example.org/b.sf2", 6 * 1024 * 1024, "", "" } };

        bl::SoundPack ma2;
        ma2.id = "ma-2";
        ma2.name = "Erhu External Archive";
        ma2.curated = false;
        ma2.statedLicense = "CC BY";
        ma2.externalPage = "https://example.org/erhu-page";

        bl::OnlineResult oRes;
        oRes.packs = { ma1, ma2 };
        oRes.hidden = 3;
        p.applyOnlineResultSyncForTest (oRes);
        p.resized();
        for (auto* child : p.getChildren())
            if (auto* vp = dynamic_cast<juce::Viewport*> (child))
                if (vp->isVisible())
                    vp->setViewPosition (0, 260);
        savePng (p, "sound_free_online.png");
        p.setLookAndFeel (nullptr);
    }

    // 2c. AddSoundDialog
    {
        bl::ui::AddSoundDialog dlg (h.ctx);
        dlg.setLookAndFeel (&lnf);
        dlg.setSize (800, 600);
        dlg.openWithPaths ({});
        savePng (dlg, "add_sound_dialog.png");
        dlg.setLookAndFeel (nullptr);
    }

    // 2d. ScorePanel - Jianpu real engraving
    {
        bl::ui::ScorePanel sp (h.ctx);
        sp.setLookAndFeel (&lnf);
        sp.setSize (1080, 420);
        sp.setNotation (bl::NotationKind::Jianpu);
        sp.resized();
        sp.forceEngraveNow();
        REQUIRE (sp.waitForEngraving (10000));
        savePng (sp, "score_jianpu.png");
        sp.setLookAndFeel (nullptr);
    }

    // 3. AgentPanel - Suggestion + Draft with conflict + History
    {
        h.session.setAgentMode (bl::AgentMode::Draft);
        bl::OpContext agentCtx { h.session, h.services, bl::Actor::agent ("claude-code"), {} };
        bl::runOp (agentCtx, "update_track", { { "track", t1 }, { "name", "竹笛主旋律" } });
        bl::runOp (agentCtx, "update_notes", { { "track", t2 }, { "from_bar", 1 }, { "to_bar", 1 }, { "transpose", 12 } });
        h.ctx.run ("update_track", { { "track", t1 }, { "name", "长笛（主版）" } });

        bl::ui::AgentPanel p (h.ctx);
        p.setLookAndFeel (&lnf);
        p.setSize (340, 920);
        p.addSuggestion ({ "harp-pack", "竖琴", "第 9–16 小节分解和弦更适合用拨弦竖琴音色。", "claude-code" }, &backend->packs);
        p.resized();
        savePng (p, "agent_panel.png");
        p.setLookAndFeel (nullptr);
    }

    // 4. SettingsDialog
    {
        bl::ui::SettingsDialog dlg (h.ctx);
        dlg.setLookAndFeel (&lnf);
        dlg.setSize (900, 720);
        dlg.open (nullptr);
        dlg.setProxyMode (bl::ui::SettingsDialog::ProxyMode::Custom, "http://127.0.0.1:1080");
        savePng (dlg, "settings_dialog.png");
        dlg.setLookAndFeel (nullptr);
    }

    // 5. ExportAudioDialog & ExportScoreDialog
    {
        bl::ui::ExportAudioDialog dlg (h.ctx);
        dlg.setLookAndFeel (&lnf);
        dlg.setSize (800, 560);
        dlg.open();
        savePng (dlg, "export_audio_dialog.png");
        dlg.setLookAndFeel (nullptr);
    }
    {
        bl::ui::ExportScoreDialog dlg (h.ctx);
        dlg.setLookAndFeel (&lnf);
        dlg.setSize (800, 560);
        bl::ScoreExport opt;
        opt.kind = bl::NotationKind::Staff;
        dlg.open (opt);
        savePng (dlg, "export_score_dialog.png");
        dlg.setLookAndFeel (nullptr);
    }
}

TEST_CASE ("Exports name every track's file apart and notice files that are already there", "[ui][panels]")
{
    bl::Project p;
    for (const char* name : { "钢琴", "二胡", "钢琴", "A/B" })
    {
        auto t = std::make_shared<bl::Track>();
        t->id = static_cast<bl::Id> (p.tracks.size() + 1);
        t->name = name;
        t->arts.push_back ({});
        p.tracks.push_back (t);
    }
    const juce::TemporaryFile temp;
    const auto dir = temp.getFile().getSiblingFile ("barline-export-test");
    REQUIRE (dir.createDirectory());
    const auto target = bl::fromUtf8 (dir.getFullPathName().toStdString()) / bl::fromUtf8 ("曲.wav");
    const auto name = [&] (bl::Id id) { return bl::toUtf8 (bl::stemPath (p, id, target).filename()); };
    CHECK (name (1) == "曲_钢琴.wav");
    CHECK (name (2) == "曲_二胡.wav");
    CHECK (name (3) == "曲_钢琴 2.wav");
    CHECK (name (4) == "曲_AB.wav");

    CHECK (bl::existingOutputs (p, target, true).empty());
    const auto touch = [&] (const char* file) { REQUIRE (dir.getChildFile (juce::String::fromUTF8 (file)).create().wasOk()); };
    touch ("曲_钢琴 2.wav");
    touch ("曲_混音笔记.wav"); // somebody else's
    touch ("曲_钢琴.mp3"); // another format
    CHECK (bl::existingOutputs (p, target, false).empty());
    REQUIRE (bl::existingOutputs (p, target, true).size() == 1);
    touch ("曲.wav");
    touch ("曲_3.wav");
    CHECK (bl::existingOutputs (p, target, false).size() == 1);
    CHECK (bl::existingOutputs (p, target, true).size() == 3);
    dir.deleteRecursively();
}
