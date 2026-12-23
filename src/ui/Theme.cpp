#include "Theme.h"
#include "audio/GmNames.h"

#include <cmath>
#include <cstdio>

namespace bl::theme
{

juce::Font ui (float height, bool bold)
{
    return juce::Font (juce::FontOptions ("Microsoft YaHei UI", height, bold ? juce::Font::bold : juce::Font::plain));
}

juce::Font digits (float height)
{
    return juce::Font (juce::FontOptions ("Bahnschrift", height, juce::Font::plain));
}

juce::String formatTime (double seconds)
{
    if (! std::isfinite (seconds) || seconds < 0.0)
        seconds = 0.0;
    const auto totalMs = static_cast<std::int64_t> (std::llround (seconds * 1000.0));
    const auto ms = totalMs % 1000;
    const auto totalSec = totalMs / 1000;
    const auto sec = totalSec % 60;
    const auto min = totalSec / 60;
    char buf[32] {};
    std::snprintf (buf, sizeof (buf), "%02lld:%02lld.%03lld",
                   static_cast<long long> (min),
                   static_cast<long long> (sec),
                   static_cast<long long> (ms));
    return juce::String (buf);
}

juce::String formatBarBeat (int bar, int beat, int sixteenth)
{
    char buf[32] {};
    std::snprintf (buf, sizeof (buf), "%03d.%d.%d", bar, beat, sixteenth);
    return juce::String (buf);
}

juce::String formatCount (std::size_t value)
{
    const std::string raw = std::to_string (value);
    std::string out;
    out.reserve (raw.size() + raw.size() / 3);
    for (std::size_t i = 0; i < raw.size(); ++i)
    {
        if (i > 0 && (raw.size() - i) % 3 == 0)
            out.push_back (',');
        out.push_back (raw[i]);
    }
    return juce::String::fromUTF8 (out.c_str());
}

juce::String fallbackGmName (const juce::String& library, const juce::String& preset)
{
    if (preset.isEmpty())
        return {};
    if (! library.startsWith ("sf2:"))
        return preset;

    const auto colon = preset.indexOfChar (':');
    const int bank = colon >= 0 ? preset.substring (0, colon).getIntValue() : 0;
    const int prog = colon >= 0 ? preset.substring (colon + 1).getIntValue() : preset.getIntValue();
    if (bank == 128)
        return juce::String::fromUTF8 ("打击乐");

    const std::string name = gmProgramName (prog);
    return name.empty() ? preset : juce::String::fromUTF8 (name.c_str());
}

} // namespace bl::theme
