#include "core/TimeMap.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace bl;
using Catch::Approx;

TEST_CASE ("TimeMap tempo and meter changes round-trip")
{
    Project p;
    p.ppq = 480;
    p.tempos = {
        { 0, 120.0 },        // 0.5 s per quarter
        { 4 * 480, 60.0 },   // bar 2: 1.0 s per quarter
        { 7 * 480, 180.0 },  // bar 3: 1/3 s per quarter
    };
    p.timeSigs = {
        { 0, 4, 4 },         // bar 1: 1920 ticks (0..1920)
        { 1920, 3, 4 },      // bar 2: 1440 ticks (1920..3360)
        { 3360, 6, 8 },      // bar 3: 1440 ticks (3360..4800), beat = 240
        { 4800, 5, 4 },      // bar 4+: 2400 ticks, beat = 480
    };

    TimeMap tm (p);

    CHECK (tm.barStart (1) == 0);
    CHECK (tm.barStart (2) == 1920);
    CHECK (tm.barStart (3) == 3360);
    CHECK (tm.barStart (4) == 4800);
    CHECK (tm.barStart (5) == 7200);

    CHECK (tm.barLength (1) == 1920);
    CHECK (tm.barLength (2) == 1440);
    CHECK (tm.barLength (3) == 1440);
    CHECK (tm.barLength (4) == 2400);

    CHECK (tm.beatTicks (1) == 480);
    CHECK (tm.beatTicks (3) == 240);
    CHECK (tm.beatTicks (4) == 480);

    CHECK (tm.barAt (-100) == 1);
    CHECK (tm.barAt (0) == 1);
    CHECK (tm.barAt (1919) == 1);
    CHECK (tm.barAt (1920) == 2);
    CHECK (tm.barAt (3359) == 2);
    CHECK (tm.barAt (3360) == 3);
    CHECK (tm.barAt (4799) == 3);
    CHECK (tm.barAt (4800) == 4);
    CHECK (tm.barAt (7200) == 5);

    // Tempo checks
    CHECK (tm.bpmAt (0) == Approx (120.0));
    CHECK (tm.bpmAt (1920) == Approx (60.0));
    CHECK (tm.bpmAt (3360) == Approx (180.0));
    CHECK (tm.tickToSeconds (1920) == Approx (2.0));
    CHECK (tm.tickToSeconds (3360) == Approx (5.0)); // 2.0 + 3 * 1.0
    CHECK (tm.tickToSeconds (4800) == Approx (6.0)); // 5.0 + 3 * (1/3)
    CHECK (tm.secondsToTick (-5.0) == 0.0);

    for (double t : { 0.0, 120.0, 1919.0, 1920.0, 2640.0, 3360.0, 4123.5, 4800.0, 9999.0 })
        CHECK (tm.secondsToTick (tm.tickToSeconds (t)) == Approx (t).margin (1e-6));

    // BarBeat round-trip
    for (Tick t : { 0, 240, 480, 1800, 1920, 2160, 3360, 3600, 4560, 4800, 6000, 8160 })
    {
        const auto bb = tm.toBarBeat (t);
        CHECK (tm.fromBarBeat (bb.bar, bb.beat) == t);
    }

    // Beats beyond the bar carry over into the next bar
    CHECK (tm.fromBarBeat (1, 5.0) == tm.barStart (2));
    CHECK (tm.fromBarBeat (2, 4.0) == tm.barStart (3));
    CHECK (tm.fromBarBeat (3, 7.0) == tm.barStart (4));
    CHECK (tm.timeSigAt (3500).num == 6);
    CHECK (tm.timeSigAt (3500).den == 8);
}
