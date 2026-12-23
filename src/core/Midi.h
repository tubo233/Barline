// Standard MIDI File import and export. Own parser: no third-party dependency.
#pragma once

#include "Model.h"

#include <filesystem>
#include <functional>
#include <span>

namespace bl
{

struct MidiImportReport
{
    int format = 1;
    int ppq = 480;
    std::vector<std::string> warnings; // readable, e.g. "轨道 3：2 个音符没有结束事件，已在轨道末尾收尾"
};

// Chooses a sound for an articulation while importing. Receives track name, GM program, drum flag.
using SoundChooser = std::function<SoundRef (const std::string& trackName, int bank, int program, bool drum)>;
SoundRef defaultSoundChooser (const std::string& trackName, int bank, int program, bool drum); // always the bundled SoundFont

// Rules
// * Each MTrk that contains notes becomes one Track. Format 0 is split into one track per channel.
// * Program, bank and controller state is tracked per (track, port, channel), never shared between tracks: files with
//   more than 16 parts reuse channels, and sharing the state would give tracks each other's sounds.
// * Every distinct (channel, bank, program) used by a note becomes an Articulation, in order of first use.
// * Volume/pan (CC7/CC10) at or before the first note go to Mix (CC7 via 40*log10(v/100)); all other controllers,
//   pitch bends and channel pressure become ControlEvents. Program/bank changes are not ControlEvents.
// * Channel 10 (index 9) tracks get drum = true.
// * Overlapping notes of the same pitch and channel pair up first-in first-out. Zero-length notes get 1 tick.
// * Track names, markers and lyrics: valid UTF-8 stays; otherwise try GB18030, then Shift-JIS, then Latin-1.
// * family and notation hints are guessed from the name (Chinese and English instrument names), then from the program.
ProjectPtr importMidi (std::span<const std::uint8_t> bytes, MidiImportReport* = nullptr,
                       const SoundChooser& = defaultSoundChooser);
ProjectPtr importMidiFile (const std::filesystem::path&, MidiImportReport* = nullptr,
                           const SoundChooser& = defaultSoundChooser);

// Format 1: a conductor track plus one MTrk per Track. Channels: keep Articulation::midiChannel when it is set and
// unique enough, otherwise assign; drums always use channel 10. When more than 15 melodic channels are needed, further
// tracks go to the next MIDI port (FF 21). Text is written as UTF-8. import(export(p)) must reproduce p's notes,
// controllers, tempos, time and key signatures, markers, names and programs exactly.
std::vector<std::uint8_t> exportMidi (const Project&);
void exportMidiFile (const Project&, const std::filesystem::path&);

// Decodes text of unknown encoding as described above.
std::string decodeText (std::span<const std::uint8_t>);

Family guessFamily (const std::string& trackName, int program, bool drum);

} // namespace bl
