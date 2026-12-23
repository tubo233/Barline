// Colours, fonts and metrics of the user interface. Components never use literal colours.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace bl::theme
{

namespace col
{
inline const juce::Colour window { 0xff0d0e11 }; // behind everything
inline const juce::Colour bar { 0xff181a1f }; // top bar, tab strips
inline const juce::Colour panel { 0xff16181d }; // lane headers, side panels
inline const juce::Colour laneA { 0xff121418 }, laneB { 0xff15171c }; // alternating lane backgrounds
inline const juce::Colour ruler { 0xff1b1d23 };
inline const juce::Colour well { 0xff0c0d10 }; // sunken displays, text fields
inline const juce::Colour line { 0xff2e323a }; // borders
inline const juce::Colour lineSoft { 0xff1f2228 };
inline const juce::Colour gridBar { 0xff2c3038 }, gridBeat { 0xff1c1f25 }, gridSub { 0xff171a1f };
inline const juce::Colour text { 0xffeef0f4 }, textMid { 0xffa9afba }, textDim { 0xff747b87 };
inline const juce::Colour accent { 0xffe9ba54 }; // amber: positions, markers, selection
inline const juce::Colour playhead { 0xffeb5046 };
inline const juce::Colour play { 0xff6ed278 };
inline const juce::Colour agent { 0xff6fc7c1 }; // everything done by agents
inline const juce::Colour danger { 0xffe0604f };
inline const juce::Colour meterLow { 0xff57c46a }, meterHigh { 0xffd8b34a }, meterClip { 0xffeb5046 };
inline const juce::Colour wellBorder { 0xff252830 };
inline const juce::Colour control { 0xff22252c };
inline const juce::Colour controlHover { 0xff2c3039 };
inline const juce::Colour controlDown { 0xff1c1f25 };
inline const juce::Colour controlActive { 0xff2f3644 };
inline const juce::Colour muteActive { 0xff9a5248 };
inline const juce::Colour soloActive { 0xffc9a03d };
inline const juce::Colour loopFill { 0x2ee9ba54 };
inline const juce::Colour loopEdge { 0xb8e9ba54 };
inline const juce::Colour unplayedVeil { 0x8a0d0e11 };
inline const juce::Colour shadow { 0x88000000 };
inline const juce::Colour overlay { 0xb00a0b0e };
inline const juce::Colour splitter { 0xff1f2228 };
inline const juce::Colour splitterHover { 0xff3f4654 };
inline const juce::Colour draftBg { 0xff152325 };
inline const juce::Colour draftLine { 0xff366e6b };
inline const juce::Colour meterBg { 0xff0e1014 };
inline const juce::Colour scrollThumb { 0xff383d48 };
inline const juce::Colour scrollThumbHover { 0xff4e5666 };
inline const juce::Colour white { 0xffffffff };
inline const juce::Colour transparent { 0x00000000 };
inline const juce::Colour scoreDesk { 0xff20232a };
inline const juce::Colour scorePaper { 0xffffffff };
inline const juce::Colour scoreInk { 0xff111111 };
inline const juce::Colour scoreHighlight { 0x55e9ba54 };
inline const juce::Colour scoreHighlightBorder { 0xffe9ba54 };
inline const juce::Colour scoreSelection { 0x446fc7c1 };
inline const juce::Colour scoreSelectionBorder { 0xff6fc7c1 };
inline const juce::Colour warning { 0xffe6a23c };
inline const juce::Colour warningBg { 0xff2b2012 };
inline const juce::Colour warningBorder { 0xff7a531e };
inline const juce::Colour agentBg { 0xff122426 };
inline const juce::Colour agentBorder { 0xff2f6865 };
inline const juce::Colour dangerBg { 0xff2a1715 };
inline const juce::Colour dangerBorder { 0xff7a3931 };
inline const juce::Colour okBg { 0xff142618 };
inline const juce::Colour okBorder { 0xff2e6b3a };
inline const juce::Colour pianoWhiteKey { 0xffd0d4dc };
inline const juce::Colour pianoWhiteKeyActive { 0xffeef0f4 };
inline const juce::Colour pianoBlackKey { 0xff1e2128 };
inline const juce::Colour pianoBlackKeyActive { 0xff363c48 };
inline const juce::Colour pianoKeyLine { 0xff2b2f38 };
inline const juce::Colour pianoRowWhite { 0xff171a20 };
inline const juce::Colour pianoRowBlack { 0xff111318 };
inline const juce::Colour pianoRowScale { 0xff1c2029 };
inline const juce::Colour pianoRowTonic { 0xff242a36 };
inline const juce::Colour pianoRowHover { 0x16ffffff };
inline const juce::Colour marqueeFill { 0x26e9ba54 };
inline const juce::Colour marqueeEdge { 0xcce9ba54 };
inline const juce::Colour chordStrip { 0xff14161c };
inline const juce::Colour faderTrack { 0xff0c0d10 };
inline const juce::Colour faderThumb { 0xff3c4250 };
inline const juce::Colour faderThumbHover { 0xff51596a };
inline const juce::Colour knobBody { 0xff1f222a };
inline const juce::Colour knobTrack { 0xff2f343f };
inline const juce::Colour clipLedOff { 0xff2a1e1e };
} // namespace col

namespace size
{
inline constexpr int menuBar = 26, topBar = 58, overview = 64, ruler = 36, laneHeader = 250;
inline constexpr int draftBar = 32, tabStrip = 28, splitter = 5;
inline constexpr int laneMin = 18, laneDefault = 34, laneMax = 320, groupGap = 6;
inline constexpr int sidePanel = 340, bottomPanel = 240, statusBar = 22;
} // namespace size

// UI text: Microsoft YaHei UI; numbers in displays: Bahnschrift (tabular, narrow). Heights in px.
juce::Font ui (float height = 13.0f, bool bold = false);
juce::Font digits (float height);

inline juce::Colour track (std::uint32_t rgb) { return juce::Colour (0xff000000u | rgb); }

// Snap a logical coordinate to the nearest physical pixel center or edge for crisp HiDPI lines.
inline float snapEdge (double logical, double scale)
{
    if (scale <= 0.0)
        return static_cast<float> (std::round (logical));
    return static_cast<float> (std::round (logical * scale) / scale);
}

inline float pixelThickness (double scale, int minPhysicalPx = 1)
{
    if (scale <= 0.0)
        return static_cast<float> (minPhysicalPx);
    return static_cast<float> (minPhysicalPx / scale);
}

juce::String formatTime (double seconds); // "02:05.000"
juce::String formatBarBeat (int bar, int beat, int sixteenth); // "062.2.4"
juce::String formatCount (std::size_t value); // "10,419"
juce::String fallbackGmName (const juce::String& library, const juce::String& preset);

} // namespace bl::theme
