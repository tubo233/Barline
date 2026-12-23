// Downloads sound packs in the background and keeps track of what is installed.
#pragma once

#include "Catalog.h"

#include <functional>

namespace bl
{

struct InstalledPack
{
    SoundPack pack; // as it was when installed, with licence and author; stored in <folder>/barline-pack.json
    std::filesystem::path folder;
    std::int64_t bytes = 0;
};

struct Transfer
{
    enum class State : std::uint8_t { Queued, Running, Verifying, Done, Failed, Cancelled };
    std::string packId, name;
    State state = State::Queued;
    std::int64_t received = 0, total = 0;
    double bytesPerSecond = 0.0;
    int filesDone = 0, filesTotal = 0;
    std::string error; // Failed
};

// * Files go to <libraryDir>/.partial/<id> first; the finished and verified folder is renamed to <libraryDir>/<id> in one
//   step. An interrupted download continues where it stopped, also after a restart of the program.
// * Up to 6 files of a pack are fetched in parallel; packs run one after the other.
// * Every file is checked: size, hash, and that .sf2/.sf3/.wav/.flac/.sfz content starts with the right signature.
//   A mismatch deletes that file and retries it once, then fails.
// * Paths from catalogs, archives or SFZ files are never trusted: anything absolute, with "..", drive letters, device
//   names or outside the pack folder is refused.
// * Search results may be .zip files: only sound files and text documents (.txt .md .pdf .html) are extracted; limits:
//   4 GB unpacked, 20000 entries, ratio 200. Programs and scripts are never extracted or run.
// * Free disk space is checked before starting (needed size + 200 MB).
class Installer
{
public:
    Installer (std::filesystem::path libraryDir, HttpSettings);
    ~Installer(); // stops running transfers; partial files stay for resuming

    void setHttpSettings (HttpSettings); // for transfers that start later
    std::filesystem::path libraryDir() const;

    void start (const SoundPack&); // no-op if it is already queued, running or installed
    void cancel (const std::string& packId); // removes the partial files
    std::vector<Transfer> transfers() const; // running, queued and the finished ones of this session
    void clearFinished();

    std::vector<InstalledPack> installed() const;
    void uninstall (const std::string& packId); // deletes the pack's folder; refuses folders without barline-pack.json

    // Called on a worker thread: progress changes (at most 10 per second) and finished installs/uninstalls.
    std::function<void()> onProgress;
    std::function<void()> onInstalledChanged;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace bl
