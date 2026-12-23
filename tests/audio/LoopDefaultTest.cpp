// Free sample libraries rely on the loop points inside their WAV files to hold long notes.
#include "audio/SoundSource.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <fstream>
#include <numbers>

using namespace bl;

namespace
{
template <typename T>
void put (std::string& s, T v) { s.append (reinterpret_cast<const char*> (&v), sizeof v); }

// Half a second of a sine, 16 bit mono 48 kHz, optionally with a smpl loop over its second half.
void writeTone (const std::filesystem::path& file, bool loop, std::uint32_t loopEnd)
{
    constexpr int frames = 24000;
    std::string data, smpl, body;
    for (int i = 0; i < frames; ++i)
        put (data, static_cast<std::int16_t> (12000.0 * std::sin (2.0 * std::numbers::pi * 480.0 * i / 48000.0)));
    for (std::uint32_t v : { 0u, 0u, 20833u, 71u, 0u, 0u, 0u, 1u, 0u, 0u, 0u, 12000u, loopEnd, 0u, 0u })
        put (smpl, v);
    body = "WAVEfmt ";
    put (body, 16u); put (body, std::uint16_t (1)); put (body, std::uint16_t (1)); put (body, 48000u); put (body, 96000u);
    put (body, std::uint16_t (2)); put (body, std::uint16_t (16));
    if (loop)
    {
        body += "smpl"; put (body, static_cast<std::uint32_t> (smpl.size())); body += smpl;
    }
    body += "data"; put (body, static_cast<std::uint32_t> (data.size())); body += data;
    std::string out = "RIFF";
    put (out, static_cast<std::uint32_t> (body.size()));
    std::ofstream (file, std::ios::binary) << out << body;
}

double levelAfter (const InstrumentPtr& def, double seconds)
{
    SamplerSource s (def);
    s.prepare (48000.0, 480);
    s.noteOn (1, 71, 127, 0);
    std::vector<float> l (480), r (480);
    double peak = 0.0;
    for (int block = 0; block < static_cast<int> (seconds * 100.0) + 10; ++block)
    {
        std::fill (l.begin(), l.end(), 0.0f);
        std::fill (r.begin(), r.end(), 0.0f);
        s.render (l.data(), r.data(), 480);
        if (block >= static_cast<int> (seconds * 100.0))
            for (float v : l)
                peak = std::max (peak, static_cast<double> (std::abs (v)));
    }
    return peak;
}
} // namespace

TEST_CASE ("loop points inside a file are used unless the SFZ says otherwise")
{
    const auto dir = std::filesystem::temp_directory_path() / "barline-loop-test";
    std::filesystem::create_directories (dir);
    const auto sfz = [&] (const std::string& name, const std::string& text)
    {
        std::ofstream (dir / name) << text;
        return parseSfz (dir / name);
    };
    writeTone (dir / "looped.wav", true, 23999);
    writeTone (dir / "past-end.wav", true, 24000);
    writeTone (dir / "plain.wav", false, 0);

    CHECK (levelAfter (sfz ("a.sfz", "<region> sample=looped.wav pitch_keycenter=71"), 3.0) > 0.1);
    CHECK (levelAfter (sfz ("b.sfz", "<region> sample=past-end.wav pitch_keycenter=71"), 3.0) > 0.1);
    CHECK (levelAfter (sfz ("c.sfz", "<region> sample=plain.wav pitch_keycenter=71"), 3.0) < 1e-4);
    CHECK (levelAfter (sfz ("d.sfz", "<region> sample=looped.wav pitch_keycenter=71 loop_mode=no_loop"), 3.0) < 1e-4);
    CHECK (levelAfter (sfz ("e.sfz", "<region> sample=plain.wav pitch_keycenter=71 loop_start=12000 loop_end=23999"), 3.0) > 0.1);
    CHECK (levelAfter (instrumentFromFiles ({ dir / "looped.wav" }), 3.0) > 0.1);
    std::filesystem::remove_all (dir);
}
