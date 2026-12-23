#include "Session.h"

#include <algorithm>
#include <chrono>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace bl
{

namespace
{

constexpr std::size_t kMaxUndoSteps = 500;

std::int64_t nowUnix()
{
    const auto now = std::chrono::system_clock::now();
    return std::chrono::duration_cast<std::chrono::seconds> (now.time_since_epoch()).count();
}

bool sameMeta (const Project& a, const Project& b)
{
    return a.title == b.title && a.subtitle == b.subtitle && a.composer == b.composer && a.arranger == b.arranger
        && a.ppq == b.ppq && a.tempos == b.tempos && a.timeSigs == b.timeSigs && a.keySigs == b.keySigs
        && a.markers == b.markers && a.masterGainDb == b.masterGainDb;
}

bool sameTrack (const TrackPtr& a, const TrackPtr& b)
{
    return a == b || (a && b && *a == *b);
}

std::vector<Id> commonOrder (const Project& p, const std::unordered_set<Id>& allowed)
{
    std::vector<Id> out;
    out.reserve (p.tracks.size());
    for (const auto& t : p.tracks)
        if (allowed.contains (t->id))
            out.push_back (t->id);
    return out;
}

std::unordered_set<Id> trackIdSet (const Project& p)
{
    std::unordered_set<Id> out;
    out.reserve (p.tracks.size());
    for (const auto& t : p.tracks)
        out.insert (t->id);
    return out;
}

bool relativeOrderChanged (const Project& base, const Project& side)
{
    const auto baseIds = trackIdSet (base);
    const auto sideIds = trackIdSet (side);
    std::unordered_set<Id> common;
    for (Id id : baseIds)
        if (sideIds.contains (id))
            common.insert (id);
    return commonOrder (base, common) != commonOrder (side, common);
}

void collectTrackIds (const Track& t, std::unordered_set<Id>& used)
{
    used.insert (t.id);
    for (const auto& n : t.notes)
        used.insert (n.id);
}

void collectMetaIds (const Project& p, std::unordered_set<Id>& used)
{
    for (const auto& m : p.markers)
        if (m.id != 0)
            used.insert (m.id);
}

bool noteOrder (const Note& a, const Note& b)
{
    if (a.start != b.start) return a.start < b.start;
    if (a.pitch != b.pitch) return a.pitch < b.pitch;
    return a.id < b.id;
}

struct MergeAnalysis
{
    bool mainUnit0Changed = false;
    bool draftUnit0Changed = false;
    bool unit0Conflict = false;
    std::vector<TrackConflict> conflicts;
};

MergeAnalysis analyzeDraft (const Project& base, const Project& main, const Project& draft)
{
    MergeAnalysis out;
    const bool mainMetaChanged = ! sameMeta (base, main);
    const bool draftMetaChanged = ! sameMeta (base, draft);
    const bool mainOrderChanged = relativeOrderChanged (base, main);
    const bool draftOrderChanged = relativeOrderChanged (base, draft);
    out.mainUnit0Changed = mainMetaChanged || mainOrderChanged;
    out.draftUnit0Changed = draftMetaChanged || draftOrderChanged;

    if (out.mainUnit0Changed && out.draftUnit0Changed)
    {
        const auto mainIds = trackIdSet (main);
        const auto draftIds = trackIdSet (draft);
        const auto baseIds = trackIdSet (base);
        std::unordered_set<Id> commonAll;
        for (Id id : baseIds)
            if (mainIds.contains (id) && draftIds.contains (id))
                commonAll.insert (id);
        const bool sameResult = sameMeta (main, draft)
            && commonOrder (main, commonAll) == commonOrder (draft, commonAll);
        if (! sameResult)
        {
            out.unit0Conflict = true;
            out.conflicts.push_back ({ 0, "曲目信息与轨道顺序", "主文档与草稿同时修改了曲目级数据" });
        }
    }

    for (const auto& bPtr : base.tracks)
    {
        const Id id = bPtr->id;
        const auto mPtr = main.findTrack (id);
        const auto dPtr = draft.findTrack (id);

        if (mPtr && dPtr)
        {
            const bool mSame = sameTrack (bPtr, mPtr);
            const bool dSame = sameTrack (bPtr, dPtr);
            if (! mSame && ! dSame && ! sameTrack (mPtr, dPtr))
                out.conflicts.push_back ({ id, mPtr->name, "主文档与草稿同时修改了该轨道" });
        }
        else if (! mPtr && dPtr)
        {
            if (! sameTrack (bPtr, dPtr))
                out.conflicts.push_back ({ id, dPtr->name, "主文档删除了该轨道，草稿修改了该轨道" });
        }
        else if (mPtr && ! dPtr)
        {
            if (! sameTrack (bPtr, mPtr))
                out.conflicts.push_back ({ id, mPtr->name, "主文档修改了该轨道，草稿删除了该轨道" });
        }
    }

    return out;
}

std::vector<Id> allTrackIds (const Project& p)
{
    std::vector<Id> out;
    out.reserve (p.tracks.size());
    for (const auto& t : p.tracks)
        out.push_back (t->id);
    return out;
}

} // namespace

std::vector<Id> changedTracks (const Project& before, const Project& after)
{
    std::unordered_map<Id, TrackPtr> beforeMap;
    beforeMap.reserve (before.tracks.size());
    for (const auto& t : before.tracks)
        beforeMap.emplace (t->id, t);

    std::vector<Id> out;
    std::unordered_set<Id> seen;
    for (const auto& t : after.tracks)
    {
        seen.insert (t->id);
        const auto it = beforeMap.find (t->id);
        if (it == beforeMap.end() || ! sameTrack (it->second, t))
            out.push_back (t->id);
    }
    for (const auto& t : before.tracks)
        if (! seen.contains (t->id))
            out.push_back (t->id);

    std::sort (out.begin(), out.end());
    return out;
}

Session::Session()
    : head_ (std::make_shared<Project>())
    , saved_ (head_)
{
    history_.push_back ({ revision_, "初始工程", Actor::user(), nowUnix(), {}, head_, {} });
}

bool Session::dirty() const
{
    return saved_ == nullptr || (head_ != saved_ && ! sameContent (*head_, *saved_));
}

void Session::markSaved()
{
    saved_ = head_;
}

void Session::replace (ProjectPtr project, std::string label)
{
    head_ = project ? std::move (project) : std::make_shared<Project>();
    saved_ = head_;
    ++revision_;
    history_.clear();
    history_.push_back ({ revision_, std::move (label), Actor::user(), nowUnix(), allTrackIds (*head_), head_, {} });
    index_ = 0;
    lastMergeKey_.clear();
    draft_.reset();
    notify ({ Change::What::Replaced, revision_, Actor::user(), allTrackIds (*head_) });
}

Session::EditResult Session::edit (const std::string& label, const Actor& actor, const EditFn& fn,
                                   std::optional<std::uint64_t> baseRevision, const std::string& mergeKey)
{
    const bool toDraft = actor.kind == Actor::Kind::Agent && mode_ == AgentMode::Draft;
    const std::uint64_t currentRev = revisionFor (actor);
    if (baseRevision.has_value() && *baseRevision != currentRev)
        throw EditError ("文档自 revision " + std::to_string (*baseRevision) + " 起已变化（当前 revision 为 "
                         + std::to_string (currentRev) + "），请重新读取后再编辑");

    ProjectPtr base = toDraft ? (draft_ ? draft_->steps.back().after : head_) : head_;
    ProjectEditor editor (base);
    fn (editor);
    ProjectPtr next = editor.finish();

    if (next == base)
        return { currentRev, false, toDraft, {} };

    if (toDraft)
    {
        if (! draft_)
            draft_ = Draft { head_, {}, revision_, actor.name };
        ++draft_->revision;
        const auto tracks = changedTracks (*base, *next);
        draft_->steps.push_back ({ draft_->revision, label, actor, nowUnix(), tracks, next, {} });
        const std::uint64_t rev = draft_->revision;
        notify ({ Change::What::Drafts, rev, actor, tracks });
        return { rev, true, true, tracks };
    }

    const auto tracks = changedTracks (*head_, *next);
    commit (std::move (next), label, actor, mergeKey);
    return { revision_, true, false, tracks };
}

ProjectPtr Session::preview (const Actor& actor, const EditFn& fn) const
{
    ProjectEditor editor (projectFor (actor));
    fn (editor);
    return editor.finish();
}

void Session::commit (ProjectPtr next, const std::string& label, const Actor& actor, const std::string& mergeKey)
{
    const bool canMerge = actor.kind == Actor::Kind::User
        && ! mergeKey.empty()
        && mergeKey == lastMergeKey_
        && index_ > 0
        && index_ + 1 == history_.size()
        && history_[index_].actor.kind == Actor::Kind::User
        && history_[index_].checkpoint.empty();

    if (canMerge)
    {
        ++revision_;
        head_ = std::move (next);
        const auto tracks = changedTracks (*history_[index_ - 1].after, *head_);
        auto& entry = history_[index_];
        entry.revision = revision_;
        entry.label = label;
        entry.unixTime = nowUnix();
        entry.tracks = tracks;
        entry.after = head_;
        notify ({ Change::What::Document, revision_, actor, tracks });
        return;
    }

    if (index_ + 1 < history_.size())
        history_.erase (history_.begin() + static_cast<std::ptrdiff_t> (index_ + 1), history_.end());

    const auto prev = head_;
    ++revision_;
    head_ = std::move (next);
    const auto tracks = changedTracks (*prev, *head_);
    history_.push_back ({ revision_, label, actor, nowUnix(), tracks, head_, {} });

    if (history_.size() > kMaxUndoSteps + 1)
        history_.erase (history_.begin());

    index_ = history_.size() - 1;
    lastMergeKey_ = actor.kind == Actor::Kind::User ? mergeKey : std::string {};
    notify ({ Change::What::Document, revision_, actor, tracks });
}

bool Session::canUndo() const
{
    return index_ > 0;
}

bool Session::canRedo() const
{
    return index_ + 1 < history_.size();
}

bool Session::undo()
{
    if (! canUndo())
        return false;
    const auto prev = head_;
    --index_;
    head_ = history_[index_].after;
    ++revision_;
    lastMergeKey_.clear();
    const auto tracks = changedTracks (*prev, *head_);
    notify ({ Change::What::Document, revision_, Actor::user(), tracks });
    return true;
}

bool Session::redo()
{
    if (! canRedo())
        return false;
    const auto prev = head_;
    ++index_;
    head_ = history_[index_].after;
    ++revision_;
    lastMergeKey_.clear();
    const auto tracks = changedTracks (*prev, *head_);
    notify ({ Change::What::Document, revision_, Actor::user(), tracks });
    return true;
}

void Session::checkpoint (const std::string& name)
{
    if (name.empty())
        throw EditError ("检查点名称不能为空");
    history_[index_].checkpoint = name;
    lastMergeKey_.clear();
}

bool Session::restore (std::size_t historyIndex, const Actor& actor)
{
    if (historyIndex >= history_.size())
        return false;
    const auto& targetEntry = history_[historyIndex];
    if (targetEntry.after == head_ || sameContent (*targetEntry.after, *head_))
        return false;

    const std::string label = targetEntry.checkpoint.empty()
        ? ("恢复历史：" + targetEntry.label)
        : ("恢复检查点：" + targetEntry.checkpoint);
    commit (targetEntry.after, label, actor, {});
    return true;
}

void Session::setAgentMode (AgentMode mode)
{
    if (mode_ == mode)
        return;
    mode_ = mode;
    notify ({ Change::What::Settings, revision_, Actor::user(), {} });
}

ProjectPtr Session::draftProject() const
{
    return draft_ ? draft_->steps.back().after : nullptr;
}

std::uint64_t Session::draftRevision() const
{
    return draft_ ? draft_->revision : 0;
}

std::vector<std::string> Session::draftSteps() const
{
    std::vector<std::string> out;
    if (! draft_)
        return out;
    out.reserve (draft_->steps.size());
    for (const auto& s : draft_->steps)
        out.push_back (s.label);
    return out;
}

std::vector<Id> Session::draftTracks() const
{
    if (! draft_)
        return {};
    return changedTracks (*draft_->base, *draft_->steps.back().after);
}

ProjectPtr Session::projectFor (const Actor& actor) const
{
    if (actor.kind == Actor::Kind::Agent && mode_ == AgentMode::Draft && draft_)
        return draft_->steps.back().after;
    return head_;
}

std::uint64_t Session::revisionFor (const Actor& actor) const
{
    if (actor.kind == Actor::Kind::Agent && mode_ == AgentMode::Draft && draft_)
        return draft_->revision;
    return revision_;
}

std::vector<TrackConflict> Session::draftConflicts() const
{
    if (! draft_)
        return {};
    return analyzeDraft (*draft_->base, *head_, *draft_->steps.back().after).conflicts;
}

void Session::acceptDraft (const std::vector<Id>& takeDraft, const std::vector<Id>& takeMain)
{
    if (! draft_)
        throw EditError ("当前没有可采用的草稿");

    std::set<Id> pickDraft (takeDraft.begin(), takeDraft.end());
    std::set<Id> pickMain (takeMain.begin(), takeMain.end());
    for (Id id : pickDraft)
        if (pickMain.contains (id))
            throw EditError ("冲突单元 id=" + std::to_string (id) + " 同时出现在 take_draft 和 take_main 中");

    const Project& base = *draft_->base;
    const Project& main = *head_;
    const Project& draft = *draft_->steps.back().after;
    const auto analysis = analyzeDraft (base, main, draft);

    std::vector<std::string> unresolved;
    for (const auto& c : analysis.conflicts)
        if (! pickDraft.contains (c.track) && ! pickMain.contains (c.track))
            unresolved.push_back ("id=" + std::to_string (c.track) + "（" + c.name + "：" + c.reason + "）");
    if (! unresolved.empty())
    {
        std::string msg = "草稿存在未解决的冲突，请在 take_draft 或 take_main 中指定每个单元：";
        for (std::size_t i = 0; i < unresolved.size(); ++i)
        {
            if (i > 0) msg += "；";
            msg += unresolved[i];
        }
        throw EditError (msg);
    }

    const bool useDraftUnit0 = analysis.unit0Conflict
        ? pickDraft.contains (0)
        : (analysis.draftUnit0Changed && ! analysis.mainUnit0Changed);

    auto merged = std::make_shared<Project>();
    const Project& metaSrc = useDraftUnit0 ? draft : main;
    merged->title = metaSrc.title;
    merged->subtitle = metaSrc.subtitle;
    merged->composer = metaSrc.composer;
    merged->arranger = metaSrc.arranger;
    merged->ppq = metaSrc.ppq;
    merged->tempos = metaSrc.tempos;
    merged->timeSigs = metaSrc.timeSigs;
    merged->keySigs = metaSrc.keySigs;
    merged->markers = metaSrc.markers;
    merged->masterGainDb = metaSrc.masterGainDb;
    Id nextId = std::max (main.nextId, draft.nextId);

    const auto baseIds = trackIdSet (base);
    std::unordered_map<Id, TrackPtr> chosenBase;
    std::unordered_set<Id> fromDraftIds;

    // Resolve tracks that existed in base.
    for (const auto& bPtr : base.tracks)
    {
        const Id id = bPtr->id;
        const auto mPtr = main.findTrack (id);
        const auto dPtr = draft.findTrack (id);

        if (mPtr && dPtr)
        {
            const bool mSame = sameTrack (bPtr, mPtr);
            const bool dSame = sameTrack (bPtr, dPtr);
            if (mSame && dSame)
                chosenBase[id] = mPtr;
            else if (mSame && ! dSame)
            {
                chosenBase[id] = dPtr;
                fromDraftIds.insert (id);
            }
            else if (! mSame && dSame)
                chosenBase[id] = mPtr;
            else if (sameTrack (mPtr, dPtr))
                chosenBase[id] = mPtr;
            else if (pickDraft.contains (id))
            {
                chosenBase[id] = dPtr;
                fromDraftIds.insert (id);
            }
            else
                chosenBase[id] = mPtr;
        }
        else if (! mPtr && dPtr)
        {
            if (! sameTrack (bPtr, dPtr) && pickDraft.contains (id))
            {
                chosenBase[id] = dPtr;
                fromDraftIds.insert (id);
            }
        }
        else if (mPtr && ! dPtr)
        {
            if (! sameTrack (bPtr, mPtr) && ! pickDraft.contains (id))
                chosenBase[id] = mPtr;
        }
    }

    // Reserve IDs from metadata and retained main tracks so newly added draft items never collide.
    std::unordered_set<Id> usedIds;
    collectMetaIds (*merged, usedIds);
    for (const auto& [id, ptr] : chosenBase)
        if (! fromDraftIds.contains (id))
            collectTrackIds (*ptr, usedIds);
    for (const auto& t : main.tracks)
        if (! baseIds.contains (t->id))
            collectTrackIds (*t, usedIds);

    auto remapDraftTrack = [&] (const TrackPtr& src, bool isNewTrack) -> TrackPtr
    {
        std::shared_ptr<Track> copy;
        auto ensureCopy = [&]() -> Track&
        {
            if (! copy)
                copy = std::make_shared<Track> (*src);
            return *copy;
        };

        if (isNewTrack && (src->id == 0 || usedIds.contains (src->id)))
            ensureCopy().id = nextId++;
        usedIds.insert (copy ? copy->id : src->id);

        bool notesChanged = false;
        for (std::size_t i = 0; i < src->notes.size(); ++i)
        {
            const Id nid = src->notes[i].id;
            if (nid == 0 || usedIds.contains (nid))
            {
                Track& dst = ensureCopy();
                dst.notes[i].id = nextId++;
                usedIds.insert (dst.notes[i].id);
                notesChanged = true;
            }
            else
            {
                usedIds.insert (nid);
            }
        }
        if (notesChanged && copy)
            std::sort (copy->notes.begin(), copy->notes.end(), noteOrder);

        return copy ? TrackPtr (copy) : src;
    };

    // Place tracks following the chosen unit-0 order, then append tracks added only on the other side.
    std::unordered_set<Id> placedBase;
    const Project& orderSrc = useDraftUnit0 ? draft : main;
    for (const auto& t : orderSrc.tracks)
    {
        if (baseIds.contains (t->id))
        {
            if (const auto it = chosenBase.find (t->id); it != chosenBase.end() && placedBase.insert (t->id).second)
                merged->tracks.push_back (fromDraftIds.contains (t->id) ? remapDraftTrack (it->second, false) : it->second);
        }
        else if (useDraftUnit0)
        {
            merged->tracks.push_back (remapDraftTrack (t, true));
        }
        else
        {
            merged->tracks.push_back (t);
        }
    }

    for (const auto& [id, ptr] : chosenBase)
    {
        if (! placedBase.contains (id))
            merged->tracks.push_back (fromDraftIds.contains (id) ? remapDraftTrack (ptr, false) : ptr);
    }

    if (useDraftUnit0)
    {
        for (const auto& t : main.tracks)
            if (! baseIds.contains (t->id))
                merged->tracks.push_back (t);
    }
    else
    {
        for (const auto& t : draft.tracks)
            if (! baseIds.contains (t->id))
                merged->tracks.push_back (remapDraftTrack (t, true));
    }

    // If metadata was replaced from draft, make sure no marker id collides with track/note ids.
    if (useDraftUnit0)
    {
        std::unordered_set<Id> nonMarkerIds;
        for (const auto& t : merged->tracks)
            collectTrackIds (*t, nonMarkerIds);
        for (auto& m : merged->markers)
        {
            if (m.id == 0 || nonMarkerIds.contains (m.id))
                m.id = nextId++;
            nonMarkerIds.insert (m.id);
        }
    }

    merged->nextId = nextId;

    const std::size_t stepCount = draft_->steps.size();
    const std::string label = stepCount == 1
        ? ("采用草稿：" + draft_->steps.front().label)
        : ("采用草稿（" + std::to_string (stepCount) + " 步）");

    draft_.reset();
    if (! sameContent (*merged, *head_))
        commit (std::move (merged), label, Actor::user(), {});
    notify ({ Change::What::Drafts, revision_, Actor::user(), {} });
}

void Session::discardDraft()
{
    if (! draft_)
        return;
    draft_.reset();
    notify ({ Change::What::Drafts, revision_, Actor::user(), {} });
}

bool Session::undoDraft()
{
    if (! draft_)
        return false;
    draft_->steps.pop_back();
    if (draft_->steps.empty())
    {
        draft_.reset();
        notify ({ Change::What::Drafts, revision_, Actor::user(), {} });
        return true;
    }
    ++draft_->revision;
    const auto tracks = draftTracks();
    notify ({ Change::What::Drafts, draft_->revision, Actor::user(), tracks });
    return true;
}

int Session::addListener (Listener listener)
{
    const int token = nextToken_++;
    listeners_.emplace_back (token, std::move (listener));
    return token;
}

void Session::removeListener (int token)
{
    std::erase_if (listeners_, [token] (const auto& pair) { return pair.first == token; });
}

void Session::notify (const Change& change)
{
    const auto snapshot = listeners_;
    for (const auto& [token, fn] : snapshot)
    {
        // Skip listeners removed by an earlier callback in the same notification pass.
        const bool stillAlive = std::any_of (listeners_.begin(), listeners_.end(),
                                             [token] (const auto& pair) { return pair.first == token; });
        if (stillAlive && fn)
            fn (change);
    }
}

} // namespace bl
