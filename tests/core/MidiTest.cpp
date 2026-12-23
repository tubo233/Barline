#include "core/Midi.h"
#include "core/ProjectEditor.h"
#include "core/Session.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <vector>

using namespace bl;
using Catch::Approx;

namespace
{

std::optional<std::filesystem::path> testDataDir()
{
    const char* env = std::getenv ("BARLINE_TEST_DATA");
    if (! env || env[0] == '\0')
        return std::nullopt;
    std::filesystem::path p (env);
    if (! std::filesystem::exists (p))
        return std::nullopt;
    return p;
}

std::vector<std::uint8_t> readAllBytes (const std::filesystem::path& p)
{
    std::ifstream in (p, std::ios::binary | std::ios::ate);
    REQUIRE (in);
    const auto sz = in.tellg();
    in.seekg (0, std::ios::beg);
    std::vector<std::uint8_t> buf (static_cast<std::size_t> (sz));
    if (! buf.empty())
        in.read (reinterpret_cast<char*> (buf.data()), static_cast<std::streamsize> (buf.size()));
    return buf;
}

bool sameMidiContent (const Project& a, const Project& b)
{
    if (a.ppq != b.ppq || a.timeSigs != b.timeSigs || a.keySigs != b.keySigs || a.markers.size() != b.markers.size()
        || a.tempos.size() != b.tempos.size() || a.tracks.size() != b.tracks.size())
        return false;
    for (std::size_t i = 0; i < a.tempos.size(); ++i)
    {
        if (a.tempos[i].tick != b.tempos[i].tick) return false;
        if (std::abs (a.tempos[i].bpm - b.tempos[i].bpm) > 0.05) return false;
    }
    for (std::size_t i = 0; i < a.markers.size(); ++i)
    {
        if (a.markers[i].tick != b.markers[i].tick || a.markers[i].text != b.markers[i].text)
            return false;
    }
    for (std::size_t i = 0; i < a.tracks.size(); ++i)
    {
        const auto& ta = *a.tracks[i];
        const auto& tb = *b.tracks[i];
        if (ta.name != tb.name || ta.drum != tb.drum || ta.notes.size() != tb.notes.size()
            || ta.controls.size() != tb.controls.size() || ta.arts.size() != tb.arts.size())
            return false;
        for (std::size_t ai = 0; ai < ta.arts.size(); ++ai)
        {
            if (ta.arts[ai].midiBank != tb.arts[ai].midiBank || ta.arts[ai].midiProgram != tb.arts[ai].midiProgram)
                return false;
        }
        for (std::size_t ni = 0; ni < ta.notes.size(); ++ni)
        {
            const auto& x = ta.notes[ni];
            const auto& y = tb.notes[ni];
            if (x.start != y.start || x.dur != y.dur || x.pitch != y.pitch || x.vel != y.vel
                || x.offVel != y.offVel || x.art != y.art)
                return false;
        }
        for (std::size_t ci = 0; ci < ta.controls.size(); ++ci)
        {
            if (ta.controls[ci] != tb.controls[ci])
                return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE ("Midi guessFamily and notation hints")
{
    CHECK (guessFamily ("竹笛", 0, false) == Family::Winds);
    CHECK (guessFamily ("梆笛", 0, false) == Family::Winds);
    CHECK (guessFamily ("曲笛", 0, false) == Family::Winds);
    CHECK (guessFamily ("洞箫", 0, false) == Family::Winds);
    CHECK (guessFamily ("笙", 0, false) == Family::Winds);
    CHECK (guessFamily ("唢呐", 0, false) == Family::Winds);
    CHECK (guessFamily ("管子", 0, false) == Family::Winds);
    CHECK (guessFamily ("长笛", 0, false) == Family::Winds);
    CHECK (guessFamily ("单簧管", 0, false) == Family::Winds);
    CHECK (guessFamily ("二胡", 0, false) == Family::Bowed);
    CHECK (guessFamily ("中胡", 0, false) == Family::Bowed);
    CHECK (guessFamily ("高胡", 0, false) == Family::Bowed);
    CHECK (guessFamily ("板胡", 0, false) == Family::Bowed);
    CHECK (guessFamily ("京胡", 0, false) == Family::Bowed);
    CHECK (guessFamily ("马头琴", 0, false) == Family::Bowed);
    CHECK (guessFamily ("琵琶", 0, false) == Family::Plucked);
    CHECK (guessFamily ("三弦", 0, false) == Family::Plucked);
    CHECK (guessFamily ("扬琴", 0, false) == Family::Plucked);
    CHECK (guessFamily ("古筝", 0, false) == Family::Plucked);
    CHECK (guessFamily ("古琴", 0, false) == Family::Plucked);
    CHECK (guessFamily ("中阮", 0, false) == Family::Plucked);
    CHECK (guessFamily ("柳琴", 0, false) == Family::Plucked);
    CHECK (guessFamily ("竖琴", 0, false) == Family::Plucked);
    CHECK (guessFamily ("大鼓", 0, false) == Family::Drums);
    CHECK (guessFamily ("堂鼓", 0, false) == Family::Drums);
    CHECK (guessFamily ("排鼓", 0, false) == Family::Drums);
    CHECK (guessFamily ("大锣", 0, false) == Family::Drums);
    CHECK (guessFamily ("架子鼓", 0, false) == Family::Drums);
    CHECK (guessFamily ("打击乐", 0, false) == Family::Drums);
    CHECK (guessFamily ("圆号（F）", 0, false) == Family::Brass);
    CHECK (guessFamily ("小号", 0, false) == Family::Brass);
    CHECK (guessFamily ("长号", 0, false) == Family::Brass);
    CHECK (guessFamily ("小提琴", 0, false) == Family::Strings);
    CHECK (guessFamily ("中提琴", 0, false) == Family::Strings);
    CHECK (guessFamily ("大提琴", 0, false) == Family::Strings);
    CHECK (guessFamily ("弦乐", 0, false) == Family::Strings);
    CHECK (guessFamily ("电吉他", 0, false) == Family::Guitar);
    CHECK (guessFamily ("木吉他", 0, false) == Family::Guitar);
    CHECK (guessFamily ("贝斯", 0, false) == Family::Bass);
    CHECK (guessFamily ("贝司", 0, false) == Family::Bass);
    CHECK (guessFamily ("低音提琴", 0, false) == Family::Bass);
    CHECK (guessFamily ("人声", 0, false) == Family::Voice);
    CHECK (guessFamily ("合唱", 0, false) == Family::Voice);
    CHECK (guessFamily ("Supersaw Lead", 0, false) == Family::Synth);
    CHECK (guessFamily ("Synth Pluck", 0, false) == Family::Synth);
    CHECK (guessFamily ("Warm Pad", 0, false) == Family::Synth);
    CHECK (guessFamily ("UnknownPart", 73, false) == Family::Winds);
    CHECK (guessFamily ("UnknownPart", 110, false) == Family::Bowed);
    CHECK (guessFamily ("UnknownPart", 0, true) == Family::Drums);
}

TEST_CASE ("Midi synthetic features, SMPTE rejection, and round-trip with >16 tracks")
{
    // Format 0 with running status, SysEx, unknown meta, overlapping FIFO notes, zero-length note, two channels.
    const std::vector<std::uint8_t> fmt0 {
        'M','T','h','d', 0,0,0,6, 0,0, 0,1, 0x01,0xE0, // format 0, 1 track, ppq 480
        'M','T','r','k', 0,0,0,42,
        0x00, 0xFF, 0x03, 0x04, 'T','e','s','t',       // track name
        0x00, 0xF0, 0x02, 0x7E, 0x7F,                  // SysEx
        0x00, 0xFF, 0x7F, 0x02, 0x01, 0x02,            // unknown meta
        0x00, 0x90, 60, 100,                           // ch0 C4 on @ 0
        0x00, 60, 80,                                  // running status: ch0 C4 on @ 0 (overlap)
        0x00, 0x90, 60, 0,                             // ch0 C4 off @ 0 -> zero-len becomes 1 tick
        0x60, 0x80, 60, 50,                            // ch0 C4 off @ 96
        0x00, 0x91, 64, 90,                            // ch1 E4 on @ 96 (unclosed!)
        0x00, 0xFF, 0x2F, 0x00
    };
    MidiImportReport report;
    const auto p0 = importMidi (fmt0, &report);
    REQUIRE (p0->tracks.size() == 2);
    REQUIRE (p0->tracks[0]->notes.size() == 2);
    CHECK (p0->tracks[0]->notes[0].vel == 100);
    CHECK (p0->tracks[0]->notes[0].dur == 1);
    CHECK (p0->tracks[0]->notes[1].vel == 80);
    CHECK (p0->tracks[0]->notes[1].dur == 96);
    CHECK (p0->tracks[0]->notes[1].offVel == 50);
    CHECK (p0->tracks[1]->notes.size() == 1);
    CHECK (! report.warnings.empty());

    // SMPTE rejection
    const std::vector<std::uint8_t> smpte {
        'M','T','h','d', 0,0,0,6, 0,1, 0,0, 0xE7, 0x28
    };
    CHECK_THROWS_AS (importMidi (smpte), EditError);

    // Format 2 treated as 1
    const std::vector<std::uint8_t> fmt2 {
        'M','T','h','d', 0,0,0,6, 0,2, 0,1, 0x01,0xE0,
        'M','T','r','k', 0,0,0,12,
        0x00, 0x90, 60, 96,
        0x60, 0x80, 60, 64,
        0x00, 0xFF, 0x2F, 0x00
    };
    REQUIRE (importMidi (fmt2)->tracks.size() == 1);

    // Round-trip with 18 tracks (tests multi-port assignment), pitch bend, pressure, CC, markers, notation hints.
    Project src;
    src.title = "多轨测试";
    src.ppq = 480;
    src.tempos = { { 0, 120.0 }, { 960, 90.0 } };
    src.timeSigs = { { 0, 4, 4 }, { 1920, 3, 4 } };
    src.keySigs = { { 0, 2, false } };
    src.markers = { { 1, 0, "A段" } };
    src.nextId = 2;
    auto base = std::make_shared<Project> (src);
    ProjectEditor ed (base);
    for (int i = 0; i < 18; ++i)
    {
        auto& t = ed.addTrack (i == 0 ? "圆号（F）" : (i == 1 ? "钢琴" : (i == 2 ? "中胡" : (i == 3 ? "电吉他" : (i == 4 ? "贝斯" : ("轨" + std::to_string (i)))))));
        t.drum = (i == 17);
        t.arts[0].midiProgram = i;
        t.arts[0].midiBank = i == 0 ? 128 : 0;
        t.arts[0].midiChannel = (i < 2) ? 0 : (t.drum ? 9 : -1);
        t.controls.push_back ({ 120, 11, 80, 0 });
        t.controls.push_back ({ 240, ControlEvent::kPitchBend, -2048, 0 });
        t.controls.push_back ({ 360, ControlEvent::kPressure, 42, 0 });
        ed.addNote (t.id, { 0, 0, 480, static_cast<std::uint8_t> (48 + i), 96, 60, 0 });
        ed.addNote (t.id, { 0, 480, 240, static_cast<std::uint8_t> (52 + i), 88, 55, 0 });
    }
    const auto built = ed.finish();
    const auto bytes = exportMidi (*built);
    const auto reimp = importMidi (bytes);
    CHECK (sameMidiContent (*built, *reimp));
    CHECK (reimp->tracks[0]->notation.transpose == 7);
    CHECK (reimp->tracks[1]->notation.staves == 2);
    CHECK (reimp->tracks[2]->notation.clef == Clef::Alto);
    CHECK (reimp->tracks[3]->notation.clef == Clef::Treble8vb);
    CHECK (reimp->tracks[4]->notation.clef == Clef::Bass8vb);
    CHECK (reimp->tracks[17]->notation.clef == Clef::Percussion);

    // decodeText: valid UTF-8, GB18030 ("竹笛"), Shift-JIS fallback ("ﾃｽﾄ", invalid in GB18030 due to trailing 0xC4).
    const std::string utf8 = "竹笛";
    CHECK (decodeText (std::span<const std::uint8_t> (reinterpret_cast<const std::uint8_t*> (utf8.data()), utf8.size())) == utf8);
#ifdef _WIN32
    const std::vector<std::uint8_t> gbk { 0xD6, 0xF1, 0xB5, 0xD1 }; // "竹笛"
    CHECK (decodeText (gbk) == "竹笛");
    const std::vector<std::uint8_t> sjis { 0xC3, 0xBD, 0xC4 }; // "ﾃｽﾄ"
    CHECK (decodeText (sjis) == "ﾃｽﾄ");
#endif

    // Per-track channel isolation: two tracks sharing channel 0 keep distinct programs (73 and 110).
    const std::vector<std::uint8_t> sharedCh {
        'M','T','h','d', 0,0,0,6, 0,1, 0,2, 0x01,0xE0,
        'M','T','r','k', 0,0,0,15,
        0x00, 0xC0, 73,
        0x00, 0x90, 72, 90,
        0x60, 0x80, 72, 64,
        0x00, 0xFF, 0x2F, 0x00,
        'M','T','r','k', 0,0,0,15,
        0x00, 0xC0, 110,
        0x00, 0x90, 69, 90,
        0x60, 0x80, 69, 64,
        0x00, 0xFF, 0x2F, 0x00
    };
    const auto iso = importMidi (sharedCh);
    REQUIRE (iso->tracks.size() == 2);
    CHECK (iso->tracks[0]->arts[0].midiChannel == 0);
    CHECK (iso->tracks[0]->arts[0].midiProgram == 73);
    CHECK (iso->tracks[1]->arts[0].midiChannel == 0);
    CHECK (iso->tracks[1]->arts[0].midiProgram == 110);
}

TEST_CASE ("Midi real files import, round-trip, and performance")
{
    const auto dir = testDataDir();
    if (! dir)
        SKIP ("BARLINE_TEST_DATA is not set");

    // score18.mid
    const auto score18 = importMidiFile (*dir / "score18.mid");
    const std::vector<std::size_t> expectedCounts {
        564, 539, 73, 153, 433, 760, 1469, 175, 977, 589, 1196, 858, 794, 155, 613, 713, 845, 479
    };
    REQUIRE (score18->tracks.size() == expectedCounts.size());
    for (std::size_t i = 0; i < expectedCounts.size(); ++i)
        CHECK (score18->tracks[i]->notes.size() == expectedCounts[i]);

    // Verify track programs (including MuseScore PC-before-FF21 tracks on port 1).
    const std::vector<int> expectedPrograms {
        73, 21, 111, 68, 60, 0, 0, 15, 105, 106, 0, 0, 29, 110, 41, 48, 42, 33
    };
    for (std::size_t i = 0; i < expectedPrograms.size(); ++i)
    {
        INFO ("track " << i << " " << score18->tracks[i]->name);
        CHECK (score18->tracks[i]->arts[0].midiProgram == expectedPrograms[i]);
    }
    bool sawDizi = false, sawErhu = false;
    for (const auto& t : score18->tracks)
    {
        if (t->name.find ("竹笛") != std::string::npos)
        {
            sawDizi = true;
            CHECK (t->arts[0].midiChannel == 0);
            CHECK (t->arts[0].midiProgram == 73);
        }
        if (t->name.find ("二胡") != std::string::npos)
        {
            sawErhu = true;
            CHECK (t->arts[0].midiChannel == 11);
            CHECK (t->arts[0].midiProgram == 110);
        }
    }
    CHECK (sawDizi);
    CHECK (sawErhu);

    // Round-trip score18, bingge5, freljord
    for (const char* file : { "score18.mid", "bingge5.mid", "freljord.mid" })
    {
        INFO (file);
        const auto orig = importMidiFile (*dir / file);
        CHECK (! orig->tracks.empty());
        const auto exported = exportMidi (*orig);
        const auto reimp = importMidi (exported);
        CHECK (sameMidiContent (*orig, *reimp));
    }

    // Single-track commit performance on score18 must stay under 5 ms.
    Session s;
    s.replace (score18, "score18");
    const Id firstTrack = score18->tracks.front()->id;
    const auto t0 = std::chrono::steady_clock::now();
    s.edit ("perf", Actor::user(), [&] (ProjectEditor& ed)
    {
        ed.addNote (firstTrack, { 0, 0, 480, 60, 96, 64, 0 });
    });
    const auto t1 = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli> (t1 - t0).count();
    CHECK (ms < 5.0);
}

TEST_CASE ("Midi fuzzing corrupted freljord.mid never crashes or hangs")
{
    const auto dir = testDataDir();
    if (! dir)
        SKIP ("BARLINE_TEST_DATA is not set");

    const auto orig = readAllBytes (*dir / "freljord.mid");
    REQUIRE (! orig.empty());

    std::mt19937 rng (42);
    int succeeded = 0;
    int rejected = 0;
    for (int i = 0; i < 2000; ++i)
    {
        auto mutated = orig;
        if (rng() % 2 == 0)
        {
            const std::size_t newSize = rng() % orig.size();
            mutated.resize (newSize);
        }
        else
        {
            const int flips = 1 + static_cast<int> (rng() % 6);
            for (int f = 0; f < flips; ++f)
                mutated[rng() % mutated.size()] = static_cast<std::uint8_t> (rng() & 0xFF);
        }
        try
        {
            (void) importMidi (mutated);
            ++succeeded;
        }
        catch (const EditError&)
        {
            ++rejected;
        }
    }
    CHECK (succeeded + rejected == 2000);
}
