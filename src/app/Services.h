// Connects the core ops with sounds, rendering, notation and downloads. Used by the window and by the command line.
#pragma once

#include "Settings.h"

#include "audio/Render.h"
#include "audio/SoundBank.h"
#include "core/Ops.h"
#include "library/Installer.h"

#include <atomic>

namespace bl
{

struct DownloadSuggestion { std::string packId, query, reason, client; };

class Services
{
public:
    explicit Services (Settings);
    ~Services();

    Settings settings; // call apply() after changing it
    void apply(); // saves and passes the settings on

    SoundBank& bank() { return *bank_; }
    Installer& installer() { return *installer_; }
    const std::vector<SoundPack>& catalog() const { return catalog_; }

    // Ops backed by real implementations. The window adds `transport` and `screenshot`.
    OpServices ops();

    void cancelRendering() { cancelled_ = true; } // running renders stop with an error; for shutdown

    std::function<void (const DownloadSuggestion&)> onSuggestion; // an agent proposes a download; the user decides

private:
    SoundBankConfig bankConfig() const; // settings + installed packs
    std::atomic<bool> cancelled_ { false };
    std::unique_ptr<SoundBank> bank_;
    std::unique_ptr<Installer> installer_;
    std::vector<SoundPack> catalog_;
};

// Files that an export writes next to `target`: one per track (stems, parts) or per page.
std::filesystem::path stemPath (const Project&, Id track, const std::filesystem::path& target); // "song_二胡.wav", "song_钢琴 2.wav"
// Files already there that this export would replace. `extras`: it writes more than the one file.
std::vector<std::filesystem::path> existingOutputs (const Project&, const std::filesystem::path& target, bool extras);

// render_preview: renders bars to <home>/previews/<n>.wav and returns path, seconds, LUFS, true peak, per-track peak/RMS,
// notes outside a sound's range, and warnings (clipping, silent tracks, missing sounds). Keeps the newest 20 files.
Json renderPreviewOp (const Project&, const SoundBank&, const Json& args, const std::function<bool (double)>& progress = {});

} // namespace bl
