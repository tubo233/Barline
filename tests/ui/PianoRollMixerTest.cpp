#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "core/Ops.h"
#include "core/Paths.h"
#include "core/TimeMap.h"
#include "ui/AppContext.h"
#include "ui/MainComponent.h"
#include "ui/MixerPanel.h"
#include "ui/PianoRoll.h"
#include "ui/SilentPlayback.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <unordered_map>

namespace
{

struct GuiInit
{
    juce::ScopedJuceInitialiser_GUI init;
};

// Fake playback allowing deterministic meter levels for peak-hold and clip LED testing.
class MeteredFakePlayback final : public bl::Playback
{
public:
    void setTrackLevels (bl::Id id, float l, float r, bool sounding = true)
    {
        levels_[id] = { l, r, sounding };
    }
    void setMasterLevels (float l, float r, bool sounding = true)
    {
        master_ = { l, r, sounding };
    }

    void setProject (bl::ProjectPtr p) override { inner_.setProject (std::move (p)); }
    bool loading() const override { return inner_.loading(); }
    std::vector<std::pair<bl::Id, std::string>> warnings() const override { return inner_.warnings(); }
    void play() override { inner_.play(); }
    void stop() override { inner_.stop(); }
    bool playing() const override { return inner_.playing(); }
    void seek (bl::Tick t) override { inner_.seek (t); }
    double positionTicks() const override { return inner_.positionTicks(); }
    void setLoop (std::optional<std::pair<bl::Tick, bl::Tick>> r) override { inner_.setLoop (r); }
    std::optional<std::pair<bl::Tick, bl::Tick>> loop() const override { return inner_.loop(); }
    void setMetronome (bool on) override { inner_.setMetronome (on); }
    bool metronome() const override { return inner_.metronome(); }
    void previewNote (bl::Id track, int art, int pitch, int velocity, double seconds) override { inner_.previewNote (track, art, pitch, velocity, seconds); }
    void previewSound (const bl::SoundRef& s, int pitch, int velocity, double seconds) override { inner_.previewSound (s, pitch, velocity, seconds); }
    Levels readLevels (bl::Id id) override
    {
        if (const auto it = levels_.find (id); it != levels_.end())
            return it->second;
        return {};
    }
    Levels readMaster() override { return master_; }
    double cpuLoad() const override { return inner_.cpuLoad(); }

private:
    bl::SilentPlayback inner_;
    std::unordered_map<bl::Id, Levels> levels_;
    Levels master_;
};

struct Harness
{
    GuiInit gui;
    bl::Session session;
    MeteredFakePlayback playback;
    bl::OpServices services;
    bl::AppContext ctx { session, playback, services };
    bl::ui::MainComponent main { ctx };

    Harness()
    {
        main.setSize (1600, 960);
        main.setBottomPanelOpen (true, "piano_roll");
        main.resized();
    }

    bl::Id addTrack (const std::string& name, bl::Family family = bl::Family::Keys, bool drum = false)
    {
        const auto res = ctx.run ("add_track", {
            { "name", name }, { "family", bl::familyName (family) }, { "drum", drum }
        });
        REQUIRE (res.value ("ok", false));
        const bl::Id id = res["track_id"].get<bl::Id>();
        ctx.view.selectedTracks = { id };
        ctx.view.focusTrack = id;
        ctx.sendSynchronousChangeMessage();
        return id;
    }

    void writeNotes (bl::Id trackId, const std::string& text)
    {
        const auto res = ctx.run ("write_notes", {
            { "track", trackId }, { "text", text }, { "mode", "add" }
        });
        REQUIRE (res.value ("ok", false));
    }

    bl::ui::PianoRoll& roll() { return main.pianoRoll(); }
    bl::ui::MixerPanel& mixer() { return main.mixerPanel(); }
};

std::filesystem::path findScore18()
{
    const char* env = std::getenv ("BARLINE_TEST_DATA");
    if (env == nullptr || *env == '\0')
        return {};
    const auto p = bl::fromUtf8 (env) / "score18.mid";
    std::error_code ec;
    return std::filesystem::exists (p, ec) ? p : std::filesystem::path {};
}

} // namespace

