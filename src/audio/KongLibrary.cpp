#include "KongLibrary.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <map>
#include <thread>
#include <unordered_set>

namespace bl
{
namespace
{

constexpr std::uint32_t kNcwMagic = 0xD69EA801u;
constexpr int kScanThreads = 4;
constexpr double kAnalysisSeconds = 0.75;
constexpr double kNormTargetLinear = 0.1; // -20 dBFS, as loud as the General MIDI sounds
constexpr double kMaxNormBoostDb = 24.0;
constexpr double kMaxNormCutDb = -24.0;

std::string pathToUtf8 (const std::filesystem::path& path)
{
    const auto u8 = path.u8string();
    return std::string (reinterpret_cast<const char*> (u8.data()), u8.size());
}

std::filesystem::path utf8ToPath (const std::string& utf8)
{
    return std::filesystem::path (std::u8string (reinterpret_cast<const char8_t*> (utf8.data()), utf8.size()));
}

std::string toLowerAscii (std::string s)
{
    for (char& ch : s)
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char> (ch - 'A' + 'a');
    return s;
}

bool isNcwFile (const std::filesystem::path& p)
{
    return toLowerAscii (pathToUtf8 (p.extension())) == ".ncw";
}

double readNcwDurationSeconds (const std::filesystem::path& path)
{
    std::ifstream in (path, std::ios::binary);
    if (! in)
        return 0.0;
    std::uint8_t header[20];
    if (! in.read (reinterpret_cast<char*> (header), 20))
        return 0.0;
    const auto magic = static_cast<std::uint32_t> (header[0])
                       | (static_cast<std::uint32_t> (header[1]) << 8)
                       | (static_cast<std::uint32_t> (header[2]) << 16)
                       | (static_cast<std::uint32_t> (header[3]) << 24);
    if (magic != kNcwMagic)
        return 0.0;
    const auto rate = static_cast<std::uint32_t> (header[12])
                      | (static_cast<std::uint32_t> (header[13]) << 8)
                      | (static_cast<std::uint32_t> (header[14]) << 16)
                      | (static_cast<std::uint32_t> (header[15]) << 24);
    const auto frames = static_cast<std::uint32_t> (header[16])
                        | (static_cast<std::uint32_t> (header[17]) << 8)
                        | (static_cast<std::uint32_t> (header[18]) << 16)
                        | (static_cast<std::uint32_t> (header[19]) << 24);
    return rate > 0 ? (static_cast<double> (frames) / static_cast<double> (rate)) : 0.0;
}

struct ParsedTakeName
{
    std::string take;
    int step = 0;
    bool hasStep = false;
};

ParsedTakeName parseTakeName (const std::string& stem)
{
    // Pattern 1: "name (12)" used by several Kong percussion folders.
    if (stem.size() >= 4 && stem.back() == ')')
    {
        const auto open = stem.rfind (" (");
        if (open != std::string::npos && open > 0)
        {
            const std::string_view digits (stem.data() + open + 2, stem.size() - open - 3);
            if (! digits.empty() && digits.size() <= 3
                && std::all_of (digits.begin(), digits.end(),
                                [] (char c) { return std::isdigit (static_cast<unsigned char> (c)) != 0; }))
            {
                int val = 0;
                const auto res = std::from_chars (digits.data(), digits.data() + digits.size(), val);
                if (res.ec == std::errc {})
                    return { stem.substr (0, open), val, true };
            }
        }
    }

    // Pattern 2: "take-NN", "take- NN" or "take NN" with 1..3 trailing digits.
    std::size_t digitStart = stem.size();
    while (digitStart > 0 && std::isdigit (static_cast<unsigned char> (stem[digitStart - 1])))
        --digitStart;
    const std::size_t digitLen = stem.size() - digitStart;
    if (digitLen >= 1 && digitLen <= 3 && digitStart > 0)
    {
        std::size_t sepStart = digitStart;
        if (stem[sepStart - 1] == ' ')
            --sepStart;
        if (sepStart > 0 && stem[sepStart - 1] == '-')
            --sepStart;
        if (sepStart < digitStart && sepStart > 0)
        {
            int val = 0;
            const auto res = std::from_chars (stem.data() + digitStart, stem.data() + stem.size(), val);
            if (res.ec == std::errc {})
                return { stem.substr (0, sepStart), val, true };
        }
    }

    return { stem, 0, false };
}

double median (std::vector<double>& vals)
{
    if (vals.empty())
        return 0.0;
    const std::size_t mid = vals.size() / 2;
    std::nth_element (vals.begin(), vals.begin() + static_cast<std::ptrdiff_t> (mid), vals.end());
    double m = vals[mid];
    if ((vals.size() & 1u) == 0 && mid > 0)
    {
        const double prev = *std::max_element (vals.begin(), vals.begin() + static_cast<std::ptrdiff_t> (mid));
        m = 0.5 * (prev + m);
    }
    return m;
}

double toDb (double linear)
{
    return 20.0 * std::log10 (std::max (linear, 1e-6));
}

double roundTo (double v, double scale)
{
    return std::round (v * scale) / scale;
}

std::filesystem::path resolvePatchFolder (const std::filesystem::path& root, const std::string& patchId)
{
    std::string id = patchId;
    std::replace (id.begin(), id.end(), '\\', '/');
    while (! id.empty() && id.front() == '/')
        id.erase (id.begin());

    const auto slash = id.find ('/');
    if (slash != std::string::npos)
    {
        const std::string top = id.substr (0, slash);
        const std::string rest = id.substr (slash + 1);
        auto candidate = root / utf8ToPath ("Chinee " + top) / utf8ToPath (rest + " Samples");
        std::error_code ec;
        if (std::filesystem::is_directory (candidate, ec))
            return candidate;
    }

    auto fallback = root / utf8ToPath (id + " Samples");
    std::error_code ec;
    if (std::filesystem::is_directory (fallback, ec))
        return fallback;

    throw EditError ("找不到 Kong 采样文件夹：" + patchId);
}

struct FileAnalysis
{
    bool ok = false;
    double seconds = 0.0;
    double peakDb = -120.0;
    double rmsDb = -120.0;
    double attackMs = 0.0;
    PitchEstimate pitch;
    bool hasSlide = false;
    double slideCents = 0.0;
};

SampleData sliceMono (const SampleData& src, std::size_t start, std::size_t count)
{
    SampleData out;
    out.rate = src.rate;
    const std::size_t n = src.left.size();
    if (start >= n)
        return out;
    const std::size_t len = std::min (count, n - start);
    const bool stereo = ! src.right.empty() && src.right.size() == n;
    out.left.resize (len);
    for (std::size_t i = 0; i < len; ++i)
    {
        out.left[i] = stereo ? (0.5f * (src.left[start + i] + src.right[start + i]))
                             : src.left[start + i];
    }
    return out;
}

FileAnalysis analyseFile (const std::filesystem::path& path)
{
    FileAnalysis fa;
    try
    {
        fa.seconds = readNcwDurationSeconds (path);
        const auto sample = loadSample (path, kAnalysisSeconds);
        const std::size_t n = sample->left.size();
        if (n == 0 || sample->rate <= 0.0)
            return fa;
        if (fa.seconds <= 0.0)
            fa.seconds = static_cast<double> (n) / sample->rate;

        const bool stereo = ! sample->right.empty() && sample->right.size() == n;
        double peak = 0.0;
        for (std::size_t i = 0; i < n; ++i)
        {
            const double p = stereo ? std::max (std::abs (sample->left[i]), std::abs (sample->right[i]))
                                    : std::abs (sample->left[i]);
            if (p > peak)
                peak = p;
        }
        fa.peakDb = toDb (peak);

        const std::int64_t atk = findOnset (*sample, 0.2);
        fa.attackMs = 1000.0 * static_cast<double> (atk) / sample->rate;

        const std::size_t rmsStart = std::min (n, static_cast<std::size_t> (std::max<std::int64_t> (0, atk)));
        const std::size_t rmsEnd = std::min (n, rmsStart + static_cast<std::size_t> (std::round (0.5 * sample->rate)));
        if (rmsEnd > rmsStart)
        {
            double sumSq = 0.0;
            for (std::size_t i = rmsStart; i < rmsEnd; ++i)
            {
                const double l = sample->left[i];
                const double p = stereo ? (0.5 * (l * l + static_cast<double> (sample->right[i]) * sample->right[i]))
                                        : (l * l);
                sumSq += p;
            }
            fa.rmsDb = toDb (std::sqrt (sumSq / static_cast<double> (rmsEnd - rmsStart)));
        }

        fa.pitch = estimatePitch (*sample, 0.26);

        const auto earlyOff = static_cast<std::size_t> (std::max<std::int64_t> (0, atk))
                              + static_cast<std::size_t> (std::round (0.042 * sample->rate));
        const auto lateOff = static_cast<std::size_t> (std::max<std::int64_t> (0, atk))
                             + static_cast<std::size_t> (std::round (0.332 * sample->rate));
        const auto sliceLen = static_cast<std::size_t> (std::round (0.18 * sample->rate));
        if (lateOff + sliceLen <= n)
        {
            const auto earlySlice = sliceMono (*sample, earlyOff, sliceLen);
            const auto lateSlice = sliceMono (*sample, lateOff, sliceLen);
            const auto pEarly = estimatePitch (earlySlice, 0.16);
            const auto pLate = estimatePitch (lateSlice, 0.16);
            if (pEarly.confidence >= 0.5 && pLate.confidence >= 0.5)
            {
                fa.hasSlide = true;
                fa.slideCents = (pLate.midi - pEarly.midi) * 100.0;
            }
        }

        fa.ok = true;
    }
    catch (const EditError&)
    {
        fa.ok = false;
    }
    return fa;
}

struct NormInfo
{
    bool ok = false;
    float gainDb = 0.0f;
    std::int64_t start = 0;
    std::int64_t lead = 0;
};

NormInfo measureFileForBuild (const std::filesystem::path& path)
{
    NormInfo info;
    try
    {
        const auto sample = loadSample (path, 0.65);
        const std::size_t n = sample->left.size();
        if (n == 0 || sample->rate <= 0.0)
            return info;

        const bool stereo = ! sample->right.empty() && sample->right.size() == n;
        const std::int64_t atk = findOnset (*sample, 0.2);
        const std::int64_t maxLead = static_cast<std::int64_t> (std::round (0.020 * sample->rate));
        info.lead = std::min (std::max<std::int64_t> (0, atk), maxLead);
        info.start = std::max<std::int64_t> (0, atk - info.lead);

        // Match bingge.py: normalise by peak short-time RMS (54 ms), floored at 0.122 * peak so sharp plucks stay tame.
        const std::size_t win = static_cast<std::size_t> (std::max (1.0, std::round (0.054 * sample->rate)));
        std::vector<double> prefix (n + 1, 0.0);
        double peak = 0.0;
        for (std::size_t i = 0; i < n; ++i)
        {
            const double l = sample->left[i];
            const double r = stereo ? static_cast<double> (sample->right[i]) : l;
            peak = std::max (peak, std::max (std::abs (l), std::abs (r)));
            const double p = stereo ? 0.5 * (l * l + r * r) : (l * l);
            prefix[i + 1] = prefix[i] + p;
        }

        double maxRms = 0.0;
        const std::size_t s0 = static_cast<std::size_t> (info.start);
        for (std::size_t i = s0; i < n; ++i)
        {
            const std::size_t hi = std::min (n, i + win);
            const double meanSq = (prefix[hi] - prefix[i]) / static_cast<double> (hi - i);
            maxRms = std::max (maxRms, std::sqrt (std::max (0.0, meanSq)));
        }

        const double norm = std::max (maxRms, peak * 0.122);
        if (norm > 1e-6)
        {
            const double gainDb = 20.0 * std::log10 (kNormTargetLinear / norm);
            info.gainDb = static_cast<float> (std::clamp (gainDb, kMaxNormCutDb, kMaxNormBoostDb));
        }
        info.ok = true;
    }
    catch (const EditError&)
    {
        info.ok = false;
    }
    return info;
}

} // namespace

KongLibrary::KongLibrary (std::filesystem::path root) : root_ (std::move (root)) {}

bool KongLibrary::looksValid (const std::filesystem::path& root)
{
    std::error_code ec;
    if (! std::filesystem::exists (root, ec) || ! std::filesystem::is_directory (root, ec))
        return false;

    for (const auto& entry : std::filesystem::directory_iterator (root, ec))
    {
        if (entry.is_directory (ec))
        {
            const auto name = pathToUtf8 (entry.path().filename());
            if (name.starts_with ("Chinee "))
                return true;
        }
    }
    return false;
}

std::vector<std::string> KongLibrary::patchIds() const
{
    std::vector<std::string> ids;
    std::error_code ec;
    if (! std::filesystem::is_directory (root_, ec))
        return ids;

    for (const auto& entry : std::filesystem::recursive_directory_iterator (root_, ec))
    {
        if (! entry.is_directory (ec))
            continue;
        const auto dirName = pathToUtf8 (entry.path().filename());
        if (! dirName.ends_with (" Samples"))
            continue;

        bool hasNcw = false;
        for (const auto& child : std::filesystem::directory_iterator (entry.path(), ec))
        {
            if (child.is_regular_file (ec) && isNcwFile (child.path()))
            {
                hasNcw = true;
                break;
            }
        }
        if (! hasNcw)
            continue;

        auto rel = pathToUtf8 (std::filesystem::relative (entry.path(), root_, ec));
        std::replace (rel.begin(), rel.end(), '\\', '/');
        if (rel.starts_with ("Chinee "))
            rel.erase (0, 7);
        if (rel.ends_with (" Samples"))
            rel.erase (rel.size() - 8);
        ids.push_back (std::move (rel));
    }

    std::sort (ids.begin(), ids.end());
    return ids;
}

KongPatch KongLibrary::analyse (const std::string& patchId) const
{
    const auto folder = resolvePatchFolder (root_, patchId);
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator (folder, ec))
    {
        if (entry.is_regular_file (ec) && isNcwFile (entry.path()))
            files.push_back (entry.path());
    }
    std::sort (files.begin(), files.end(),
               [] (const auto& a, const auto& b) { return pathToUtf8 (a.filename()) < pathToUtf8 (b.filename()); });

