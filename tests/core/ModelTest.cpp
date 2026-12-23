#include "core/Model.h"

#include <catch2/catch_test_macros.hpp>

using namespace bl;

TEST_CASE ("pitch names round-trip")
{
    for (int p = 0; p < 128; ++p)
    {
        CHECK (parsePitch (pitchName (p)) == p);
        CHECK (parsePitch (pitchName (p, true)) == p);
    }
    CHECK (pitchName (60) == "C4");
    CHECK (parsePitch ("e5") == 76);
    CHECK (parsePitch ("Cb4") == 59);
    for (auto bad : { "", "H4", "C", "C#", "C99", "C4x", "-1" })
        CHECK (! parsePitch (bad));
}
