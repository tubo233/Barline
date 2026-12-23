// Engraving: Score -> pages.
#pragma once

#include "Canvas.h"
#include "Score.h"

#include <filesystem>

namespace bl
{

struct PageSetup
{
    double width = 210.0, height = 297.0; // mm; A4 portrait
    double margin = 14.0;
    double scale = 1.0; // 1.0 = 7 mm staff height / 4.6 mm jianpu digits; automatic reduction for full scores
    bool autoScale = true; // shrink until a system of all parts fits on a page
    bool barNumbers = true;
    bool hideEmptyStaves = false; // full scores: leave out staves that rest for a whole system
};

class ScorePages
{
public:
    virtual ~ScorePages() = default;
    virtual int count() const = 0;
    virtual void draw (int page, Canvas&) const = 0; // 0-based; calls beginPage/endPage
};

// Five-line staff, engraved by Verovio from toMusicXml(). Runs entirely in-process; the fonts are embedded resources.
std::unique_ptr<ScorePages> engraveStaff (const Score&, const PageSetup&);

// Jianpu (numbered notation), engraved by our own layout code.
struct JianpuOptions
{
    bool fixedDo = false; // false = movable do: 1 is the major tonic of the key signature (A minor is written with 1=C)
    bool octaveShift = true; // write very high or low parts some octaves away, so that most notes need at most one dot
};
std::unique_ptr<ScorePages> engraveJianpu (const Score&, const PageSetup&, const JianpuOptions& = {});

// How many octaves a part sounds above (> 0) or below (< 0) what is written; the page says so next to the part's name.
// 0 for drums, with octaveShift off, and for parts where most notes have at most one dot anyway.
int jianpuOctaveShift (const Score&, int part, const JianpuOptions& = {});

// The logical symbols the jianpu renderer draws, for tests: decode(encode(score)) must give the same attacks.
// Rests are written as one 0 per beat. The voices of a drum part are drawn as one rhythm and appear as voice 0.
struct JianpuToken
{
    int part, staff, voice, measure, pos;
    std::string digit; // "0".."7", "X" = drum hit, "R" = whole-bar rest of a drum part
    int accidental = 0; // -1 flat, 1 sharp, 2 = natural sign shown
    int octaveDots = 0; // >0 above, <0 below; only octaves, staccato is a separate sign
    int underlines = 0; // 1 = eighth, 2 = sixteenth...
    int dashes = 0; // augmentation dashes that follow
    int dots = 0;
    bool tieStart = false, tieStop = false;
    int tupletActual = 1, tupletNormal = 1;
    bool staccato = false; // drawn as a small solid wedge above the octave dots
};
std::vector<JianpuToken> jianpuTokens (const Score&, const JianpuOptions& = {});
std::vector<ScoreAttack> decodeJianpu (const Score& context, const std::vector<JianpuToken>&, const JianpuOptions& = {});

enum class ScoreFormat : std::uint8_t { Pdf, Svg, MusicXml };
enum class NotationKind : std::uint8_t { Staff, Jianpu };
struct ScoreExport
{
    NotationKind kind = NotationKind::Staff;
    ScoreFormat format = ScoreFormat::Pdf;
    bool parts = false; // also write one file per track
    ScoreOptions score;
    PageSetup page;
    JianpuOptions jianpu;
};
// Writes `target` (and "<stem>_<track name>.<ext>" for parts, "<stem>_<page>.svg" for several SVG pages).
// Returns the files written.
std::vector<std::filesystem::path> exportScore (const Project&, const ScoreExport&, const std::filesystem::path& target);

} // namespace bl