    KongPatch patch;
    patch.id = patchId;
    if (files.empty())
        return patch;

    std::vector<FileAnalysis> results (files.size());
    std::atomic<std::size_t> nextIndex { 0 };
    const std::size_t workerCount = std::min<std::size_t> (kScanThreads, files.size());
    std::vector<std::thread> workers;
    workers.reserve (workerCount);
    for (std::size_t t = 0; t < workerCount; ++t)
    {
        workers.emplace_back ([&]
        {
            for (;;)
            {
                const std::size_t idx = nextIndex.fetch_add (1, std::memory_order_relaxed);
                if (idx >= files.size())
                    break;
                results[idx] = analyseFile (files[idx]);
            }
        });
    }
    for (auto& w : workers)
        w.join();

    struct TakeMember
    {
        std::string filename;
        int step = 0;
        std::size_t fileIndex = 0;
    };
    std::map<std::string, std::vector<TakeMember>> grouped;
    for (std::size_t i = 0; i < files.size(); ++i)
    {
        const auto parsed = parseTakeName (pathToUtf8 (files[i].stem()));
        grouped[parsed.take].push_back (TakeMember { pathToUtf8 (files[i].filename()), parsed.step, i });
    }

    for (auto& [takeName, members] : grouped)
    {
        std::sort (members.begin(), members.end(),
                   [] (const TakeMember& a, const TakeMember& b)
                   {
                       if (a.step != b.step)
                           return a.step < b.step;
                       return a.filename < b.filename;
                   });

        KongTake take;
        take.name = takeName;
        take.files.reserve (members.size());
        take.steps.reserve (members.size());
        take.cents.assign (members.size(), 0.0f);

        std::vector<double> secs, peaks, rmss, atks, slides;
        std::vector<std::pair<int, double>> pitched; // (member index, detected midi)

        for (std::size_t i = 0; i < members.size(); ++i)
        {
            take.files.push_back (members[i].filename);
            take.steps.push_back (members[i].step);

            const auto& fa = results[members[i].fileIndex];
            if (! fa.ok)
                continue;
            secs.push_back (fa.seconds);
            peaks.push_back (fa.peakDb);
            rmss.push_back (fa.rmsDb);
            atks.push_back (fa.attackMs);
            if (fa.hasSlide)
                slides.push_back (fa.slideCents);
            if (fa.pitch.confidence >= 0.5)
                pitched.emplace_back (static_cast<int> (i), fa.pitch.midi);
        }

        take.seconds = median (secs);
        take.peakDb = median (peaks);
        take.rmsDb = median (rmss);
        take.attackMs = median (atks);
        take.slideCents = median (slides);

        // Consensus root fitting: pick the integer root that agrees with the most files within 50 cents.
        int bestRoot = 0;
        std::size_t bestAgree = 0;
        double bestErr = 1e18;
        std::unordered_set<int> triedRoots;
        for (const auto& [mi, midi] : pitched)
        {
            const int cand = static_cast<int> (std::lround (midi - static_cast<double> (take.steps[static_cast<std::size_t> (mi)])));
            if (! triedRoots.insert (cand).second)
                continue;
            std::size_t agree = 0;
            double totalErr = 0.0;
            for (const auto& [mj, mjMidi] : pitched)
            {
                const double diff = mjMidi - (static_cast<double> (cand) + static_cast<double> (take.steps[static_cast<std::size_t> (mj)]));
                if (std::abs (diff) <= 0.50)
                {
                    ++agree;
                    totalErr += std::abs (diff);
                }
            }
            if (agree > bestAgree || (agree == bestAgree && totalErr < bestErr))
            {
                bestAgree = agree;
                bestErr = totalErr;
                bestRoot = cand;
            }
        }

        if (bestAgree > 0)
        {
            take.root = static_cast<double> (bestRoot);
            take.agreement = static_cast<double> (bestAgree) / static_cast<double> (members.size());
            for (const auto& [mi, midi] : pitched)
            {
                const std::size_t idx = static_cast<std::size_t> (mi);
                const double diff = midi - (take.root + static_cast<double> (take.steps[idx]));
                if (std::abs (diff) <= 0.50)
                    take.cents[idx] = static_cast<float> (diff * 100.0);
            }
        }

        patch.takes.push_back (std::move (take));
    }

