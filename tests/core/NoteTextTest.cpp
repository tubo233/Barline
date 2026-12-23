#include "core/Midi.h"
#include "core/NoteText.h"
#include "core/ProjectEditor.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <filesystem>

using namespace bl;

TEST_CASE ("NoteText formatting, chord merging, fractions, ticks, and parse errors")
{
    Project p;
    p.ppq = 960;
    Track t;
    t.id = 1;
    t.name = "琵琶";
    t.arts = { { "弹奏", {}, 0, 0, -1 }, { "轮指", {}, 0, 0, -1 } };
    t.notes = {
        { 1, 0, 960, 60, 80, 64, 1 },
        { 2, 0, 960, 64, 80, 64, 1 },
        { 3, 0, 960, 67, 80, 64, 1 },
        { 4, 0, 480, 72, 80, 64, 1 }, // different duration -> separate line
        { 5, 960, 320, 69, 96, 64, 0 },
        { 6, 1440, 17, 71, 100, 64, 0 }, // odd tick duration
    };

    const std::string text = formatNotes (p, t, 0, 3840);
    CHECK (text.find ("1:1 C4+E4+G4 1 v80 @轮指") != std::string::npos);
    CHECK (text.find ("1:1 C5 0.5 v80 @轮指") != std::string::npos);

    const auto parsed = parseNotes (p, t, text);
    REQUIRE (parsed.size() == t.notes.size());
    for (std::size_t i = 0; i < t.notes.size(); ++i)
    {
        CHECK (parsed[i].id == 0);
        CHECK (parsed[i].start == t.notes[i].start);
        CHECK (parsed[i].dur == t.notes[i].dur);
        CHECK (parsed[i].pitch == t.notes[i].pitch);
        CHECK (parsed[i].vel == t.notes[i].vel);
        CHECK (parsed[i].art == t.notes[i].art);
    }

    // withIds disables chord merging; maxLines truncates with comment.
    NoteTextOptions idOpts;
    idOpts.withIds = true;
    idOpts.maxLines = 2;
    const std::string idText = formatNotes (p, t, 0, 3840, idOpts);
    CHECK (idText.find ("#1") != std::string::npos);
    CHECK (idText.find ("# ... 4 more") != std::string::npos);

    // Explicit fraction and tick syntax.
    const auto explicitParsed = parseNotes (p, t,
        "# comment line\n"
        "1:1 C4 1/3 v77 @1\n"
        "1:2 D4 123t\n");
    REQUIRE (explicitParsed.size() == 2);
    CHECK (explicitParsed[0].dur == 320);
    CHECK (explicitParsed[0].vel == 77);
    CHECK (explicitParsed[0].art == 1);
    CHECK (explicitParsed[1].dur == 123);
    CHECK (explicitParsed[1].vel == 96);

    // Invalid syntax reports line number.
    try
    {
        (void) parseNotes (p, t, "1:1 C4 1\n1:bad Z9 1\n");
        FAIL ("expected EditError");
    }
    catch (const EditError& e)
    {
        CHECK (std::string (e.what()).find ("2") != std::string::npos);
    }
}

TEST_CASE ("NoteText round-trips every note of score18.mid")
{
    const char* env = std::getenv ("BARLINE_TEST_DATA");
    if (! env || env[0] == '\0')
        SKIP ("BARLINE_TEST_DATA is not set");
    const std::filesystem::path dir (env);
    if (! std::filesystem::exists (dir / "score18.mid"))
        SKIP ("score18.mid not found");

    const auto p = importMidiFile (dir / "score18.mid");
    const Tick end = p->endTick() + 1;
    NoteTextOptions opts;
    opts.maxLines = 100000;

    for (const auto& tp : p->tracks)
    {
        INFO (tp->name);
        const std::string txt = formatNotes (*p, *tp, 0, end, opts);
        auto parsed = parseNotes (*p, *tp, txt);
        REQUIRE (parsed.size() == tp->notes.size());

        auto orig = tp->notes;
        auto cmp = [] (const Note& a, const Note& b)
        {
            if (a.start != b.start) return a.start < b.start;
            if (a.pitch != b.pitch) return a.pitch < b.pitch;
            if (a.dur != b.dur) return a.dur < b.dur;
            if (a.vel != b.vel) return a.vel < b.vel;
            return a.art < b.art;
        };
        std::sort (orig.begin(), orig.end(), cmp);
        std::sort (parsed.begin(), parsed.end(), cmp);
        for (std::size_t i = 0; i < orig.size(); ++i)
        {
            CHECK (parsed[i].start == orig[i].start);
            CHECK (parsed[i].dur == orig[i].dur);
            CHECK (parsed[i].pitch == orig[i].pitch);
            CHECK (parsed[i].vel == orig[i].vel);
            CHECK (parsed[i].art == orig[i].art);
        }
    }
}
