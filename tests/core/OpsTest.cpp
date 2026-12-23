#include "core/Ops.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>

using namespace bl;

TEST_CASE ("Ops all 47 commands: valid and invalid invocations")
{
    Session session;
    OpServices services;
    services.searchSounds = [] (const Json&) -> Json { return { { "items", Json::array ({ "flute" }) } }; };
    services.renderPreview = [] (const Project&, const Json&) -> Json { return { { "preview", "ok" } }; };
    services.screenshot = [] (const Json&) -> Json { return { { "png", "stub" } }; };
    services.exportAudio = [] (const Project&, const Json&) -> Json { return { { "exported", true } }; };
    services.exportScore = [] (const Project&, const Json&) -> Json { return { { "exported", true } }; };
    services.transport = [] (const Json&) -> Json { return { { "state", "playing" } }; };
    services.suggestDownload = [] (const Json&) -> Json { return { { "queued", true } }; };
    services.soundExists = [] (const SoundRef& s) { return s.library == "sf2:default"; };

    OpContext userCtx { session, services, Actor::user(), {} };
    OpContext agentCtx { session, services, Actor::agent ("tester"), {} };

    const auto tmpDir = std::filesystem::temp_directory_path() / "barline_ops_test";
    std::filesystem::create_directories (tmpDir);
    const std::string projFile = (tmpDir / "song.barline").string();
    const std::string midFile = (tmpDir / "song.mid").string();

    auto ok = [&] (OpContext& ctx, const std::string& op, const Json& args) -> Json
    {
        INFO (op << " args=" << args.dump());
        const Json r = runOp (ctx, op, args);
        INFO ("resp=" << r.dump());
        REQUIRE (r.value ("ok", false));
        return r;
    };
    auto fail = [&] (OpContext& ctx, const std::string& op, const Json& args) -> Json
    {
        INFO ("expect fail " << op << " args=" << args.dump());
        const Json r = runOp (ctx, op, args);
        REQUIRE_FALSE (r.value ("ok", true));
        CHECK (! r.value ("error", std::string {}).empty());
        return r;
    };

    // Unknown op & non-object args
    fail (userCtx, "no_such_op", Json::object());
    fail (userCtx, "get_overview", Json::array ());

    // Verify every spec has a complete schema object with descriptions.
    CHECK (allOps().size() == 47);
    for (const auto& spec : allOps())
    {
        INFO (spec.name);
        CHECK (spec.schema["type"] == "object");
        CHECK (spec.schema["additionalProperties"] == false);
        CHECK (spec.schema.contains ("properties"));
        for (const auto& [k, prop] : spec.schema["properties"].items())
        {
            (void) k;
            CHECK (prop.contains ("description"));
        }
    }

    // Read-only ops
    ok (userCtx, "get_overview", Json::object());
    fail (userCtx, "get_overview", { { "bogus", 1 } });

    ok (userCtx, "get_history", { { "limit", 10 } });
    fail (userCtx, "get_history", { { "limit", 0 } });

    ok (userCtx, "search_sounds", { { "query", "dizi" } });
    fail (userCtx, "search_sounds", { { "limit", 999 } });

    ok (userCtx, "render_preview", { { "from_bar", 1 }, { "to_bar", 2 } });
    fail (userCtx, "render_preview", { { "from_bar", 1 } });

    ok (userCtx, "screenshot", { { "view", "timeline" } });
    fail (userCtx, "screenshot", { { "view", 123 } });

    // Song metadata ops
    ok (userCtx, "set_song", { { "title", "测试曲" }, { "composer", "甲" } });
    fail (userCtx, "set_song", { { "title", 123 } });

    ok (userCtx, "set_tempo", { { "bar", 1 }, { "bpm", 110 } });
    ok (userCtx, "set_tempo", { { "bar", 2 }, { "beat", 1 }, { "bpm", 132 } });
    fail (userCtx, "set_tempo", { { "bar", 1 }, { "bpm", -1 } });

    ok (userCtx, "remove_tempo", { { "bar", 2 } });
    fail (userCtx, "remove_tempo", { { "bar", 1 } });

    ok (userCtx, "set_time_signature", { { "bar", 2 }, { "num", 3 }, { "den", 4 } });
    fail (userCtx, "set_time_signature", { { "bar", 1 }, { "num", 4 }, { "den", 5 } });

    ok (userCtx, "set_key", { { "bar", 1 }, { "key", "Bb major" } });
    ok (userCtx, "set_key", { { "bar", 2 }, { "key", "Am" } });
    fail (userCtx, "set_key", { { "bar", 1 }, { "key", "H major" } });

    const auto mk = ok (userCtx, "add_marker", { { "bar", 1 }, { "text", "Intro" } });
    fail (userCtx, "add_marker", { { "bar", 0 }, { "text", "Bad" } });

    ok (userCtx, "remove_marker", { { "marker", mk["marker_id"] } });
    fail (userCtx, "remove_marker", { { "marker", "Missing" } });

    ok (userCtx, "set_master", { { "gain_db", -3.0 } });
    fail (userCtx, "set_master", { { "gain_db", 99.0 } });

    // Track ops
    const auto t1 = ok (userCtx, "add_track", {
        { "name", "竹笛主奏" },
        { "sound", { { "library", "sf2:default" }, { "preset", "0:73" } } },
        { "notes", "1:1 C5 1 v90\n1:2 D5 1 v92\n1:3 E5 2 v95\n" }
    });
    const auto t2 = ok (userCtx, "add_track", { { "name", "竹笛副声部" } });
    fail (userCtx, "add_track", { { "name", "Bad" }, { "sound", { { "library", "missing" }, { "preset", "0:0" } } } });
    // Ambiguous substring error
    fail (userCtx, "get_notes", { { "track", "竹笛" }, { "from_bar", 1 }, { "to_bar", 2 } });

    ok (userCtx, "move_track", { { "track", t2["track_id"] }, { "index", 0 } });
    fail (userCtx, "move_track", { { "track", t2["track_id"] }, { "index", 99 } });

    ok (userCtx, "update_track", { { "track", "主奏" }, { "family", "winds" }, { "clef", "treble" }, { "color", "#E9BA54" }, { "include_in_score", true } });
    fail (userCtx, "update_track", { { "track", "主奏" }, { "family", "not_a_family" } });

    ok (userCtx, "set_sound", { { "track", "主奏" }, { "sound", { { "library", "sf2:default" }, { "preset", "0:74" } } } });
    fail (userCtx, "set_sound", { { "track", "主奏" }, { "sound", { { "library", "unknown" }, { "preset", "0:0" } } } });

    ok (userCtx, "add_articulation", { { "track", "主奏" }, { "name", "颤音" }, { "sound", { { "library", "sf2:default" }, { "preset", "0:75" } } } });
    fail (userCtx, "add_articulation", { { "track", "主奏" }, { "name", "", }, { "sound", { { "library", "sf2:default" }, { "preset", "0:75" } } } });

    ok (userCtx, "set_mix", { { "track", "主奏" }, { "gain_db", -2.0 }, { "pan", 0.1 }, { "reverb", 0.2 }, { "mute", false }, { "solo", false } });
    fail (userCtx, "set_mix", { { "track", "主奏" }, { "pan", 5.0 } });

    // Read notes & analyze
    const auto gn = ok (userCtx, "get_notes", { { "track", "主奏" }, { "from_bar", 1 }, { "to_bar", 2 }, { "with_ids", true } });
    CHECK (gn["text"].get<std::string>().find ("C5") != std::string::npos);
    fail (userCtx, "get_notes", { { "track", "主奏" }, { "from_bar", 3 }, { "to_bar", 1 } });

    ok (userCtx, "analyze", { { "from_bar", 1 }, { "to_bar", 2 }, { "tracks", Json::array ({ "主奏" }) } });
    fail (userCtx, "analyze", { { "from_bar", 0 } });

    // Write / update / quantize / humanize / copy / delete notes
    ok (userCtx, "write_notes", { { "track", "主奏" }, { "mode", "replace" }, { "from_bar", 1 }, { "to_bar", 1 }, { "text", "1:1 G4 1 v80 @颤音\n1:2 A4 1 v85\n" } });
    fail (userCtx, "write_notes", { { "track", "主奏" }, { "mode", "replace" }, { "text", "1:1 C4 1\n" } }); // missing from_bar/to_bar
    fail (userCtx, "write_notes", { { "track", "主奏" }, { "mode", "replace" }, { "from_bar", 1 }, { "to_bar", 1 }, { "text", "2:1 C4 1\n" } }); // out of range

    // Renaming keeps the position and the notes.
    ok (userCtx, "rename_articulation", { { "track", "主奏" }, { "articulation", "颤音" }, { "name", "滚奏" } });
    {
        const auto& tracks = session.project()->tracks;
        const auto lead = std::find_if (tracks.begin(), tracks.end(), [] (const auto& t) { return t->name == "竹笛主奏"; });
        REQUIRE (lead != tracks.end());
        CHECK ((*lead)->arts.back().name == "滚奏");
    }
    ok (userCtx, "rename_articulation", { { "track", "主奏" }, { "articulation", 1 }, { "name", "颤音" } });
    fail (userCtx, "rename_articulation", { { "track", "主奏" }, { "articulation", "不存在" }, { "name", "x" } });

    // remove_articulation requires move_to when in use
    fail (userCtx, "remove_articulation", { { "track", "主奏" }, { "articulation", "颤音" } });
    ok (userCtx, "remove_articulation", { { "track", "主奏" }, { "articulation", "颤音" }, { "move_to", 0 } });

    ok (userCtx, "update_notes", { { "track", "主奏" }, { "from_bar", 1 }, { "to_bar", 2 }, { "transpose", 2 }, { "velocity_add", 5 } });
    fail (userCtx, "update_notes", { { "track", "主奏" }, { "transpose", 2 } });

    ok (userCtx, "quantize", { { "tracks", Json::array ({ "主奏" }) }, { "grid", "1/8T" }, { "strength", 1.0 }, { "swing", 0.2 }, { "ends", true } });
    fail (userCtx, "quantize", { { "tracks", Json::array ({ "主奏" }) }, { "grid", "bad" } });

    // humanize seed determinism
    const auto beforeHum = session.project();
    ok (userCtx, "humanize", { { "tracks", Json::array ({ "主奏" }) }, { "timing_beats", 0.05 }, { "velocity", 10 }, { "seed", 123 } });
    const auto hum1 = session.project();
    REQUIRE (session.undo());
    ok (userCtx, "humanize", { { "tracks", Json::array ({ "主奏" }) }, { "timing_beats", 0.05 }, { "velocity", 10 }, { "seed", 123 } });
    const auto hum2 = session.project();
    CHECK (sameContent (*hum1, *hum2));
    CHECK (! sameContent (*beforeHum, *hum1));
    fail (userCtx, "humanize", { { "tracks", Json::array () } });

    ok (userCtx, "copy_notes", { { "from_track", "主奏" }, { "from_bar", 1 }, { "to_bar", 1 }, { "to_track", "副声部" }, { "at_bar", 2 }, { "transpose", -12 }, { "mode", "replace" } });
    fail (userCtx, "copy_notes", { { "from_track", "主奏" }, { "from_bar", 1 }, { "to_bar", 1 }, { "to_track", "副声部" }, { "at_bar", 2 }, { "mode", "invalid" } });

    ok (userCtx, "delete_notes", { { "track", "副声部" }, { "pitches", Json::array ({ "A3", "B3" }) } });
    fail (userCtx, "delete_notes", { { "track", "副声部" } });

    // base_revision mismatch check
    fail (userCtx, "set_song", { { "title", "Stale" }, { "base_revision", 0 } });

    // batch: dry_run, atomicity, step visibility, rollback naming step number
    const auto preBatch = session.project();
    const auto dry = ok (userCtx, "batch", {
        { "dry_run", true },
        { "steps", Json::array ({
            { { "op", "add_track" }, { "args", { { "name", "TempBatch" } } } },
            { { "op", "write_notes" }, { "args", { { "track", "TempBatch" }, { "mode", "add" }, { "text", "1:1 C4 1\n" } } } },
            { { "op", "get_notes" }, { "args", { { "track", "TempBatch" }, { "from_bar", 1 }, { "to_bar", 1 } } } }
        }) }
    });
    CHECK (dry["dry_run"] == true);
    CHECK (sameContent (*session.project(), *preBatch));

    const auto badBatch = fail (userCtx, "batch", {
        { "steps", Json::array ({
            { { "op", "set_song" }, { "args", { { "title", "ShouldRollback" } } } },
            { { "op", "set_tempo" }, { "args", { { "bar", 1 }, { "bpm", -5 } } } }
        }) }
    });
    CHECK (badBatch["error"].get<std::string>().find ("2") != std::string::npos);
    CHECK (sameContent (*session.project(), *preBatch));

    const auto histBeforeBatch = session.history().size();
    ok (userCtx, "batch", {
        { "label", "批处理" },
        { "steps", Json::array ({
            { { "op", "add_track" }, { "args", { { "name", "BatchTrack" } } } },
            { { "op", "write_notes" }, { "args", { { "track", "BatchTrack" }, { "mode", "add" }, { "text", "1:1 E4 1\n" } } } }
        }) }
    });
    CHECK (session.history().size() == histBeforeBatch + 1);

    // checkpoint / restore_checkpoint
    ok (userCtx, "checkpoint", { { "name", "cp1" } });
    fail (userCtx, "checkpoint", { { "name", "" } });
    ok (userCtx, "remove_track", { { "track", "BatchTrack" } });
    fail (userCtx, "remove_track", { { "track", "MissingTrack" } });
    ok (userCtx, "restore_checkpoint", { { "name", "cp1" } });
    fail (userCtx, "restore_checkpoint", { { "name", "missing_cp" } });

    // Agent undo restriction in direct mode
    fail (agentCtx, "undo", Json::object());
    ok (agentCtx, "set_song", { { "title", "AgentTitle" } });
    ok (agentCtx, "undo", Json::object());
    ok (userCtx, "redo", Json::object());
    fail (userCtx, "redo", { { "extra", 1 } });

    // userOnly enforcement
    fail (agentCtx, "set_agent_mode", { { "mode", "draft" } });
    fail (agentCtx, "accept_draft", Json::object());
    fail (agentCtx, "discard_draft", Json::object());

    // User switches to draft mode, agent edits and undoes draft
    ok (userCtx, "set_agent_mode", { { "mode", "draft" } });
    fail (userCtx, "set_agent_mode", { { "mode", "invalid" } });
    ok (agentCtx, "set_song", { { "title", "DraftTitle" } });
    ok (agentCtx, "undo", Json::object());
    ok (agentCtx, "set_song", { { "title", "DraftTitle2" } });
    ok (userCtx, "accept_draft", Json::object());
    fail (userCtx, "accept_draft", Json::object()); // no draft left
    ok (agentCtx, "set_song", { { "title", "WillDiscard" } });
    ok (userCtx, "discard_draft", Json::object());
    fail (userCtx, "discard_draft", { { "extra", 1 } });

    // External services
    ok (userCtx, "export_audio", { { "path", (tmpDir / "out.wav").string() }, { "format", "wav" } });
    fail (userCtx, "export_audio", { { "path", "x.wav" }, { "format", "mp9" } });
    ok (userCtx, "export_score", { { "path", (tmpDir / "out.pdf").string() }, { "format", "pdf" } });
    fail (userCtx, "export_score", { { "path", "x.pdf" }, { "format", "doc" } });
    ok (userCtx, "transport", { { "action", "play" } });
    fail (userCtx, "transport", { { "action", "rewind" } });
    ok (userCtx, "suggest_sound_download", { { "query", "二胡" }, { "reason", "需要独奏二胡" } });
    fail (userCtx, "suggest_sound_download", { { "query", "" }, { "reason", "x" } });

    // Save / export MIDI / dirty guard / open / import / new
    ok (userCtx, "save_project", { { "path", projFile } });
    fail (userCtx, "save_project", { { "path", "" } });
    ok (userCtx, "export_midi", { { "path", midFile } });
    fail (userCtx, "export_midi", { { "path", "" } });

    // Dirty guard blocks agent new_project/open_project/import_midi(new)
    ok (userCtx, "set_agent_mode", { { "mode", "direct" } });
    ok (userCtx, "set_song", { { "title", "Unsaved" } });
    fail (agentCtx, "new_project", Json::object());
    fail (agentCtx, "open_project", { { "path", projFile } });
    fail (agentCtx, "import_midi", { { "path", midFile }, { "mode", "new" } });

    ok (userCtx, "import_midi", { { "path", midFile }, { "mode", "append" } });
    fail (userCtx, "import_midi", { { "path", midFile }, { "mode", "invalid" } });
    ok (userCtx, "import_midi", { { "path", midFile }, { "mode", "new" } });
    ok (userCtx, "open_project", { { "path", projFile } });
    fail (userCtx, "open_project", { { "path", (tmpDir / "missing.barline").string() } });
    ok (userCtx, "new_project", Json::object());
    fail (userCtx, "new_project", { { "extra", 1 } });

    // Null OpServices returns clear error
    OpServices emptySvc;
    OpContext nullCtx { session, emptySvc, Actor::user(), {} };
    fail (nullCtx, "search_sounds", Json::object());

    std::error_code ec;
    std::filesystem::remove_all (tmpDir, ec);
}
