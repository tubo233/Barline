// Chinese names of the General MIDI programs and drum kits.
#pragma once

#include <string>

namespace bl
{

std::string gmProgramName (int program); // 0..127; empty outside
std::string gmDrumKitName (int program); // "标准鼓组"; empty for numbers without a General MIDI / GS kit

} // namespace bl
