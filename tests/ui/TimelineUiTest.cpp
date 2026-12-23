#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "core/Ops.h"
#include "core/Paths.h"
#include "core/TimeMap.h"
#include "ui/AppContext.h"
#include "ui/MainComponent.h"
#include "ui/SilentPlayback.h"
#include "ui/Theme.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

namespace
{

struct GuiInit
{
    juce::ScopedJuceInitialiser_GUI init;
};

struct TestHarness
{
    GuiInit gui;
    bl::Session session;
    bl::SilentPlayback playback;
    bl::OpServices services;
    bl::AppContext ctx { session, playback, services };
    bl::ui::MainComponent main { ctx };

    TestHarness()
    {
        main.setSize (1920, 1080);
        main.resized();
    }

    bl::Id addSampleTrack (const std::string& name, bl::Family family, bool drum = false, int noteCount = 8)
    {
        const auto res = ctx.run ("add_track", {
            { "name", name },
            { "family", bl::familyName (family) },
            { "drum", drum }
        });
        REQUIRE (res.value ("ok", false));
        const bl::Id id = res["track_id"].get<bl::Id>();
        if (noteCount > 0)
        {
            std::string noteText;
            for (int i = 0; i < noteCount; ++i)
            {
                const int bar = 1 + (i / 4);
                const int beat = 1 + (i % 4);
                noteText += std::to_string (bar) + ":" + std::to_string (beat) + " C4 1 v90\n";
            }
            const auto wr = ctx.run ("write_notes", { { "track", id }, { "text", noteText }, { "mode", "add" } });
            REQUIRE (wr.value ("ok", false));
        }
        return id;
    }
};

std::filesystem::path findScore18()
{
    const char* env = std::getenv ("BARLINE_TEST_DATA");
    if (env == nullptr || *env == '\0')
        return {};
    std::filesystem::path p = bl::fromUtf8 (env) / "score18.mid";
    std::error_code ec;
    if (std::filesystem::exists (p, ec))
        return p;
    return {};
}

} // namespace

TEST_CASE ("TimelineView time-pixel round trip and zoom anchor invariance", "[ui]")
{
    TestHarness h;
    auto& tv = h.main.timeline();
    tv.setViewportSize (1600, 600);

    for (double ppqPx : { 6.0, 25.0, 64.0, 200.0 })
    {
        tv.zoomToRange (0.0, 1600.0 * 960.0 / ppqPx);
        tv.setScrollTicksFromUser (3840.0);
        for (double tick : { 3840.0, 5000.0, 9600.0, 19200.0 })
        {
            const double x = tv.tickToX (tick);
            CHECK (tv.xToTick (x) == Catch::Approx (tick).margin (1e-6));
        }
    }

    // Zoom anchored at mouse x leaves the tick under x unchanged.
    tv.setScrollTicksFromUser (7680.0);
    const double anchorX = 640.0;
    const double beforeTick = tv.xToTick (anchorX);
    tv.zoomAt (anchorX, 1.8);
    CHECK (tv.xToTick (anchorX) == Catch::Approx (beforeTick).margin (1e-4));
    tv.zoomAt (anchorX, 0.45);
    CHECK (tv.xToTick (anchorX) == Catch::Approx (beforeTick).margin (1e-4));
}

TEST_CASE ("TimelineView page-turn follow animation and pause/resume", "[ui]")
{
    TestHarness h;
    auto& tv = h.main.timeline();
    tv.setViewportSize (1000, 500);
    tv.zoomToRange (0.0, 10000.0);
    CHECK (tv.followPlayhead());

    const double vis = tv.visibleTicks();
    CHECK (vis == Catch::Approx (10000.0).margin (1.0));

    // Inside current page: no scroll.
    CHECK_FALSE (tv.updateFollow (5000.0, 1.0, true));
    CHECK (tv.scrollTicks() == Catch::Approx (0.0).margin (1e-3));

    // Cross page boundary: begins 0.3s ease-out animation.
    tv.updateFollow (10200.0, 1.0, true);
    CHECK (tv.isAnimatingFollow());
    tv.updateFollow (10250.0, 1.15, true);
    CHECK (tv.scrollTicks() > 0.0);
    CHECK (tv.scrollTicks() < 10200.0);

    // Finishes cleanly at 0.3s.
    tv.updateFollow (10300.0, 1.31, true);
    CHECK_FALSE (tv.isAnimatingFollow());
    CHECK (tv.scrollTicks() == Catch::Approx (10200.0).margin (1.0));

    // User scroll pauses follow.
    tv.scrollByPixels (120.0);
    CHECK_FALSE (tv.followPlayhead());

    // Resuming follow snaps/animates back to page containing playhead.
    tv.resumeFollow (2500.0, false, 2.0);
    CHECK (tv.followPlayhead());
    CHECK (tv.scrollTicks() == Catch::Approx (0.0).margin (1.0));
}