    return patch;
}

InstrumentPtr KongLibrary::build (const KongPatch& patch, const Json& preset) const
{
    const auto folder = resolvePatchFolder (root_, patch.id);
    auto def = std::make_shared<InstrumentDef>();
    def->name = preset.value ("name", patch.id);

    const float release = preset.value ("release", 0.12f);
    const float globalGainDb = preset.value ("gain_db", 0.0f);
    const bool forcePercussive = preset.value ("percussive", false);
    const bool normalize = preset.value ("normalize", true);
    const bool hasLow = preset.contains ("low") && preset["low"].is_number();
    const bool hasHigh = preset.contains ("high") && preset["high"].is_number();
    const int userLow = hasLow ? std::clamp (preset["low"].get<int>(), 0, 127) : 0;
    const int userHigh = hasHigh ? std::clamp (preset["high"].get<int>(), 0, 127) : 127;

    std::vector<const KongTake*> chosen;
    bool manualTakes = false;
    if (preset.contains ("takes") && preset["takes"].is_array() && ! preset["takes"].empty())
    {
        manualTakes = true;
        for (const auto& item : preset["takes"])
        {
            if (! item.is_string())
                continue;
            const auto name = item.get<std::string>();
            auto it = std::find_if (patch.takes.begin(), patch.takes.end(),
                                    [&] (const KongTake& t) { return t.name == name; });
            if (it != patch.takes.end())
                chosen.push_back (&*it);
            else
                def->warnings.push_back ("找不到指定的采样组：" + name);
        }
    }
    else if (! forcePercussive)
    {
        std::vector<const KongTake*> valid;
        double maxLen = 0.0;
        for (const auto& t : patch.takes)
        {
            if (t.agreement >= 0.6 && std::abs (t.slideCents) < 60.0 && ! t.files.empty())
            {
                valid.push_back (&t);
                maxLen = std::max (maxLen, t.seconds);
            }
        }
        for (const auto* t : valid)
        {
            if (maxLen <= 0.0 || t->seconds >= 0.45 * maxLen)
                chosen.push_back (t);
        }
    }

    const bool percussive = forcePercussive || (! manualTakes && chosen.empty());
    if (percussive)
    {
        if (chosen.empty())
            for (const auto& t : patch.takes)
                chosen.push_back (&t);

        std::vector<std::filesystem::path> allFiles;
        for (const auto* t : chosen)
            for (const auto& f : t->files)
                allFiles.push_back (folder / utf8ToPath (f));

        std::vector<NormInfo> norms (allFiles.size());
        if (normalize && ! allFiles.empty())
        {
            std::atomic<std::size_t> next { 0 };
            const std::size_t nw = std::min<std::size_t> (kScanThreads, allFiles.size());
            std::vector<std::thread> pool;
            for (std::size_t w = 0; w < nw; ++w)
            {
                pool.emplace_back ([&]
                {
                    for (;;)
                    {
                        const auto idx = next.fetch_add (1, std::memory_order_relaxed);
                        if (idx >= allFiles.size())
                            break;
                        norms[idx] = measureFileForBuild (allFiles[idx]);
                    }
                });
            }
            for (auto& th : pool)
                th.join();
        }

        def->percussive = true;
        int key = 36;
        for (std::size_t i = 0; i < allFiles.size() && key <= 127; ++i, ++key)
        {
            Region r;
            r.file = allFiles[i];
            r.loKey = key;
            r.hiKey = key;
            r.rootKey = static_cast<double> (key);
            r.keyTrack = 0.0;
            r.loop = LoopMode::OneShot;
            r.release = release;
            r.gainDb = (norms[i].ok ? norms[i].gainDb : 0.0f) + globalGainDb;
            r.start = norms[i].ok ? norms[i].start : 0;
            r.lead = norms[i].ok ? norms[i].lead : 0;
            def->regions.push_back (std::move (r));
            def->keyNames.emplace_back (key, pathToUtf8 (allFiles[i].stem()));
        }
        def->lowKey = 36;
        def->highKey = std::max (36, key - 1);
        return def;
    }

    if (chosen.empty())
        throw EditError ("Kong 音色没有可用的采样组：" + patch.id);

    // Measure per-file normalisation and pre-attack lead time in parallel.
    std::vector<std::filesystem::path> fileList;
    std::map<std::pair<const KongTake*, std::size_t>, std::size_t> fileSlot;
    for (const auto* t : chosen)
    {
        for (std::size_t i = 0; i < t->files.size(); ++i)
        {
            fileSlot[{ t, i }] = fileList.size();
            fileList.push_back (folder / utf8ToPath (t->files[i]));
        }
    }

    std::vector<NormInfo> norms (fileList.size());
    if (normalize && ! fileList.empty())
    {
        std::atomic<std::size_t> next { 0 };
        const std::size_t nw = std::min<std::size_t> (kScanThreads, fileList.size());
        std::vector<std::thread> pool;
        for (std::size_t w = 0; w < nw; ++w)
        {
            pool.emplace_back ([&]
            {
                for (;;)
                {
                    const auto idx = next.fetch_add (1, std::memory_order_relaxed);
                    if (idx >= fileList.size())
                        break;
                    norms[idx] = measureFileForBuild (fileList[idx]);
                }
            });
        }
        for (auto& th : pool)
            th.join();
    }

    // Group takes by loudness (within 3.5 dB -> round robins, capped at 4; further apart -> velocity layers).
    std::sort (chosen.begin(), chosen.end(),
               [] (const KongTake* a, const KongTake* b) { return a->rmsDb < b->rmsDb; });

    std::vector<std::vector<const KongTake*>> layers;
    for (const auto* t : chosen)
    {
        if (layers.empty() || std::abs (t->rmsDb - layers.back().front()->rmsDb) > 3.5)
            layers.push_back ({ t });
        else if (layers.back().size() < 4)
            layers.back().push_back (t);
    }

    int minMapped = 127;
    int maxMapped = 0;
    const std::size_t layerCount = layers.size();
    for (std::size_t li = 0; li < layerCount; ++li)
    {
        const int loVel = (li == 0) ? 1 : static_cast<int> (std::lround (static_cast<double> (li) * 127.0 / layerCount)) + 1;
        const int hiVel = (li + 1 == layerCount) ? 127 : static_cast<int> (std::lround (static_cast<double> (li + 1) * 127.0 / layerCount));
        const auto& rrs = layers[li];

        for (std::size_t ri = 0; ri < rrs.size(); ++ri)
        {
            const KongTake* t = rrs[ri];
            struct Entry
            {
                int key;
                double rootKey;
                std::size_t fileIdx;
            };
            std::vector<Entry> entries;
            entries.reserve (t->files.size());
            for (std::size_t i = 0; i < t->files.size(); ++i)
            {
                if (i >= t->steps.size())
                    break;
                const int key = static_cast<int> (std::lround (t->root)) + t->steps[i];
                if (key < 0 || key > 127)
                    continue;
                const double cents = i < t->cents.size() ? static_cast<double> (t->cents[i]) : 0.0;
                entries.push_back (Entry { key, static_cast<double> (key) + cents / 100.0, i });
            }
            std::sort (entries.begin(), entries.end(),
                       [] (const Entry& a, const Entry& b) { return a.key < b.key; });
            // Keep one entry per chromatic key inside a single take.
            entries.erase (std::unique (entries.begin(), entries.end(),
                                        [] (const Entry& a, const Entry& b) { return a.key == b.key; }),
                           entries.end());
            if (entries.empty())
                continue;

            const int rangeLo = hasLow ? userLow : std::max (0, entries.front().key - 6);
            const int rangeHi = hasHigh ? userHigh : std::min (127, entries.back().key + 6);

            for (std::size_t ei = 0; ei < entries.size(); ++ei)
            {
                int loKey = (ei == 0) ? rangeLo : ((entries[ei - 1].key + entries[ei].key) / 2 + 1);
                int hiKey = (ei + 1 == entries.size()) ? rangeHi : ((entries[ei].key + entries[ei + 1].key) / 2);
                loKey = std::max (loKey, rangeLo);
                hiKey = std::min (hiKey, rangeHi);
                if (loKey > hiKey)
                    continue;

                const std::size_t slot = fileSlot.at ({ t, entries[ei].fileIdx });
                const auto& ni = norms[slot];

                Region r;
                r.file = fileList[slot];
                r.loKey = loKey;
                r.hiKey = hiKey;
                r.loVel = std::clamp (loVel, 1, 127);
                r.hiVel = std::clamp (std::max (loVel, hiVel), 1, 127);
                r.rootKey = entries[ei].rootKey;
                r.rrIndex = static_cast<int> (ri);
                r.rrCount = static_cast<int> (rrs.size());
                r.gainDb = (ni.ok ? ni.gainDb : 0.0f) + globalGainDb;
                r.start = ni.ok ? ni.start : 0;
                r.lead = ni.ok ? ni.lead : 0;
                r.release = release;
                minMapped = std::min (minMapped, loKey);
                maxMapped = std::max (maxMapped, hiKey);
                def->regions.push_back (std::move (r));
            }
        }
    }

    if (def->regions.empty())
        throw EditError ("Kong 音色在指定音域内没有可用的采样区域：" + patch.id);

    def->lowKey = hasLow ? userLow : minMapped;
    def->highKey = hasHigh ? userHigh : maxMapped;
    return def;
}

