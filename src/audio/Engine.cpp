#include "Engine.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <map>
#include <deque>
#include <future>
#include <mutex>
#include <numbers>
#include <thread>
#include <unordered_map>
#include <vector>

namespace bl
{
namespace
{

constexpr std::size_t kMaxTracks = 256;
constexpr std::size_t kMaxRetiring = 32;
constexpr std::size_t kMaxPreviews = 32;
constexpr std::size_t kCmdQueueCap = 256;
constexpr std::size_t kRetireQueueCap = 512;
constexpr int kMinScratchBlock = 2048;
constexpr double kAutoStopTailSec = 2.0;
constexpr double kRetireTailSec = 3.0;
constexpr double kReverbActiveFloor = 1e-6;
constexpr double kReverbIdleSeconds = 4.0;

template <typename T, std::size_t Capacity>
class SpscQueue
{
public:
    static_assert ((Capacity & (Capacity - 1)) == 0, "Capacity must be a power of two");

    bool push (T&& item) noexcept
    {
        const auto head = head_.load (std::memory_order_relaxed);
        const auto next = (head + 1) & (Capacity - 1);
        if (next == tail_.load (std::memory_order_acquire))
            return false;
        slots_[head] = std::move (item);
        head_.store (next, std::memory_order_release);
        return true;
    }

    bool pop (T& out) noexcept
    {
        const auto tail = tail_.load (std::memory_order_relaxed);
        if (tail == head_.load (std::memory_order_acquire))
            return false;
        out = std::move (slots_[tail]);
        slots_[tail] = T {};
        tail_.store ((tail + 1) & (Capacity - 1), std::memory_order_release);
        return true;
    }

private:
    std::array<T, Capacity> slots_ {};
    std::atomic<std::size_t> head_ { 0 };
    std::atomic<std::size_t> tail_ { 0 };
};

void atomicMaxPeak (std::atomic<float>& target, float value) noexcept
{
    float cur = target.load (std::memory_order_relaxed);
    while (value > cur && ! target.compare_exchange_weak (cur, value, std::memory_order_release, std::memory_order_relaxed))
    {
    }
}

float masterDbToLinear (float db) noexcept
{
    return db <= -60.0f ? 0.0f : static_cast<float> (std::pow (10.0, static_cast<double> (db) / 20.0));
}

bool sameTimingAndSounds (const Project& a, const Project& b)
{
    return a.ppq == b.ppq && a.tempos == b.tempos && a.timeSigs == b.timeSigs;
}

bool sameTrackPlayback (const Track& a, const Track& b)
{
    return a.arts == b.arts && a.notes == b.notes && a.controls == b.controls;
}

enum class CmdKind : std::uint8_t
{
    Play,
    Stop,
    Seek,
    SetLoop,
    SetMetronome,
    PreviewNote,
    PreviewSound
};

struct EngineCommand
{
    CmdKind kind = CmdKind::Play;
    std::int64_t a = 0;
    std::int64_t b = 0;
    Id trackId = 0;
    int art = 0;
    int pitch = 60;
    int velocity = 100;
    bool flag = false;
    std::shared_ptr<SoundSource> source;
};

enum class SwapMode : std::uint8_t { Keep, UpdateNotes, Replace };

struct SnapshotTrack
{
    Id id = 0;
    std::shared_ptr<TrackPlayer> player;
    std::shared_ptr<Meter> meter;
    Gains targetGains;
    float targetReverb = 0.0f;
    bool audible = true;
    SwapMode swapMode = SwapMode::Keep;
};

struct LiveSnapshot
{
    ProjectPtr project;
    std::shared_ptr<const TimeMap> timeMap;
    std::vector<SnapshotTrack> tracks;
    float masterGain = 1.0f;
    std::int64_t songEndFrame = 0;
    std::uint64_t generation = 0;
};

struct RetiredItem
{
    std::shared_ptr<TrackPlayer> player;
    std::shared_ptr<SoundSource> source;
    LiveSnapshot* snap = nullptr;
};

struct RtTrack
{
    Id id = 0;
    std::shared_ptr<TrackPlayer> player;
    std::shared_ptr<Meter> meter;
    float curGainL = 1.0f;
    float curGainR = 1.0f;
    float targetGainL = 1.0f;
    float targetGainR = 1.0f;
    float curReverb = 0.0f;
    float targetReverb = 0.0f;
    bool audible = true;
    bool active = false;
};

struct RetiringPlayer
{
    std::shared_ptr<TrackPlayer> player;
    float gainL = 1.0f;
    float gainR = 1.0f;
    float reverb = 0.0f;
    std::int64_t remainingFrames = 0;
    bool used = false;
};

struct ActivePreview
{
    bool isTrackNote = false;
    Id trackId = 0;
    int art = 0;
    std::uint32_t handle = 0;
    std::shared_ptr<SoundSource> source;
    std::int64_t remainingFrames = 0;
    std::int64_t tailFrames = 0;
    bool released = false;
    bool used = false;
};

struct WorkerTrackCache
{
    TrackPtr track;
    std::shared_ptr<TrackPlayer> player;
    std::shared_ptr<Meter> meter;
};

} // namespace

struct Engine::Impl : private juce::Timer
{
    const SoundBank& bank;
    Engine& owner;

    // Shared metadata protected by metaMutex_ (never locked on the audio thread).
    mutable std::mutex metaMutex;
    ProjectPtr requestedProject;
    std::shared_ptr<const TimeMap> latestTimeMap;
    std::uint64_t latestGen = 0;
    std::uint64_t builtGen = 0;
    std::atomic<bool> loadingFlag { false };
    std::map<Id, std::shared_ptr<Meter>> meterMap;
    std::shared_ptr<Meter> masterMeter = std::make_shared<Meter>();
    std::vector<std::pair<Id, std::string>> warningsList;
    double requestedSampleRate = 48000.0;
    int requestedMaxBlock = 512;
    std::optional<std::pair<Tick, Tick>> loopTicks;
    bool metronomeEnabled = false;
    bool stopWorker = false;
    struct SoundPreviewRequest { SoundRef ref; int pitch; int velocity; double seconds; };
    std::vector<SoundPreviewRequest> previewRequests;
    std::condition_variable workerCv;
    std::thread workerThread;

    // Command producer serialization (message thread side only).
    std::mutex cmdProducerMutex;
    SpscQueue<EngineCommand, kCmdQueueCap> cmdQueue;
    SpscQueue<RetiredItem, kRetireQueueCap> retireQueue;
    std::atomic<LiveSnapshot*> pendingSnap { nullptr };

    // Atomic transport telemetry read by the message thread.
    std::atomic<bool> rtPlaying { false };
    std::atomic<std::int64_t> rtFrame { 0 };
    std::atomic<double> rtCallbackTimeSec { 0.0 };
    std::atomic<double> rtSampleRate { 48000.0 };
    std::atomic<double> cpuLoadAvg { 0.0 };
    std::atomic<bool> autoStoppedFlag { false };
    std::atomic<bool> rtLoopEnabled { false };
    std::atomic<std::int64_t> rtLoopStartFrame { 0 };
    std::atomic<std::int64_t> rtLoopEndFrame { 0 };