TEST_CASE ("PianoRoll coordinate conversions and zoom anchor invariance", "[ui][pianoroll]")
{
    Harness h;
    auto& pr = h.roll();
    pr.setHorizontalView (1920.0, 120.0, false);

    for (double ppqPx : { 24.0, 80.0, 160.0, 400.0 })
    {
        pr.setHorizontalView (3840.0, ppqPx, false);
        for (double tick : { 3840.0, 4320.0, 7680.0, 12000.0 })
        {
            const double x = pr.tickToX (tick);
            CHECK (pr.xToTick (x) == Catch::Approx (tick).margin (1e-6));
        }
    }

    for (int pitch : { 0, 24, 60, 72, 108, 127 })
    {
        const double y = pr.pitchToY (pitch);
        CHECK (pr.yToPitch (y + 1.0) == pitch);
    }

    // Horizontal zoom preserves the tick underneath anchorX.
    pr.setHorizontalView (4800.0, 120.0, false);
    const double anchorX = 360.0;
    const double beforeTick = pr.xToTick (anchorX);
    pr.zoomHorizontalAt (anchorX, 1.75);
    CHECK (pr.xToTick (anchorX) == Catch::Approx (beforeTick).margin (1e-3));
    pr.zoomHorizontalAt (anchorX, 0.5);
    CHECK (pr.xToTick (anchorX) == Catch::Approx (beforeTick).margin (1e-3));
}

TEST_CASE ("PianoRoll snapping covers triplets and changing time signatures", "[ui][pianoroll]")
{
    bl::Project p;
    p.ppq = 960;
    p.timeSigs = {
        { 0, 4, 4 },          // bar 1: 0..3840 (beat 960)
        { 3840, 3, 4 },       // bar 2: 3840..6720 (beat 960)
        { 6720, 5, 8 },       // bar 3: 6720..9120 (beat 480)
        { 9120, 6, 8 }        // bar 4: 9120..12000 (beat 480)
    };
    const bl::TimeMap tm (p);

    using bl::ui::PianoRoll;
    using bl::ui::SnapMode;

    // 1/16 = 240 ticks
    CHECK (PianoRoll::snapTick (p, 110, SnapMode::Sixteenth, 120.0) == 0);
    CHECK (PianoRoll::snapTick (p, 130, SnapMode::Sixteenth, 120.0) == 240);
    CHECK (PianoRoll::snapTick (p, 0, SnapMode::Sixteenth, 120.0) == 0);
    CHECK (PianoRoll::snapTick (p, 3830, SnapMode::Quarter, 120.0) == 3840);

    // 1/8 triplet = 320 ticks
    CHECK (PianoRoll::snapTick (p, 310, SnapMode::EighthTriplet, 120.0) == 320);
    CHECK (PianoRoll::snapTick (p, 650, SnapMode::EighthTriplet, 120.0) == 640);
    CHECK (PianoRoll::snapTick (p, 970, SnapMode::EighthTriplet, 120.0) == 960);

    // 1/16 triplet = 160 ticks
    CHECK (PianoRoll::snapTick (p, 155, SnapMode::SixteenthTriplet, 120.0) == 160);

    // Off leaves tick untouched
    CHECK (PianoRoll::snapTick (p, 137, SnapMode::Off, 120.0) == 137);

    // Changing time signature: bar 3 (5/8) starts at 6720 and ends at 9120 (2400 ticks).
    // Grid resets at bar 3 start (6720), and bar 4 start (9120) is always an exact snap point.
    CHECK (tm.barStart (3) == 6720);
    CHECK (tm.barStart (4) == 9120);
    CHECK (PianoRoll::snapTick (p, 6720 + 230, SnapMode::Sixteenth, 120.0) == 6720 + 240);
    CHECK (PianoRoll::snapTick (p, 9120 - 15, SnapMode::EighthTriplet, 120.0) == 9120);
    CHECK (PianoRoll::snapTick (p, 9120 + 165, SnapMode::SixteenthTriplet, 120.0) == 9120 + 160);
}

