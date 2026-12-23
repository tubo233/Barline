#include "ProjectFile.h"
#include "ProjectEditor.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace bl
{

namespace
{

constexpr std::array<const char*, 9> kClefNames { {
    "auto", "treble", "bass", "alto", "tenor", "treble8va", "treble8vb", "bass8vb", "percussion"
} };

const char* clefToString (Clef c)
{
    const auto idx = static_cast<std::size_t> (c);
    return idx < kClefNames.size() ? kClefNames[idx] : "auto";
}

Clef clefFromString (const std::string& s)
{
    for (std::size_t i = 0; i < kClefNames.size(); ++i)
        if (s == kClefNames[i])
            return static_cast<Clef> (i);
    throw EditError ("谱号名称无效：" + s + "（可选：auto, treble, bass, alto, tenor, treble8va, treble8vb, bass8vb, percussion）");
}

std::string colorToHex (std::uint32_t c)
{
    char buf[8] {};
    std::snprintf (buf, sizeof (buf), "#%06X", static_cast<unsigned> (c & 0xFFFFFFu));
    return buf;
}

std::uint32_t parseColor (const Json& v)
{
    if (v.is_number_unsigned() || v.is_number_integer())
    {
        const auto n = v.get<std::int64_t>();
        if (n < 0 || n > 0xFFFFFF)
            throw EditError ("颜色值超出范围：" + std::to_string (n) + "（可接受范围 0..0xFFFFFF）");
        return static_cast<std::uint32_t> (n);
    }
    if (v.is_string())
    {
        std::string s = v.get<std::string>();
        if (s.empty())
            return 0;
        if (s.front() == '#')
            s.erase (s.begin());
        if (s.size() != 6)
            throw EditError ("颜色格式无效：" + v.get<std::string>() + "（需要 #RRGGBB 或整数）");
        std::uint32_t out = 0;
        for (char ch : s)
        {
            out <<= 4;
            if (ch >= '0' && ch <= '9') out |= static_cast<std::uint32_t> (ch - '0');
            else if (ch >= 'a' && ch <= 'f') out |= static_cast<std::uint32_t> (ch - 'a' + 10);
            else if (ch >= 'A' && ch <= 'F') out |= static_cast<std::uint32_t> (ch - 'A' + 10);
            else throw EditError ("颜色格式无效：" + v.get<std::string>() + "（需要 #RRGGBB）");
        }
        return out;
    }
    throw EditError ("颜色字段类型无效，需要 #RRGGBB 字符串或整数");
}

void writeIndent (std::string& out, int depth)
{
    out.append (static_cast<std::size_t> (depth * 2), ' ');
}

// Writes JSON with normal 2-space indentation except for compact arrays inside "notes" and "controls".
void dumpReadable (std::string& out, const Json& value, int depth, bool compactElements)
{
    if (value.is_object())
    {
        if (value.empty())
        {
            out += "{}";
            return;
        }
        out += "{\n";
        std::size_t i = 0;
        for (const auto& [key, val] : value.items())
        {
            writeIndent (out, depth + 1);
            out += Json (key).dump();
            out += ": ";
            const bool compact = key == "notes" || key == "controls";
            dumpReadable (out, val, depth + 1, compact);
            if (++i < value.size())
                out += ',';
            out += '\n';
        }
        writeIndent (out, depth);
        out += '}';
        return;
    }

    if (value.is_array())
    {
        if (value.empty())
        {
            out += "[]";
            return;
        }
        out += "[\n";
        for (std::size_t i = 0; i < value.size(); ++i)
        {
            writeIndent (out, depth + 1);
            if (compactElements)
                out += value[i].dump();
            else
                dumpReadable (out, value[i], depth + 1, false);
            if (i + 1 < value.size())
                out += ',';
            out += '\n';
        }
        writeIndent (out, depth);
        out += ']';
        return;
    }

    out += value.dump();
}

void requireFieldType (const Json& obj, const char* key, bool ok, const char* expected)
{
    if (! ok)
        throw EditError (std::string ("字段 ") + key + " 类型或值无效，需要" + expected);
}

std::string pathToUtf8 (const std::filesystem::path& p)
{
    const auto u8 = p.u8string();
    return { reinterpret_cast<const char*> (u8.data()), u8.size() };
}

} // namespace

Json projectToJson (const Project& p)
{
    Json j;
    j["version"] = kFormatVersion;
    j["title"] = p.title;
    j["subtitle"] = p.subtitle;
    j["composer"] = p.composer;
    j["arranger"] = p.arranger;
    j["ppq"] = p.ppq;
    j["masterGainDb"] = p.masterGainDb;

    Json tempos = Json::array();
    for (const auto& t : p.tempos)
        tempos.push_back ({ { "tick", t.tick }, { "bpm", t.bpm } });
    j["tempos"] = std::move (tempos);

    Json timeSigs = Json::array();
    for (const auto& s : p.timeSigs)
        timeSigs.push_back ({ { "tick", s.tick }, { "num", s.num }, { "den", s.den } });
    j["timeSigs"] = std::move (timeSigs);

    Json keySigs = Json::array();
    for (const auto& k : p.keySigs)
        keySigs.push_back ({ { "tick", k.tick }, { "fifths", k.fifths }, { "minor", k.minor } });
    j["keySigs"] = std::move (keySigs);

    Json markers = Json::array();
    for (const auto& m : p.markers)
        markers.push_back ({ { "id", m.id }, { "tick", m.tick }, { "text", m.text } });
    j["markers"] = std::move (markers);

    Json tracks = Json::array();
    for (const auto& tp : p.tracks)
    {
        const auto& t = *tp;
        Json tj;
        tj["id"] = t.id;
        tj["name"] = t.name;
        tj["family"] = familyName (t.family);
        tj["color"] = t.color == 0 ? Json (0) : Json (colorToHex (t.color));
        tj["drum"] = t.drum;
        tj["laneHeight"] = t.laneHeight;

        Json arts = Json::array();
        for (const auto& a : t.arts)
        {
            arts.push_back ({
                { "name", a.name },
                { "sound", { { "library", a.sound.library }, { "preset", a.sound.preset } } },
                { "midiProgram", a.midiProgram },
                { "midiBank", a.midiBank },
                { "midiChannel", a.midiChannel }
            });
        }
        tj["arts"] = std::move (arts);

        tj["mix"] = {
            { "gainDb", t.mix.gainDb },
            { "pan", t.mix.pan },
            { "reverb", t.mix.reverb },
            { "mute", t.mix.mute },
            { "solo", t.mix.solo }
        };

        tj["notation"] = {
            { "clef", clefToString (t.notation.clef) },
            { "staves", t.notation.staves },
            { "transpose", t.notation.transpose },
            { "include", t.notation.include },
            { "shortName", t.notation.shortName }
        };

        Json controls = Json::array();
        for (const auto& c : t.controls)
            controls.push_back (Json::array ({ c.tick, c.kind, c.value, c.art }));
        tj["controls"] = std::move (controls);

        Json notes = Json::array();
        for (const auto& n : t.notes)
            notes.push_back (Json::array ({ n.start, n.dur, n.pitch, n.vel, n.offVel, n.art }));
        tj["notes"] = std::move (notes);

        tracks.push_back (std::move (tj));
    }
    j["tracks"] = std::move (tracks);
    return j;
}

ProjectPtr projectFromJson (const Json& j)
{
    if (! j.is_object())
        throw EditError ("工程文件根节点必须是 JSON 对象");

    if (! j.contains ("version") || ! j["version"].is_number_integer())
        throw EditError ("工程文件缺少有效的 version 字段");
    const int version = j["version"].get<int>();
    if (version < 1 || version > kFormatVersion)
        throw EditError ("不支持的工程文件版本：" + std::to_string (version) + "（当前最高支持 "
                         + std::to_string (kFormatVersion) + "）");

    auto p = std::make_shared<Project>();
    auto getStr = [&] (const Json& obj, const char* key, std::string& dst)
    {
        if (auto it = obj.find (key); it != obj.end())
        {
            requireFieldType (obj, key, it->is_string(), "字符串");
            dst = it->get<std::string>();
        }
    };

    getStr (j, "title", p->title);
    getStr (j, "subtitle", p->subtitle);
    getStr (j, "composer", p->composer);
    getStr (j, "arranger", p->arranger);

    if (auto it = j.find ("ppq"); it != j.end())
    {
        requireFieldType (j, "ppq", it->is_number_integer() && it->get<int>() >= 1, "正整数");
        p->ppq = it->get<int>();
    }
    if (auto it = j.find ("masterGainDb"); it != j.end())
    {
        requireFieldType (j, "masterGainDb", it->is_number() && std::isfinite (it->get<double>()), "有限数字");
        p->masterGainDb = static_cast<float> (it->get<double>());
    }

    if (auto it = j.find ("tempos"); it != j.end())
    {
        requireFieldType (j, "tempos", it->is_array(), "数组");
        p->tempos.clear();
        for (const auto& item : *it)
        {
            if (! item.is_object() || ! item.contains ("tick") || ! item.contains ("bpm"))
                throw EditError ("tempos 项缺少 tick 或 bpm");
            const Tick tick = item["tick"].get<Tick>();
            const double bpm = item["bpm"].get<double>();
            if (tick < 0 || bpm <= 0.0 || ! std::isfinite (bpm))
                throw EditError ("tempos 项数值无效：tick=" + std::to_string (tick) + ", bpm=" + std::to_string (bpm));
            p->tempos.push_back ({ tick, bpm });
        }
        std::stable_sort (p->tempos.begin(), p->tempos.end(),
                          [] (const TempoEvent& a, const TempoEvent& b) { return a.tick < b.tick; });
    }
    if (p->tempos.empty() || p->tempos.front().tick != 0)
        throw EditError ("工程文件缺少 tick 0 处的速度事件");

    if (auto it = j.find ("timeSigs"); it != j.end())
    {
        requireFieldType (j, "timeSigs", it->is_array(), "数组");
        p->timeSigs.clear();
        for (const auto& item : *it)
        {
            if (! item.is_object() || ! item.contains ("tick") || ! item.contains ("num") || ! item.contains ("den"))
                throw EditError ("timeSigs 项缺少 tick、num 或 den");
            const Tick tick = item["tick"].get<Tick>();
            const int num = item["num"].get<int>();
            const int den = item["den"].get<int>();
            if (tick < 0 || num < 1 || den < 1)
                throw EditError ("timeSigs 项数值无效");
            p->timeSigs.push_back ({ tick, num, den });
        }
        std::stable_sort (p->timeSigs.begin(), p->timeSigs.end(),
                          [] (const TimeSigEvent& a, const TimeSigEvent& b) { return a.tick < b.tick; });
    }
    if (p->timeSigs.empty() || p->timeSigs.front().tick != 0)
        throw EditError ("工程文件缺少 tick 0 处的拍号事件");

    if (auto it = j.find ("keySigs"); it != j.end())
    {
        requireFieldType (j, "keySigs", it->is_array(), "数组");
        for (const auto& item : *it)
        {
            if (! item.is_object() || ! item.contains ("tick") || ! item.contains ("fifths"))
                throw EditError ("keySigs 项缺少 tick 或 fifths");
            const Tick tick = item["tick"].get<Tick>();
            const int fifths = item["fifths"].get<int>();
            const bool minor = item.value ("minor", false);
            if (tick < 0 || fifths < -7 || fifths > 7)
                throw EditError ("keySigs 项数值无效");
            p->keySigs.push_back ({ tick, fifths, minor });
        }
        std::stable_sort (p->keySigs.begin(), p->keySigs.end(),
                          [] (const KeySigEvent& a, const KeySigEvent& b) { return a.tick < b.tick; });
    }

    Id maxId = 0;
    std::vector<Marker> pendingMarkers;
    if (auto it = j.find ("markers"); it != j.end())
    {
        requireFieldType (j, "markers", it->is_array(), "数组");
        for (const auto& item : *it)
        {
            if (! item.is_object() || ! item.contains ("tick") || ! item.contains ("text"))
                throw EditError ("markers 项缺少 tick 或 text");
            Marker m;
            m.id = item.value ("id", Id { 0 });
            m.tick = item["tick"].get<Tick>();
            m.text = item["text"].get<std::string>();
            if (m.tick < 0)
                throw EditError ("marker tick 不能为负数：" + std::to_string (m.tick));
            if (m.id != 0)
                maxId = std::max (maxId, m.id);
            pendingMarkers.push_back (std::move (m));
        }
    }

    std::unordered_set<Id> trackIds;
    std::vector<std::shared_ptr<Track>> mutableTracks;
    if (auto it = j.find ("tracks"); it != j.end())
    {
        requireFieldType (j, "tracks", it->is_array(), "数组");
        for (const auto& tj : *it)
        {
            if (! tj.is_object())
                throw EditError ("tracks 数组元素必须是对象");
            auto t = std::make_shared<Track>();
            if (! tj.contains ("id") || ! tj["id"].is_number_unsigned())
                throw EditError ("轨道缺少有效的 id");
            t->id = tj["id"].get<Id>();
            if (t->id == 0 || ! trackIds.insert (t->id).second)
                throw EditError ("轨道 id 无效或重复：" + std::to_string (t->id));
            maxId = std::max (maxId, t->id);

            getStr (tj, "name", t->name);
            if (auto fit = tj.find ("family"); fit != tj.end())
            {
                requireFieldType (tj, "family", fit->is_string(), "字符串");
                t->family = familyFromName (fit->get<std::string>());
            }
            if (auto cit = tj.find ("color"); cit != tj.end())
                t->color = parseColor (*cit);
            if (auto dit = tj.find ("drum"); dit != tj.end())
            {
                requireFieldType (tj, "drum", dit->is_boolean(), "布尔值");
                t->drum = dit->get<bool>();
            }
            if (auto lit = tj.find ("laneHeight"); lit != tj.end())
            {
                requireFieldType (tj, "laneHeight", lit->is_number_integer(), "整数");
                t->laneHeight = lit->get<int>();
            }

            if (auto ait = tj.find ("arts"); ait != tj.end())
            {
                requireFieldType (tj, "arts", ait->is_array(), "数组");
                for (const auto& aj : *ait)
                {
                    if (! aj.is_object())
                        throw EditError ("arts 数组元素必须是对象");
                    Articulation a;
                    getStr (aj, "name", a.name);
                    if (auto sit = aj.find ("sound"); sit != aj.end() && sit->is_object())
                    {
                        getStr (*sit, "library", a.sound.library);
                        getStr (*sit, "preset", a.sound.preset);
                    }
                    a.midiProgram = aj.value ("midiProgram", 0);
                    a.midiBank = aj.value ("midiBank", 0);
                    a.midiChannel = aj.value ("midiChannel", -1);
                    t->arts.push_back (std::move (a));
                }
            }
            if (t->arts.empty())
                throw EditError ("轨道 id=" + std::to_string (t->id) + " 至少需要一个技法");

            if (auto mit = tj.find ("mix"); mit != tj.end() && mit->is_object())
            {
                t->mix.gainDb = mit->value ("gainDb", 0.0f);
                t->mix.pan = mit->value ("pan", 0.0f);
                t->mix.reverb = mit->value ("reverb", 0.12f);
                t->mix.mute = mit->value ("mute", false);
                t->mix.solo = mit->value ("solo", false);
            }

            if (auto nit = tj.find ("notation"); nit != tj.end() && nit->is_object())
            {
                if (auto cf = nit->find ("clef"); cf != nit->end() && cf->is_string())
                    t->notation.clef = clefFromString (cf->get<std::string>());
                t->notation.staves = nit->value ("staves", 0);
                t->notation.transpose = nit->value ("transpose", 0);
                t->notation.include = nit->value ("include", true);
                getStr (*nit, "shortName", t->notation.shortName);
            }

            if (auto cit = tj.find ("controls"); cit != tj.end())
            {
                requireFieldType (tj, "controls", cit->is_array(), "数组");
                t->controls.reserve (cit->size());
                for (const auto& cj : *cit)
                {
                    if (! cj.is_array() || cj.size() != 4)
                        throw EditError ("controls 元素必须是 [tick, kind, value, art]");
                    ControlEvent c;
                    c.tick = cj[0].get<Tick>();
                    c.kind = cj[1].get<std::int16_t>();
                    c.value = cj[2].get<std::int16_t>();
                    c.art = cj[3].get<std::uint8_t>();
                    if (c.tick < 0 || c.kind < 0 || c.kind > ControlEvent::kPressure || c.art >= t->arts.size())
                        throw EditError ("controls 元素数值超出范围");
                    if (c.kind == ControlEvent::kPitchBend ? (c.value < -8192 || c.value > 8191) : (c.value < 0 || c.value > 127))
                        throw EditError ("controls 事件值超出范围");
                    t->controls.push_back (c);
                }
                std::stable_sort (t->controls.begin(), t->controls.end(),
                                  [] (const ControlEvent& a, const ControlEvent& b) { return a.tick < b.tick; });
            }

            if (auto notesIt = tj.find ("notes"); notesIt != tj.end())
            {
                requireFieldType (tj, "notes", notesIt->is_array(), "数组");
                t->notes.reserve (notesIt->size());
                for (const auto& nj : *notesIt)
                {
                    if (! nj.is_array() || nj.size() < 4 || nj.size() > 6)
                        throw EditError ("notes 元素必须是 [start, dur, pitch, vel, offVel, art]");
                    Note n;
                    n.start = nj[0].get<Tick>();
                    n.dur = nj[1].get<Tick>();
                    const int pitch = nj[2].get<int>();
                    const int vel = nj[3].get<int>();
                    const int offVel = nj.size() >= 5 ? nj[4].get<int>() : 64;
                    const int art = nj.size() >= 6 ? nj[5].get<int>() : 0;
                    if (n.start < 0 || n.dur <= 0 || pitch < 0 || pitch > 127 || vel < 1 || vel > 127
                        || offVel < 0 || offVel > 127 || art < 0 || static_cast<std::size_t> (art) >= t->arts.size())
                        throw EditError ("音符字段超出有效范围");
                    n.pitch = static_cast<std::uint8_t> (pitch);
                    n.vel = static_cast<std::uint8_t> (vel);
                    n.offVel = static_cast<std::uint8_t> (offVel);
                    n.art = static_cast<std::uint8_t> (art);
                    t->notes.push_back (n);
                }
            }

            mutableTracks.push_back (std::move (t));
        }
    }

    // Assign fresh IDs to markers missing/colliding an id and to every note so IDs never collide.
    Id nextId = maxId + 1;
    std::unordered_set<Id> usedMarkerIds = trackIds;
    for (auto& m : pendingMarkers)
    {
        if (m.id == 0 || ! usedMarkerIds.insert (m.id).second)
            m.id = nextId++;
    }
    std::stable_sort (pendingMarkers.begin(), pendingMarkers.end(),
                      [] (const Marker& a, const Marker& b) { return a.tick < b.tick; });
    p->markers = std::move (pendingMarkers);

    p->tracks.reserve (mutableTracks.size());
    for (auto& t : mutableTracks)
    {
        for (auto& n : t->notes)
            n.id = nextId++;
        std::sort (t->notes.begin(), t->notes.end(),
                   [] (const Note& a, const Note& b)
                   {
                       if (a.start != b.start) return a.start < b.start;
                       if (a.pitch != b.pitch) return a.pitch < b.pitch;
                       return a.id < b.id;
                   });
        p->tracks.push_back (std::move (t));
    }
    p->nextId = nextId;
    return p;
}

void saveProject (const Project& project, const std::filesystem::path& path)
{
    static std::atomic<std::uint64_t> counter { 0 };
    std::string text;
    text.reserve (project.noteCount() * 28 + 1024);
    dumpReadable (text, projectToJson (project), 0, false);
    text += '\n';

    const auto parent = path.parent_path();
    std::error_code ec;
    if (! parent.empty() && ! std::filesystem::exists (parent, ec))
        throw EditError ("保存目录不存在：" + pathToUtf8 (parent));

    auto tempPath = path;
    tempPath += ".tmp." + std::to_string (++counter);

    {
        std::ofstream out (tempPath, std::ios::binary | std::ios::trunc);
        if (! out)
            throw EditError ("无法创建临时文件：" + pathToUtf8 (tempPath));
        out.write (text.data(), static_cast<std::streamsize> (text.size()));
        out.flush();
        if (! out)
        {
            out.close();
            std::filesystem::remove (tempPath, ec);
            throw EditError ("写入临时文件失败：" + pathToUtf8 (tempPath));
        }
    }

    std::filesystem::rename (tempPath, path, ec);
    if (ec)
    {
        std::error_code rmEc;
        std::filesystem::remove (tempPath, rmEc);
        throw EditError ("无法替换目标文件 " + pathToUtf8 (path) + "：" + ec.message());
    }
}

ProjectPtr loadProject (const std::filesystem::path& path)
{
    std::ifstream in (path, std::ios::binary);
    if (! in)
        throw EditError ("无法打开工程文件：" + pathToUtf8 (path));

    std::ostringstream ss;
    ss << in.rdbuf();
    if (! in && ! in.eof())
        throw EditError ("读取工程文件失败：" + pathToUtf8 (path));

    Json parsed;
    try
    {
        parsed = Json::parse (ss.str());
    }
    catch (const Json::exception& e)
    {
        throw EditError ("工程文件 JSON 解析失败（" + pathToUtf8 (path) + "）：" + e.what());
    }
    return projectFromJson (parsed);
}

} // namespace bl
