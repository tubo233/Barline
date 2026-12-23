#include "core/Midi.h"
#include "core/Ops.h"
#include "core/Paths.h"

#include <catch2/catch_test_macros.hpp>

using namespace bl;

TEST_CASE ("an imported MIDI file without a title is called like the file")
{
    const auto dir = std::filesystem::temp_directory_path() / "barline-title-test";
    std::filesystem::create_directories (dir);
    const auto file = dir / fromUtf8 ("夜曲.mid");

    Session session;
    OpServices services;
    OpContext ctx { session, services, Actor::user(), {} };
    REQUIRE (runOp (ctx, "add_track", { { "name", "Piano" }, { "notes", "1:1 C4 1" } })["ok"].get<bool>());
    REQUIRE (runOp (ctx, "export_midi", { { "path", toUtf8 (file) }, { "overwrite", true } })["ok"].get<bool>());

    REQUIRE (runOp (ctx, "import_midi", { { "path", toUtf8 (file) }, { "mode", "new" } })["ok"].get<bool>());
    CHECK (session.project()->title == "夜曲");
    CHECK_FALSE (session.dirty());

    runOp (ctx, "set_song", { { "title", "月光" } });
    REQUIRE (runOp (ctx, "export_midi", { { "path", toUtf8 (file) }, { "overwrite", true } })["ok"].get<bool>());
    REQUIRE (runOp (ctx, "import_midi", { { "path", toUtf8 (file) }, { "mode", "new" } })["ok"].get<bool>());
    CHECK (session.project()->title == "月光");
    std::filesystem::remove_all (dir);
}
