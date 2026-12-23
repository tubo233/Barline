// Which note values a stretch of music is written with.
#pragma once

#include "Score.h"

#include <utility>
#include <vector>

namespace bl::notation_internal
{

struct WrittenValue
{
    int dur; // kDiv units
    int log2den; // as in ScoreEvent
    int dots;
};

struct Metre
{
    int num = 4, den = 4;
    int length = 4 * kDiv;
    std::vector<std::pair<int, int>> beats; // [start, end) from the start of the measure
};
Metre makeMetre (int num, int den, int length);

// Writes [from, to) of a measure with as few symbols as the metre allows; among equal numbers it ties at the strongest
// positions, then puts the longer value first (3.5 beats = dotted half + eighth).
std::vector<WrittenValue> splitIntoValues (int from, int to, const Metre&, bool isRest);

} // namespace bl::notation_internal