    // Audio-thread exclusive state.
    double audioSr = 48000.0;
    int scratchCap = kMinScratchBlock;
    float smoothCoeff = 0.005f;
    bool playing = false;
    std::int64_t playFrame = 0;
    std::int64_t songEndFrame = 0;
    bool loopEnabled = false;
    std::int64_t loopStartFrame = 0;
    std::int64_t loopEndFrame = 0;
    bool loopDirty = false;
    bool metronome = false;
    bool hasAppliedSnap = false;
    std::uint64_t activeGen = 0;
    float curMasterGain = 1.0f;
    float targetMasterGain = 1.0f;
    std::uint32_t nextPreviewHandle = 0x80000001u;
    std::int64_t reverbSilentFrames = 0;
    bool reverbHasEnergy = false;

    std::shared_ptr<const TimeMap> rtTimeMap;
    std::array<RtTrack, kMaxTracks> rtTracks {};
    std::size_t rtTrackCount = 0;
    std::array<RetiringPlayer, kMaxRetiring> retiring {};
    std::array<ActivePreview, kMaxPreviews> previews {};

    HallReverb reverb;
    std::vector<float> dryL, dryR, mixL, mixR, revInL, revInR, wetL, wetR;
    std::vector<float> clickAccent, clickRegular;
    std::int64_t activeClickPos = -1;
    bool activeClickIsAccent = false;

    // Worker-thread state.
    std::unordered_map<Id, WorkerTrackCache> workerCache;
    ProjectPtr workerTimeMapProject;
    std::shared_ptr<const TimeMap> workerTimeMap;
    double workerSr = 48000.0;
    int workerMaxBlock = 512;

    Impl (const SoundBank& b, Engine& o) : bank (b), owner (o)
    {
        latestTimeMap = std::make_shared<TimeMap> (Project {});
        workerTimeMap = latestTimeMap;
        rtTimeMap = latestTimeMap;
        prepareAudioBuffers (48000.0, kMinScratchBlock);
        workerThread = std::thread ([this] { workerLoop(); });
        if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
            startTimer (33);
    }

    ~Impl() override
    {
        stopTimer();
        {
            std::lock_guard lock (metaMutex);
            stopWorker = true;
        }
        workerCv.notify_all();
        if (workerThread.joinable())
            workerThread.join();

        drainRetireQueue();
        if (LiveSnapshot* leftover = pendingSnap.exchange (nullptr, std::memory_order_acq_rel))
            delete leftover;
        for (auto& rt : rtTracks)
            rt.player.reset();
        for (auto& r : retiring)
            r.player.reset();
        for (auto& p : previews)
            p.source.reset();
    }

    void timerCallback() override
    {
        if (autoStoppedFlag.exchange (false, std::memory_order_acq_rel))
        {
            if (owner.onStopped)
                owner.onStopped();
        }
    }

    void buildClickBuffers (double sr)
    {
        auto makeClick = [sr] (double freq, double seconds, float amp)
        {
            const std::size_t len = static_cast<std::size_t> (std::max (64.0, std::round (seconds * sr)));
            std::vector<float> buf (len);
            for (std::size_t i = 0; i < len; ++i)
            {
                const double t = static_cast<double> (i) / sr;
                const double env = std::exp (-t / (seconds * 0.25));
                buf[i] = static_cast<float> (amp * env * std::sin (2.0 * std::numbers::pi * freq * t));
            }
            return buf;
        };
        clickAccent = makeClick (1200.0, 0.025, 0.28f);
        clickRegular = makeClick (850.0, 0.020, 0.19f);
    }

    void prepareAudioBuffers (double sr, int blockSize)
    {
        audioSr = sr > 0.0 ? sr : 48000.0;
        scratchCap = std::max (kMinScratchBlock, blockSize);
        smoothCoeff = static_cast<float> (1.0 - std::exp (-1.0 / (0.005 * audioSr)));
        reverb.prepare (audioSr);
        dryL.assign (static_cast<std::size_t> (scratchCap), 0.0f);
        dryR.assign (static_cast<std::size_t> (scratchCap), 0.0f);
        mixL.assign (static_cast<std::size_t> (scratchCap), 0.0f);
        mixR.assign (static_cast<std::size_t> (scratchCap), 0.0f);
        revInL.assign (static_cast<std::size_t> (scratchCap), 0.0f);
        revInR.assign (static_cast<std::size_t> (scratchCap), 0.0f);
        wetL.assign (static_cast<std::size_t> (scratchCap), 0.0f);
        wetR.assign (static_cast<std::size_t> (scratchCap), 0.0f);
        buildClickBuffers (audioSr);
        rtSampleRate.store (audioSr, std::memory_order_release);
    }

    void sendCommand (EngineCommand cmd)
    {
        std::lock_guard lock (cmdProducerMutex);
        if (! cmdQueue.push (std::move (cmd)))
        {
            // Keep retired audio-side ownership off the message thread if full; drop command cleanly.
        }
    }

    void retirePlayer (std::shared_ptr<TrackPlayer>&& player) noexcept
    {
        if (! player)
            return;
        RetiredItem item;
        item.player = std::move (player);
        retireQueue.push (std::move (item));
    }

    void retireSource (std::shared_ptr<SoundSource>&& source) noexcept
    {
        if (! source)
            return;
        RetiredItem item;
        item.source = std::move (source);
        retireQueue.push (std::move (item));
    }

    void retireSnapshot (LiveSnapshot* snap) noexcept
    {
        if (! snap)
            return;
        RetiredItem item;
        item.snap = snap;
        retireQueue.push (std::move (item));
    }

    void drainRetireQueue()
    {
        RetiredItem item;
        while (retireQueue.pop (item))
        {
            item.player.reset();
            item.source.reset();
            delete item.snap;
            item.snap = nullptr;
        }
    }

    void publishSnapshot (LiveSnapshot* snap)
    {
        if (LiveSnapshot* unconsumed = pendingSnap.exchange (snap, std::memory_order_acq_rel))
            delete unconsumed;
    }

    std::shared_ptr<Meter> ensureMeter (Id trackId)
    {
        std::lock_guard lock (metaMutex);
        auto& m = meterMap[trackId];
        if (! m)
            m = std::make_shared<Meter>();
        return m;
    }

