// All sounds the program knows, and how to turn a SoundRef into something playable.
#pragma once

#include "SoundSource.h"

#include "core/Model.h"

#include <functional>

namespace bl
{

struct SoundInfo
{
    SoundRef ref;
    std::string name; // display name: "Flute", "琵琶·亮音"
    std::string source; // display name of the library: "MS Basic", "Kong Audio", "我的音色"
    Family family = Family::Other;
    std::string articulation; // "长音", "短音", ... may be empty
    int low = 0, high = 127; // usable range
    bool drum = false;
    std::vector<std::pair<int, std::string>> keyNames; // drums
};

// An SFZ instrument from a downloaded pack; plays as {"pack", id}.
struct PackSound
{
    std::string id; // "violins/0"
    std::string name, source, articulation;
    Family family = Family::Other;
    std::filesystem::path sfz;
};

struct SoundBankConfig
{
    std::filesystem::path resources; // directory with kong/map.json and kong/presets.json
    std::filesystem::path defaultSoundFont; // plays "sf2:default"
    std::vector<std::filesystem::path> soundFonts; // more .sf2/.sf3 files
    std::vector<PackSound> packSounds;
    std::filesystem::path kongRoot; // empty = not configured
    std::filesystem::path userDir; // instruments added by the user: <userDir>/instruments/<id>.json
};

// Thread-safe. Listing is cheap; create() may take seconds the first time and belongs on worker threads.
class SoundBank
{
public:
    explicit SoundBank (SoundBankConfig);
    ~SoundBank();

    SoundBankConfig config() const;
    void setConfig (SoundBankConfig); // re-lists everything; running sources stay valid

    std::vector<SoundInfo> all() const;
    // Every word of the query must occur in name, source, articulation, family or a built-in Chinese/English synonym
    // ("长笛" finds Flute, "erhu" finds 二胡). Best matches first. Empty query = everything.
    std::vector<SoundInfo> search (const std::string& query, std::optional<Family> = {}, std::size_t limit = 100) const;
    std::optional<SoundInfo> info (const SoundRef&) const; // nullopt = unknown or its library is not available
    std::string displayName (const SoundRef&) const; // readable even if the sound is missing: "缺失：..."

    // Sound for an imported track: the bundled SoundFont's GM program, or bank 128 for drums.
    SoundRef chooseForImport (const std::string& trackName, int bank, int program, bool drum) const;
    // Better matching sounds from other installed libraries for a track, best first (used for suggestions in the UI).
    std::vector<SoundInfo> suggestionsFor (const Track&) const;

    // Prepared source ready for the audio thread. Unknown or broken sounds throw EditError.
    std::unique_ptr<SoundSource> create (const SoundRef&, double sampleRate, int maxBlock) const;

    // ---- user sounds. Files are referenced where they are, not copied. Return the new sound's ref.
    std::vector<SoundRef> addSoundFont (const std::filesystem::path&);
    SoundRef addInstrument (const std::vector<std::filesystem::path>& filesOrFolderOrSfz, const std::string& name,
                            Family, std::optional<bool> percussive = {});
    void removeInstrument (const SoundRef&); // removes the definition, never the audio files

    void setChangeCallback (std::function<void()>); // called on the thread that changed the bank

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// One preset of a SoundFont, played by its own FluidSynth instance (sample data is shared inside FluidSynth).
class FluidSource : public SoundSource
{
public:
    FluidSource (const std::filesystem::path& soundFont, int bank, int program); // throws EditError
    ~FluidSource() override;

    void prepare (double sampleRate, int maxBlock) override;
    void noteOn (std::uint32_t handle, int pitch, int velocity, std::uint32_t ordinal) override;
    void noteOff (std::uint32_t handle) override;
    void control (int kind, int value) override;
    void allNotesOff() override;
    void reset() override;
    void render (float* left, float* right, int frames) override;
    bool active() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace bl
