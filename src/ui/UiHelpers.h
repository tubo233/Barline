// Small stateless helpers shared by the sound, score, agent, settings and export panels.
#pragma once

#include "Theme.h"
#include "core/Model.h"
#include "core/Paths.h"

#include <juce_core/juce_core.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>

namespace bl::ui
{

inline juce::String utf8 (const std::string& s)
{
    return juce::String::fromUTF8 (s.c_str());
}

inline juce::String utf8 (const char* s)
{
    return juce::String::fromUTF8 (s);
}

inline juce::String familyLabelZh (Family f)
{
    switch (f)
    {
        case Family::Winds:   return utf8 ("管乐");
        case Family::Bowed:   return utf8 ("拉弦");
        case Family::Keys:    return utf8 ("键盘");
        case Family::Plucked: return utf8 ("弹拨");
        case Family::Drums:   return utf8 ("打击乐");
        case Family::Brass:   return utf8 ("铜管");
        case Family::Strings: return utf8 ("弦乐");
        case Family::Guitar:  return utf8 ("吉他");
        case Family::Bass:    return utf8 ("贝斯");
        case Family::Synth:   return utf8 ("合成器");
        case Family::Voice:   return utf8 ("人声");
        case Family::Other:   return utf8 ("其他");
    }
    return utf8 ("其他");
}

inline constexpr std::array<Family, 12> kAllFamilies { {
    Family::Winds, Family::Bowed, Family::Keys, Family::Plucked,
    Family::Drums, Family::Brass, Family::Strings, Family::Guitar,
    Family::Bass, Family::Synth, Family::Voice, Family::Other
} };

inline juce::String formatBytes (std::int64_t bytes)
{
    if (bytes <= 0)
        return utf8 ("未知大小");
    const double b = static_cast<double> (bytes);
    char buf[48] {};
    if (b >= 1073741824.0)
        std::snprintf (buf, sizeof (buf), "%.2f GB", b / 1073741824.0);
    else if (b >= 1048576.0)
        std::snprintf (buf, sizeof (buf), "%.1f MB", b / 1048576.0);
    else if (b >= 1024.0)
        std::snprintf (buf, sizeof (buf), "%.0f KB", b / 1024.0);
    else
        std::snprintf (buf, sizeof (buf), "%lld B", static_cast<long long> (bytes));
    return juce::String (buf);
}

inline juce::String formatSpeed (double bytesPerSecond)
{
    if (! std::isfinite (bytesPerSecond) || bytesPerSecond <= 0.0)
        return {};
    char buf[48] {};
    if (bytesPerSecond >= 1048576.0)
        std::snprintf (buf, sizeof (buf), "%.1f MB/s", bytesPerSecond / 1048576.0);
    else if (bytesPerSecond >= 1024.0)
        std::snprintf (buf, sizeof (buf), "%.0f KB/s", bytesPerSecond / 1024.0);
    else
        std::snprintf (buf, sizeof (buf), "%.0f B/s", bytesPerSecond);
    return juce::String (buf);
}

inline juce::String formatUnixTime (std::int64_t unixSec)
{
    if (unixSec <= 0)
        return utf8 ("--:--:--");
    std::time_t t = static_cast<std::time_t> (unixSec);
    std::tm tm {};
#ifdef _WIN32
    localtime_s (&tm, &t);
#else
    localtime_r (&t, &tm);
#endif
    char buf[32] {};
    std::snprintf (buf, sizeof (buf), "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
    return juce::String (buf);
}

inline juce::String formatRangeZh (int low, int high, bool drum)
{
    if (drum)
        return utf8 ("打击乐");
    return utf8 (pitchName (low)) + utf8 ("–") + utf8 (pitchName (high));
}

inline void openPathInExplorer (const std::filesystem::path& path)
{
    const juce::File f (utf8 (toUtf8 (path)));
    if (f.exists())
        f.revealToUser();
    else if (f.getParentDirectory().exists())
        f.getParentDirectory().startAsProcess();
}

inline bool isSafeWebUrl (const std::string& url)
{
    return url.starts_with ("https://") || url.starts_with ("http://");
}

inline void openWebPage (const std::string& url)
{
    if (isSafeWebUrl (url))
        juce::URL (utf8 (url)).launchInDefaultBrowser();
}

inline juce::String extractExtensionLower (const std::filesystem::path& p)
{
    return utf8 (toUtf8 (p.extension())).toLowerCase();
}

inline bool hasAnyExtension (const std::filesystem::path& p, std::initializer_list<const char*> exts)
{
    const auto ext = extractExtensionLower (p);
    for (const char* e : exts)
        if (ext == e)
            return true;
    return false;
}

inline juce::String paperSizeLabel (int idx)
{
    switch (idx)
    {
        case 0: return utf8 ("A4 竖版");
        case 1: return utf8 ("A4 横版");
        case 2: return utf8 ("A3 竖版");
        case 3: return utf8 ("A3 横版");
        case 4: return utf8 ("B5 竖版");
        default: return utf8 ("A4 竖版");
    }
}

inline void applyPaperSize (int idx, double& widthMm, double& heightMm)
{
    switch (idx)
    {
        case 1: widthMm = 297.0; heightMm = 210.0; break;
        case 2: widthMm = 297.0; heightMm = 420.0; break;
        case 3: widthMm = 420.0; heightMm = 297.0; break;
        case 4: widthMm = 176.0; heightMm = 250.0; break;
        case 0:
        default: widthMm = 210.0; heightMm = 297.0; break;
    }
}

inline int measureTextWidth (const juce::Font& font, const juce::String& text)
{
    juce::GlyphArrangement glyphs;
    glyphs.addLineOfText (font, text, 0.0f, 0.0f);
    return static_cast<int> (std::ceil (glyphs.getBoundingBox (0, -1, true).getWidth()));
}

inline void drawPillBadge (juce::Graphics& g, juce::Rectangle<float> bounds, const juce::String& text,
                           juce::Colour bg, juce::Colour border, juce::Colour fg, float fontSize = 10.5f)
{
    g.setColour (bg);
    g.fillRoundedRectangle (bounds, 3.0f);
    if (! border.isTransparent())
    {
        g.setColour (border);
        g.drawRoundedRectangle (bounds.reduced (0.5f), 3.0f, 1.0f);
    }
    g.setColour (fg);
    g.setFont (theme::ui (fontSize, true));
    g.drawText (text, bounds.toNearestInt(), juce::Justification::centred, true);
}

inline void paintThemedProgress (juce::Graphics& g, juce::Rectangle<float> bounds, double progress,
                                 juce::Colour fillColour)
{
    g.setColour (theme::col::well);
    g.fillRoundedRectangle (bounds, 3.0f);
    g.setColour (theme::col::line);
    g.drawRoundedRectangle (bounds.reduced (0.5f), 3.0f, 1.0f);
    const float w = static_cast<float> (std::clamp (progress, 0.0, 1.0)) * bounds.getWidth();
    if (w > 1.0f)
    {
        g.setColour (fillColour);
        g.fillRoundedRectangle (bounds.withWidth (w), 3.0f);
    }
}

} // namespace bl::ui