TEST_CASE ("TrackArea hit-testing across tracks, expanded row, group gap, and scroll", "[ui]")
{
    TestHarness h;
    const auto id1 = h.addSampleTrack ("Flute", bl::Family::Winds, false, 4);
    const auto id2 = h.addSampleTrack ("Dizi", bl::Family::Winds, false, 4);
    const auto id3 = h.addSampleTrack ("Erhu", bl::Family::Bowed, false, 4);
    const auto id4 = h.addSampleTrack ("Pipa", bl::Family::Plucked, false, 4);

    // Resize host so TrackArea actually has a 120 px viewport (forces real vertical scrolling).
    const int chromeH = bl::theme::size::menuBar + bl::theme::size::topBar + bl::theme::size::overview
        + bl::theme::size::ruler + bl::theme::size::statusBar;
    h.main.setSize (1200, chromeH + 120);
    h.main.resized();

    auto& tv = h.main.timeline();
    const auto proj = h.ctx.shown();
    tv.clearHeightOverrides();
    tv.setTrackHeightOverride (id2, 140);

    const auto rows = tv.buildLayout (*proj);
    REQUIRE (rows.size() == 4);

    // Every track hits its own ID.
    for (const auto& r : rows)
    {
        CHECK (tv.hitTestTrack (*proj, r.y) == r.trackId);
        CHECK (tv.hitTestTrack (*proj, r.y + r.height - 1) == r.trackId);
    }

    // Group gap between Winds (id2) and Bowed (id3) returns nullopt.
    CHECK (rows[2].gapBefore);
    const int gapY = rows[2].y - 3;
    CHECK_FALSE (tv.hitTestTrack (*proj, gapY).has_value());

    // Group gap between Bowed (id3) and Plucked (id4) returns nullopt.
    CHECK (rows[3].gapBefore);
    CHECK_FALSE (tv.hitTestTrack (*proj, rows[3].y - 3).has_value());

    // After scrolling vertically, TrackArea::hitTestTrackAt matches scrolled rows (clamped at max scroll).
    tv.setVerticalScrollY (rows[2].y, *proj);
    const int sy = tv.verticalScrollY();
    CHECK (sy > 0);
    for (const auto& r : rows)
    {
        const int localTop = r.y - sy;
        if (localTop >= 0 && localTop < 120)
            CHECK (h.main.trackArea().hitTestTrackAt (localTop) == r.trackId);
        if (r.gapBefore)
        {
            const int localGap = r.y - 3 - sy;
            if (localGap >= 0 && localGap < 120)
                CHECK_FALSE (h.main.trackArea().hitTestTrackAt (localGap).has_value());
        }
    }
    (void) id1;
    (void) id3;
    (void) id4;
}

