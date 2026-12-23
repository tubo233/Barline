#include "Model.h"

#include <algorithm>
#include <array>
#include <cctype>

namespace bl
{

Tick Project::endTick() const
{
    Tick end = 0;
    for (const auto& t : tracks)
        for (const auto& n : t->notes)
            end = std::max (end, n.end());
    return end;
}

int Project::trackIndex (Id id) const
{
    for (std::size_t i = 0; i < tracks.size(); ++i)
        if (tracks[i]->id == id)
            return static_cast<int> (i);
    return -1;
}

TrackPtr Project::findTrack (Id id) const
{
    const auto i = trackIndex (id);
    return i < 0 ? nullptr : tracks[static_cast<std::size_t> (i)];
}

std::size_t Project::noteCount() const
{
    std::size_t n = 0;
    for (const auto& t : tracks)
        n += t->notes.size();
    return n;
}

bool sameContent (const Project& a, const Project& b)
{
    if (a.title != b.title || a.subtitle != b.subtitle || a.composer != b.composer || a.arranger != b.arranger
        || a.ppq != b.ppq || a.tempos != b.tempos || a.timeSigs != b.timeSigs || a.keySigs != b.keySigs
        || a.markers != b.markers || a.masterGainDb != b.masterGainDb || a.tracks.size() != b.tracks.size())
        return false;

    return std::equal (a.tracks.begin(), a.tracks.end(), b.tracks.begin(),
                       [] (const TrackPtr& x, const TrackPtr& y) { return x == y || *x == *y; });
}

namespace
{
struct FamilyInfo { const char* name; std::uint32_t color; };
constexpr std::array<FamilyInfo, 12> kFamilies { {
    { "winds", 0xE9BA54 }, { "bowed", 0xE46884 }, { "keys", 0x9CC4EE }, { "plucked", 0xF2603E },
    { "drums", 0xD68E48 }, { "brass", 0x7FB6A6 }, { "strings", 0x70A2C0 }, { "guitar", 0xBA96FA },
    { "bass", 0x968ADE }, { "synth", 0x6FC7C1 }, { "voice", 0xE08BC8 }, { "other", 0x8A92A8 },
} };
} // namespace

const char* familyName (Family f) { return kFamilies[static_cast<std::size_t> (f)].name; }

Family familyFromName (const std::string& s)
{
    for (std::size_t i = 0; i < kFamilies.size(); ++i)
        if (s == kFamilies[i].name)
            return static_cast<Family> (i);
    return Family::Other;
}

std::uint32_t familyColor (Family f) { return kFamilies[static_cast<std::size_t> (f)].color; }

std::uint32_t trackColor (const Project& p, int index)
{
    if (index < 0 || index >= static_cast<int> (p.tracks.size()))
        return familyColor (Family::Other);

    const auto& t = *p.tracks[static_cast<std::size_t> (index)];
    if (t.color != 0)
        return t.color;

    int nth = 0;
    for (int i = 0; i < index; ++i)
        if (p.tracks[static_cast<std::size_t> (i)]->family == t.family)
            ++nth;

    // Later members of a family get slightly darker so that neighbours stay distinguishable.
    const double scale = std::max (0.62, 1.0 - 0.07 * nth);
    const double lift = nth == 0 ? 18.0 : 0.0;
    std::uint32_t out = 0;
    for (int shift : { 16, 8, 0 })
    {
        const double c = ((familyColor (t.family) >> shift) & 0xFF) * scale + lift;
        out |= static_cast<std::uint32_t> (std::clamp (c, 0.0, 255.0)) << shift;
    }
    return out;
}

std::string pitchName (int pitch, bool preferFlats)
{
    static constexpr const char* sharps[] { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    static constexpr const char* flats[] { "C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B" };
    if (pitch < 0 || pitch > 127)
        return "?";
    return std::string ((preferFlats ? flats : sharps)[pitch % 12]) + std::to_string (pitch / 12 - 1);
}

std::optional<int> parsePitch (const std::string& text)
{
    if (text.empty())
        return {};

    static constexpr int steps[] { 9, 11, 0, 2, 4, 5, 7 }; // a b c d e f g
    const auto letter = std::tolower (static_cast<unsigned char> (text[0]));
    if (letter < 'a' || letter > 'g')
        return {};

    int value = steps[letter - 'a'];
    std::size_t i = 1;
    for (;;)
    {
        if (text.compare (i, 1, "#") == 0) { ++value; ++i; }
        else if (text.compare (i, 1, "b") == 0) { --value; ++i; }
        else if (text.compare (i, 3, "\xE2\x99\xAF") == 0) { ++value; i += 3; } // ♯
        else if (text.compare (i, 3, "\xE2\x99\xAD") == 0) { --value; i += 3; } // ♭
        else break;
    }

    const bool negative = i < text.size() && text[i] == '-';
    if (negative)
        ++i;
    if (i >= text.size() || text.size() - i > 2)
        return {};

    int octave = 0;
    for (; i < text.size(); ++i)
    {
        if (! std::isdigit (static_cast<unsigned char> (text[i])))
            return {};
        octave = octave * 10 + (text[i] - '0');
    }

    const int pitch = value + ((negative ? -octave : octave) + 1) * 12;
    return pitch >= 0 && pitch <= 127 ? std::optional<int> (pitch) : std::nullopt;
}

} // namespace bl
