// Internal helpers shared by Score, MusicXML, Jianpu, and Export.
#pragma once

#include "Canvas.h"
#include "Engrave.h"
#include "Score.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace bl::notation_internal
{

// Diatonic C..B pitch classes (0..11) and sharp/flat order in step indices (0 = C .. 6 = B).
inline constexpr std::array<int, 7> kStepPc { { 0, 2, 4, 5, 7, 9, 11 } };
inline constexpr std::array<int, 7> kSharpOrder { { 3, 0, 4, 1, 5, 2, 6 } }; // F C G D A E B
inline constexpr std::array<int, 7> kFlatOrder { { 6, 2, 5, 1, 4, 0, 3 } };  // B E A D G C F

struct KeyInfo
{
    int fifths = 0; // -7..7
    bool minor = false;
    int majorStep = 0; // 0..6
    int majorAlter = 0; // -1..1
    std::array<int, 7> alters {}; // key signature alteration per diatonic step 0..6
};

KeyInfo describeKey (int fifths, bool minor);
int transposeFifths (int fifths, int semitones);
int jianpuTonicOctave (int fifths, bool fixedDo);
int floorDiv (int a, int b);

// Converts sounding pitch + transpose to MusicXML <transpose> values (sounding - written).
struct XmlTranspose
{
    int diatonic = 0;
    int chromatic = 0;
    int octaveChange = 0;
};
XmlTranspose xmlTransposeFor (int transposeSemitones);

// Spells a sounding (or already-written) MIDI pitch into diatonic step/alter/octave.
Spelled spellMidi (int midi, int fifths, bool minor, int prevMidi, int nextMidi);

// Normalizes a pitch's step/alter so that (alter - keyAlter[step]) stays within -1..1 for jianpu accidentals.
void normalizeForJianpu (int midi, const std::array<int, 7>& keyAlters, int& step, int& alter, int& octave);

// Beat/beam groups inside one measure in kDiv units: each pair is [start, end).
std::vector<std::pair<int, int>> measureBeamGroups (int num, int den, int measLen);

// GM drum key display mapping (step, octave, notehead, Chinese label).
struct DrumGlyphInfo
{
    char step = 'C';
    int octave = 5;
    const char* notehead = nullptr; // nullptr = normal, else "x", "circle-x", "diamond", "triangle"
    const char* nameZh = "军鼓";
    const char* nameEn = "Acoustic Snare";
    int lane = 2; // 0 = kick/low, 1 = floor tom, 2 = snare/mid tom, 3 = high tom/hh/cymbal
    bool voiceDown = false;
};
DrumGlyphInfo drumInfoForKey (int midiKey);

// Shared MusicXML generator returning optional element id -> project note ids mapping.
std::string buildMusicXml (const Score&, XmlNoteIds* outNoteIds);

// Shared page chrome (first-page title block, running header for multi-part scores, page numbers).
struct JianpuHeaderMeta
{
    int fifths = 0;
    bool fixedDo = false;
    int num = 4;
    int den = 4;
    std::optional<double> tempo;
    std::string note; // small remark after the tempo
};

struct PageHeaderInfo
{
    std::string title;
    std::string subtitle;
    std::string attribution; // composer and/or arranger
    bool isFullScore = false;
};

PageHeaderInfo headerInfoFromScore (const Score&);
double firstPageTitleHeightMm (const PageHeaderInfo&, double availWidthMm, const std::optional<JianpuHeaderMeta>& = {});
double runningHeaderHeightMm (const PageHeaderInfo&);
double pageFooterHeightMm();

void drawFirstPageTitleBlock (Canvas&, const PageHeaderInfo&, double pageWidthMm, double marginMm,
                              const std::optional<JianpuHeaderMeta>& = {});
void drawRunningHeaderFooter (Canvas&, const PageHeaderInfo&, int pageIndex, int pageCount,
                              double pageWidthMm, double pageHeightMm, double marginMm);

// Crisp vector music glyphs (independent of system fonts).
// Draws accidental centered around (cx, cy) with overall height ~heightMm; alter: -2, -1, 0(natural), 1, 2.
void drawAccidentalSymbol (Canvas&, int alter, double cx, double cy, double heightMm, std::uint32_t argb = 0xFF000000);
double accidentalWidthMm (int alter, double heightMm);

// Draws quarter-note icon with notehead bottom aligned near baselineY; returns total advance width.
double drawQuarterNoteSymbol (Canvas&, double x, double baselineY, double heightMm, std::uint32_t argb = 0xFF000000);

// Draws "1=X" (with vector accidental if sharp/flat) starting at x, baseline y; returns total width.
double drawJianpuKeyLabel (Canvas&, int fifths, bool fixedDo, double x, double baselineY, double sizeMm,
                           std::uint32_t argb = 0xFF000000);
double measureJianpuKeyLabel (int fifths, bool fixedDo, double sizeMm);

// Sanitizes a UTF-8 filename component for Windows.
std::string sanitizeFilename (const std::string& name);

// Formats a BPM double concisely (integer when whole, 1 decimal otherwise).
std::string formatTempoValue (double bpm);

} // namespace bl::notation_internal
