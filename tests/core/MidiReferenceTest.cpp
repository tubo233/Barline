// Compares the importer with reference data extracted by an unrelated MIDI library (mido).
// Needs BARLINE_TEST_DATA with <song>.mid and <song>.ref.json; skipped otherwise.
#include "core/Midi.h"
#include "core/NoteText.h"
#include "core/Ops.h"
#include "core/TimeMap.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cstdlib>
#include <fstream>

using namespace bl;

namespace
{
std::filesystem::path dataDir()
{
    const char* d = std::getenv ("BARLINE_TEST_DATA");
    return d != nullptr ? std::filesystem::path (d) : std::filesystem::path();
}

std::string utf8 (const std::filesystem::path& p)
{
    const auto s = p.u8string();
    return { s.begin(), s.end() };
}
} // namespace

TEST_CASE ("imported notes equal the reference", "[reference]")
{
    if (dataDir().empty())
        SKIP ("BARLINE_TEST_DATA not set");

    const std::string song = GENERATE ("score18", "bingge5", "freljord");
    CAPTURE (song);
    const auto ref = Json::parse (std::ifstream (dataDir() / (song + ".ref.json")));
    const auto p = importMidiFile (dataDir() / (song + ".mid"));

    REQUIRE (p->ppq == ref["ppq"].get<int>());
    REQUIRE (p->tracks.size() == ref["tracks"].size());

    using Key = std::tuple<Tick, Tick, int, int, int, int>; // start, dur, pitch, vel, channel, program
    for (std::size_t i = 0; i < p->tracks.size(); ++i)
    {
        const auto& t = *p->tracks[i];
        CAPTURE (i, t.name);
        CHECK (t.name == ref["tracks"][i]["name"].get<std::string>());
        std::vector<Key> got, want;
        for (const auto& n : t.notes)
        {
            const auto& a = t.arts.at (n.art);
            got.emplace_back (n.start, n.dur, n.pitch, n.vel, a.midiChannel, a.midiProgram);
        }
        for (const auto& n : ref["tracks"][i]["notes"])
            want.emplace_back (n[0], n[1], n[2], n[3], n[4], n[5]);
        std::sort (got.begin(), got.end());
        std::sort (want.begin(), want.end());
        CHECK (got == want);
        for (const auto& a : t.arts)
            CHECK_FALSE (a.sound.empty());
    }

    // Last note end in seconds never exceeds the file length reported by the reference.
    const TimeMap map (*p);
    CHECK (map.tickToSeconds (static_cast<double> (p->endTick())) <= ref["seconds"].get<double>() + 0.01);
    for (const auto& e : ref["tempos"])
        CHECK_THAT (map.bpmAt (e[0]), Catch::Matchers::WithinRel (e[1].get<double>(), 1e-4));
}

TEST_CASE ("an agent can arrange through ops alone", "[reference]")
{
    if (dataDir().empty())
        SKIP ("BARLINE_TEST_DATA not set");

    Session s;
    OpServices none;
    OpContext user { s, none, Actor::user(), {} };
    OpContext agent { s, none, Actor::agent ("test"), {} };

    REQUIRE (runOp (user, "import_midi", { { "path", utf8 (dataDir() / "score18.mid") }, { "mode", "new" } })["ok"] == true);
    const auto before = s.project();

    const auto overview = runOp (agent, "get_overview", Json::object());
    REQUIRE (overview["ok"] == true);
    const auto rev = overview["revision"].get<std::uint64_t>();

    // direct mode: visible immediately, one undo step, everything else untouched
    auto r = runOp (agent, "write_notes", { { "track", "二胡" }, { "text", "51:1 A5 1.5 v84\n51:2.5 C6 0.5\n51:3 B5 2 v90\n52:1 E5+A5 4" }, { "mode", "add" }, { "base_revision", rev } });
    INFO (r.dump());
    REQUIRE (r["ok"] == true);
    CHECK (s.project()->noteCount() == before->noteCount() + 5);
    CHECK (runOp (agent, "write_notes", { { "track", "二胡" }, { "text", "53:1 A5 1" }, { "mode", "add" }, { "base_revision", rev } })["ok"] == false);
    CHECK (runOp (agent, "undo", Json::object())["ok"] == true);
    CHECK (sameContent (*s.project(), *before));
    CHECK (runOp (agent, "undo", Json::object())["ok"] == false); // the import was the user's

    // draft mode: the main document stays as it is until the user accepts; the agent cannot accept
    REQUIRE (runOp (user, "set_agent_mode", { { "mode", "draft" } })["ok"] == true);
    CHECK (runOp (agent, "set_agent_mode", { { "mode", "direct" } })["ok"] == false);
    REQUIRE (runOp (agent, "write_notes", { { "track", "二胡" }, { "text", "51:1 A5 4" }, { "mode", "add" } })["to_draft"] == true);
    CHECK (sameContent (*s.project(), *before));
    CHECK (runOp (agent, "accept_draft", Json::object())["ok"] == false);
    REQUIRE (runOp (user, "set_mix", { { "track", "琵琶" }, { "gain_db", -3 } })["ok"] == true);
    REQUIRE (runOp (user, "accept_draft", Json::object())["ok"] == true);
    CHECK (s.project()->noteCount() == before->noteCount() + 1);
    CHECK (s.project()->tracks[8]->mix.gainDb == -3.0f);
    CHECK_FALSE (s.hasDraft());
}

