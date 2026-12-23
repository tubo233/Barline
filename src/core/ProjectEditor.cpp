#include "ProjectEditor.h"

#include <algorithm>
#include <cmath>

namespace bl
{

namespace
{

bool noteOrder (const Note& a, const Note& b)
{
    if (a.start != b.start) return a.start < b.start;
    if (a.pitch != b.pitch) return a.pitch < b.pitch;
    return a.id < b.id;
}

bool sameMeta (const Project& a, const Project& b)
{
    return a.title == b.title && a.subtitle == b.subtitle && a.composer == b.composer && a.arranger == b.arranger
        && a.ppq == b.ppq && a.tempos == b.tempos && a.timeSigs == b.timeSigs && a.keySigs == b.keySigs
        && a.markers == b.markers && a.masterGainDb == b.masterGainDb;
}

void validateNote (const Note& n, std::size_t artCount)
{
    if (n.start < 0)
        throw EditError ("音符起点无效：" + std::to_string (n.start) + "（必须 >= 0）");
    if (n.dur <= 0)
        throw EditError ("音符时值无效：" + std::to_string (n.dur) + "（必须 > 0）");
    if (n.pitch > 127)
        throw EditError ("音高无效：" + std::to_string (n.pitch) + "（可接受范围 0..127）");
    if (n.vel < 1 || n.vel > 127)
        throw EditError ("力度无效：" + std::to_string (n.vel) + "（可接受范围 1..127）");
    if (n.offVel > 127)
        throw EditError ("离键力度无效：" + std::to_string (n.offVel) + "（可接受范围 0..127）");
    if (n.art >= artCount)
        throw EditError ("技法索引无效：" + std::to_string (n.art) + "（可接受范围 0.."
                         + std::to_string (artCount - 1) + "）");
}

void validateControl (const ControlEvent& c, std::size_t artCount)
{
    if (c.tick < 0)
        throw EditError ("控制事件位置无效：" + std::to_string (c.tick) + "（必须 >= 0）");
    if (c.kind < 0 || c.kind > ControlEvent::kPressure)
        throw EditError ("控制事件类型无效：" + std::to_string (c.kind) + "（可接受范围 0..129）");
    if (c.kind == ControlEvent::kPitchBend)
    {
        if (c.value < -8192 || c.value > 8191)
            throw EditError ("弯音值无效：" + std::to_string (c.value) + "（可接受范围 -8192..8191）");
    }
    else if (c.value < 0 || c.value > 127)
    {
        throw EditError ("控制事件值无效：" + std::to_string (c.value) + "（可接受范围 0..127）");
    }
    if (c.art >= artCount)
        throw EditError ("控制事件技法索引无效：" + std::to_string (c.art) + "（可接受范围 0.."
                         + std::to_string (artCount - 1) + "）");
}

void normalizeAndValidateMeta (Project& p)
{
    if (p.ppq < 1)
        throw EditError ("PPQ 无效：" + std::to_string (p.ppq) + "（必须 >= 1）");
    if (! std::isfinite (p.masterGainDb))
        throw EditError ("总音量无效（必须是有限数值）");

    if (p.tempos.empty())
        throw EditError ("速度事件不能为空，至少需要 tick 0 处的速度");
    std::stable_sort (p.tempos.begin(), p.tempos.end(),
                      [] (const TempoEvent& a, const TempoEvent& b) { return a.tick < b.tick; });
    std::vector<TempoEvent> cleanTempos;
    cleanTempos.reserve (p.tempos.size());
    for (const auto& t : p.tempos)
    {
        if (t.tick < 0)
            throw EditError ("速度事件位置无效：" + std::to_string (t.tick) + "（必须 >= 0）");
        if (t.bpm <= 0.0 || ! std::isfinite (t.bpm))
            throw EditError ("速度无效：" + std::to_string (t.bpm) + "（必须为正数）");
        if (! cleanTempos.empty() && cleanTempos.back().tick == t.tick)
            cleanTempos.back().bpm = t.bpm;
        else
            cleanTempos.push_back (t);
    }
    if (cleanTempos.front().tick != 0)
        throw EditError ("首个速度事件必须位于 tick 0，当前为 " + std::to_string (cleanTempos.front().tick));
    p.tempos = std::move (cleanTempos);

    if (p.timeSigs.empty())
        throw EditError ("拍号事件不能为空，至少需要 tick 0 处的拍号");
    std::stable_sort (p.timeSigs.begin(), p.timeSigs.end(),
                      [] (const TimeSigEvent& a, const TimeSigEvent& b) { return a.tick < b.tick; });
    std::vector<TimeSigEvent> cleanSigs;
    cleanSigs.reserve (p.timeSigs.size());
    for (const auto& s : p.timeSigs)
    {
        if (s.tick < 0)
            throw EditError ("拍号事件位置无效：" + std::to_string (s.tick) + "（必须 >= 0）");
        if (s.num < 1 || s.den < 1)
            throw EditError ("拍号无效：" + std::to_string (s.num) + "/" + std::to_string (s.den)
                             + "（分子和分母都必须 >= 1）");
        if (! cleanSigs.empty() && cleanSigs.back().tick == s.tick)
            cleanSigs.back() = s;
        else
            cleanSigs.push_back (s);
    }
    if (cleanSigs.front().tick != 0)
        throw EditError ("首个拍号事件必须位于 tick 0，当前为 " + std::to_string (cleanSigs.front().tick));
    p.timeSigs = std::move (cleanSigs);

    std::stable_sort (p.keySigs.begin(), p.keySigs.end(),
                      [] (const KeySigEvent& a, const KeySigEvent& b) { return a.tick < b.tick; });
    std::vector<KeySigEvent> cleanKeys;
    cleanKeys.reserve (p.keySigs.size());
    for (const auto& k : p.keySigs)
    {
        if (k.tick < 0)
            throw EditError ("调号事件位置无效：" + std::to_string (k.tick) + "（必须 >= 0）");
        if (k.fifths < -7 || k.fifths > 7)
            throw EditError ("调号升降号数量无效：" + std::to_string (k.fifths) + "（可接受范围 -7..7）");
        if (! cleanKeys.empty() && cleanKeys.back().tick == k.tick)
            cleanKeys.back() = k;
        else
            cleanKeys.push_back (k);
    }
    p.keySigs = std::move (cleanKeys);

    std::stable_sort (p.markers.begin(), p.markers.end(),
                      [] (const Marker& a, const Marker& b) { return a.tick < b.tick; });
    for (const auto& m : p.markers)
        if (m.tick < 0)
            throw EditError ("标记位置无效：" + std::to_string (m.tick) + "（必须 >= 0）");
}

} // namespace

ProjectEditor::ProjectEditor (ProjectPtr base)
    : base_ (base ? std::move (base) : std::make_shared<Project>())
    , work_ (std::make_shared<Project> (*base_))
{
}

Track& ProjectEditor::track (Id id)
{
    if (const auto it = open_.find (id); it != open_.end())
        return *it->second;

    const int idx = work_->trackIndex (id);
    if (idx < 0)
        throw EditError ("找不到轨道 id=" + std::to_string (id));

    auto copy = std::make_shared<Track> (*work_->tracks[static_cast<std::size_t> (idx)]);
    work_->tracks[static_cast<std::size_t> (idx)] = copy;
    open_[id] = copy;
    return *copy;
}

Track& ProjectEditor::addTrack (std::string name, int index)
{
    auto t = std::make_shared<Track>();
    t->id = newId();
    t->name = std::move (name);
    t->arts.push_back (Articulation {});

    const int count = static_cast<int> (work_->tracks.size());
    if (index < 0 || index >= count)
        work_->tracks.push_back (t);
    else
        work_->tracks.insert (work_->tracks.begin() + index, t);

    open_[t->id] = t;
    return *t;
}

void ProjectEditor::removeTrack (Id id)
{
    const int idx = work_->trackIndex (id);
    if (idx < 0)
        throw EditError ("找不到轨道 id=" + std::to_string (id));

    work_->tracks.erase (work_->tracks.begin() + idx);
    open_.erase (id);
}

void ProjectEditor::moveTrack (Id id, int newIndex)
{
    const int idx = work_->trackIndex (id);
    if (idx < 0)
        throw EditError ("找不到轨道 id=" + std::to_string (id));
    if (work_->tracks.empty())
        return;

    const int target = std::clamp (newIndex, 0, static_cast<int> (work_->tracks.size()) - 1);
    if (target == idx)
        return;

    auto ptr = work_->tracks[static_cast<std::size_t> (idx)];
    work_->tracks.erase (work_->tracks.begin() + idx);
    work_->tracks.insert (work_->tracks.begin() + target, std::move (ptr));
}

Id ProjectEditor::addNote (Id trackId, Note note)
{
    Track& t = track (trackId);
    if (t.arts.empty())
        throw EditError ("轨道 id=" + std::to_string (trackId) + " 没有任何技法");
    validateNote (note, t.arts.size());
    note.id = newId();
    t.notes.push_back (note);
    return note.id;
}

ProjectPtr ProjectEditor::finish()
{
    if (! sameMeta (*work_, *base_))
        normalizeAndValidateMeta (*work_);

    for (auto& [id, t] : open_)
    {
        if (t->arts.empty())
            throw EditError ("轨道 id=" + std::to_string (id) + " 至少需要一个技法");

        for (const auto& n : t->notes)
            validateNote (n, t->arts.size());
        for (const auto& c : t->controls)
            validateControl (c, t->arts.size());

        if (! std::is_sorted (t->notes.begin(), t->notes.end(), noteOrder))
            std::sort (t->notes.begin(), t->notes.end(), noteOrder);
        if (! std::is_sorted (t->controls.begin(), t->controls.end(),
                              [] (const ControlEvent& a, const ControlEvent& b) { return a.tick < b.tick; }))
            std::stable_sort (t->controls.begin(), t->controls.end(),
                              [] (const ControlEvent& a, const ControlEvent& b) { return a.tick < b.tick; });

        // Keep the original shared_ptr when an opened track ends up identical to the base snapshot.
        if (const auto old = base_->findTrack (id); old && *old == *t)
        {
            const int idx = work_->trackIndex (id);
            if (idx >= 0)
                work_->tracks[static_cast<std::size_t> (idx)] = old;
        }
    }
    open_.clear();

    const bool metaChanged = ! sameMeta (*work_, *base_);
    const bool tracksChanged = work_->tracks.size() != base_->tracks.size()
        || ! std::equal (work_->tracks.begin(), work_->tracks.end(), base_->tracks.begin());

    if (! metaChanged && ! tracksChanged)
        return base_;

    return work_;
}

} // namespace bl