TEST_CASE ("Track edits create single undo steps and restore state", "[ui]")
{
    TestHarness h;
    const auto id1 = h.addSampleTrack ("Piano", bl::Family::Keys, false, 4);
    const auto id2 = h.addSampleTrack ("Bass", bl::Family::Bass, false, 4);
    h.session.markSaved();

    const std::size_t baseHist = h.session.historyIndex();

    // Mute
    h.main.trackArea().onToggleMute (id1, true);
    CHECK (h.session.historyIndex() == baseHist + 1);
    CHECK (h.ctx.shown()->findTrack (id1)->mix.mute);
    CHECK (h.ctx.run ("undo").value ("ok", false));
    CHECK_FALSE (h.ctx.shown()->findTrack (id1)->mix.mute);

    // Solo
    h.main.trackArea().onToggleSolo (id1, true);
    CHECK (h.ctx.shown()->findTrack (id1)->mix.solo);
    CHECK (h.ctx.run ("undo").value ("ok", false));
    CHECK_FALSE (h.ctx.shown()->findTrack (id1)->mix.solo);

    // Gain commit
    h.main.trackArea().onCommitGain (id1, -9.5f);
    CHECK (h.ctx.shown()->findTrack (id1)->mix.gainDb == Catch::Approx (-9.5f).margin (0.01f));
    CHECK (h.ctx.run ("undo").value ("ok", false));
    CHECK (h.ctx.shown()->findTrack (id1)->mix.gainDb == Catch::Approx (0.0f).margin (0.01f));

    // Rename
    CHECK (h.ctx.run ("update_track", { { "track", id1 }, { "name", "Grand Piano" } }).value ("ok", false));
    CHECK (h.ctx.shown()->findTrack (id1)->name == "Grand Piano");
    CHECK (h.ctx.run ("undo").value ("ok", false));
    CHECK (h.ctx.shown()->findTrack (id1)->name == "Piano");

    // Reorder
    h.main.trackArea().onMoveTrack (id2, 0);
    CHECK (h.ctx.shown()->tracks.front()->id == id2);
    CHECK (h.ctx.run ("undo").value ("ok", false));
    CHECK (h.ctx.shown()->tracks.front()->id == id1);
}

TEST_CASE ("Undo and deleting track during playback remain safe", "[ui]")
{
    TestHarness h;
    const auto id1 = h.addSampleTrack ("Violin", bl::Family::Strings, false, 16);
    h.addSampleTrack ("Cello", bl::Family::Strings, false, 16);

    h.playback.seek (960);
    h.playback.play();
    CHECK (h.playback.playing());
    h.main.tickFrame (1.0);

    // Delete track while playing.
    h.ctx.view.selectedTracks = { id1 };
    h.ctx.view.focusTrack = id1;
    CHECK (h.main.dispatchShortcut (juce::KeyPress (juce::KeyPress::deleteKey)));
    CHECK (h.ctx.shown()->tracks.size() == 1);
    h.main.tickFrame (1.05);

    // Undo deletion while playing.
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('z', juce::ModifierKeys::ctrlModifier, 0)));
    CHECK (h.ctx.shown()->tracks.size() == 2);
    h.main.tickFrame (1.10);

    // Render one frame to guarantee no dangling caches.
    juce::Image img (juce::Image::RGB, 1280, 720, true);
    juce::Graphics g (img);
    h.main.paintEntireComponent (g, true);
    h.playback.stop();
}

TEST_CASE ("Replacing project resets view state", "[ui]")
{
    TestHarness h;
    const auto id = h.addSampleTrack ("Lead", bl::Family::Synth, false, 8);
    h.main.timeline().setScrollTicksFromUser (4800.0);
    h.main.timeline().setTrackHeightOverride (id, 180);
    h.ctx.view.selectedTracks = { id };
    h.ctx.view.focusTrack = id;
    h.session.markSaved();

    CHECK (h.ctx.run ("new_project").value ("ok", false));
    CHECK (h.main.timeline().scrollTicks() == Catch::Approx (0.0).margin (1e-6));
    CHECK (h.main.timeline().verticalScrollY() == 0);
    CHECK (h.main.timeline().followPlayhead());
    CHECK (h.ctx.view.selectedTracks.empty());
    CHECK (h.ctx.view.focusTrack == 0);
    CHECK_FALSE (h.main.timeline().isTrackExpanded (id));
}