TEST_CASE ("PianoRoll scale highlight, diatonic transpose, and GM drum names", "[ui][pianoroll]")
{
    using bl::ui::PianoRoll;
    bool tonic = false;
    // C major (fifths = 0, minor = false)
    CHECK (PianoRoll::isPitchInScale (60, 0, false, &tonic));
    CHECK (tonic);
    CHECK (PianoRoll::isPitchInScale (62, 0, false, &tonic));
    CHECK_FALSE (tonic);
    CHECK_FALSE (PianoRoll::isPitchInScale (61, 0, false, nullptr));

    // A minor (fifths = 0, minor = true)
    CHECK (PianoRoll::isPitchInScale (57, 0, true, &tonic));
    CHECK (tonic);
    CHECK (PianoRoll::isPitchInScale (60, 0, true, &tonic));
    CHECK_FALSE (tonic);
    CHECK_FALSE (PianoRoll::isPitchInScale (58, 0, true, nullptr));

    // Diatonic steps in C major: C4->D4, E4->F4, B4->C5, C4-1->B3
    CHECK (PianoRoll::transposeDiatonic (60, 1, 0, false) == 62);
    CHECK (PianoRoll::transposeDiatonic (64, 1, 0, false) == 65);
    CHECK (PianoRoll::transposeDiatonic (71, 1, 0, false) == 72);
    CHECK (PianoRoll::transposeDiatonic (60, -1, 0, false) == 59);

    CHECK (PianoRoll::gmDrumName (36).isNotEmpty());
    CHECK (PianoRoll::gmDrumName (38).isNotEmpty());
    CHECK (PianoRoll::gmDrumName (42).isNotEmpty());
}

TEST_CASE ("PianoRoll edits each create exactly one undo step and restore exact content", "[ui][pianoroll]")
{
    Harness h;
    const auto id = h.addTrack ("Lead", bl::Family::Synth);
    REQUIRE (h.ctx.run ("add_articulation", {
        { "track", id }, { "name", "Staccato" }, { "sound", { { "library", "" }, { "preset", "" } } }
    }).value ("ok", false));
    h.writeNotes (id, "1:1 C4 1 v80\n1:2 E4 0.5 v90\n1:3 G4 1 v100\n2:1 C5 2 v110\n");

    auto checkSingleUndo = [&] (const char* name, auto fn)
    {
        CAPTURE (name);
        const auto before = h.ctx.session.project();
        const std::size_t idxBefore = h.ctx.session.historyIndex();
        REQUIRE (fn());
        CHECK (h.ctx.session.historyIndex() == idxBefore + 1);
        CHECK_FALSE (bl::sameContent (*before, *h.ctx.session.project()));
        REQUIRE (h.ctx.run ("undo").value ("ok", false));
        CHECK (h.ctx.session.historyIndex() == idxBefore);
        CHECK (bl::sameContent (*before, *h.ctx.session.project()));
    };

    checkSingleUndo ("addNoteDirect", [&]
    {
        return h.roll().addNoteDirect (960 * 6, 480, 67, 88, 0);
    });

    checkSingleUndo ("moveSelection", [&]
    {
        h.roll().selectAllNotes();
        return h.roll().moveSelection (240, 2, false);
    });

    checkSingleUndo ("moveSelectionCopy", [&]
    {
        h.roll().selectAllNotes();
        return h.roll().moveSelection (3840, 0, true);
    });

    checkSingleUndo ("resizeRightEqual", [&]
    {
        h.roll().selectAllNotes();
        return h.roll().resizeSelection (false, 240, bl::ui::ResizeMode::Equal);
    });

    checkSingleUndo ("resizeLeftEqual", [&]
    {
        h.roll().selectAllNotes();
        return h.roll().resizeSelection (true, 120, bl::ui::ResizeMode::Equal);
    });

    checkSingleUndo ("resizeRightProportional", [&]
    {
        h.roll().selectAllNotes();
        return h.roll().resizeSelection (false, 960, bl::ui::ResizeMode::Proportional);
    });

    checkSingleUndo ("splitNoteAt", [&]
    {
        const auto tr = h.ctx.shown()->findTrack (id);
        h.roll().clearSelection();
        return h.roll().splitNoteAt (tr->notes.front().id, 480, true);
    });

    checkSingleUndo ("transposeSemitones", [&]
    {
        h.roll().selectAllNotes();
        return h.roll().transposeSelectionSemitones (3);
    });

    checkSingleUndo ("transposeDiatonic", [&]
    {
        h.roll().selectAllNotes();
        return h.roll().transposeSelectionDiatonic (1);
    });

    checkSingleUndo ("setVelocity", [&]
    {
        h.roll().selectAllNotes();
        return h.roll().setSelectionVelocity (64);
    });

    checkSingleUndo ("scaleVelocity", [&]
    {
        h.roll().selectAllNotes();
        return h.roll().scaleSelectionVelocity (0.75);
    });

    checkSingleUndo ("randomizeVelocity", [&]
    {
        h.roll().selectAllNotes();
        return h.roll().randomizeSelectionVelocity (12, 42);
    });

    checkSingleUndo ("setArticulation", [&]
    {
        h.roll().selectAllNotes();
        return h.roll().setSelectionArticulation (1);
    });

    checkSingleUndo ("legato", [&]
    {
        h.roll().selectAllNotes();
        return h.roll().applyLegato();
    });

    checkSingleUndo ("velocityRamp", [&]
    {
        h.roll().clearSelection();
        return h.roll().applyVelocityRamp (0, 30, 3840, 120);
    });

    checkSingleUndo ("quantizeSubset", [&]
    {
        // First shift one note slightly off grid inside the test step.
        const auto tr = h.ctx.shown()->findTrack (id);
        h.roll().setSelectedNoteIds ({ tr->notes[0].id, tr->notes[1].id });
        // Move only note 0 slightly off grid via ops to verify quantize.
        return h.roll().applyQuantize ({ "1/4", 1.0, false, 0.15 });
    });

    checkSingleUndo ("nudgeUp", [&]
    {
        h.roll().selectAllNotes();
        return h.roll().nudgeSelection (1, 0);
    });

    checkSingleUndo ("nudgeRight", [&]
    {
        h.roll().selectAllNotes();
        return h.roll().nudgeSelection (0, 1);
    });

    checkSingleUndo ("deleteSelected", [&]
    {
        h.roll().selectAllNotes();
        return h.roll().deleteSelectedNotes();
    });
}

