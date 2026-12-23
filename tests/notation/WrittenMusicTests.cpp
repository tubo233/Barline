// Short handwritten examples for the rules of written music: each asserts exactly what is printed.
#include "core/ProjectEditor.h"
#include "notation/Canvas.h"
#include "notation/Engrave.h"
#include "notation/Score.h"
#include "notation/ScoreRender.h"
#include "notation/SvgPath.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace bl;

namespace
{

constexpr Tick kPpq = 960;

struct N { double start, length; int pitch; }; // quarter notes from the start of the piece

struct Tune
{
    Family family = Family::Winds;
    int num = 4, den = 4;
    std::vector<N> notes;
    std::vector<std::pair<int, std::string>> markers; // bar (from 1), name
    std::string title;
};

ProjectPtr project (const std::vector<Tune>& tunes)
{
    auto base = std::make_shared<Project>();
    base->ppq = static_cast<int> (kPpq);
    base->title = tunes.front().title;
    base->tempos = { { 0, 135.0 } };
    base->timeSigs = { { 0, tunes.front().num, tunes.front().den } };
    base->keySigs = { { 0, 0, false } };
    ProjectEditor ed (base);
    for (const auto& [bar, name] : tunes.front().markers)
        ed.meta().markers.push_back ({ ed.newId(), static_cast<Tick> ((bar - 1) * kPpq * 4 * tunes.front().num / tunes.front().den), name });
    for (const auto& tune : tunes)
    {
        const Id track = ed.addTrack ("声部").id;
        ed.track (track).family = tune.family;
        ed.track (track).drum = tune.family == Family::Drums;
        if (tune.family == Family::Keys)
            ed.track (track).notation.staves = 2;
        for (const auto& n : tune.notes)
            ed.addNote (track, { 0, static_cast<Tick> (std::llround (n.start * kPpq)), static_cast<Tick> (std::llround (n.length * kPpq)),
                                 static_cast<std::uint8_t> (n.pitch), 90, 64, 0 });
    }
    return ed.finish();
}

Score scoreOf (const Tune& tune) { return buildScore (*project ({ tune }), {}); }

// "C5+E5/4.~ r/8 A4/16!" : pitches or r, value, dots, ~ tied to the next, ! staccato, | between bars, 3: inside a triplet
std::string written (const Score& score, int staff = 0, int voice = 0, int part = 0)
{
    static constexpr std::array<const char*, 12> kNames { { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" } };
    std::string out;
    for (const auto& staves : score.parts[static_cast<std::size_t> (part)].measures)
    {
        if (! out.empty())
            out += " |";
        const auto& voices = staves[static_cast<std::size_t> (staff)].voices;
        if (voice >= static_cast<int> (voices.size()))
            continue;
        for (const auto& ev : voices[static_cast<std::size_t> (voice)].events)
        {
            out += out.empty() ? "" : " ";
            if (ev.tuplet)
                out += std::to_string (ev.tuplet->actual) + ":";
            if (ev.pitches.empty())
                out += ev.measureRest ? "R" : "r";
            for (std::size_t i = 0; i < ev.pitches.size(); ++i)
            {
                const int midi = ev.pitches[i].spelled.midi;
                out += (i > 0 ? "+" : "") + std::string (kNames[static_cast<std::size_t> (midi % 12)]) + std::to_string (midi / 12 - 1);
            }
            out += "/" + std::to_string (1 << ev.log2den) + std::string (static_cast<std::size_t> (ev.dots), '.');
            if (ev.staccato)
                out += "!";
            if (! ev.pitches.empty() && ev.pitches.front().tieStart)
                out += "~";
        }
    }
    return out;
}

// "6'~ - 6_ 0 X" : digit, ' and , octave dots, _ underlines, . dots, ! staccato, ~ tied to the next, - dashes, + chord
std::string jianpu (const Score& score, const JianpuOptions& options = {}, int staff = 0, int voice = 0)
{
    std::string out;
    const JianpuToken* last = nullptr;
    const auto tokens = jianpuTokens (score, options);
    for (const auto& t : tokens)
    {
        if (t.part != 0 || t.staff != staff || t.voice != voice)
            continue;
        const bool newBar = last != nullptr && last->measure != t.measure;
        const bool chord = last != nullptr && ! newBar && last->pos == t.pos;
        out += last == nullptr ? "" : newBar ? " | " : chord ? "+" : " ";
        out += t.accidental == 2 ? "=" : t.accidental == 1 ? "#" : t.accidental == -1 ? "b" : "";
        out += t.digit;
        out += std::string (static_cast<std::size_t> (std::abs (t.octaveDots)), t.octaveDots > 0 ? '\'' : ',');
        out += std::string (static_cast<std::size_t> (t.underlines), '_') + std::string (static_cast<std::size_t> (t.dots), '.');
        out += std::string (t.staccato ? "!" : "") + (t.tieStart ? "~" : "");
        for (int i = 0; i < t.dashes; ++i)
            out += " -";
        last = &t;
    }
    return out;
}

RecordingCanvas record (const ScorePages& pages)
{
    RecordingCanvas canvas;
    for (int i = 0; i < pages.count(); ++i)
        pages.draw (i, canvas);
    return canvas;
}

int countGlyphs (const RecordedPage& page, const std::string& character, TextStyle style)
{
    const auto key = TextLayout::layout (character, 5.0, style).glyphs.front().glyph->key;
    return static_cast<int> (std::count_if (page.items.begin(), page.items.end(), [&] (const RecordedPage::Item& i)
    {
        return i.kind == RecordedPage::Item::Kind::Glyph && i.glyph->key == key;
    }));
}

// Wide black bars: multi-bar rests of jianpu.
int countBlocks (const RecordedPage& page, double minWidth, double maxWidth)
{
    return static_cast<int> (std::count_if (page.items.begin(), page.items.end(), [&] (const RecordedPage::Item& i)
    {
        if (i.kind != RecordedPage::Item::Kind::Fill || i.argb != 0xFF000000 || i.path.pts.size() != 4)
            return false;
        const auto b = notation_internal::pathBounds (i.path);
        return b.x1 - b.x0 >= minWidth && b.x1 - b.x0 <= maxWidth && b.y1 - b.y0 > 0.5 && b.y1 - b.y0 < 2.0;
    }));
}

} // namespace

TEST_CASE ("Written values: no splits inside a beat, long notes in one piece", "[score][rules]")
{
    const auto winds = [] (std::vector<N> notes) { return written (scoreOf ({ .notes = std::move (notes) })); };

    // Inside a beat
    CHECK (winds ({ { 0, .25, 72 }, { .25, .5, 74 }, { .75, .25, 76 }, { 1, .75, 77 }, { 1.75, .25, 76 }, { 2, .25, 74 }, { 2.25, .75, 72 }, { 3, 1, 71 } })
           == "C5/16 D5/8 E5/16 F5/8. E5/16 D5/16 C5/8. B4/4");
    // Three beats from beat 1 and from beat 2, three and a half beats, a whole bar
    CHECK (winds ({ { 0, 3, 72 }, { 3, 1, 74 } }) == "C5/2. D5/4");
    CHECK (winds ({ { 0, 1, 72 }, { 1, 3, 74 } }) == "C5/4 D5/2.");
    CHECK (winds ({ { 0, 3.5, 72 }, { 3.5, .5, 74 } }) == "C5/2.~ C5/8 D5/8");
    CHECK (winds ({ { 0, 4, 72 } }) == "C5/1");
    // The two syncopations that stay whole
    CHECK (winds ({ { 0, 1, 72 }, { 1, 2, 74 }, { 3, 1, 76 } }) == "C5/4 D5/2 E5/4");
    CHECK (winds ({ { 0, .5, 72 }, { .5, 1, 74 }, { 1.5, .5, 76 }, { 2, 2, 77 } }) == "C5/8 D5/4 E5/8 F5/2");
    // Everything else is split at the middle of the bar
    CHECK (winds ({ { 0, 1.5, 72 }, { 1.5, 1, 74 }, { 2.5, 1.5, 76 } }) == "C5/4. D5/8~ D5/8 E5/4.");
    CHECK (winds ({ { 0, 1.5, 72 }, { 1.5, 2.5, 74 } }) == "C5/4. D5/8~ D5/2");
    // Across the bar line
    CHECK (winds ({ { 0, 3, 72 }, { 3, 4, 74 }, { 7, 1, 76 } }) == "C5/2. D5/4~ | D5/2. E5/4");
}

TEST_CASE ("Written rests are joined by the metre", "[score][rules]")
{
    const auto winds = [] (std::vector<N> notes, int num, int den) { return written (scoreOf ({ .num = num, .den = den, .notes = std::move (notes) })); };
    CHECK (winds ({ { 0, 2, 72 }, { 6, 2, 74 } }, 4, 4) == "C5/2 r/2 | r/2 D5/2");
    CHECK (winds ({ { 0, 1, 72 }, { 7, 1, 74 } }, 4, 4) == "C5/4 r/4 r/2 | r/2 r/4 D5/4");
    CHECK (winds ({ { 0, 4, 72 }, { 8, 4, 74 } }, 4, 4) == "C5/1 | R/1 | D5/1");
    CHECK (winds ({ { 0, 1.5, 72 }, { 4.5, 1.5, 74 } }, 6, 8) == "C5/4. r/4. | r/4. D5/4.");
    CHECK (winds ({ { 0, .5, 72 }, { 2, .5, 74 }, { 2.5, .5, 76 } }, 6, 8) == "C5/8 r/8 r/8 r/8 D5/8 E5/8");
}

TEST_CASE ("Jianpu: long notes are a digit and dashes, rests one 0 per beat", "[score][rules][jianpu]")
{
    CHECK (jianpu (scoreOf ({ .notes = { { 0, 3.5, 69 }, { 3.5, .5, 71 } } })) == "6~ - - 6_ 7_");
    CHECK (jianpu (scoreOf ({ .notes = { { 0, 1, 69 }, { 1, 3, 71 } } })) == "6 7 - -");
    CHECK (jianpu (scoreOf ({ .notes = { { 0, .25, 60 }, { .25, .5, 62 }, { .75, .25, 64 }, { 1, 1, 65 }, { 2, 1.5, 67 }, { 3.5, .5, 69 } } }))
           == "1__ 2_ 3__ 4 5. 6_");
    CHECK (jianpu (scoreOf ({ .notes = { { 0, 1, 60 }, { 7, 1, 62 } } })) == "1 0 0 0 | 0 0 0 2");
    CHECK (jianpu (scoreOf ({ .notes = { { 0, 4, 60 }, { 8, 4, 62 } } })) == "1 - - - | 0 0 0 0 | 2 - - -");
    CHECK (jianpu (scoreOf ({ .num = 6, .den = 8, .notes = { { 0, 1.5, 60 }, { 4.5, 1.5, 62 } } })) == "1. 0. | 0. 2.");
}

TEST_CASE ("Winds, brass, voices and bowed strings keep one voice", "[score][rules]")
{
    // The first note sounds on under the second and third; the chord's lower note ends earlier than its upper one.
    const std::vector<N> notes { { 0, 2.5, 72 }, { 1, 1.5, 74 }, { 2, 1, 76 }, { 3, .5, 72 }, { 3, 1, 76 } };
    for (const auto family : { Family::Winds, Family::Brass, Family::Voice, Family::Bowed })
    {
        const auto score = scoreOf ({ .family = family, .notes = notes });
        INFO (familyName (family));
        CHECK (score.parts[0].measures[0][0].voices.size() == 1);
        CHECK (written (score) == "C5/4 D5/4 E5/4 C5+E5/4");
        CHECK (scoreAttacks (score).size() == notes.size());
    }

    // Other instruments can sustain one note under another.
    const auto plucked = scoreOf ({ .family = Family::Plucked, .notes = { { 0, 4, 60 }, { 0, 1, 72 }, { 1, 1, 74 }, { 2, 2, 76 } } });
    CHECK (written (plucked, 0, 0) == "C5/4 D5/4 E5/2");
    CHECK (written (plucked, 0, 1) == "C4/1");
    // An overlap of up to a 32nd is legato, more is a second voice.
    CHECK (scoreOf ({ .family = Family::Plucked, .notes = { { 0, 1.12, 72 }, { 1, 1, 74 } } }).parts[0].measures[0][0].voices.size() == 1);
    CHECK (scoreOf ({ .family = Family::Plucked, .notes = { { 0, 1.5, 72 }, { 1, 1, 74 } } }).parts[0].measures[0][0].voices.size() == 2);
    // A chord whose fingers leave one after the other is one chord with the longest value.
    CHECK (written (scoreOf ({ .family = Family::Plucked, .notes = { { 0, 1.6, 60 }, { 0, 1.8, 64 }, { 0, 2, 67 }, { 2, 2, 72 } } }))
           == "C4+E4+G4/2 C5/2");
}

TEST_CASE ("Short notes become staccato, never tied notes", "[score][rules]")
{
    const auto winds = [] (std::vector<N> notes) { return written (scoreOf ({ .notes = std::move (notes) })); };

    // Written 1.5 times as long as it sounds or more: staccato. Less: nothing.
    CHECK (winds ({ { 0, .25, 72 }, { .5, .25, 74 }, { 1, .4, 76 }, { 1.5, .4, 77 }, { 2, 2, 79 } }) == "C5/8! D5/8! E5/8 F5/8 G5/2");
    // Up to the next note only inside the beat; the gap that is left is a rest, not a tie.
    CHECK (winds ({ { .5, .2, 72 }, { .75, .5, 74 }, { 2, 2, 76 } }) == "r/8 C5/16 D5/16~ D5/16 r/16 r/8 E5/2");
    CHECK (winds ({ { .75, .125, 72 }, { 1.25, .75, 74 }, { 2, 2, 76 } }) == "r/8 r/16 C5/16! r/16 D5/8. E5/2");
    // Nothing is prolonged over the bar line.
    CHECK (winds ({ { 3.5, .25, 72 }, { 4.5, 3.5, 74 } }) == "r/2 r/4 r/8 C5/16 r/16 | r/8 D5/4.~ D5/2");
    // A small gap before the next onset closes without a mark, also after a note that is tied anyway.
    CHECK (winds ({ { 0, .9, 72 }, { 1, .9, 74 }, { 2, 1.9, 76 } }) == "C5/4 D5/4 E5/2");
    CHECK (winds ({ { 0, 3.4, 72 }, { 3.5, .5, 74 } }) == "C5/2.~ C5/8 D5/8");

    // The same rule over many lengths: a staccato note is never tied and at least 1.5 times as long on paper.
    int staccati = 0;
    for (int gap = 1; gap <= 24; ++gap)
        for (int length = 1; length <= gap; ++length)
            for (int offset = 0; offset < 8; ++offset)
            {
                std::vector<N> notes;
                for (double t = offset / 8.0; t < 16.0; t += gap / 8.0)
                    notes.push_back ({ t, length / 8.0, 72 + static_cast<int> (notes.size() % 5) });
                const auto score = scoreOf ({ .notes = notes });
                CHECK (scoreAttacks (score).size() == notes.size());
                for (const auto& staves : score.parts[0].measures)
                    for (const auto& ev : staves[0].voices[0].events)
                        if (ev.staccato)
                        {
                            ++staccati;
                            INFO ("gap " << gap << " length " << length << " offset " << offset);
                            CHECK (ev.pitches.size() == 1);
                            CHECK_FALSE (ev.pitches[0].tieStart);
                            CHECK_FALSE (ev.pitches[0].tieStop);
                            CHECK (ev.dur * 8.0 / kDiv >= 1.5 * length - 1e-6);
                        }
            }
    CHECK (staccati > 1000);
}

TEST_CASE ("Piano hands: a figure under one hand stays on one staff", "[score][rules]")
{
    std::vector<N> low, high, both;
    for (int bar = 0; bar < 4; ++bar)
        for (const auto& [t, p] : std::vector<std::pair<double, int>> { { 0, 45 }, { .5, 52 }, { 1, 57 }, { 1.5, 45 }, { 1.75, 52 }, { 2.25, 57 }, { 2.75, 45 }, { 3, 52 }, { 3.5, 57 } })
        {
            low.push_back ({ bar * 4 + t, .25, p });
            high.push_back ({ bar * 4 + t, .25, p + 24 });
        }
    const auto lowScore = scoreOf ({ .family = Family::Keys, .notes = low });
    REQUIRE (lowScore.parts[0].staves == 2);
    CHECK (written (lowScore, 0) == "R/1 | R/1 | R/1 | R/1");
    CHECK (scoreAttacks (lowScore).size() == low.size());
    const auto highScore = scoreOf ({ .family = Family::Keys, .notes = high });
    CHECK (written (highScore, 1) == "R/1 | R/1 | R/1 | R/1");

    // Both together are two hands.
    both = low;
    both.insert (both.end(), high.begin(), high.end());
    const auto bothScore = scoreOf ({ .family = Family::Keys, .notes = both });
    CHECK (written (bothScore, 0) == written (highScore, 0));
    CHECK (written (bothScore, 1) == written (lowScore, 1));

    // Octaves are not torn apart, and one low note does not call the left hand for the whole line.
    const auto octaves = scoreOf ({ .family = Family::Keys, .notes = { { 0, 1, 60 }, { 0, 1, 72 }, { 1, 1, 62 }, { 1, 1, 74 }, { 2, 1, 57 }, { 2, 1, 69 }, { 3, 1, 60 }, { 3, 1, 72 } } });
    CHECK (written (octaves, 0) == "C4+C5/4 D4+D5/4 A3+A4/4 C4+C5/4");
    CHECK (written (octaves, 1) == "R/1");
}

TEST_CASE ("Jianpu octave shift keeps the dots few and decodes to the same notes", "[score][rules][jianpu]")
{
    Tune tune { .notes = { { 0, 1, 84 }, { 1, 1, 88 }, { 2, 1, 91 }, { 3, 1, 95 }, { 4, 1, 96 }, { 5, 1, 91 }, { 6, 2, 83 } } };
    const auto high = scoreOf (tune);
    const JianpuOptions off { .fixedDo = false, .octaveShift = false };
    CHECK (jianpuOctaveShift (high, 0) == 2);
    CHECK (jianpuOctaveShift (high, 0, off) == 0);
    CHECK (jianpu (high) == "1 3 5 7 | 1' 5 7, -");
    CHECK (jianpu (high, off) == "1'' 3'' 5'' 7'' | 1''' 5'' 7' -");

    const auto attacks = scoreAttacks (high);
    for (const auto& options : { JianpuOptions {}, off, JianpuOptions { .fixedDo = true } })
    {
        const auto decoded = decodeJianpu (high, jianpuTokens (high, options), options);
        REQUIRE (decoded.size() == attacks.size());
        for (std::size_t i = 0; i < attacks.size(); ++i)
        {
            CHECK (decoded[i].midi == attacks[i].midi);
            CHECK (decoded[i].measure == attacks[i].measure);
            CHECK (decoded[i].pos == attacks[i].pos);
            CHECK (decoded[i].length == attacks[i].length);
        }
    }

    // The page says so, in the title of a part and next to the name in a full score: the same twelve characters.
    auto totalGlyphs = [] (const Score& score, const JianpuOptions& options)
    {
        const auto canvas = record (*engraveJianpu (score, {}, options));
        return std::count_if (canvas.pages[0].items.begin(), canvas.pages[0].items.end(),
                              [] (const auto& i) { return i.kind == RecordedPage::Item::Kind::Glyph; });
    };
    CHECK (totalGlyphs (high, {}) - totalGlyphs (high, off) == 12);
    const auto two = buildScore (*project ({ tune, { .notes = { { 0, 4, 60 } } } }), {});
    CHECK (jianpuOctaveShift (two, 1) == 0);
    CHECK (totalGlyphs (two, {}) - totalGlyphs (two, off) == 12);

    for (auto& n : tune.notes)
        n.pitch -= 48;
    CHECK (jianpuOctaveShift (scoreOf (tune), 0) == -2);
    // Few notes with two dots are not worth a remark.
    CHECK (jianpuOctaveShift (scoreOf ({ .notes = { { 0, 1, 60 }, { 1, 1, 64 }, { 2, 1, 67 }, { 3, 1, 72 }, { 4, 1, 76 }, { 5, 1, 72 }, { 6, 1, 67 }, { 7, 1, 84 } } }), 0) == 0);
}

TEST_CASE ("Jianpu staccato is a wedge above the octave dots", "[score][rules][jianpu]")
{
    const auto score = scoreOf ({ .notes = { { 0, .25, 72 }, { .5, .25, 60 }, { 1, 1, 72 }, { 2, 2, 60 } } });
    CHECK (jianpu (score) == "1'_! 1_! 1' 1 -");

    const auto canvas = record (*engraveJianpu (score, {}));
    REQUIRE (canvas.pages.size() == 1);
    int wedges = 0, dots = 0;
    std::map<int, double> dotTop; // by note box
    for (const auto& item : canvas.pages[0].items)
        if (item.note >= 0 && item.kind == RecordedPage::Item::Kind::Fill && item.path.ops.size() > 1 && item.path.ops[1] == VPath::Op::Cubic)
        {
            ++dots;
            dotTop[item.note] = notation_internal::pathBounds (item.path).y0;
        }
    CHECK (dots == 2); // only the octave dots are round
    for (const auto& item : canvas.pages[0].items)
    {
        if (item.kind != RecordedPage::Item::Kind::Fill || item.path.pts.size() != 3)
            continue;
        ++wedges;
        const auto& p = item.path.pts;
        CHECK (p[0].y == p[1].y); // flat side up, tip down
        CHECK (p[2].y > p[0].y);
        if (wedges == 1)
        {
            REQUIRE (! dotTop.empty());
            CHECK (p[2].y < dotTop.begin()->second); // clear of the octave dot below it
        }
    }
    CHECK (wedges == 2);
}

TEST_CASE ("Jianpu multi-bar rests start at a rehearsal mark and stop before the next", "[score][rules][jianpu]")
{
    // Bar 1 plays, bars 2-9 rest from mark B, bars 10-11 rest from mark C, bar 12 plays.
    const auto score = scoreOf ({ .notes = { { 0, 4, 60 }, { 44, 4, 62 } }, .markers = { { 1, "A" }, { 2, "B" }, { 10, "C" } } });
    REQUIRE (score.measures.size() == 12);
    const auto canvas = record (*engraveJianpu (score, {}));
    REQUIRE (canvas.pages.size() == 1);
    CHECK (countGlyphs (canvas.pages[0], "0", TextStyle::Numerals) == 0);
    CHECK (countBlocks (canvas.pages[0], 5.0, 200.0) == 2);
    CHECK (countGlyphs (canvas.pages[0], "8", TextStyle::Bold) == 1);
    CHECK (countGlyphs (canvas.pages[0], "2", TextStyle::Bold) == 1);
}

TEST_CASE ("Drums in jianpu: one rhythm for the kit, no 0 while a drum plays", "[score][rules][jianpu]")
{
    // Kick on 1, hi-hat on every other eighth, two toms at once on 4; bar 2 silent; bar 3 only a snare on 2.
    const Tune kit { .family = Family::Drums,
                     .notes = { { 0, .1, 36 }, { .5, .1, 42 }, { 1.5, .1, 42 }, { 2, .1, 36 }, { 2.5, .1, 42 }, { 3, .1, 41 }, { 3, .1, 48 }, { 9, .1, 38 } } };
    const auto score = scoreOf (kit);
    CHECK (jianpu (score) == "X_ X_ 0_ X_ X_ X_ X+X | R | 0 X 0 0");

    const auto canvas = record (*engraveJianpu (score, {}));
    REQUIRE (canvas.pages.size() == 1);
    std::set<std::uint32_t> drawn;
    for (const auto& box : canvas.pages[0].notes)
        drawn.insert (box.ids.begin(), box.ids.end());
    CHECK (drawn.size() == kit.notes.size());
    // Four 0 and the one of the legend; one bar rest in the music and one in the legend.
    CHECK (countGlyphs (canvas.pages[0], "0", TextStyle::Numerals) == 5);
    CHECK (countBlocks (canvas.pages[0], 1.5, 4.0) == 2);
    // The two toms struck together do not cover each other.
    const auto& notes = canvas.pages[0].notes;
    for (std::size_t i = 0; i < notes.size(); ++i)
        for (std::size_t j = i + 1; j < notes.size(); ++j)
            CHECK ((std::min (notes[i].x1, notes[j].x1) - std::max (notes[i].x0, notes[j].x0) <= 0.0
                    || std::min (notes[i].y1, notes[j].y1) - std::max (notes[i].y0, notes[j].y0) <= 0.0));

    // On a staff every hit lasts to the next one of its voice or the end of the beat, whatever the MIDI length is.
    CHECK (written (score, 0, 0) == "r/8 F#2/8 r/8 F#2/8 r/8 F#2/8 C3/4 | R/1 | r/4 D2/4 r/2");
    CHECK (written (score, 0, 1) == "C2/4 r/4 C2/4 F2/4 | |");
}

TEST_CASE ("Accidentals are printed on the staff, not only stored", "[score][rules][engrave]")
{
    // F#, F natural, F# held over the bar line, then F natural and F# again.
    const auto score = scoreOf ({ .notes = { { 0, 1, 66 }, { 1, 1, 67 }, { 2, 1, 65 }, { 3, 2, 66 }, { 5, 1, 65 }, { 6, 2, 66 } } });
    REQUIRE (written (score) == "F#4/4 G4/4 F4/4 F#4/4~ | F#4/4 F4/4 F#4/2");
    const auto xml = toMusicXml (score);
    std::string printed;
    for (auto at = xml.find ("<accidental>"); at != std::string::npos; at = xml.find ("<accidental>", at + 1))
        printed += xml.substr (at + 12, xml.find ('<', at + 12) - at - 12) + " ";
    CHECK (printed == "sharp natural sharp natural sharp ");
    CHECK (jianpu (score) == "#4 5 =4 #4~ | 4 =4 #4 -");

    // A repeated note keeps its spelling, whatever follows.
    const auto repeated = scoreOf ({ .notes = { { 0, 1, 66 }, { 1, 1, 66 }, { 2, 2, 65 } } });
    const auto& events = repeated.parts[0].measures[0][0].voices[0].events;
    CHECK (events[0].pitches[0].spelled.step == events[1].pitches[0].spelled.step);

    // The five signs reach the page: the same notes without them draw five glyphs less.
    auto glyphs = [] (std::string text, bool strip)
    {
        for (auto at = text.find ("<accidental>"); strip && at != std::string::npos; at = text.find ("<accidental>"))
            text.erase (at, text.find ("</accidental>", at) + 13 - at);
        const auto canvas = record (*engraveMusicXml (text, {}));
        return std::count_if (canvas.pages[0].items.begin(), canvas.pages[0].items.end(),
                              [] (const auto& i) { return i.kind == RecordedPage::Item::Kind::Glyph; });
    };
    CHECK (glyphs (xml, false) - glyphs (xml, true) == 5);
}

TEST_CASE ("Full scores show only the drums that play in a system", "[score][rules][jianpu]")
{
    // Snare only at first, much later the kick and the cymbal; the melody fills the systems between them.
    Tune melody, kit { .family = Family::Drums };
    for (int i = 0; i < 160; ++i)
        melody.notes.push_back ({ i * .5, .5, 60 + i % 7 });
    kit.notes = { { 0, .1, 38 }, { 76, .1, 36 }, { 76, .1, 49 } };
    const auto score = buildScore (*project ({ melody, kit }), {});

    auto guideLines = [&] (bool hideEmptyStaves)
    {
        PageSetup setup;
        setup.hideEmptyStaves = hideEmptyStaves;
        int count = 0;
        std::set<std::uint32_t> drawn;
        for (const auto& page : record (*engraveJianpu (score, setup)).pages)
        {
            for (const auto& i : page.items)
                count += i.kind == RecordedPage::Item::Kind::Stroke && i.argb == 0xFFD0D0D0;
            for (const auto& box : page.notes)
                drawn.insert (box.ids.begin(), box.ids.end());
        }
        CHECK (drawn.size() == melody.notes.size() + kit.notes.size());
        return count;
    };
    CHECK (guideLines (true) == 1 + 2);
    CHECK (guideLines (false) > 6);
}

TEST_CASE ("A tempo is printed again only when its number changes", "[score][rules]")
{
    auto p = std::make_shared<Project> (*project ({ { .notes = { { 0, 16, 60 } } } }));
    p->tempos = { { 0, 119.0 }, { 4 * kPpq, 119.01 }, { 8 * kPpq, 90.0 }, { 12 * kPpq, 119.0 } };
    const auto score = buildScore (*p, {});
    REQUIRE (score.measures.size() == 4);
    CHECK (score.measures[0].tempo.has_value());
    CHECK_FALSE (score.measures[1].tempo.has_value());
    CHECK (score.measures[2].tempo.has_value());
    CHECK (score.measures[3].tempo.has_value());
}

TEST_CASE ("Only the first page keeps room for the title", "[score][rules][engrave]")
{
    Tune tune { .title = "标题" };
    for (int i = 0; i < 1600; ++i)
        tune.notes.push_back ({ i * .5, .5, 60 + i % 13 });
    const auto xml = toMusicXml (scoreOf (tune));

    EngraveChrome chrome;
    chrome.enabled = true;
    chrome.firstPageTopMm = 60.0;
    chrome.otherPageTopMm = 10.0;
    chrome.footerMm = 8.0;
    const PageSetup setup;
    const auto canvas = record (*engraveMusicXml (xml, setup, {}, chrome));
    REQUIRE (canvas.pages.size() >= 2);

    std::vector<double> top;
    for (const auto& page : canvas.pages)
    {
        notation_internal::Bounds b;
        for (const auto& item : page.items)
            b.include (item.kind == RecordedPage::Item::Kind::Glyph ? notation_internal::pathBounds (item.glyph->path, item.transform)
                                                                    : notation_internal::pathBounds (item.path));
        top.push_back (b.y0);
        CHECK (b.y1 <= setup.height - setup.margin - chrome.footerMm + 0.5);
    }
    CHECK (top[0] >= setup.margin + chrome.firstPageTopMm - 0.5);
    CHECK (top[0] <= setup.margin + chrome.firstPageTopMm + 12.0);
    CHECK (top[1] >= setup.margin + chrome.otherPageTopMm - 0.5);
    CHECK (top[1] <= setup.margin + chrome.otherPageTopMm + 12.0);

    chrome.otherPageTopMm = chrome.firstPageTopMm;
    const auto reservedEverywhere = record (*engraveMusicXml (xml, setup, {}, chrome));
    CHECK (canvas.pages.size() <= reservedEverywhere.pages.size());
    CHECK (canvas.pages[0].items.size() == reservedEverywhere.pages[0].items.size());
    CHECK (canvas.pages[1].items.size() > reservedEverywhere.pages[1].items.size());
}