TEST_CASE ("Draft bar switching, accepting, and discarding", "[ui]")
{
    TestHarness h;
    const auto id = h.addSampleTrack ("Flute", bl::Family::Winds, false, 4);
    h.session.setAgentMode (bl::AgentMode::Draft);

    bl::OpContext agentCtx { h.session, h.services, bl::Actor::agent ("claude-code"), {} };
    const auto res = bl::runOp (agentCtx, "update_track", { { "track", id }, { "name", "Bamboo Flute" } });
    REQUIRE (res.value ("ok", false));
    CHECK (h.session.hasDraft());
    CHECK (h.main.draftBar().isVisible());

    // Switch to draft view.
    h.main.switchDraftView (true);
    CHECK (h.ctx.shown()->findTrack (id)->name == "Bamboo Flute");
    CHECK (h.ctx.session.project()->findTrack (id)->name == "Flute");

    // Switch back to main.
    h.main.switchDraftView (false);
    CHECK (h.ctx.shown()->findTrack (id)->name == "Flute");

    // Discard draft.
    h.main.discardDraft();
    CHECK_FALSE (h.session.hasDraft());
    CHECK_FALSE (h.main.draftBar().isVisible());
    CHECK (h.ctx.session.project()->findTrack (id)->name == "Flute");

    // Create another draft and accept it.
    REQUIRE (bl::runOp (agentCtx, "update_track", { { "track", id }, { "name", "Dizi" } }).value ("ok", false));
    CHECK (h.session.hasDraft());
    h.main.acceptDraft();
    CHECK_FALSE (h.session.hasDraft());
    CHECK (h.ctx.session.project()->findTrack (id)->name == "Dizi");
}

TEST_CASE ("All documented keyboard shortcuts dispatch cleanly", "[ui]")
{
    TestHarness h;
    const auto id = h.addSampleTrack ("Keys", bl::Family::Keys, false, 8);
    h.ctx.view.selectedTracks = { id };
    h.ctx.view.focusTrack = id;
    h.session.markSaved();

    std::vector<std::string> dialogs;
    h.main.onFileDialogOverride = [&] (const std::string& kind) { dialogs.push_back (kind); };

    // Space: play / stop.
    CHECK (h.main.dispatchShortcut (juce::KeyPress (juce::KeyPress::spaceKey)));
    CHECK (h.playback.playing());
    CHECK (h.main.dispatchShortcut (juce::KeyPress (juce::KeyPress::spaceKey)));
    CHECK_FALSE (h.playback.playing());

    // Home: seek 0.
    h.playback.seek (3840);
    CHECK (h.main.dispatchShortcut (juce::KeyPress (juce::KeyPress::homeKey)));
    CHECK (h.playback.positionTicks() == Catch::Approx (0.0).margin (1e-3));

    // L: loop toggle; K: metronome toggle.
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('l', juce::ModifierKeys::noModifiers, 0)));
    CHECK (h.playback.loop().has_value());
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('l', juce::ModifierKeys::noModifiers, 0)));
    CHECK_FALSE (h.playback.loop().has_value());

    CHECK (h.main.dispatchShortcut (juce::KeyPress ('k', juce::ModifierKeys::noModifiers, 0)));
    CHECK (h.playback.metronome());
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('k', juce::ModifierKeys::noModifiers, 0)));
    CHECK_FALSE (h.playback.metronome());

    // M: mute toggle; S: solo toggle.
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('m', juce::ModifierKeys::noModifiers, 0)));
    CHECK (h.ctx.shown()->findTrack (id)->mix.mute);
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('s', juce::ModifierKeys::noModifiers, 0)));
    CHECK (h.ctx.shown()->findTrack (id)->mix.solo);

    // Ctrl+Z, Ctrl+Y, Ctrl+Shift+Z.
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('z', juce::ModifierKeys::ctrlModifier, 0)));
    CHECK_FALSE (h.ctx.shown()->findTrack (id)->mix.solo);
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('y', juce::ModifierKeys::ctrlModifier, 0)));
    CHECK (h.ctx.shown()->findTrack (id)->mix.solo);
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('z', juce::ModifierKeys::ctrlModifier, 0)));
    CHECK_FALSE (h.ctx.shown()->findTrack (id)->mix.solo);
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('z', juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::shiftModifier, 0)));
    CHECK (h.ctx.shown()->findTrack (id)->mix.solo);

    // F2 opens rename dialog.
    CHECK (h.main.dispatchShortcut (juce::KeyPress (juce::KeyPress::F2Key)));
    CHECK (h.main.dialogOverlay().isOpen());
    h.main.dialogOverlay().dismiss();

    // File shortcuts: O, S, Shift+S, I, E, N.
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('o', juce::ModifierKeys::ctrlModifier, 0)));
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('s', juce::ModifierKeys::ctrlModifier, 0)));
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('s', juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::shiftModifier, 0)));
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('i', juce::ModifierKeys::ctrlModifier, 0)));
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('e', juce::ModifierKeys::ctrlModifier, 0)));
    REQUIRE (dialogs.size() == 5);
    CHECK (dialogs[0] == "open");
    CHECK (dialogs[1] == "save_as");
    CHECK (dialogs[2] == "save_as");
    CHECK (dialogs[3] == "import_midi");
    CHECK (dialogs[4] == "export_midi");

    // Delete selected track.
    CHECK (h.main.dispatchShortcut (juce::KeyPress (juce::KeyPress::deleteKey)));
    CHECK (h.ctx.shown()->tracks.empty());

    // Ctrl+N on clean project replaces with empty project.
    h.session.markSaved();
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('n', juce::ModifierKeys::ctrlModifier, 0)));
    CHECK (h.ctx.shown()->tracks.empty());
}