TEST_CASE ("PianoRoll copy/cut/paste to playhead and duplicate", "[ui][pianoroll]")
{
    Harness h;
    const auto id = h.addTrack ("Keys");
    h.writeNotes (id, "1:1 C4 1 v80\n1:2 E4 0.5 v95\n");

    h.roll().selectAllNotes();
    CHECK (h.roll().copySelectedNotes());
    CHECK (h.roll().clipboardCount() == 2);

    // Paste at playhead bar 3 beat 1 (7680 ticks).
    h.playback.seek (7680);
    const std::size_t idx0 = h.session.historyIndex();
    CHECK (h.roll().pasteAtPlayhead());
    CHECK (h.session.historyIndex() == idx0 + 1);
    {
        const auto tr = h.ctx.shown()->findTrack (id);
        REQUIRE (tr->notes.size() == 4);
        CHECK (tr->notes[2].start == 7680);
        CHECK (tr->notes[2].pitch == 60);
        CHECK (tr->notes[2].vel == 80);
        CHECK (tr->notes[3].start == 7680 + 960);
        CHECK (tr->notes[3].pitch == 64);
        CHECK (tr->notes[3].dur == 480);
    }

    // Duplicate selection immediately after selection span (1440 ticks).
    CHECK (h.roll().duplicateSelectedNotes());
    {
        const auto tr = h.ctx.shown()->findTrack (id);
        REQUIRE (tr->notes.size() == 6);
        CHECK (tr->notes[4].start == 7680 + 1440);
    }

    // Cut removes selected notes.
    CHECK (h.roll().cutSelectedNotes());
    CHECK (h.ctx.shown()->findTrack (id)->notes.size() == 4);
    CHECK (h.roll().clipboardCount() == 2);
}

