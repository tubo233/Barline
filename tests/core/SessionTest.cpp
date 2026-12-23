#include "core/Session.h"

#include <catch2/catch_test_macros.hpp>

#include <random>
#include <set>
#include <vector>

using namespace bl;

TEST_CASE ("Session undo/redo 500 random edits")
{
    Session s;
    Id t1 = 0, t2 = 0, t3 = 0;
    s.edit ("init tracks", Actor::user(), [&] (ProjectEditor& ed)
    {
        t1 = ed.addTrack ("Flute").id;
        t2 = ed.addTrack ("Erhu").id;
        t3 = ed.addTrack ("Pipa").id;
    });
    const std::vector<Id> ids { t1, t2, t3 };

    std::mt19937 rng (20261223);
    std::vector<ProjectPtr> snapshots;
    snapshots.push_back (s.project());

    for (int step = 0; step < 500; ++step)
    {
        const int action = static_cast<int> (rng() % 5);
        const Id tid = ids[rng() % ids.size()];
        const auto res = s.edit ("step " + std::to_string (step), Actor::user(), [&] (ProjectEditor& ed)
        {
            if (action <= 2)
            {
                Note n;
                n.start = static_cast<Tick> ((rng() % 64) * 120);
                n.dur = static_cast<Tick> ((1 + rng() % 8) * 120);
                n.pitch = static_cast<std::uint8_t> (48 + (rng() % 36));
                n.vel = static_cast<std::uint8_t> (40 + (rng() % 80));
                ed.addNote (tid, n);
            }
            else if (action == 3)
            {
                auto& t = ed.track (tid);
                if (! t.notes.empty())
                {
                    const auto idx = rng() % t.notes.size();
                    t.notes[idx].vel = static_cast<std::uint8_t> (1 + (rng() % 127));
                }
                else
                {
                    t.mix.gainDb = static_cast<float> (-20 + static_cast<int> (rng() % 25));
                }
            }
            else
            {
                auto& t = ed.track (tid);
                if (! t.notes.empty())
                    t.notes.erase (t.notes.begin() + static_cast<std::ptrdiff_t> (rng() % t.notes.size()));
                else
                    ed.meta().masterGainDb = static_cast<float> (-12 + static_cast<int> (rng() % 18));
            }
        });
        REQUIRE (res.changed);
        snapshots.push_back (s.project());
    }

    // History cap is 500 undo steps (501 entries including base state).
    REQUIRE (s.history().size() == 501);

    // Undo all 500 steps checking exact content at each state.
    for (int i = 499; i >= 0; --i)
    {
        const auto revBefore = s.revision();
        REQUIRE (s.undo());
        CHECK (s.revision() == revBefore + 1);
        CHECK (sameContent (*s.project(), *snapshots[static_cast<std::size_t> (i)]));
    }
    CHECK_FALSE (s.canUndo());
    CHECK_FALSE (s.undo());

    // Redo all 500 steps checking exact content at each state.
    for (int i = 1; i <= 500; ++i)
    {
        const auto revBefore = s.revision();
        REQUIRE (s.redo());
        CHECK (s.revision() == revBefore + 1);
        CHECK (sameContent (*s.project(), *snapshots[static_cast<std::size_t> (i)]));
    }
    CHECK_FALSE (s.canRedo());
}

TEST_CASE ("Session shares untouched track pointers and skips no-op edits")
{
    Session s;
    Id t1 = 0, t2 = 0;
    s.edit ("setup", Actor::user(), [&] (ProjectEditor& ed)
    {
        t1 = ed.addTrack ("A").id;
        t2 = ed.addTrack ("B").id;
        ed.addNote (t1, { 0, 0, 480, 60, 96, 64, 0 });
        ed.addNote (t2, { 0, 0, 480, 64, 96, 64, 0 });
    });

    int events = 0;
    s.addListener ([&] (const Change&) { ++events; });

    const auto before = s.project();
    const auto revBefore = s.revision();
    const auto histBefore = s.history().size();

    // No-op edit (touch track, mutate and revert).
    const auto noop = s.edit ("noop", Actor::user(), [&] (ProjectEditor& ed)
    {
        auto& t = ed.track (t1);
        const auto old = t.notes[0].pitch;
        t.notes[0].pitch = 72;
        t.notes[0].pitch = old;
    });
    CHECK_FALSE (noop.changed);
    CHECK (s.project() == before);
    CHECK (s.revision() == revBefore);
    CHECK (s.history().size() == histBefore);
    CHECK (events == 0);

    // Real single-track edit: untouched track keeps exact same pointer.
    const auto real = s.edit ("edit t1", Actor::user(), [&] (ProjectEditor& ed)
    {
        ed.addNote (t1, { 0, 480, 480, 62, 96, 64, 0 });
    });
    CHECK (real.changed);
    CHECK (events == 1);
    CHECK (s.project()->findTrack (t1) != before->findTrack (t1));
    CHECK (s.project()->findTrack (t2) == before->findTrack (t2));

    // Redo tail dropped when editing after undo.
    REQUIRE (s.undo());
    REQUIRE (s.canRedo());
    s.edit ("branch", Actor::user(), [&] (ProjectEditor& ed) { ed.meta().title = "Branch"; });
    CHECK_FALSE (s.canRedo());
}