    std::unique_ptr<LiveSnapshot> makeSnapshot (const ProjectPtr& proj, const std::shared_ptr<const TimeMap>& tm,
                                                const std::unordered_map<Id, WorkerTrackCache>& cache,
                                                const std::unordered_map<Id, SwapMode>& modes,
                                                double sr, std::uint64_t gen)
    {
        auto snap = std::make_unique<LiveSnapshot>();
        snap->project = proj;
        snap->timeMap = tm;
        snap->masterGain = masterDbToLinear (proj->masterGainDb);
        snap->songEndFrame = std::llround (tm->tickToSeconds (static_cast<double> (proj->endTick())) * sr);
        snap->generation = gen;
        snap->tracks.reserve (std::min (kMaxTracks, proj->tracks.size()));

        for (std::size_t i = 0; i < proj->tracks.size() && i < kMaxTracks; ++i)
        {
            const auto& t = proj->tracks[i];
            if (! t)
                continue;
            const auto cit = cache.find (t->id);
            if (cit == cache.end() || ! cit->second.player)
                continue;

            SnapshotTrack st;
            st.id = t->id;
            st.player = cit->second.player;
            st.meter = cit->second.meter;
            st.audible = isAudible (*proj, *t);
            st.targetGains = st.audible ? mixGains (t->mix) : Gains { 0.0f, 0.0f };
            st.targetReverb = st.audible ? std::clamp (t->mix.reverb, 0.0f, 1.0f) : 0.0f;
            if (auto mit = modes.find (t->id); mit != modes.end())
                st.swapMode = mit->second;
            snap->tracks.push_back (std::move (st));
        }

        return snap;
    }

    void workerLoop()
    {
        for (;;)
        {
            drainRetireQueue();

            ProjectPtr proj;
            std::uint64_t gen = 0;
            double sr = 48000.0;
            int maxBlock = 512;
            std::vector<SoundPreviewRequest> pendingPreviews;
            {
                std::unique_lock lock (metaMutex);
                workerCv.wait_for (lock, std::chrono::milliseconds (5), [this]
                {
                    return stopWorker || latestGen != builtGen || ! previewRequests.empty();
                });
                if (stopWorker)
                    break;
                pendingPreviews.swap (previewRequests);
                drainRetireQueue();
                if (latestGen != builtGen && requestedProject)
                {
                    proj = requestedProject;
                    gen = latestGen;
                    sr = requestedSampleRate;
                    maxBlock = requestedMaxBlock;
                }
            }

            for (const auto& pr : pendingPreviews)
            {
                try
                {
                    const double psr = std::max (1.0, rtSampleRate.load (std::memory_order_acquire));
                    std::unique_ptr<SoundSource> raw = bank.create (pr.ref, psr, scratchCap);
                    auto src = std::shared_ptr<SoundSource> (std::move (raw));
                    src->noteOn (1, std::clamp (pr.pitch, 0, 127), std::clamp (pr.velocity, 1, 127), 0);
                    EngineCommand cmd;
                    cmd.kind = CmdKind::PreviewSound;
                    cmd.source = std::move (src);
                    cmd.a = std::max<std::int64_t> (1, std::llround (std::max (0.01, pr.seconds) * psr));
                    sendCommand (std::move (cmd));
                }
                catch (const std::exception&)
                {
                }
            }

            if (! proj)
                continue;

            const bool srChanged = std::abs (sr - workerSr) > 1e-3;
            const bool timingChanged = ! workerTimeMapProject || ! sameTimingAndSounds (*workerTimeMapProject, *proj);
            auto tm = (timingChanged || srChanged) ? std::make_shared<TimeMap> (*proj) : workerTimeMap;

            if (srChanged)
            {
                workerCache.clear();
                workerSr = sr;
                workerMaxBlock = maxBlock;
            }

            std::unordered_map<Id, SwapMode> modes;
            std::vector<TrackPtr> needFullBuild;

            // Fast pass: keep unchanged players, update note/controller-only edits, defer slow sound loads.
            for (const auto& t : proj->tracks)
            {
                if (! t)
                    continue;
                auto& entry = workerCache[t->id];
                if (! entry.meter)
                    entry.meter = ensureMeter (t->id);

                if (entry.player && entry.track == t && ! timingChanged && ! srChanged)
                {
                    modes[t->id] = SwapMode::Keep;
                }
                else if (entry.player && entry.track && ! timingChanged && ! srChanged
                         && sameTrackPlayback (*entry.track, *t))
                {
                    // Mix/mute/solo/metadata-only change: keep the exact running TrackPlayer.
                    entry.track = t;
                    modes[t->id] = SwapMode::Keep;
                }
                else if (entry.player && entry.player->sameSounds (*t))
                {
                    entry.player = TrackPlayer::update (entry.player, t, *tm);
                    entry.track = t;
                    modes[t->id] = SwapMode::UpdateNotes;
                }
                else
                {
                    if (entry.player)
                        modes[t->id] = SwapMode::Keep; // keep old sound running until replacement finishes
                    needFullBuild.push_back (t);
                }
            }

            // Drop deleted tracks from cache.
            for (auto it = workerCache.begin(); it != workerCache.end(); )
            {
                if (proj->findTrack (it->first) == nullptr)
                    it = workerCache.erase (it);
                else
                    ++it;
            }

            // Publish fast updates immediately so live fader/note edits never wait on slow sound loading.
            auto fastSnap = makeSnapshot (proj, tm, workerCache, modes, sr, gen);
            publishSnapshot (fastSnap.release());

            // Sounds load a few at a time; every finished track starts to play at once.
            const auto batch = std::clamp<std::size_t> (std::thread::hardware_concurrency() / 2, 1, 6);
            std::deque<std::future<std::shared_ptr<TrackPlayer>>> building;
            bool superseded = false;
            for (std::size_t index = 0; index < needFullBuild.size(); ++index)
            {
                const auto& t = needFullBuild[index];
                {
                    std::lock_guard lock (metaMutex);
                    if (stopWorker || latestGen != gen)
                    {
                        superseded = true;
                        break;
                    }
                }

                while (building.size() < batch && index + building.size() < needFullBuild.size())
                    building.push_back (std::async (std::launch::async, [this, track = needFullBuild[index + building.size()], tm, sr, maxBlock]
                    {
                        return std::make_shared<TrackPlayer> (track, *tm, bank, sr, maxBlock);
                    }));
                auto built = building.front().get();
                building.pop_front();
                auto& entry = workerCache[t->id];
                if (! entry.meter)
                    entry.meter = ensureMeter (t->id);
                entry.track = t;
                entry.player = std::move (built);
                modes[t->id] = SwapMode::Replace;

                std::vector<std::pair<Id, std::string>> warns;
                for (const auto& tr : proj->tracks)
                {
                    if (auto cit = workerCache.find (tr->id); cit != workerCache.end() && cit->second.player)
                        for (const auto& w : cit->second.player->warnings())
                            warns.emplace_back (tr->id, w);
                }
                {
                    std::lock_guard lock (metaMutex);
                    warningsList = std::move (warns);
                }

                auto stepSnap = makeSnapshot (proj, tm, workerCache, modes, sr, gen);
                publishSnapshot (stepSnap.release());
                modes[t->id] = SwapMode::Keep;
            }

            if (! superseded)
            {
                workerTimeMapProject = proj;
                workerTimeMap = tm;
                std::vector<std::pair<Id, std::string>> warns;
                for (const auto& tr : proj->tracks)
                {
                    if (auto cit = workerCache.find (tr->id); cit != workerCache.end() && cit->second.player)
                        for (const auto& w : cit->second.player->warnings())
                            warns.emplace_back (tr->id, w);
                }

                std::lock_guard lock (metaMutex);
                warningsList = std::move (warns);
                builtGen = gen;
                if (latestGen == builtGen)
                    loadingFlag.store (false, std::memory_order_release);
            }
        }
    }