Json kongPatchToJson (const KongPatch& patch)
{
    Json takes = Json::array();
    for (const auto& t : patch.takes)
    {
        Json cents = Json::array();
        for (float c : t.cents)
            cents.push_back (roundTo (c, 10.0));

        takes.push_back (Json {
            { "name", t.name },
            { "files", t.files },
            { "steps", t.steps },
            { "root", roundTo (t.root, 10.0) },
            { "cents", std::move (cents) },
            { "agreement", roundTo (t.agreement, 1000.0) },
            { "seconds", roundTo (t.seconds, 100.0) },
            { "peakDb", roundTo (t.peakDb, 10.0) },
            { "rmsDb", roundTo (t.rmsDb, 10.0) },
            { "attackMs", roundTo (t.attackMs, 10.0) },
            { "slideCents", roundTo (t.slideCents, 10.0) },
        });
    }
    return Json { { "id", patch.id }, { "takes", std::move (takes) } };
}

KongPatch kongPatchFromJson (const Json& j)
{
    if (! j.is_object() || ! j.contains ("id") || ! j.contains ("takes") || ! j["takes"].is_array())
        throw EditError ("Kong 音色映射 JSON 格式无效");

    KongPatch patch;
    patch.id = j.at ("id").get<std::string>();
    for (const auto& jt : j.at ("takes"))
    {
        KongTake t;
        t.name = jt.at ("name").get<std::string>();
        t.files = jt.at ("files").get<std::vector<std::string>>();
        t.steps = jt.at ("steps").get<std::vector<int>>();
        t.root = jt.at ("root").get<double>();
        if (jt.contains ("cents"))
            t.cents = jt.at ("cents").get<std::vector<float>>();
        else
            t.cents.assign (t.files.size(), 0.0f);
        t.agreement = jt.value ("agreement", 0.0);
        t.seconds = jt.value ("seconds", 0.0);
        t.peakDb = jt.value ("peakDb", 0.0);
        t.rmsDb = jt.value ("rmsDb", 0.0);
        t.attackMs = jt.value ("attackMs", 0.0);
        t.slideCents = jt.value ("slideCents", 0.0);
        patch.takes.push_back (std::move (t));
    }
    return patch;
}

} // namespace bl