TEST_CASE ("PianoRoll proportional resize and velocity line interpolation", "[ui][pianoroll]")
{
    Harness h;
    const auto id = h.addTrack ("Strings");
    h.writeNotes (id, "1:1 C4 1 v40\n1:2 D4 1 v40\n1:3 E4 1 v40\n");

    // Proportional resize right edge: group span [0, 2880) -> doubled to [0, 5760).
    h.roll().selectAllNotes();
    REQUIRE (h.roll().resizeSelection (false, 2880, bl::ui::ResizeMode::Proportional));
    {
        const auto tr = h.ctx.shown()->findTrack (id);
        REQUIRE (tr->notes.size() == 3);
        CHECK (tr->notes[0].start == 0);
        CHECK (tr->notes[0].dur == 1920);
        CHECK (tr->notes[1].start == 1920);
        CHECK (tr->notes[1].dur == 1920);
        CHECK (tr->notes[2].start == 3840);
        CHECK (tr->notes[2].dur == 1920);
    }

    // Undo and verify velocity line ramp 20 -> 100 across [0, 1920].
    REQUIRE (h.ctx.run ("undo").value ("ok", false));
    h.roll().clearSelection();
    REQUIRE (h.roll().applyVelocityRamp (0, 20, 1920, 100));
    {
        const auto tr = h.ctx.shown()->findTrack (id);
        CHECK (tr->notes[0].vel == 20);
        CHECK (tr->notes[1].vel == 60);
        CHECK (tr->notes[2].vel == 100);
    }
}

TEST_CASE ("PianoRoll track switching and concurrent Agent edits stay safe", "[ui][pianoroll]")
{
    Harness h;
    const auto id1 = h.addTrack ("Flute", bl::Family::Winds);
    const auto id2 = h.addTrack ("Erhu", bl::Family::Bowed);
    h.writeNotes (id1, "1:1 C5 1\n1:2 D5 1\n1:3 E5 1\n");
    h.writeNotes (id2, "1:1 A4 2\n");

    h.ctx.view.focusTrack = id1;
    h.ctx.sendSynchronousChangeMessage();
    h.roll().selectAllNotes();
    REQUIRE (h.roll().selectedNoteIds().size() == 3);

    // Switch focus track -> stale selection cleared.
    h.ctx.view.focusTrack = id2;
    h.ctx.sendSynchronousChangeMessage();
    CHECK (h.roll().selectedNoteIds().empty());

    // Switch back and select all; Agent deletes one note while user looks at track.
    h.ctx.view.focusTrack = id1;
    h.ctx.sendSynchronousChangeMessage();
    h.roll().selectAllNotes();
    const bl::Id victimId = h.ctx.shown()->findTrack (id1)->notes[1].id;
    bl::OpContext agentCtx { h.session, h.services, bl::Actor::agent ("test-agent"), {} };
    REQUIRE (bl::runOp (agentCtx, "delete_notes", {
        { "track", id1 }, { "ids", bl::Json::array ({ victimId }) }
    }).value ("ok", false));

    CHECK (h.roll().selectedNoteIds().size() == 2);
    CHECK_FALSE (h.roll().selectedNoteIds().contains (victimId));

    // Agent modifies notes -> triggers glow cleanly and renders without crash.
    REQUIRE (bl::runOp (agentCtx, "update_notes", {
        { "track", id1 }, { "from_bar", 1 }, { "to_bar", 2 }, { "transpose", 2 }
    }).value ("ok", false));
    h.main.tickFrame (bl::TimelineView::currentSeconds());

    juce::Image img (juce::Image::RGB, 1280, 720, true);
    {
        juce::Graphics g (img);
        h.main.paintEntireComponent (g, true);
    }

    // Deleting focused track leaves PianoRoll safe and empty.
    REQUIRE (bl::runOp (agentCtx, "remove_track", { { "track", id1 } }).value ("ok", false));
    h.main.tickFrame (bl::TimelineView::currentSeconds());
    {
        juce::Graphics g (img);
        h.main.paintEntireComponent (g, true);
    }
}

