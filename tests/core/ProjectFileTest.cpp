#include "core/ProjectEditor.h"
#include "core/ProjectFile.h"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>

using namespace bl;

TEST_CASE ("ProjectFile round-trip and compact note formatting")
{
    auto p = std::make_shared<Project>();
    p->title = "测试曲目";
    p->composer = "作曲者";
    p->ppq = 480;
    p->masterGainDb = -2.5f;
    p->tempos = { { 0, 108.0 }, { 1920, 120.0 } };
    p->timeSigs = { { 0, 4, 4 }, { 1920, 3, 4 } };
    p->keySigs = { { 0, -2, false } };
    p->markers = { { 10, 0, "前奏" } };
    p->nextId = 11;

    ProjectEditor ed (p);
    auto& t = ed.addTrack ("竹笛");
    t.family = Family::Winds;
    t.color = 0x123456;
    t.arts[0].name = "吹奏";
    t.arts[0].sound = { "sf2:default", "0:73" };
    t.arts[0].midiProgram = 73;
    t.arts[0].midiChannel = 0;
    t.mix = { -3.0f, 0.25f, 0.3f, false, true };
    t.notation = { Clef::Treble, 1, 0, true, "笛" };
    t.controls.push_back ({ 240, 11, 90, 0 });
    ed.addNote (t.id, { 0, 0, 480, 60, 100, 64, 0 });
    ed.addNote (t.id, { 0, 480, 240, 64, 88, 50, 0 });
    const auto finished = ed.finish();

    const auto tmp = std::filesystem::temp_directory_path() / "barline_test_project.barline";
    std::filesystem::remove (tmp);

    saveProject (*finished, tmp);
    // Overwrite existing file works too.
    saveProject (*finished, tmp);

    std::ifstream in (tmp);
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string raw = ss.str();
    in.close();
    std::filesystem::remove (tmp);

    // Compact single-line note array format
    CHECK (raw.find ("[0,480,60,100,64,0]") != std::string::npos);
    CHECK (raw.find ("[480,240,64,88,50,0]") != std::string::npos);

    const auto loaded = projectFromJson (Json::parse (raw));
    CHECK (loaded->title == finished->title);
    CHECK (loaded->ppq == finished->ppq);
    CHECK (loaded->tempos == finished->tempos);
    CHECK (loaded->timeSigs == finished->timeSigs);
    CHECK (loaded->keySigs == finished->keySigs);
    CHECK (loaded->markers == finished->markers);
    REQUIRE (loaded->tracks.size() == 1);
    CHECK (loaded->tracks[0]->id == finished->tracks[0]->id);
    CHECK (loaded->tracks[0]->family == Family::Winds);
    CHECK (loaded->tracks[0]->color == 0x123456u);
    CHECK (loaded->tracks[0]->controls == finished->tracks[0]->controls);
    REQUIRE (loaded->tracks[0]->notes.size() == 2);
    CHECK (loaded->tracks[0]->notes[0].start == 0);
    CHECK (loaded->tracks[0]->notes[0].pitch == 60);
    CHECK (loaded->tracks[0]->notes[0].vel == 100);
    CHECK (loaded->tracks[0]->notes[0].id != 0);
    CHECK (loaded->tracks[0]->notes[0].id != loaded->tracks[0]->notes[1].id);
    CHECK (loaded->tracks[0]->notes[1].id < loaded->nextId);
}

TEST_CASE ("ProjectFile ignores unknown fields and rejects invalid/newer versions")
{
    Json valid = projectToJson (Project {});
    valid["future_unknown_field"] = { { "a", 1 } };
    REQUIRE_NOTHROW (projectFromJson (valid));

    Json newer = valid;
    newer["version"] = kFormatVersion + 1;
    CHECK_THROWS_AS (projectFromJson (newer), EditError);

    Json badRoot = Json::array ({ 1, 2, 3 });
    CHECK_THROWS_AS (projectFromJson (badRoot), EditError);

    Json noVersion = valid;
    noVersion.erase ("version");
    CHECK_THROWS_AS (projectFromJson (noVersion), EditError);

    Json dupTrack = valid;
    dupTrack["tracks"] = Json::array ({
        { { "id", 1 }, { "arts", Json::array ({ Json::object() }) } },
        { { "id", 1 }, { "arts", Json::array ({ Json::object() }) } }
    });
    CHECK_THROWS_AS (projectFromJson (dupTrack), EditError);
}