    // --------------------------------------------------------- Audio thread helpers

    void moveToRetiring (RtTrack& rt) noexcept
    {
        if (! rt.player)
            return;
        rt.player->stopNotes();
        if (! rt.player->active())
        {
            retirePlayer (std::move (rt.player));
            return;
        }

        std::size_t slot = retiring.size();
        std::int64_t minRem = std::numeric_limits<std::int64_t>::max();
        std::size_t oldest = 0;
        for (std::size_t i = 0; i < retiring.size(); ++i)
        {
            if (! retiring[i].used)
            {
                slot = i;
                break;
            }
            if (retiring[i].remainingFrames < minRem)
            {
                minRem = retiring[i].remainingFrames;
                oldest = i;
            }
        }
        if (slot == retiring.size())
        {
            retirePlayer (std::move (retiring[oldest].player));
            slot = oldest;
        }
        retiring[slot] = { std::move (rt.player), rt.curGainL, rt.curGainR, rt.curReverb,
                           static_cast<std::int64_t> (std::llround (kRetireTailSec * audioSr)), true };
    }

    void applySnapshot (LiveSnapshot* snap) noexcept
    {
        const bool snapGains = ! hasAppliedSnap || ! playing;
        std::array<bool, kMaxTracks> matchedOld {};

        // Build new active track table in place using stack-local temporary indices.
        std::array<RtTrack, kMaxTracks> nextTracks {};
        const std::size_t nextCount = std::min (kMaxTracks, snap->tracks.size());

        for (std::size_t ni = 0; ni < nextCount; ++ni)
        {
            auto& src = snap->tracks[ni];
            std::size_t oldIdx = rtTrackCount;
            for (std::size_t oi = 0; oi < rtTrackCount; ++oi)
            {
                if (rtTracks[oi].id == src.id && ! matchedOld[oi])
                {
                    oldIdx = oi;
                    matchedOld[oi] = true;
                    break;
                }
            }

            auto& dst = nextTracks[ni];
            dst.id = src.id;
            dst.meter = std::move (src.meter);
            dst.targetGainL = src.targetGains.left;
            dst.targetGainR = src.targetGains.right;
            dst.targetReverb = src.targetReverb;
            dst.audible = src.audible;
            dst.active = true;

            if (oldIdx == rtTrackCount)
            {
                dst.player = std::move (src.player);
                dst.curGainL = dst.targetGainL;
                dst.curGainR = dst.targetGainR;
                dst.curReverb = dst.targetReverb;
                if (dst.player)
                {
                    dst.player->seek (playFrame);
                    if (loopEnabled && loopEndFrame > loopStartFrame)
                        dst.player->setLoop (loopStartFrame, loopEndFrame);
                }
            }
            else
            {
                auto& old = rtTracks[oldIdx];
                dst.curGainL = snapGains ? dst.targetGainL : old.curGainL;
                dst.curGainR = snapGains ? dst.targetGainR : old.curGainR;
                dst.curReverb = snapGains ? dst.targetReverb : old.curReverb;

                if (old.player == src.player)
                {
                    dst.player = std::move (old.player);
                    src.player.reset();
                }
                else if (src.swapMode == SwapMode::UpdateNotes && old.player && src.player)
                {
                    src.player->adoptStateFrom (*old.player, playFrame);
                    if (loopEnabled && loopEndFrame > loopStartFrame)
                        src.player->setLoop (loopStartFrame, loopEndFrame);
                    retirePlayer (std::move (old.player));
                    dst.player = std::move (src.player);
                }
                else
                {
                    moveToRetiring (old);
                    dst.player = std::move (src.player);
                    if (dst.player)
                    {
                        dst.player->seek (playFrame);
                        if (loopEnabled && loopEndFrame > loopStartFrame)
                            dst.player->setLoop (loopStartFrame, loopEndFrame);
                    }
                }
            }
        }

        // Any unmatched old tracks were deleted: release them smoothly in retiring_.
        for (std::size_t oi = 0; oi < rtTrackCount; ++oi)
        {
            if (! matchedOld[oi] && rtTracks[oi].player)
                moveToRetiring (rtTracks[oi]);
            rtTracks[oi].player.reset();
            rtTracks[oi].meter.reset();
            rtTracks[oi].active = false;
        }

        for (std::size_t i = 0; i < nextCount; ++i)
            rtTracks[i] = std::move (nextTracks[i]);
        rtTrackCount = nextCount;

        rtTimeMap = std::move (snap->timeMap);
        songEndFrame = snap->songEndFrame;
        targetMasterGain = snap->masterGain;
        if (snapGains)
            curMasterGain = targetMasterGain;
        activeGen = snap->generation;
        hasAppliedSnap = true;
        loopDirty = true;

        retireSnapshot (snap);
    }