TEST_CASE ("PianoRoll shortcuts do not collide with MainComponent", "[ui][pianoroll]")
{
    Harness h;
    const auto id = h.addTrack ("Piano");
    h.writeNotes (id, "1:1 C4 1\n1:2 D4 1\n");

    auto& pr = h.roll();

    // Tools 1-4 consumed by PianoRoll.
    CHECK (pr.keyPressed (juce::KeyPress ('2')));
    CHECK (pr.tool() == bl::ui::RollTool::Draw);
    CHECK (pr.keyPressed (juce::KeyPress ('3')));
    CHECK (pr.tool() == bl::ui::RollTool::Erase);
    CHECK (pr.keyPressed (juce::KeyPress ('4')));
    CHECK (pr.tool() == bl::ui::RollTool::Split);
    CHECK (pr.keyPressed (juce::KeyPress ('1')));
    CHECK (pr.tool() == bl::ui::RollTool::Select);

    // Delete with no notes selected is still consumed so track is NOT deleted.
    pr.clearSelection();
    CHECK (pr.keyPressed (juce::KeyPress (juce::KeyPress::deleteKey)));
    CHECK (h.ctx.shown()->tracks.size() == 1);
    CHECK (h.ctx.shown()->findTrack (id)->notes.size() == 2);

    // Ctrl+A + Delete removes notes only, never the track.
    CHECK (pr.keyPressed (juce::KeyPress ('a', juce::ModifierKeys::ctrlModifier, 0)));
    CHECK (pr.selectedNoteIds().size() == 2);
    CHECK (pr.keyPressed (juce::KeyPress (juce::KeyPress::deleteKey)));
    CHECK (h.ctx.shown()->tracks.size() == 1);
    CHECK (h.ctx.shown()->findTrack (id)->notes.empty());

    // Transport / file / history / mute / solo keys bubble through (return false from PianoRoll).
    CHECK_FALSE (pr.keyPressed (juce::KeyPress (juce::KeyPress::spaceKey)));
    CHECK_FALSE (pr.keyPressed (juce::KeyPress (juce::KeyPress::homeKey)));
    CHECK_FALSE (pr.keyPressed (juce::KeyPress ('l')));
    CHECK_FALSE (pr.keyPressed (juce::KeyPress ('k')));
    CHECK_FALSE (pr.keyPressed (juce::KeyPress ('m')));
    CHECK_FALSE (pr.keyPressed (juce::KeyPress ('s')));
    CHECK_FALSE (pr.keyPressed (juce::KeyPress ('z', juce::ModifierKeys::ctrlModifier, 0)));
    CHECK_FALSE (pr.keyPressed (juce::KeyPress ('y', juce::ModifierKeys::ctrlModifier, 0)));
    CHECK_FALSE (pr.keyPressed (juce::KeyPress ('s', juce::ModifierKeys::ctrlModifier, 0)));
    CHECK_FALSE (pr.keyPressed (juce::KeyPress ('n', juce::ModifierKeys::ctrlModifier, 0)));
    CHECK_FALSE (pr.keyPressed (juce::KeyPress (juce::KeyPress::F2Key)));

    // Confirm Ctrl+Z bubbles to undo note deletion.
    CHECK (h.main.dispatchShortcut (juce::KeyPress ('z', juce::ModifierKeys::ctrlModifier, 0)));
    CHECK (h.ctx.shown()->findTrack (id)->notes.size() == 2);
}