TEST_CASE ("every op rejects unknown arguments and documents itself")
{
    Session s;
    OpServices none;
    OpContext user { s, none, Actor::user(), {} };
    CHECK (allOps().size() >= 40);
    for (const auto& op : allOps())
    {
        CAPTURE (op.name);
        CHECK_FALSE (op.summary.empty());
        CHECK_FALSE (op.description.empty());
        CHECK (op.schema["type"] == "object");
        for (const auto& [key, value] : op.schema["properties"].items())
        {
            CAPTURE (key);
            CHECK (value.contains ("description"));
        }
        const auto r = runOp (user, op.name, { { "no_such_argument", 1 } });
        CHECK (r["ok"] == false);
        CHECK (r["error"].get<std::string>().find ("no_such_argument") != std::string::npos);
    }
}

TEST_CASE ("agents act under their own name and never on the user's steps")
{
    Session s;
    OpServices none;
    OpContext user { s, none, Actor::user(), {} };
    OpContext agent { s, none, Actor::agent ("test"), {} };

    CHECK (runOp (agent, "undo", Json::object())["ok"] == false); // nothing to undo is an error, not a silent success
    CHECK (runOp (user, "redo", Json::object())["ok"] == false);

    REQUIRE (runOp (user, "add_track", { { "name", "Lead" } })["ok"] == true);
    REQUIRE (runOp (user, "undo", Json::object())["ok"] == true);
    CHECK (runOp (agent, "redo", Json::object())["ok"] == false); // the user took this step back
    REQUIRE (runOp (user, "redo", Json::object())["ok"] == true);

    REQUIRE (runOp (user, "checkpoint", { { "name", "start" } })["ok"] == true);
    REQUIRE (runOp (agent, "write_notes", { { "track", "Lead" }, { "text", "1:1 C4 1" }, { "mode", "add" } })["ok"] == true);
    REQUIRE (runOp (agent, "undo", Json::object())["ok"] == true);
    REQUIRE (runOp (agent, "redo", Json::object())["ok"] == true); // its own step
    REQUIRE (runOp (agent, "restore_checkpoint", { { "name", "start" } })["ok"] == true);
    CHECK (s.history().back().actor.name == "test");
    CHECK (s.project()->noteCount() == 0);
}

TEST_CASE ("files are only replaced on request")
{
    Session s;
    OpServices none;
    OpContext user { s, none, Actor::user(), {} };
    REQUIRE (runOp (user, "add_track", { { "name", "Lead" }, { "notes", "1:1 C4 1" } })["ok"] == true);
    const auto dir = std::filesystem::temp_directory_path() / "barline-overwrite-test";
    std::filesystem::remove_all (dir);
    std::filesystem::create_directories (dir);
    for (const std::string op : { "export_midi", "save_project" })
    {
        CAPTURE (op);
        const auto path = utf8 (dir / (op + ".out"));
        CHECK (runOp (user, op, { { "path", path } })["ok"] == true);
        user.currentFile.clear();
        CHECK (runOp (user, op, { { "path", path } })["ok"] == false);
        CHECK (runOp (user, op, { { "path", path }, { "overwrite", true } })["ok"] == true);
    }
    CHECK (runOp (user, "save_project", Json::object())["ok"] == true); // the current file needs no confirmation
    std::filesystem::remove_all (dir);
}

TEST_CASE ("services receive track ids, whatever the caller wrote")
{
    Session s;
    OpServices services;
    Json seen;
    services.renderPreview = [&] (const Project&, const Json& args) { seen = args; return Json::object(); };
    OpContext agent { s, services, Actor::agent ("test"), {} };
    const auto id = runOp (agent, "add_track", { { "name", "二胡" } });
    INFO (id.dump());
    REQUIRE (runOp (agent, "render_preview", { { "from_bar", 1 }, { "to_bar", 2 }, { "tracks", { "二胡" } } })["ok"] == true);
    CHECK (seen["tracks"][0] == s.project()->tracks[0]->id);
    CHECK (runOp (agent, "render_preview", { { "from_bar", 1 }, { "to_bar", 2 }, { "tracks", { "琵琶" } } })["ok"] == false);
}