    void processCommands() noexcept
    {
        EngineCommand cmd;
        while (cmdQueue.pop (cmd))
        {
            switch (cmd.kind)
            {
                case CmdKind::Play:
                    if (! playing)
                    {
                        for (std::size_t i = 0; i < rtTrackCount; ++i)
                        {
                            auto& rt = rtTracks[i];
                            rt.curGainL = rt.targetGainL;
                            rt.curGainR = rt.targetGainR;
                            rt.curReverb = rt.targetReverb;
                            if (rt.player)
                            {
                                rt.player->seek (playFrame);
                                if (loopEnabled && loopEndFrame > loopStartFrame)
                                    rt.player->setLoop (loopStartFrame, loopEndFrame);
                                else
                                    rt.player->clearLoop();
                            }
                        }
                        curMasterGain = targetMasterGain;
                        playing = true;
                        rtPlaying.store (true, std::memory_order_release);
                    }
                    break;

                case CmdKind::Stop:
                    if (playing)
                    {
                        playing = false;
                        rtPlaying.store (false, std::memory_order_release);
                        for (std::size_t i = 0; i < rtTrackCount; ++i)
                            if (rtTracks[i].player)
                                rtTracks[i].player->stopNotes();
                    }
                    break;

                case CmdKind::Seek:
                    playFrame = std::max<std::int64_t> (0, cmd.a);
                    rtFrame.store (playFrame, std::memory_order_release);
                    for (std::size_t i = 0; i < rtTrackCount; ++i)
                    {
                        auto& rt = rtTracks[i];
                        rt.curGainL = rt.targetGainL;
                        rt.curGainR = rt.targetGainR;
                        rt.curReverb = rt.targetReverb;
                        if (rt.player)
                            rt.player->seek (playFrame);
                    }
                    curMasterGain = targetMasterGain;
                    reverb.reset();
                    reverbHasEnergy = false;
                    reverbSilentFrames = 0;
                    activeClickPos = -1;
                    break;

                case CmdKind::SetLoop:
                    loopEnabled = cmd.flag && (cmd.b > cmd.a);
                    loopStartFrame = std::max<std::int64_t> (0, cmd.a);
                    loopEndFrame = std::max (loopStartFrame, cmd.b);
                    loopDirty = true;
                    rtLoopEnabled.store (loopEnabled, std::memory_order_release);
                    rtLoopStartFrame.store (loopStartFrame, std::memory_order_release);
                    rtLoopEndFrame.store (loopEndFrame, std::memory_order_release);
                    break;

                case CmdKind::SetMetronome:
                    metronome = cmd.flag;
                    if (! metronome)
                        activeClickPos = -1;
                    break;

                case CmdKind::PreviewNote:
                    startPreviewNote (cmd.trackId, cmd.art, cmd.pitch, cmd.velocity, cmd.a);
                    break;

                case CmdKind::PreviewSound:
                    startPreviewSound (std::move (cmd.source), cmd.a);
                    break;
            }
        }

        if (loopDirty)
        {
            for (std::size_t i = 0; i < rtTrackCount; ++i)
            {
                if (! rtTracks[i].player)
                    continue;
                if (loopEnabled)
                    rtTracks[i].player->setLoop (loopStartFrame, loopEndFrame);
                else
                    rtTracks[i].player->clearLoop();
            }
            loopDirty = false;
        }
    }

    void startPreviewNote (Id trackId, int art, int pitch, int vel, std::int64_t durationFrames) noexcept
    {
        TrackPlayer* target = nullptr;
        for (std::size_t i = 0; i < rtTrackCount; ++i)
        {
            if (rtTracks[i].id == trackId && rtTracks[i].player)
            {
                target = rtTracks[i].player.get();
                break;
            }
        }
        if (! target)
            return;

        std::size_t slot = previews.size();
        for (std::size_t i = 0; i < previews.size(); ++i)
        {
            if (! previews[i].used)
            {
                slot = i;
                break;
            }
        }
        if (slot == previews.size())
            return;

        const std::uint32_t handle = nextPreviewHandle++;
        if (nextPreviewHandle < 0x80000000u)
            nextPreviewHandle = 0x80000001u;
        target->previewNoteOn (art, handle, pitch, vel);
        previews[slot] = { true, trackId, art, handle, nullptr,
                           std::max<std::int64_t> (1, durationFrames),
                           0, false, true };
    }

    void startPreviewSound (std::shared_ptr<SoundSource>&& source, std::int64_t durationFrames) noexcept
    {
        if (! source)
            return;
        std::size_t slot = previews.size();
        for (std::size_t i = 0; i < previews.size(); ++i)
        {
            if (! previews[i].used)
            {
                slot = i;
                break;
            }
        }
        if (slot == previews.size())
        {
            retireSource (std::move (source));
            return;
        }
        previews[slot] = { false, 0, 0, 1, std::move (source),
                           std::max<std::int64_t> (1, durationFrames),
                           static_cast<std::int64_t> (std::llround (2.5 * audioSr)),
                           false, true };
    }

    void renderMetronome (std::int64_t startFrame, int frames, float* outL, float* outR) noexcept
    {
        if (! metronome || ! rtTimeMap || clickAccent.empty())
            return;

        const double sec0 = static_cast<double> (startFrame) / audioSr;
        const double sec1 = static_cast<double> (startFrame + frames) / audioSr;
        const double t0 = rtTimeMap->secondsToTick (sec0);
        const double t1 = rtTimeMap->secondsToTick (sec1);

        const Tick baseTick = std::max<Tick> (0, static_cast<Tick> (std::floor (t0)));
        const int bar = rtTimeMap->barAt (baseTick);
        const Tick bStart = rtTimeMap->barStart (bar);
        const Tick bLen = rtTimeMap->beatTicks (bar);
        const std::int64_t beatIndex = (baseTick - bStart) / std::max<Tick> (1, bLen);
        Tick candidate = bStart + beatIndex * bLen;
        while (candidate < static_cast<Tick> (std::ceil (t0)))
        {
            const int cb = rtTimeMap->barAt (candidate);
            candidate += rtTimeMap->beatTicks (cb);
        }

        bool triggered = false;
        while (static_cast<double> (candidate) < t1)
        {
            const std::int64_t beatFrame = std::llround (rtTimeMap->tickToSeconds (static_cast<double> (candidate)) * audioSr);
            if (beatFrame >= startFrame && beatFrame < startFrame + frames)
            {
                const int offset = static_cast<int> (beatFrame - startFrame);
                if (activeClickPos >= 0 && offset > 0)
                {
                    const auto& prevBuf = activeClickIsAccent ? clickAccent : clickRegular;
                    const std::size_t prevRem = prevBuf.size() - static_cast<std::size_t> (activeClickPos);
                    const int prevCopy = static_cast<int> (std::min<std::size_t> (static_cast<std::size_t> (offset), prevRem));
                    for (int i = 0; i < prevCopy; ++i)
                    {
                        const float s = prevBuf[static_cast<std::size_t> (activeClickPos + i)];
                        outL[i] += s;
                        outR[i] += s;
                    }
                }
                const auto bb = rtTimeMap->toBarBeat (candidate);
                const bool accent = (std::abs (bb.beat - 1.0) < 0.05);
                activeClickIsAccent = accent;
                const auto& buf = accent ? clickAccent : clickRegular;
                const int copy = std::min (frames - offset, static_cast<int> (buf.size()));
                for (int i = 0; i < copy; ++i)
                {
                    outL[offset + i] += buf[static_cast<std::size_t> (i)];
                    outR[offset + i] += buf[static_cast<std::size_t> (i)];
                }
                activeClickPos = copy < static_cast<int> (buf.size()) ? copy : -1;
                triggered = true;
                break;
            }
            const int cb = rtTimeMap->barAt (candidate);
            candidate += rtTimeMap->beatTicks (cb);
        }

        if (! triggered && activeClickPos >= 0)
        {
            const auto& buf = activeClickIsAccent ? clickAccent : clickRegular;
            const std::size_t rem = buf.size() - static_cast<std::size_t> (activeClickPos);
            const int copy = static_cast<int> (std::min<std::size_t> (static_cast<std::size_t> (frames), rem));
            for (int i = 0; i < copy; ++i)
            {
                const float s = buf[static_cast<std::size_t> (activeClickPos + i)];
                outL[i] += s;
                outR[i] += s;
            }
            activeClickPos += copy;
            if (static_cast<std::size_t> (activeClickPos) >= buf.size())
                activeClickPos = -1;
        }
    }