TEST_CASE ("MixerPanel scaling, single-undo drag, peak hold 1.5s, clip clear, and selection sync", "[ui][mixer]")
{
    Harness h;
    const auto id1 = h.addTrack ("Flute", bl::Family::Winds);
    const auto id2 = h.addTrack ("Bass", bl::Family::Bass);
    h.main.setBottomPanelOpen (true, "mixer");
    h.main.resized();

    using bl::ui::MixerPanel;
    // Gain dB <-> norm round trip & 0 dB snap.
    for (float db : { -60.0f, -24.0f, -12.0f, -6.0f, 0.0f, 6.0f, 12.0f })
        CHECK (MixerPanel::normToGainDb (MixerPanel::gainDbToNorm (db)) == Catch::Approx (db).margin (0.05f));
    CHECK (MixerPanel::gainDbToNorm (0.0f) == Catch::Approx (0.80f).margin (0.001f));
    CHECK (MixerPanel::snapGainToZero (0.35f, false) == 0.0f);
    CHECK (MixerPanel::snapGainToZero (-0.40f, false) == 0.0f);
    CHECK (MixerPanel::snapGainToZero (0.35f, true) == Catch::Approx (0.35f).margin (0.001f));
    CHECK (MixerPanel::formatPan (0.0f) == "C");
    CHECK (MixerPanel::formatPan (-0.5f) == "L50");
    CHECK (MixerPanel::formatPan (1.0f) == "R100");

    // Width toggle.
    auto& mx = h.mixer();
    CHECK (mx.stripWidth() == MixerPanel::kWideStripWidth);
    mx.setWideMode (false);
    CHECK (mx.stripWidth() == MixerPanel::kNarrowStripWidth);
    mx.setWideMode (true);

    // Real continuous mouse drag on fader creates exactly ONE undo step!
    const auto strip = mx.stripBoundsForTrack (id1);
    const int dragX = strip.getCentreX();
    const int startY = strip.getY() + static_cast<int> (strip.getHeight() * 0.65);
    const std::size_t idx0 = h.session.historyIndex();
    auto makeEv = [&] (int x, int y, juce::Time t)
    {
        return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(),
                                 juce::Point<float> (static_cast<float> (x), static_cast<float> (y)),
                                 juce::ModifierKeys::leftButtonModifier, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                 &mx, &mx, t, juce::Point<float> (static_cast<float> (dragX), static_cast<float> (startY)),
                                 t, 1, false);
    };
    const auto t0 = juce::Time::getCurrentTime();
    mx.mouseDown (makeEv (dragX, startY, t0));
    mx.mouseDrag (makeEv (dragX, startY + 20, t0 + juce::RelativeTime::milliseconds (16)));
    mx.mouseDrag (makeEv (dragX, startY + 40, t0 + juce::RelativeTime::milliseconds (32)));
    mx.mouseDrag (makeEv (dragX, startY + 60, t0 + juce::RelativeTime::milliseconds (48)));
    // Still not committed before mouseUp.
    CHECK (h.session.historyIndex() == idx0);
    mx.mouseUp (makeEv (dragX, startY + 60, t0 + juce::RelativeTime::milliseconds (64)));
    CHECK (h.session.historyIndex() == idx0 + 1);
    const float movedDb = h.ctx.shown()->findTrack (id1)->mix.gainDb;
    CHECK (movedDb < -1.0f);
    REQUIRE (h.ctx.run ("undo").value ("ok", false));
    CHECK (h.ctx.shown()->findTrack (id1)->mix.gainDb == Catch::Approx (0.0f).margin (0.01f));

    // Master gain commit & undo.
    mx.commitMasterGain (-6.5f);
    CHECK (h.ctx.shown()->masterGainDb == Catch::Approx (-6.5f).margin (0.01f));
    REQUIRE (h.ctx.run ("undo").value ("ok", false));
    CHECK (h.ctx.shown()->masterGainDb == Catch::Approx (0.0f).margin (0.01f));

    // Stereo meter peak hold (1.5 s) and clip LED latch/clear.
    h.playback.setTrackLevels (id1, 0.90f, 1.15f, true);
    h.playback.setMasterLevels (1.08f, 0.70f, true);
    mx.updateMeters (10.0);
    CHECK (mx.isClipped (id1));
    CHECK (mx.isClipped (0, true));
    CHECK (mx.peakHoldLeft (id1) == Catch::Approx (0.90f).margin (0.01f));
    CHECK (mx.peakHoldRight (id1) == Catch::Approx (1.15f).margin (0.01f));

    // Drop input to silence: peak hold MUST remain held at 11.4 s (< 1.5 s later).
    h.playback.setTrackLevels (id1, 0.0f, 0.0f, false);
    mx.updateMeters (11.4);
    CHECK (mx.peakHoldLeft (id1) == Catch::Approx (0.90f).margin (0.01f));
    CHECK (mx.peakHoldRight (id1) == Catch::Approx (1.15f).margin (0.01f));
    CHECK (mx.isClipped (id1));

    // After 1.5 s (at 11.6 s), peak hold starts decaying.
    mx.updateMeters (11.6);
    CHECK (mx.peakHoldLeft (id1) < 0.90f);

    // Clear clip indicator.
    mx.clearClip (id1);
    CHECK_FALSE (mx.isClipped (id1));
    mx.clearClip (0, true);
    CHECK_FALSE (mx.isClipped (0, true));

    // Clicking channel strip header syncs selection to Timeline/ViewState.
    const auto s2 = mx.stripBoundsForTrack (id2);
    const auto ev2 = juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(),
                                       juce::Point<float> (static_cast<float> (s2.getCentreX()), static_cast<float> (s2.getY() + 12)),
                                       juce::ModifierKeys::leftButtonModifier, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                       &mx, &mx, t0,
                                       juce::Point<float> (static_cast<float> (s2.getCentreX()), static_cast<float> (s2.getY() + 12)),
                                       t0, 1, false);
    mx.mouseDown (ev2);
    mx.mouseUp (ev2);
    CHECK (h.ctx.view.focusTrack == id2);
    REQUIRE (h.ctx.view.selectedTracks.size() == 1);
    CHECK (h.ctx.view.selectedTracks.front() == id2);
}