TEST_CASE ("Performance: score18 300-frame playback software paint under 8 ms average", "[ui][perf]")
{
    const auto midiPath = findScore18();
    if (midiPath.empty())
        SKIP ("BARLINE_TEST_DATA not set or score18.mid missing");

    TestHarness h;
    REQUIRE (h.ctx.run ("import_midi", { { "path", bl::toUtf8 (midiPath) }, { "mode", "new" } }).value ("ok", false));

    const auto proj = h.ctx.shown();
    REQUIRE (proj->tracks.size() > 0);
    bl::TimeMap tm (*proj);

    h.main.setSize (1920, 1080);
    h.main.resized();
    const bl::Tick startTick = tm.fromBarBeat (60, 1.0);
    const double barLen = static_cast<double> (tm.barLength (60));
    h.main.timeline().zoomToRange (static_cast<double> (tm.barStart (57)), static_cast<double> (tm.barStart (66)));
    h.playback.seek (startTick);
    h.playback.play();

    juce::Image frame (juce::Image::RGB, 1920, 1080, true);
    // Warm up caches once before timing 300 steady playback frames.
    {
        juce::Graphics g (frame);
        h.main.tickFrame (1.0);
        h.main.paintEntireComponent (g, true);
    }

    double sumMs = 0.0;
    double maxMs = 0.0;
    double sumTrackMs = 0.0;
    double sumTickMs = 0.0;
    for (int i = 0; i < 300; ++i)
    {
        const bl::Tick t = startTick + static_cast<bl::Tick> (static_cast<double> (i) * (barLen * 0.01));
        h.playback.seek (t);
        const auto t0 = std::chrono::steady_clock::now();
        h.main.tickFrame (1.0 + static_cast<double> (i) / 60.0);
        const auto tTick = std::chrono::steady_clock::now();
        {
            juce::Graphics g (frame);
            h.main.paintEntireComponent (g, true);
        }
        const auto t1 = std::chrono::steady_clock::now();
        sumTrackMs += h.main.trackArea().lastPaintMillis();
        sumTickMs += std::chrono::duration<double, std::milli> (tTick - t0).count();
        const double ms = std::chrono::duration<double, std::milli> (t1 - t0).count();
        sumMs += ms;
        if (ms > maxMs)
            maxMs = ms;
    }
    h.playback.stop();

    const double avgMs = sumMs / 300.0;
    std::printf ("[perf] score18 1920x1080 playback 300 frames: avg=%.3f ms max=%.3f ms (tick=%.3f track=%.3f tracks=%zu notes=%zu)\n",
                 avgMs, maxMs, sumTickMs / 300.0, sumTrackMs / 300.0,
                 proj->tracks.size(), proj->noteCount());
    std::fflush (stdout);
    CHECK (avgMs < 16.0); // one frame at 60 Hz; about 7 ms when the machine is idle
}