    void renderChunk (int n, float* outL, float* outR) noexcept
    {
        std::fill_n (mixL.data(), n, 0.0f);
        std::fill_n (mixR.data(), n, 0.0f);
        std::fill_n (revInL.data(), n, 0.0f);
        std::fill_n (revInR.data(), n, 0.0f);

        const float sc = smoothCoeff;
        bool anyRevSend = false;

        for (std::size_t ti = 0; ti < rtTrackCount; ++ti)
        {
            auto& rt = rtTracks[ti];
            if (! rt.player)
                continue;

            std::fill_n (dryL.data(), n, 0.0f);
            std::fill_n (dryR.data(), n, 0.0f);

            if (playing)
                rt.player->render (playFrame, dryL.data(), dryR.data(), n);
            else if (rt.player->active())
                rt.player->renderTail (dryL.data(), dryR.data(), n);

            float peakL = 0.0f;
            float peakR = 0.0f;
            const bool gainsStatic = (std::abs (rt.targetGainL - rt.curGainL) < 1e-6f)
                                     && (std::abs (rt.targetGainR - rt.curGainR) < 1e-6f)
                                     && (std::abs (rt.targetReverb - rt.curReverb) < 1e-6f);

            if (gainsStatic)
            {
                const float gL = rt.curGainL = rt.targetGainL;
                const float gR = rt.curGainR = rt.targetGainR;
                const float rv = rt.curReverb = rt.targetReverb;
                if (rv > 0.0f)
                    anyRevSend = true;

                for (int i = 0; i < n; ++i)
                {
                    const float l = dryL[static_cast<std::size_t> (i)] * gL;
                    const float r = dryR[static_cast<std::size_t> (i)] * gR;
                    mixL[static_cast<std::size_t> (i)] += l;
                    mixR[static_cast<std::size_t> (i)] += r;
                    if (rv > 0.0f)
                    {
                        revInL[static_cast<std::size_t> (i)] += l * rv;
                        revInR[static_cast<std::size_t> (i)] += r * rv;
                    }
                    peakL = std::max (peakL, std::abs (l));
                    peakR = std::max (peakR, std::abs (r));
                }
            }
            else
            {
                for (int i = 0; i < n; ++i)
                {
                    rt.curGainL += (rt.targetGainL - rt.curGainL) * sc;
                    rt.curGainR += (rt.targetGainR - rt.curGainR) * sc;
                    rt.curReverb += (rt.targetReverb - rt.curReverb) * sc;
                    if (rt.curReverb > 0.0f)
                        anyRevSend = true;
                    const float l = dryL[static_cast<std::size_t> (i)] * rt.curGainL;
                    const float r = dryR[static_cast<std::size_t> (i)] * rt.curGainR;
                    mixL[static_cast<std::size_t> (i)] += l;
                    mixR[static_cast<std::size_t> (i)] += r;
                    revInL[static_cast<std::size_t> (i)] += l * rt.curReverb;
                    revInR[static_cast<std::size_t> (i)] += r * rt.curReverb;
                    peakL = std::max (peakL, std::abs (l));
                    peakR = std::max (peakR, std::abs (r));
                }
            }

            if (rt.meter)
            {
                atomicMaxPeak (rt.meter->peakLeft, peakL);
                atomicMaxPeak (rt.meter->peakRight, peakR);
                rt.meter->sounding.store (rt.player->active() || peakL > 1e-4f || peakR > 1e-4f, std::memory_order_release);
            }
        }

        // Continue release tails of replaced or deleted tracks.
        for (auto& ret : retiring)
        {
            if (! ret.used || ! ret.player)
                continue;
            std::fill_n (dryL.data(), n, 0.0f);
            std::fill_n (dryR.data(), n, 0.0f);
            ret.player->renderTail (dryL.data(), dryR.data(), n);
            if (ret.reverb > 0.0f)
                anyRevSend = true;
            for (int i = 0; i < n; ++i)
            {
                const float l = dryL[static_cast<std::size_t> (i)] * ret.gainL;
                const float r = dryR[static_cast<std::size_t> (i)] * ret.gainR;
                mixL[static_cast<std::size_t> (i)] += l;
                mixR[static_cast<std::size_t> (i)] += r;
                if (ret.reverb > 0.0f)
                {
                    revInL[static_cast<std::size_t> (i)] += l * ret.reverb;
                    revInR[static_cast<std::size_t> (i)] += r * ret.reverb;
                }
            }
            ret.remainingFrames -= n;
            if (! ret.player->active() || ret.remainingFrames <= 0)
            {
                retirePlayer (std::move (ret.player));
                ret.used = false;
            }
        }

        // Advance active note/sound previews.
        for (auto& pv : previews)
        {
            if (! pv.used)
                continue;
            if (! pv.released)
            {
                pv.remainingFrames -= n;
                if (pv.remainingFrames <= 0)
                {
                    pv.released = true;
                    if (pv.isTrackNote)
                    {
                        for (std::size_t ti = 0; ti < rtTrackCount; ++ti)
                        {
                            if (rtTracks[ti].id == pv.trackId && rtTracks[ti].player)
                            {
                                rtTracks[ti].player->previewNoteOff (pv.art, pv.handle);
                                break;
                            }
                        }
                        pv.used = false;
                        continue;
                    }
                    else if (pv.source)
                    {
                        pv.source->noteOff (pv.handle);
                    }
                }
            }
            if (! pv.isTrackNote && pv.source)
            {
                std::fill_n (dryL.data(), n, 0.0f);
                std::fill_n (dryR.data(), n, 0.0f);
                pv.source->render (dryL.data(), dryR.data(), n);
                for (int i = 0; i < n; ++i)
                {
                    mixL[static_cast<std::size_t> (i)] += dryL[static_cast<std::size_t> (i)];
                    mixR[static_cast<std::size_t> (i)] += dryR[static_cast<std::size_t> (i)];
                }
                if (pv.released)
                {
                    pv.tailFrames -= n;
                    if (! pv.source->active() || pv.tailFrames <= 0)
                    {
                        retireSource (std::move (pv.source));
                        pv.used = false;
                    }
                }
            }
        }

        // Hall reverb (skipped only after prolonged silence when stopped).
        if (anyRevSend || reverbHasEnergy || playing)
        {
            std::fill_n (wetL.data(), n, 0.0f);
            std::fill_n (wetR.data(), n, 0.0f);
            reverb.render (revInL.data(), revInR.data(), wetL.data(), wetR.data(), n);
            float wetPeak = 0.0f;
            for (int i = 0; i < n; ++i)
            {
                mixL[static_cast<std::size_t> (i)] += wetL[static_cast<std::size_t> (i)];
                mixR[static_cast<std::size_t> (i)] += wetR[static_cast<std::size_t> (i)];
                wetPeak = std::max (wetPeak, std::max (std::abs (wetL[static_cast<std::size_t> (i)]),
                                                       std::abs (wetR[static_cast<std::size_t> (i)])));
            }
            if (anyRevSend || wetPeak > static_cast<float> (kReverbActiveFloor))
            {
                reverbHasEnergy = true;
                reverbSilentFrames = 0;
            }
            else
            {
                reverbSilentFrames += n;
                if (reverbSilentFrames >= static_cast<std::int64_t> (kReverbIdleSeconds * audioSr))
                {
                    reverbHasEnergy = false;
                    reverb.reset();
                }
            }
        }

        // Apply master gain and measure master peak.
        float mPeakL = 0.0f;
        float mPeakR = 0.0f;
        const bool masterStatic = std::abs (targetMasterGain - curMasterGain) < 1e-6f;
        if (masterStatic)
        {
            const float mg = curMasterGain = targetMasterGain;
            for (int i = 0; i < n; ++i)
            {
                const float l = mixL[static_cast<std::size_t> (i)] * mg;
                const float r = mixR[static_cast<std::size_t> (i)] * mg;
                outL[i] = l;
                if (outR)
                    outR[i] = r;
                mPeakL = std::max (mPeakL, std::abs (l));
                mPeakR = std::max (mPeakR, std::abs (r));
            }
        }
        else
        {
            for (int i = 0; i < n; ++i)
            {
                curMasterGain += (targetMasterGain - curMasterGain) * sc;
                const float l = mixL[static_cast<std::size_t> (i)] * curMasterGain;
                const float r = mixR[static_cast<std::size_t> (i)] * curMasterGain;
                outL[i] = l;
                if (outR)
                    outR[i] = r;
                mPeakL = std::max (mPeakL, std::abs (l));
                mPeakR = std::max (mPeakR, std::abs (r));
            }
        }

        if (playing)
            renderMetronome (playFrame, n, outL, outR ? outR : outL);

        atomicMaxPeak (masterMeter->peakLeft, mPeakL);
        atomicMaxPeak (masterMeter->peakRight, mPeakR);
        masterMeter->sounding.store (mPeakL > 1e-4f || mPeakR > 1e-4f, std::memory_order_release);

        if (playing)
        {
            playFrame += n;
            if (! loopEnabled)
            {
                const std::int64_t stopFrame = songEndFrame + static_cast<std::int64_t> (std::llround (kAutoStopTailSec * audioSr));
                if (playFrame >= stopFrame)
                {
                    playing = false;
                    rtPlaying.store (false, std::memory_order_release);
                    for (std::size_t i = 0; i < rtTrackCount; ++i)
                        if (rtTracks[i].player)
                            rtTracks[i].player->stopNotes();
                    autoStoppedFlag.store (true, std::memory_order_release);
                }
            }
        }
    }
};

Engine::Engine (const SoundBank& bank)
    : impl_ (std::make_unique<Impl> (bank, *this))
{
}

Engine::~Engine()
{
    devices_.removeAudioCallback (this);
    devices_.closeAudioDevice();
    impl_.reset();
}

juce::String Engine::openDefaultDevice()
{
    const auto err = devices_.initialiseWithDefaultDevices (0, 2);
    if (err.isNotEmpty())
        return err;
    devices_.addAudioCallback (this);
    return {};
}

void Engine::setProject (ProjectPtr project)
{
    if (! project)
        return;
    {
        std::lock_guard lock (impl_->metaMutex);
        impl_->requestedProject = std::move (project);
        impl_->latestTimeMap = std::make_shared<TimeMap> (*impl_->requestedProject);
        ++impl_->latestGen;
        impl_->loadingFlag.store (true, std::memory_order_release);
    }
    impl_->workerCv.notify_one();
}

bool Engine::loading() const
{
    return impl_->loadingFlag.load (std::memory_order_acquire);
}

std::vector<std::pair<Id, std::string>> Engine::warnings() const
{
    std::lock_guard lock (impl_->metaMutex);
    return impl_->warningsList;
}

void Engine::play()
{
    EngineCommand cmd;
    cmd.kind = CmdKind::Play;
    impl_->sendCommand (std::move (cmd));
}

void Engine::stop()
{
    EngineCommand cmd;
    cmd.kind = CmdKind::Stop;
    impl_->sendCommand (std::move (cmd));
}

bool Engine::playing() const
{
    return impl_->rtPlaying.load (std::memory_order_acquire);
}

void Engine::seek (Tick tick)
{
    std::int64_t frame = 0;
    {
        std::lock_guard lock (impl_->metaMutex);
        const double sr = impl_->rtSampleRate.load (std::memory_order_acquire);
        frame = std::max<std::int64_t> (0, std::llround (impl_->latestTimeMap->tickToSeconds (static_cast<double> (std::max<Tick> (0, tick))) * sr));
    }
    impl_->rtFrame.store (frame, std::memory_order_release);
    EngineCommand cmd;
    cmd.kind = CmdKind::Seek;
    cmd.a = frame;
    impl_->sendCommand (std::move (cmd));
}

double Engine::positionTicks() const
{
    const bool isPlaying = impl_->rtPlaying.load (std::memory_order_acquire);
    const std::int64_t frame = impl_->rtFrame.load (std::memory_order_acquire);
    const double sr = std::max (1.0, impl_->rtSampleRate.load (std::memory_order_acquire));
    double sec = static_cast<double> (frame) / sr;
    if (isPlaying)
    {
        const double cbTime = impl_->rtCallbackTimeSec.load (std::memory_order_acquire);
        const double now = juce::Time::getMillisecondCounterHiRes() * 0.001;
        const double elapsed = std::clamp (now - cbTime, 0.0, 0.05);
        sec += elapsed;
        if (impl_->rtLoopEnabled.load (std::memory_order_acquire))
        {
            const double ls = static_cast<double> (impl_->rtLoopStartFrame.load (std::memory_order_acquire)) / sr;
            const double le = static_cast<double> (impl_->rtLoopEndFrame.load (std::memory_order_acquire)) / sr;
            if (le > ls && sec >= le)
                sec = ls + std::fmod (sec - ls, le - ls);
        }
    }

    std::lock_guard lock (impl_->metaMutex);
    return impl_->latestTimeMap->secondsToTick (std::max (0.0, sec));
}

void Engine::setLoop (std::optional<std::pair<Tick, Tick>> loop)
{
    EngineCommand cmd;
    cmd.kind = CmdKind::SetLoop;
    {
        std::lock_guard lock (impl_->metaMutex);
        impl_->loopTicks = loop;
        if (loop.has_value() && loop->second > loop->first)
        {
            const double sr = impl_->rtSampleRate.load (std::memory_order_acquire);
            cmd.flag = true;
            cmd.a = std::max<std::int64_t> (0, std::llround (impl_->latestTimeMap->tickToSeconds (static_cast<double> (loop->first)) * sr));
            cmd.b = std::max<std::int64_t> (cmd.a, std::llround (impl_->latestTimeMap->tickToSeconds (static_cast<double> (loop->second)) * sr));
        }
    }
    impl_->sendCommand (std::move (cmd));
}

std::optional<std::pair<Tick, Tick>> Engine::loop() const
{
    std::lock_guard lock (impl_->metaMutex);
    return impl_->loopTicks;
}

void Engine::setMetronome (bool on)
{
    {
        std::lock_guard lock (impl_->metaMutex);
        impl_->metronomeEnabled = on;
    }
    EngineCommand cmd;
    cmd.kind = CmdKind::SetMetronome;
    cmd.flag = on;
    impl_->sendCommand (std::move (cmd));
}

bool Engine::metronome() const
{
    std::lock_guard lock (impl_->metaMutex);
    return impl_->metronomeEnabled;
}

void Engine::previewNote (Id track, int art, int pitch, int velocity, double seconds)
{
    const double sr = std::max (1.0, impl_->rtSampleRate.load (std::memory_order_acquire));
    EngineCommand cmd;
    cmd.kind = CmdKind::PreviewNote;
    cmd.trackId = track;
    cmd.art = art;
    cmd.pitch = std::clamp (pitch, 0, 127);
    cmd.velocity = std::clamp (velocity, 1, 127);
    cmd.a = std::max<std::int64_t> (1, std::llround (std::max (0.01, seconds) * sr));
    impl_->sendCommand (std::move (cmd));
}

void Engine::previewSound (const SoundRef& ref, int pitch, int velocity, double seconds)
{
    {
        std::lock_guard lock (impl_->metaMutex);
        impl_->previewRequests.push_back ({ ref, pitch, velocity, seconds });
    }
    impl_->workerCv.notify_one();
}

Playback::Levels Engine::readLevels (Id track)
{
    std::shared_ptr<Meter> m;
    {
        std::lock_guard lock (impl_->metaMutex);
        if (auto it = impl_->meterMap.find (track); it != impl_->meterMap.end())
            m = it->second;
    }
    if (! m)
        return {};
    return {
        m->peakLeft.exchange (0.0f, std::memory_order_acq_rel),
        m->peakRight.exchange (0.0f, std::memory_order_acq_rel),
        m->sounding.load (std::memory_order_acquire)
    };
}

Playback::Levels Engine::readMaster()
{
    const auto& m = impl_->masterMeter;
    return {
        m->peakLeft.exchange (0.0f, std::memory_order_acq_rel),
        m->peakRight.exchange (0.0f, std::memory_order_acq_rel),
        m->sounding.load (std::memory_order_acquire)
    };
}

double Engine::cpuLoad() const
{
    return impl_->cpuLoadAvg.load (std::memory_order_acquire);
}

void Engine::audioDeviceIOCallbackWithContext (const float* const* /*inputChannelData*/, int /*numInputChannels*/,
                                               float* const* outputChannelData, int numOutputChannels, int numSamples,
                                               const juce::AudioIODeviceCallbackContext& /*context*/)
{
    const auto tStart = std::chrono::steady_clock::now();
    juce::ScopedNoDenormals noDenormals;

    if (! outputChannelData || numOutputChannels <= 0 || numSamples <= 0)
        return;

    impl_->rtCallbackTimeSec.store (juce::Time::getMillisecondCounterHiRes() * 0.001, std::memory_order_release);

    if (LiveSnapshot* snap = impl_->pendingSnap.exchange (nullptr, std::memory_order_acq_rel))
        impl_->applySnapshot (snap);
    impl_->processCommands();

    impl_->rtFrame.store (impl_->playFrame, std::memory_order_release);

    float* baseL = outputChannelData[0];
    float* baseR = numOutputChannels >= 2 ? outputChannelData[1] : nullptr;
    for (int ch = 2; ch < numOutputChannels; ++ch)
        if (outputChannelData[ch])
            std::fill_n (outputChannelData[ch], numSamples, 0.0f);

    int offset = 0;
    while (offset < numSamples)
    {
        int chunk = std::min (numSamples - offset, impl_->scratchCap);
        if (impl_->playing && impl_->loopEnabled && impl_->loopEndFrame > impl_->loopStartFrame)
        {
            if (impl_->playFrame >= impl_->loopEndFrame)
            {
                for (std::size_t i = 0; i < impl_->rtTrackCount; ++i)
                    if (impl_->rtTracks[i].player)
                        impl_->rtTracks[i].player->wrapToLoop (impl_->loopStartFrame);
                impl_->playFrame = impl_->loopStartFrame;
            }
            const std::int64_t untilEnd = impl_->loopEndFrame - impl_->playFrame;
            chunk = static_cast<int> (std::min<std::int64_t> (chunk, untilEnd));
        }

        float* outL = baseL ? baseL + offset : nullptr;
        float* outR = baseR ? baseR + offset : nullptr;
        if (outL)
            impl_->renderChunk (chunk, outL, outR);
        else if (outR)
            std::fill_n (outR, chunk, 0.0f);

        offset += chunk;

        if (impl_->playing && impl_->loopEnabled && impl_->loopEndFrame > impl_->loopStartFrame
            && impl_->playFrame >= impl_->loopEndFrame)
        {
            for (std::size_t i = 0; i < impl_->rtTrackCount; ++i)
                if (impl_->rtTracks[i].player)
                    impl_->rtTracks[i].player->wrapToLoop (impl_->loopStartFrame);
            impl_->playFrame = impl_->loopStartFrame;
        }
    }

    const auto tEnd = std::chrono::steady_clock::now();
    const double elapsedSec = std::chrono::duration<double> (tEnd - tStart).count();
    const double budgetSec = static_cast<double> (numSamples) / std::max (1.0, impl_->audioSr);
    const double inst = std::clamp (elapsedSec / budgetSec, 0.0, 1.0);
    const double prev = impl_->cpuLoadAvg.load (std::memory_order_relaxed);
    impl_->cpuLoadAvg.store (prev * 0.9 + inst * 0.1, std::memory_order_release);
}

void Engine::audioDeviceAboutToStart (juce::AudioIODevice* device)
{
    const double sr = device ? device->getCurrentSampleRate() : 48000.0;
    const int bufSize = device ? device->getCurrentBufferSizeSamples() : 512;
    impl_->prepareAudioBuffers (sr, bufSize);

    bool needRebuild = false;
    {
        std::lock_guard lock (impl_->metaMutex);
        if (std::abs (impl_->requestedSampleRate - sr) > 1e-3 || bufSize > impl_->requestedMaxBlock)
        {
            impl_->requestedSampleRate = sr;
            impl_->requestedMaxBlock = std::max (bufSize, 512);
            if (impl_->requestedProject)
            {
                ++impl_->latestGen;
                impl_->loadingFlag.store (true, std::memory_order_release);
                needRebuild = true;
            }
        }
    }
    if (needRebuild)
        impl_->workerCv.notify_one();
}

void Engine::audioDeviceStopped()
{
    impl_->rtPlaying.store (false, std::memory_order_release);
    impl_->playing = false;
}

} // namespace bl