TEST_CASE ("Session allows listener add/remove during notify and collapses mergeKey")
{
    Session s;
    int callsA = 0, callsB = 0, callsC = 0;
    int tokenA = 0, tokenC = 0;
    tokenA = s.addListener ([&] (const Change&)
    {
        ++callsA;
        s.removeListener (tokenA);
        tokenC = s.addListener ([&] (const Change&) { ++callsC; });
    });
    s.addListener ([&] (const Change&) { ++callsB; });

    s.edit ("drag 1", Actor::user(), [] (ProjectEditor& ed) { ed.meta().masterGainDb = -1.0f; }, {}, "master");
    s.edit ("drag 2", Actor::user(), [] (ProjectEditor& ed) { ed.meta().masterGainDb = -2.0f; }, {}, "master");
    s.edit ("drag 3", Actor::user(), [] (ProjectEditor& ed) { ed.meta().masterGainDb = -3.0f; }, {}, "master");

    CHECK (callsA == 1);
    CHECK (callsB == 3);
    CHECK (callsC == 2);
    CHECK (s.history().size() == 2); // initial + single collapsed drag step
    s.removeListener (tokenC);
}

TEST_CASE ("Session drafts: accept, discard, conflicts, and concurrent new track IDs")
{
    Session s;
    Id t1 = 0, t2 = 0;
    s.edit ("base", Actor::user(), [&] (ProjectEditor& ed)
    {
        t1 = ed.addTrack ("T1").id;
        t2 = ed.addTrack ("T2").id;
        ed.addNote (t1, { 0, 0, 480, 60, 96, 64, 0 });
        ed.addNote (t2, { 0, 0, 480, 64, 96, 64, 0 });
    });
    const auto agent = Actor::agent ("test-agent");
    s.setAgentMode (AgentMode::Draft);

    // Discard flow
    s.edit ("draft temp", agent, [&] (ProjectEditor& ed) { ed.addNote (t1, { 0, 480, 480, 62, 96, 64, 0 }); });
    CHECK (s.hasDraft());
    CHECK (s.project()->findTrack (t1)->notes.size() == 1);
    CHECK (s.draftProject()->findTrack (t1)->notes.size() == 2);
    s.discardDraft();
    CHECK_FALSE (s.hasDraft());

    // Both main and draft add a new track (both start from the same nextId!).
    const auto r1 = s.edit ("agent adds track", agent, [&] (ProjectEditor& ed)
    {
        auto& tr = ed.addTrack ("AgentTrack");
        ed.addNote (tr.id, { 0, 0, 480, 72, 96, 64, 0 });
    });
    REQUIRE (r1.toDraft);
    s.edit ("user adds track", Actor::user(), [&] (ProjectEditor& ed)
    {
        auto& tr = ed.addTrack ("UserTrack");
        ed.addNote (tr.id, { 0, 0, 480, 67, 96, 64, 0 });
    });
    CHECK (s.draftConflicts().empty());
    s.acceptDraft();
    CHECK_FALSE (s.hasDraft());
    REQUIRE (s.project()->tracks.size() == 4);

    std::set<Id> seenIds;
    for (const auto& tp : s.project()->tracks)
    {
        CHECK (seenIds.insert (tp->id).second);
        CHECK (tp->id < s.project()->nextId);
        for (const auto& n : tp->notes)
        {
            CHECK (seenIds.insert (n.id).second);
            CHECK (n.id < s.project()->nextId);
        }
    }

    // Conflict on track t1 and unit 0 (metadata)
    s.edit ("agent edits t1 and title", agent, [&] (ProjectEditor& ed)
    {
        ed.meta().title = "DraftTitle";
        ed.addNote (t1, { 0, 960, 480, 65, 96, 64, 0 });
    });
    s.edit ("user edits t1 and title", Actor::user(), [&] (ProjectEditor& ed)
    {
        ed.meta().title = "MainTitle";
        ed.addNote (t1, { 0, 960, 480, 69, 96, 64, 0 });
    });
    const auto conflicts = s.draftConflicts();
    REQUIRE (conflicts.size() == 2);
    CHECK_THROWS_AS (s.acceptDraft(), EditError);
    CHECK_THROWS_AS (s.acceptDraft ({ t1 }, { t1 }), EditError);

    // Resolve unit 0 from main, t1 from draft.
    s.acceptDraft ({ t1 }, { 0 });
    CHECK_FALSE (s.hasDraft());
    CHECK (s.project()->title == "MainTitle");
    REQUIRE (s.project()->findTrack (t1)->notes.size() == 2);
    CHECK (s.project()->findTrack (t1)->notes[1].pitch == 65);
}

TEST_CASE ("Session undoDraft empties draft cleanly")
{
    Session s;
    s.setAgentMode (AgentMode::Draft);
    const auto agent = Actor::agent ("a");
    s.edit ("m1", agent, [] (ProjectEditor& ed) { ed.meta().title = "One"; });
    s.edit ("m2", agent, [] (ProjectEditor& ed) { ed.meta().title = "Two"; });
    REQUIRE (s.draftSteps().size() == 2);
    REQUIRE (s.undoDraft());
    CHECK (s.draftProject()->title == "One");
    REQUIRE (s.undoDraft());
    CHECK_FALSE (s.hasDraft());
    CHECK_FALSE (s.undoDraft());
}