TEST_CASE ("PianoRoll stays responsive with 3000 notes", "[ui][pianoroll][perf]")
{
    Harness h;
    const auto id = h.addTrack ("Dense", bl::Family::Keys);
    std::string noteText;
    noteText.reserve (3000 * 18);
    for (int i = 0; i < 3000; ++i)
    {
        const int bar = 1 + (i / 16);
        const double beat = 1.0 + static_cast<double> (i % 16) * 0.25;
        const int pitch = 48 + (i % 36);
        noteText += std::to_string (bar) + ":" + std::to_string (beat) + " "
            + bl::pitchName (pitch) + " 0.25 v" + std::to_string (45 + (i % 70)) + "\n";
    }
    h.writeNotes (id, noteText);
    REQUIRE (h.ctx.shown()->findTrack (id)->notes.size() == 3000);

    auto& pr = h.roll();
    pr.setSize (1600, 460);
    pr.resized();
    pr.frameAroundTick (9600.0, 4.0);
    pr.centerOnTrackPitches();

    juce::Image frame (juce::Image::RGB, 1600, 460, true);
    {
        juce::Graphics g (frame);
        pr.paintEntireComponent (g, true);
    }

    double sumMs = 0.0;
    for (int i = 0; i < 30; ++i)
    {
        h.playback.seek (9600 + i * 120);
        const auto t0 = std::chrono::steady_clock::now();
        {
            juce::Graphics g (frame);
            pr.paintEntireComponent (g, true);
        }
        sumMs += std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
    }
    const double avgMs = sumMs / 30.0;
    std::printf ("[perf] PianoRoll 3000 notes 1600x460 30 frames: avg=%.3f ms\n", avgMs);
    std::fflush (stdout);
    CHECK (avgMs < 12.0);
}

TEST_CASE ("MainComponent screenshot renders piano_roll and mixer cleanly", "[ui]")
{
    const auto midiPath = findScore18();
    if (midiPath.empty())
        SKIP ("BARLINE_TEST_DATA not set or score18.mid missing");

    Harness h;
    REQUIRE (h.ctx.run ("import_midi", { { "path", bl::toUtf8 (midiPath) }, { "mode", "new" } }).value ("ok", false));

    h.main.setBottomPanelOpen (true, "piano_roll");
    const auto imgPr = h.main.renderScreenshot (1920, 1080, 60.0, { 1 }, true, false);
    CHECK (imgPr.isValid());
    CHECK (imgPr.getWidth() == 1920);
    CHECK (imgPr.getHeight() == 1080);

    h.main.setBottomPanelOpen (true, "mixer");
    const auto imgMx = h.main.renderScreenshot (1920, 1080, 60.0, {}, true, false);
    CHECK (imgMx.isValid());
    CHECK (imgMx.getWidth() == 1920);
    CHECK (imgMx.getHeight() == 1080);
}
