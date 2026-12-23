#include "core/Analysis.h"
#include "core/ProjectEditor.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <vector>

using namespace bl;
using Catch::Approx;

namespace
{

Project makeChordProject (const std::vector<int>& pitches)
{
    Project p;
    p.ppq = 480;
    auto t = std::make_shared<Track>();
    t->id = 1;
    t->arts.push_back (Articulation {});
    Id nid = 2;
    for (int pitch : pitches)
        t->notes.push_back ({ nid++, 0, 1920, static_cast<std::uint8_t> (pitch), 96, 64, 0 });
    p.tracks.push_back (t);
    p.nextId = nid;
    return p;
}

} // namespace

TEST_CASE ("Analysis key estimation and names")
{
    CHECK (keyName (0, true) == "A minor");
    CHECK (keyNameZh (0, true) == "a小调 (1=C)");
    CHECK (keyName (-2, false) == "Bb major");
    CHECK (keyNameZh (-2, false) == "Bb大调 (1=Bb)");

    // Empty project -> 0 confidence
    Project empty;
    CHECK (estimateKey (empty, 0, 1920).confidence == 0.0);

    // C major scale + chord; drum track should be ignored.
    Project p;
    p.ppq = 480;
    auto t = std::make_shared<Track>();
    t->id = 1;
    t->arts.push_back (Articulation {});
    const std::vector<int> cMaj { 60, 62, 64, 65, 67, 69, 71, 60, 64, 67 };
    Tick tick = 0;
    Id nid = 2;
    for (int pitch : cMaj)
    {
        t->notes.push_back ({ nid++, tick, 480, static_cast<std::uint8_t> (pitch), 96, 64, 0 });
        tick += 480;
    }
    auto drums = std::make_shared<Track>();
    drums->id = nid++;
    drums->drum = true;
    drums->arts.push_back (Articulation {});
    for (int i = 0; i < 20; ++i)
        drums->notes.push_back ({ nid++, i * 240, 240, 37, 100, 64, 0 }); // C# would skew key if not ignored
    p.tracks = { t, drums };

    const auto key = estimateKey (p, 0, tick);
    CHECK (key.fifths == 0);
    CHECK_FALSE (key.minor);
    CHECK (key.confidence > 0.0);
}

TEST_CASE ("Analysis recognizes all required chord qualities")
{
    struct Case { std::vector<int> pitches; std::string expected; };
    const std::vector<Case> cases {
        { { 48, 60, 64, 67 }, "C" },
        { { 45, 57, 60, 64 }, "Am" },
        { { 43, 55, 59, 62, 65 }, "G7" },
        { { 41, 53, 57, 60, 64 }, "Fmaj7" },
        { { 50, 62, 65, 69, 72 }, "Dm7" },
        { { 47, 59, 62, 65 }, "Bdim" },
        { { 48, 60, 64, 68 }, "Caug" },
        { { 48, 60, 65, 67 }, "Csus4" },
        { { 48, 60, 62, 67 }, "Csus2" },
        { { 40, 52, 59 }, "E5" },
    };

    for (const auto& c : cases)
    {
        const Project p = makeChordProject (c.pitches);
        const auto chords = estimateChords (p, 0, 1920);
        REQUIRE (chords.size() == 1);
        INFO ("Expected " << c.expected << " got " << chords[0].name);
        CHECK (chords[0].name == c.expected);
    }

    const auto nc = estimateChords (Project {}, 0, 1920);
    REQUIRE (nc.size() == 1);
    CHECK (nc[0].name == "N.C.");
}

TEST_CASE ("Analysis trackStats polyphony and active bars")
{
    Project p;
    p.ppq = 480;
    Track t;
    t.id = 7;
    t.notes = {
        { 1, 0, 480, 60, 96, 64, 0 },
        { 2, 480, 480, 62, 96, 64, 0 }, // touches note 1 at 480 -> polyphony still 1
        { 3, 1920, 960, 64, 96, 64, 0 },
        { 4, 2160, 480, 67, 96, 64, 0 },
        { 5, 2200, 480, 72, 96, 64, 0 }, // 3-note overlap in bar 2
        { 6, 7680, 480, 55, 96, 64, 0 }, // bar 5
    };
    const auto st = trackStats (p, t, 0, 9600);
    CHECK (st.track == 7);
    CHECK (st.notes == 6);
    CHECK (st.low == 55);
    CHECK (st.high == 72);
    CHECK (st.maxPolyphony == 3);
    CHECK (st.notesPerBar == Approx (2.0));
    REQUIRE (st.activeBars.size() == 2);
    CHECK (st.activeBars[0] == std::pair<int, int> { 1, 2 });
    CHECK (st.activeBars[1] == std::pair<int, int> { 5, 5 });
}
