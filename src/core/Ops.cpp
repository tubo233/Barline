#include "Ops.h"
#include "Analysis.h"
#include "Midi.h"
#include "NoteText.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <set>
#include <sstream>
#include <unordered_set>
#include <vector>

namespace bl
{

namespace
{

constexpr std::array<const char*, 9> kClefNames { {
    "auto", "treble", "bass", "alto", "tenor", "treble8va", "treble8vb", "bass8vb", "percussion"
} };

constexpr std::array<const char*, 12> kFamilyNames { {
    "winds", "bowed", "keys", "plucked", "drums", "brass", "strings", "guitar", "bass", "synth", "voice", "other"
} };

std::filesystem::path utf8ToPath (const std::string& s)
{
    return std::filesystem::path (
        std::u8string_view (reinterpret_cast<const char8_t*> (s.data()), s.size()));
}

std::string pathToUtf8 (const std::filesystem::path& p)
{
    const auto u8 = p.u8string();
    return { reinterpret_cast<const char*> (u8.data()), u8.size() };
}

std::string toLowerAscii (std::string s)
{
    for (char& ch : s)
        ch = static_cast<char> (std::tolower (static_cast<unsigned char> (ch)));
    return s;
}

std::string formatBarBeatStr (const TimeMap& tm, Tick tick)
{
    const auto bb = tm.toBarBeat (std::max<Tick> (0, tick));
    const double frac = bb.beat - std::floor (bb.beat);
    if (frac < 1e-4 || frac > 1.0 - 1e-4)
        return std::to_string (bb.bar) + ":" + std::to_string (static_cast<int> (std::llround (bb.beat)));

    char buf[32] {};
    std::snprintf (buf, sizeof (buf), "%.3f", bb.beat);
    std::string beat = buf;
    while (! beat.empty() && beat.back() == '0') beat.pop_back();
    if (! beat.empty() && beat.back() == '.') beat.pop_back();
    return std::to_string (bb.bar) + ":" + beat;
}

std::optional<std::uint64_t> optionalBaseRev (const Json& args)
{
    if (auto it = args.find ("base_revision"); it != args.end() && ! it->is_null())
        return it->get<std::uint64_t>();
    return std::nullopt;
}

Json baseRevProp()
{
    return { { "type", "integer" }, { "minimum", 0 }, { "description", "可选的乐观锁版本号；与当前版本不一致时拒绝修改" } };
}

Json trackRefSchema (const std::string& desc)
{
    return { { "type", Json::array ({ "integer", "string" }) }, { "description", desc } };
}

Json soundSchema (const std::string& desc)
{
    return {
        { "type", "object" },
        { "description", desc },
        { "additionalProperties", false },
        { "required", Json::array ({ "library", "preset" }) },
        { "properties", {
            { "library", { { "type", "string" }, { "description", "音色库标识，如 sf2:default、kong、user" } } },
            { "preset",  { { "type", "string" }, { "description", "音色库内预设标识，如 0:73" } } }
        } }
    };
}

Json schemaObj (Json props, Json required = Json::array())
{
    return {
        { "type", "object" },
        { "additionalProperties", false },
        { "properties", std::move (props) },
        { "required", std::move (required) }
    };
}

std::string jsonTypeName (const Json& v)
{
    if (v.is_null()) return "null";
    if (v.is_boolean()) return "boolean";
    if (v.is_number_integer() || v.is_number_unsigned()) return "integer";
    if (v.is_number_float()) return "number";
    if (v.is_string()) return "string";
    if (v.is_array()) return "array";
    if (v.is_object()) return "object";
    return "unknown";
}

bool matchesSingleType (const Json& v, const std::string& expected)
{
    if (expected == "object") return v.is_object();
    if (expected == "array") return v.is_array();
    if (expected == "string") return v.is_string();
    if (expected == "boolean") return v.is_boolean();
    if (expected == "integer") return (v.is_number_integer() || v.is_number_unsigned()) && ! v.is_boolean();
    if (expected == "number") return v.is_number() && ! v.is_boolean();
    if (expected == "null") return v.is_null();
    return false;
}

void validateSchema (const Json& val, const Json& schema, const std::string& path)
{
    const std::string field = path.empty() ? "参数" : ("参数 " + path);

    if (auto tit = schema.find ("type"); tit != schema.end())
    {
        bool ok = false;
        std::string expectedDesc;
        if (tit->is_string())
        {
            expectedDesc = tit->get<std::string>();
            ok = matchesSingleType (val, expectedDesc);
        }
        else if (tit->is_array())
        {
            for (std::size_t i = 0; i < tit->size(); ++i)
            {
                const std::string t = (*tit)[i].get<std::string>();
                if (i > 0) expectedDesc += "|";
                expectedDesc += t;
                if (matchesSingleType (val, t))
                    ok = true;
            }
        }
        if (! ok)
            throw EditError (field + " 类型错误：收到 " + jsonTypeName (val) + "（" + val.dump()
                             + "），需要 " + expectedDesc);
    }

    if (auto eit = schema.find ("enum"); eit != schema.end())
    {
        bool matched = false;
        for (const auto& candidate : *eit)
        {
            if (val == candidate)
            {
                matched = true;
                break;
            }
        }
        if (! matched)
            throw EditError (field + " 取值无效：" + val.dump() + "（可选：" + eit->dump() + "）");
    }

    if (val.is_number() && ! val.is_boolean())
    {
        const double num = val.get<double>();
        if (! std::isfinite (num))
            throw EditError (field + " 必须是有限数字");
        if (auto mit = schema.find ("minimum"); mit != schema.end() && num < mit->get<double>())
            throw EditError (field + " 过小：" + val.dump() + "（最小值 " + mit->dump() + "）");
        if (auto xit = schema.find ("maximum"); xit != schema.end() && num > xit->get<double>())
            throw EditError (field + " 过大：" + val.dump() + "（最大值 " + xit->dump() + "）");
    }

    if (val.is_string())
    {
        const auto len = val.get<std::string>().size();
        if (auto mit = schema.find ("minLength"); mit != schema.end() && len < mit->get<std::size_t>())
            throw EditError (field + " 长度不足（最短 " + mit->dump() + "）");
    }

    if (val.is_array())
    {
        if (auto mit = schema.find ("minItems"); mit != schema.end() && val.size() < mit->get<std::size_t>())
            throw EditError (field + " 元素数量不足（至少 " + mit->dump() + " 个）");
        if (auto iit = schema.find ("items"); iit != schema.end())
        {
            for (std::size_t i = 0; i < val.size(); ++i)
                validateSchema (val[i], *iit, path + "[" + std::to_string (i) + "]");
        }
    }

    if (val.is_object())
    {
        const bool disallowUnknown = schema.contains ("additionalProperties")
            && schema["additionalProperties"].is_boolean()
            && ! schema["additionalProperties"].get<bool>();
        const auto pit = schema.find ("properties");

        for (const auto& [k, v] : val.items())
        {
            const std::string childPath = path.empty() ? k : (path + "." + k);
            if (pit != schema.end() && pit->contains (k))
            {
                validateSchema (v, (*pit)[k], childPath);
            }
            else if (disallowUnknown)
            {
                std::string allowed;
                if (pit != schema.end())
                {
                    std::size_t idx = 0;
                    for (const auto& [ak, av] : pit->items())
                    {
                        (void) av;
                        if (idx++ > 0) allowed += ", ";
                        allowed += ak;
                    }
                }
                throw EditError ("未知参数：" + childPath + (allowed.empty() ? "（此命令没有参数）" : ("（可用参数：" + allowed + "）")));
            }
        }

        if (auto rit = schema.find ("required"); rit != schema.end())
        {
            for (const auto& r : *rit)
            {
                const std::string key = r.get<std::string>();
                if (! val.contains (key))
                    throw EditError ("缺少必填参数：" + (path.empty() ? key : (path + "." + key)));
            }
        }
    }
}

std::string listTracks (const Project& p)
{
    if (p.tracks.empty())
        return "（当前没有轨道）";
    std::string out;
    for (std::size_t i = 0; i < p.tracks.size(); ++i)
    {
        if (i > 0) out += ", ";
        out += std::to_string (p.tracks[i]->id) + ":" + p.tracks[i]->name;
    }
    return out;
}

Id resolveTrack (const Project& p, const Json& val)
{
    if (val.is_number_integer() || val.is_number_unsigned())
    {
        const auto raw = val.get<std::int64_t>();
        if (raw <= 0 || raw > std::numeric_limits<Id>::max())
            throw EditError ("轨道 id 无效：" + val.dump() + "（可用轨道：" + listTracks (p) + "）");
        const Id id = static_cast<Id> (raw);
        if (p.trackIndex (id) < 0)
            throw EditError ("找不到轨道 id=" + std::to_string (id) + "（可用轨道：" + listTracks (p) + "）");
        return id;
    }

    const std::string query = val.get<std::string>();
    std::vector<TrackPtr> exact;
    for (const auto& t : p.tracks)
        if (t->name == query)
            exact.push_back (t);
    if (exact.size() == 1)
        return exact.front()->id;
    if (exact.size() > 1)
    {
        std::string cands;
        for (std::size_t i = 0; i < exact.size(); ++i)
        {
            if (i > 0) cands += ", ";
            cands += std::to_string (exact[i]->id) + ":" + exact[i]->name;
        }
        throw EditError ("轨名 \"" + query + "\" 不唯一，请改用 id：" + cands);
    }

    const std::string lowerQ = toLowerAscii (query);
    std::vector<TrackPtr> sub;
    for (const auto& t : p.tracks)
        if (toLowerAscii (t->name).find (lowerQ) != std::string::npos)
            sub.push_back (t);
    if (sub.size() == 1)
        return sub.front()->id;
    if (sub.size() > 1)
    {
        std::string cands;
        for (std::size_t i = 0; i < sub.size(); ++i)
        {
            if (i > 0) cands += ", ";
            cands += std::to_string (sub[i]->id) + ":" + sub[i]->name;
        }
        throw EditError ("轨名子串 \"" + query + "\" 匹配到多条轨道，请明确指定：" + cands);
    }

    throw EditError ("找不到轨道 \"" + query + "\"（可用轨道：" + listTracks (p) + "）");
}

std::size_t resolveArticulation (const Track& t, const Json& val)
{
    if (val.is_number_integer() || val.is_number_unsigned())
    {
        const auto idx = val.get<std::int64_t>();
        if (idx < 0 || static_cast<std::size_t> (idx) >= t.arts.size())
            throw EditError ("技法索引越界：" + std::to_string (idx) + "（可接受 0.."
                             + std::to_string (t.arts.size() - 1) + "）");
        return static_cast<std::size_t> (idx);
    }

    const std::string name = val.get<std::string>();
    std::vector<std::size_t> matches;
    for (std::size_t i = 0; i < t.arts.size(); ++i)
        if (t.arts[i].name == name)
            matches.push_back (i);
    if (matches.size() == 1)
        return matches.front();
    if (matches.size() > 1)
        throw EditError ("技法名称 \"" + name + "\" 不唯一，请改用索引");

    std::string avail;
    for (std::size_t i = 0; i < t.arts.size(); ++i)
    {
        if (i > 0) avail += ", ";
        avail += std::to_string (i) + (t.arts[i].name.empty() ? "" : (":" + t.arts[i].name));
    }
    throw EditError ("找不到技法 \"" + name + "\"（可用：" + avail + "）");
}

SoundRef parseAndCheckSound (const Json& val, OpServices& services)
{
    SoundRef ref { val["library"].get<std::string>(), val["preset"].get<std::string>() };
    if (! ref.empty() && services.soundExists && ! services.soundExists (ref))
        throw EditError ("音色不存在：{" + ref.library + ", " + ref.preset + "}，请先用 search_sounds 查询");
    return ref;
}

std::string clefToString (Clef c)
{
    const auto idx = static_cast<std::size_t> (c);
    return idx < kClefNames.size() ? kClefNames[idx] : "auto";
}

Clef parseClef (const std::string& s)
{
    for (std::size_t i = 0; i < kClefNames.size(); ++i)
        if (s == kClefNames[i])
            return static_cast<Clef> (i);
    throw EditError ("谱号无效：" + s + "（可选：auto, treble, bass, alto, tenor, treble8va, treble8vb, bass8vb, percussion）");
}

Family parseFamilyStrict (const std::string& s)
{
    for (std::size_t i = 0; i < kFamilyNames.size(); ++i)
        if (s == kFamilyNames[i])
            return static_cast<Family> (i);
    throw EditError ("乐器家族无效：" + s + "（可选：winds, bowed, keys, plucked, drums, brass, strings, guitar, bass, synth, voice, other）");
}

std::uint32_t parseColorVal (const Json& val)
{
    if (val.is_number_integer() || val.is_number_unsigned())
    {
        const auto n = val.get<std::int64_t>();
        if (n < 0 || n > 0xFFFFFF)
            throw EditError ("颜色整数超出范围：" + std::to_string (n) + "（可接受 0..16777215）");
        return static_cast<std::uint32_t> (n);
    }
    std::string s = val.get<std::string>();
    if (s.empty())
        return 0;
    if (s.front() == '#')
        s.erase (s.begin());
    if (s.size() != 6)
        throw EditError ("颜色格式无效：" + val.get<std::string>() + "（需要 #RRGGBB 或整数 0..0xFFFFFF）");
    std::uint32_t out = 0;
    for (char ch : s)
    {
        out <<= 4;
        if (ch >= '0' && ch <= '9') out |= static_cast<std::uint32_t> (ch - '0');
        else if (ch >= 'a' && ch <= 'f') out |= static_cast<std::uint32_t> (ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F') out |= static_cast<std::uint32_t> (ch - 'A' + 10);
        else throw EditError ("颜色格式无效：" + val.get<std::string>() + "（需要 #RRGGBB）");
    }
    return out;
}

std::pair<int, bool> parseKeyString (const std::string& raw)
{
    std::string s = raw;
    while (! s.empty() && std::isspace (static_cast<unsigned char> (s.front()))) s.erase (s.begin());
    while (! s.empty() && std::isspace (static_cast<unsigned char> (s.back()))) s.pop_back();
    if (s.empty())
        throw EditError ("调号不能为空（例如 \"C\"、\"Am\"、\"Bb major\"、\"F# minor\"）");

    const char first = static_cast<char> (std::tolower (static_cast<unsigned char> (s[0])));
    if (first < 'a' || first > 'g')
        throw EditError ("调号无效：" + raw + "（例如 \"C\"、\"Am\"、\"Bb major\"、\"A minor\"）");

    // Offset along the circle of fifths relative to C major (0).
    static constexpr int kFifthsOfLetter[7] { 3, 5, 0, 2, 4, -1, 1 }; // A B C D E F G
    int fifths = kFifthsOfLetter[first - 'a'];
    std::size_t i = 1;
    while (i < s.size())
    {
        if (s[i] == '#') { fifths += 7; ++i; }
        else if (s[i] == 'b') { fifths -= 7; ++i; }
        else if (s.compare (i, 3, "\xE2\x99\xAF") == 0) { fifths += 7; i += 3; }
        else if (s.compare (i, 3, "\xE2\x99\xAD") == 0) { fifths -= 7; i += 3; }
        else break;
    }

    std::string rest = s.substr (i);
    while (! rest.empty() && std::isspace (static_cast<unsigned char> (rest.front()))) rest.erase (rest.begin());
    const std::string lowerRest = toLowerAscii (rest);

    bool minor = false;
    if (lowerRest.empty() || lowerRest == "major" || lowerRest == "maj" || rest == "大调")
        minor = false;
    else if (lowerRest == "m" || lowerRest == "minor" || lowerRest == "min" || rest == "小调")
        minor = true;
    else
        throw EditError ("调号调式无效：" + raw + "（支持 major/maj/大调 或 m/minor/min/小调）");

    if (minor)
        fifths -= 3; // relative major of A minor (3) is C major (0)

    if (fifths < -7 || fifths > 7)
        throw EditError ("调号超出常用五度圈范围（-7..7 升降号）：" + raw + "（请改用等音调号）");
    return { fifths, minor };
}

Tick parseGrid (const std::string& grid, int ppq)
{
    if (grid.size() < 3 || grid[0] != '1' || grid[1] != '/')
        throw EditError ("量化网格格式无效：" + grid + "（例如 \"1/4\"、\"1/8\"、\"1/16\"、\"1/8T\"、\"1/16.\"）");

    std::size_t end = 2;
    while (end < grid.size() && std::isdigit (static_cast<unsigned char> (grid[end])))
        ++end;
    if (end == 2)
        throw EditError ("量化网格分母缺失：" + grid + "（例如 \"1/16\"）");

    const int den = std::stoi (grid.substr (2, end - 2));
    if (den < 1 || den > 128)
        throw EditError ("量化网格分母无效：" + grid + "（可接受 1..128）");

    double ticks = 4.0 * static_cast<double> (ppq) / static_cast<double> (den);
    const std::string suffix = grid.substr (end);
    if (suffix == "T" || suffix == "t")
        ticks *= 2.0 / 3.0;
    else if (suffix == ".")
        ticks *= 1.5;
    else if (! suffix.empty())
        throw EditError ("量化网格后缀无效：" + grid + "（仅支持 T 三连音 或 . 附点）");

    const Tick result = static_cast<Tick> (std::llround (ticks));
    if (result < 1)
        throw EditError ("量化网格过小：" + grid);
    return result;
}

int parsePitchParam (const Json& val)
{
    if (val.is_number_integer() || val.is_number_unsigned())
    {
        const int p = val.get<int>();
        if (p < 0 || p > 127)
            throw EditError ("音高超出范围：" + std::to_string (p) + "（可接受 0..127）");
        return p;
    }
    const auto p = parsePitch (val.get<std::string>());
    if (! p)
        throw EditError ("音高格式无效：" + val.dump() + "（需要 0..127 或 C4/F#3 等音名）");
    return *p;
}

std::pair<Tick, Tick> barRangeToTicks (const Project& p, const Json& args, bool defaultToWholeSong)
{
    TimeMap tm (p);
    const bool hasFrom = args.contains ("from_bar");
    const bool hasTo = args.contains ("to_bar");
    if (! hasFrom && ! hasTo && ! defaultToWholeSong)
        throw EditError ("需要指定 from_bar 或 to_bar");

    const int lastSongBar = std::max (1, tm.barAt (std::max<Tick> (0, p.endTick() - 1)));
    const int fromBar = hasFrom ? args["from_bar"].get<int>() : 1;
    const int toBar = hasTo ? args["to_bar"].get<int>() : std::max (fromBar, lastSongBar);
    if (fromBar < 1)
        throw EditError ("from_bar 无效：" + std::to_string (fromBar) + "（必须 >= 1）");
    if (toBar < fromBar)
        throw EditError ("小节范围无效：from_bar=" + std::to_string (fromBar) + " 大于 to_bar=" + std::to_string (toBar));
    return { tm.barStart (fromBar), tm.barStart (toBar + 1) };
}

Json editReply (const Session::EditResult& res, Json extra = Json::object())
{
    extra["revision"] = res.revision;
    extra["changed"] = res.changed;
    extra["to_draft"] = res.toDraft;
    return extra;
}

void ensureCleanForAgentReplace (const OpContext& ctx)
{
    if (ctx.actor.kind == Actor::Kind::Agent && ctx.session.dirty())
        throw EditError ("当前工程有未保存的修改，请先保存或由用户确认后再切换或新建工程");
}

std::uint64_t splitMix64 (std::uint64_t& state)
{
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

double randUnit (std::uint64_t& state)
{
    return static_cast<double> (splitMix64 (state) >> 11) * (1.0 / 9007199254740992.0) * 2.0 - 1.0; // -1..1
}

Tick scaleTick (Tick t, int srcPpq, int dstPpq)
{
    if (srcPpq == dstPpq) return t;
    return static_cast<Tick> (std::llround (static_cast<double> (t) * static_cast<double> (dstPpq) / static_cast<double> (srcPpq)));
}

const std::set<std::string>& batchAllowedOps()
{
    static const std::set<std::string> kAllowed {
        "get_notes", "analyze",
        "set_song", "set_tempo", "remove_tempo", "set_time_signature", "set_key",
        "add_marker", "remove_marker", "set_master",
        "add_track", "remove_track", "move_track", "update_track",
        "set_sound", "add_articulation", "rename_articulation", "remove_articulation", "set_mix",
        "write_notes", "delete_notes", "update_notes", "quantize", "humanize", "copy_notes"
    };
    return kAllowed;
}

// Files are never replaced by accident: the caller has to say so.
void checkOverwrite (const std::filesystem::path& path, const Json& args)
{
    std::error_code ec;
    if (! args.value ("overwrite", false) && std::filesystem::exists (path, ec))
        throw EditError ("文件已存在：" + pathToUtf8 (path) + "。换个名字，或传 overwrite: true 覆盖。");
}

Json overwriteProp()
{
    return { { "type", "boolean" }, { "description", "文件已存在时是否覆盖，默认 false（报错）" } };
}

Json forwardService (const std::string& opName, const std::function<Json (const Json&)>& fn, const Json& args)
{
    if (! fn)
        throw EditError ("当前环境不支持 " + opName + "（需要打开 Barline 窗口，或此版本未包含该功能）");
    Json r = fn (args);
    return r.is_object() ? r : Json { { "result", r } };
}

Json forwardProjectService (const std::string& opName, const std::function<Json (const Project&, const Json&)>& fn,
                            const OpContext& ctx, const Json& args)
{
    if (! fn)
        throw EditError ("当前环境不支持 " + opName + "（需要打开 Barline 窗口，或此版本未包含该功能）");
    const auto project = ctx.session.projectFor (ctx.actor);
    Json resolved = args;
    if (const auto it = resolved.find ("tracks"); it != resolved.end())
        for (auto& t : *it)
            t = resolveTrack (*project, t);
    Json r = fn (*project, resolved);
    return r.is_object() ? r : Json { { "result", r } };
}

std::vector<OpSpec> buildOps()
{
    std::vector<OpSpec> ops;

    // --------------------------------------------------------- read-only
    ops.push_back ({
        "get_overview", "获取工程总览",
        "返回标题、版本号、小节数、时长、速度/拍号/调号/标记、草稿状态和每条轨的摘要。",
        schemaObj ({}), true, false,
        [] (OpContext& ctx, const Json&) -> Json
        {
            const auto proj = ctx.session.projectFor (ctx.actor);
            const TimeMap tm (*proj);
            const Tick endTick = proj->endTick();
            const int totalBars = endTick > 0 ? tm.barAt (endTick - 1) : 1;

            Json tempos = Json::array();
            for (const auto& t : proj->tempos)
                tempos.push_back ({ { "pos", formatBarBeatStr (tm, t.tick) }, { "bpm", t.bpm } });

            Json sigs = Json::array();
            for (const auto& s : proj->timeSigs)
                sigs.push_back ({ { "pos", formatBarBeatStr (tm, s.tick) }, { "num", s.num }, { "den", s.den } });

            Json keys = Json::array();
            for (const auto& k : proj->keySigs)
                keys.push_back ({ { "pos", formatBarBeatStr (tm, k.tick) },
                                  { "key", keyName (k.fifths, k.minor) },
                                  { "fifths", k.fifths }, { "minor", k.minor } });

            Json markers = Json::array();
            for (const auto& m : proj->markers)
                markers.push_back ({ { "id", m.id }, { "pos", formatBarBeatStr (tm, m.tick) }, { "text", m.text } });

            Json tracks = Json::array();
            for (const auto& tp : proj->tracks)
            {
                const auto& t = *tp;
                const auto stats = trackStats (*proj, t, 0, endTick + 1);
                Json arts = Json::array();
                for (std::size_t i = 0; i < t.arts.size(); ++i)
                {
                    arts.push_back ({
                        { "index", i },
                        { "name", t.arts[i].name },
                        { "sound", { { "library", t.arts[i].sound.library }, { "preset", t.arts[i].sound.preset } } }
                    });
                }
                Json active = Json::array();
                for (const auto& [a, b] : stats.activeBars)
                    active.push_back (Json::array ({ a, b }));

                Json range = stats.notes > 0
                    ? Json { { "low", pitchName (stats.low) }, { "high", pitchName (stats.high) },
                             { "low_midi", stats.low }, { "high_midi", stats.high } }
                    : Json (nullptr);

                tracks.push_back ({
                    { "id", t.id }, { "name", t.name }, { "family", familyName (t.family) },
                    { "drum", t.drum }, { "note_count", t.notes.size() },
                    { "pitch_range", range }, { "articulations", std::move (arts) },
                    { "mix", { { "gain_db", t.mix.gainDb }, { "pan", t.mix.pan },
                               { "reverb", t.mix.reverb }, { "mute", t.mix.mute }, { "solo", t.mix.solo } } },
                    { "active_bars", std::move (active) }
                });
            }

            return {
                { "title", proj->title },
                { "subtitle", proj->subtitle },
                { "composer", proj->composer },
                { "arranger", proj->arranger },
                { "ppq", proj->ppq },
                { "revision", ctx.session.revisionFor (ctx.actor) },
                { "bars", totalBars },
                { "duration_seconds", tm.tickToSeconds (static_cast<double> (endTick)) },
                { "master_gain_db", proj->masterGainDb },
                { "file", pathToUtf8 (ctx.currentFile) }, // empty while the project has never been saved
                { "dirty", ctx.session.dirty() },
                { "agent_mode", ctx.session.agentMode() == AgentMode::Draft ? "draft" : "direct" },
                { "has_draft", ctx.session.hasDraft() },
                { "tempos", std::move (tempos) },
                { "time_sigs", std::move (sigs) },
                { "key_sigs", std::move (keys) },
                { "markers", std::move (markers) },
                { "tracks", std::move (tracks) }
            };
        }
    });

    ops.push_back ({
        "get_notes", "读取音符文本",
        "以 NoteText 紧凑格式读取某条轨在 [from_bar, to_bar]（闭区间）内的音符。",
        schemaObj ({
            { "track", trackRefSchema ("轨道 id 或名称") },
            { "from_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "起始小节（从 1 开始，含）" } } },
            { "to_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "结束小节（含）" } } },
            { "with_ids", { { "type", "boolean" }, { "description", "是否附带音符 #id（开启时不合并和弦）" } } },
            { "max_lines", { { "type", "integer" }, { "minimum", 1 }, { "maximum", 20000 }, { "description", "最大输出行数，默认 2000" } } }
        }, Json::array ({ "track", "from_bar", "to_bar" })), true, false,
        [] (OpContext& ctx, const Json& args) -> Json
        {
            const auto proj = ctx.session.projectFor (ctx.actor);
            const Id id = resolveTrack (*proj, args["track"]);
            const auto [fromTick, toTick] = barRangeToTicks (*proj, args, false);
            NoteTextOptions opts;
            opts.withIds = args.value ("with_ids", false);
            opts.maxLines = args.value ("max_lines", std::size_t { 2000 });
            const auto tr = proj->findTrack (id);
            return {
                { "track_id", tr->id },
                { "track_name", tr->name },
                { "revision", ctx.session.revisionFor (ctx.actor) },
                { "text", formatNotes (*proj, *tr, fromTick, toTick, opts) }
            };
        }
    });

    ops.push_back ({
        "analyze", "分析调性、和弦与轨道统计",
        "对指定小节范围和轨道做 Krumhansl 调性估计、半小节和弦识别与各轨统计。",
        schemaObj ({
            { "from_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "起始小节（含），默认 1" } } },
            { "to_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "结束小节（含），默认曲尾" } } },
            { "tracks", { { "type", "array" }, { "items", trackRefSchema ("轨道 id 或名称") }, { "description", "只分析这些轨道（可选）" } } }
        }), true, false,
        [] (OpContext& ctx, const Json& args) -> Json
        {
            const auto proj = ctx.session.projectFor (ctx.actor);
            const auto [fromTick, toTick] = barRangeToTicks (*proj, args, true);
            TimeMap tm (*proj);

            Project filtered = *proj;
            if (args.contains ("tracks"))
            {
                filtered.tracks.clear();
                for (const auto& tref : args["tracks"])
                    filtered.tracks.push_back (proj->findTrack (resolveTrack (*proj, tref)));
            }

            const auto key = estimateKey (filtered, fromTick, toTick);
            const auto chords = estimateChords (filtered, fromTick, toTick);

            Json chordArr = Json::array();
            for (const auto& c : chords)
                chordArr.push_back ({
                    { "pos", formatBarBeatStr (tm, c.start) },
                    { "end_pos", formatBarBeatStr (tm, c.end) },
                    { "name", c.name }
                });

            Json statsArr = Json::array();
            for (const auto& tp : filtered.tracks)
            {
                const auto st = trackStats (*proj, *tp, fromTick, toTick);
                Json active = Json::array();
                for (const auto& [a, b] : st.activeBars)
                    active.push_back (Json::array ({ a, b }));
                statsArr.push_back ({
                    { "track_id", tp->id },
                    { "track_name", tp->name },
                    { "notes", st.notes },
                    { "low", st.notes > 0 ? Json (pitchName (st.low)) : Json (nullptr) },
                    { "high", st.notes > 0 ? Json (pitchName (st.high)) : Json (nullptr) },
                    { "max_polyphony", st.maxPolyphony },
                    { "notes_per_bar", st.notesPerBar },
                    { "active_bars", std::move (active) }
                });
            }

            return {
                { "key", { { "name", keyName (key.fifths, key.minor) },
                           { "name_zh", keyNameZh (key.fifths, key.minor) },
                           { "fifths", key.fifths }, { "minor", key.minor },
                           { "confidence", key.confidence } } },
                { "chords", std::move (chordArr) },
                { "tracks", std::move (statsArr) }
            };
        }
    });

    ops.push_back ({
        "get_history", "获取历史记录",
        "返回最近的撤销历史步骤与当前下标。",
        schemaObj ({
            { "limit", { { "type", "integer" }, { "minimum", 1 }, { "maximum", 500 }, { "description", "最多返回条数，默认 50" } } }
        }), true, false,
        [] (OpContext& ctx, const Json& args) -> Json
        {
            const auto& hist = ctx.session.history();
            const std::size_t limit = args.value ("limit", std::size_t { 50 });
            const std::size_t start = hist.size() > limit ? hist.size() - limit : 0;
            Json items = Json::array();
            for (std::size_t i = start; i < hist.size(); ++i)
            {
                const auto& e = hist[i];
                items.push_back ({
                    { "index", i },
                    { "revision", e.revision },
                    { "label", e.label },
                    { "actor", e.actor.kind == Actor::Kind::Agent ? ("agent:" + e.actor.name) : "user" },
                    { "unix_time", e.unixTime },
                    { "checkpoint", e.checkpoint },
                    { "tracks", e.tracks },
                    { "current", i == ctx.session.historyIndex() }
                });
            }
            return {
                { "index", ctx.session.historyIndex() },
                { "total", hist.size() },
                { "entries", std::move (items) }
            };
        }
    });

    ops.push_back ({
        "search_sounds", "搜索音色",
        "在已安装的音色里搜索，用于给 set_sound / add_track / add_articulation 找 {library, preset}。"
        "query 支持中英文乐器名（如 \"长笛\"、\"flute\"、\"二胡\"），多个词要同时满足；留空列出全部。返回音域 low/high，写音符时不要超出。",
        schemaObj ({
            { "query", { { "type", "string" }, { "description", "关键词，如 \"violin pizzicato\"" } } },
            { "family", { { "type", "string" }, { "enum", Json (kFamilyNames) }, { "description", "只看某一类乐器" } } },
            { "library", { { "type", "string" }, { "description", "只看某个来源，如 \"sf2:default\"" } } },
            { "limit", { { "type", "integer" }, { "minimum", 1 }, { "maximum", 200 }, { "description", "最多返回几条，默认 30" } } }
        }), true, false,
        [] (OpContext& ctx, const Json& args) { return forwardService ("search_sounds", ctx.services.searchSounds, args); }
    });

    ops.push_back ({
        "render_preview", "试渲染并测量",
        "把指定小节渲染成 WAV 并返回测量结果：整体响度（LUFS）、真峰值、每条轨的峰值和 RMS、超出音域的音符、没有声音的轨、削波警告。"
        "改完一段后用它检查平衡和错误。最长 180 秒；4 到 16 小节比较合适。",
        schemaObj ({
            { "from_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "起始小节（含）" } } },
            { "to_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "结束小节（含）" } } },
            { "tracks", { { "type", "array" }, { "items", trackRefSchema ("轨道 id 或名称") }, { "description", "只渲染这些轨（忽略静音和独奏）；省略则渲染整个混音" } } }
        }, Json::array ({ "from_bar", "to_bar" })), true, false,
        [] (OpContext& ctx, const Json& args) { return forwardProjectService ("render_preview", ctx.services.renderPreview, ctx, args); },
        true
    });

    ops.push_back ({
        "screenshot", "截取界面",
        "返回 Barline 窗口当前画面的图片，用来看清轨道布局、钢琴卷帘或乐谱排版。只在程序窗口打开时可用。",
        schemaObj ({
            { "view", { { "type", "string" }, { "enum", Json::array ({ "window", "timeline", "piano_roll", "mixer", "score" }) }, { "description", "截取哪一部分，默认 window" } } }
        }), true, false,
        [] (OpContext& ctx, const Json& args) { return forwardService ("screenshot", ctx.services.screenshot, args); }
    });

    // --------------------------------------------------------- song metadata
    ops.push_back ({
        "set_song", "修改曲目信息",
        "更新标题、副标题、作曲或编曲。",
        schemaObj ({
            { "title", { { "type", "string" }, { "description", "标题" } } },
            { "subtitle", { { "type", "string" }, { "description", "副标题" } } },
            { "composer", { { "type", "string" }, { "description", "作曲" } } },
            { "arranger", { { "type", "string" }, { "description", "编曲" } } },
            { "base_revision", baseRevProp() }
        }), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const auto res = ctx.session.edit ("修改曲目信息", ctx.actor, [&] (ProjectEditor& ed)
            {
                auto& m = ed.meta();
                if (args.contains ("title")) m.title = args["title"].get<std::string>();
                if (args.contains ("subtitle")) m.subtitle = args["subtitle"].get<std::string>();
                if (args.contains ("composer")) m.composer = args["composer"].get<std::string>();
                if (args.contains ("arranger")) m.arranger = args["arranger"].get<std::string>();
            }, optionalBaseRev (args));
            return editReply (res);
        }
    });

    ops.push_back ({
        "set_tempo", "设置速度",
        "在指定小节:拍添加或修改速度事件（BPM）。",
        schemaObj ({
            { "bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "小节号（从 1 开始）" } } },
            { "beat", { { "type", "number" }, { "minimum", 1.0 }, { "description", "拍号（从 1 开始），默认 1" } } },
            { "bpm", { { "type", "number" }, { "minimum", 1.0 }, { "maximum", 999.0 }, { "description", "每分钟四分音符数" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "bar", "bpm" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const int bar = args["bar"].get<int>();
            const double beat = args.value ("beat", 1.0);
            const double bpm = args["bpm"].get<double>();
            const auto res = ctx.session.edit ("设置速度", ctx.actor, [&] (ProjectEditor& ed)
            {
                TimeMap tm (ed.view());
                const Tick tick = tm.fromBarBeat (bar, beat);
                auto& list = ed.meta().tempos;
                auto it = std::find_if (list.begin(), list.end(), [tick] (const TempoEvent& e) { return e.tick == tick; });
                if (it != list.end()) it->bpm = bpm;
                else list.push_back ({ tick, bpm });
            }, optionalBaseRev (args));
            return editReply (res, { { "bpm", bpm } });
        }
    });

    ops.push_back ({
        "remove_tempo", "删除速度变化",
        "删除指定小节:拍的速度事件（不能删除开头 1:1）。",
        schemaObj ({
            { "bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "小节号（从 1 开始）" } } },
            { "beat", { { "type", "number" }, { "minimum", 1.0 }, { "description", "拍号（从 1 开始），默认 1" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "bar" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const int bar = args["bar"].get<int>();
            const double beat = args.value ("beat", 1.0);
            const auto res = ctx.session.edit ("删除速度事件", ctx.actor, [&] (ProjectEditor& ed)
            {
                TimeMap tm (ed.view());
                const Tick tick = tm.fromBarBeat (bar, beat);
                if (tick == 0)
                    throw EditError ("不能删除 1:1（tick 0）处的初始速度事件，请改用 set_tempo 修改");
                auto& list = ed.meta().tempos;
                const auto erased = std::erase_if (list, [tick] (const TempoEvent& e) { return e.tick == tick; });
                if (erased == 0)
                    throw EditError ("在 " + formatBarBeatStr (tm, tick) + " 处找不到速度事件");
            }, optionalBaseRev (args));
            return editReply (res);
        }
    });

    ops.push_back ({
        "set_time_signature", "设置拍号",
        "在指定小节开头设置或修改拍号。",
        schemaObj ({
            { "bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "小节号（从 1 开始）" } } },
            { "num", { { "type", "integer" }, { "minimum", 1 }, { "maximum", 32 }, { "description", "分子" } } },
            { "den", { { "type", "integer" }, { "enum", Json::array ({ 1, 2, 4, 8, 16, 32, 64 }) }, { "description", "分母" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "bar", "num", "den" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const int bar = args["bar"].get<int>();
            const int num = args["num"].get<int>();
            const int den = args["den"].get<int>();
            const auto res = ctx.session.edit ("设置拍号 " + std::to_string (num) + "/" + std::to_string (den), ctx.actor,
                [&] (ProjectEditor& ed)
                {
                    TimeMap tm (ed.view());
                    const Tick tick = tm.barStart (bar);
                    auto& list = ed.meta().timeSigs;
                    auto it = std::find_if (list.begin(), list.end(), [tick] (const TimeSigEvent& e) { return e.tick == tick; });
                    if (it != list.end()) { it->num = num; it->den = den; }
                    else list.push_back ({ tick, num, den });
                }, optionalBaseRev (args));
            return editReply (res);
        }
    });

    ops.push_back ({
        "set_key", "设置调号",
        "在指定小节开头设置调号，接受 \"C\"、\"Am\"、\"Bb major\"、\"A minor\" 等写法。",
        schemaObj ({
            { "bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "小节号（从 1 开始）" } } },
            { "key", { { "type", "string" }, { "minLength", 1 }, { "description", "调号名称" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "bar", "key" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const int bar = args["bar"].get<int>();
            const auto [fifths, minor] = parseKeyString (args["key"].get<std::string>());
            const auto res = ctx.session.edit ("设置调号 " + keyName (fifths, minor), ctx.actor, [&] (ProjectEditor& ed)
            {
                TimeMap tm (ed.view());
                const Tick tick = tm.barStart (bar);
                auto& list = ed.meta().keySigs;
                auto it = std::find_if (list.begin(), list.end(), [tick] (const KeySigEvent& e) { return e.tick == tick; });
                if (it != list.end()) { it->fifths = fifths; it->minor = minor; }
                else list.push_back ({ tick, fifths, minor });
            }, optionalBaseRev (args));
            return editReply (res, { { "key", keyName (fifths, minor) }, { "fifths", fifths }, { "minor", minor } });
        }
    });

    ops.push_back ({
        "add_marker", "添加标记",
        "在指定小节:拍添加段落或提示标记。",
        schemaObj ({
            { "bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "小节号（从 1 开始）" } } },
            { "beat", { { "type", "number" }, { "minimum", 1.0 }, { "description", "拍号（从 1 开始），默认 1" } } },
            { "text", { { "type", "string" }, { "minLength", 1 }, { "description", "标记文本" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "bar", "text" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const int bar = args["bar"].get<int>();
            const double beat = args.value ("beat", 1.0);
            const std::string text = args["text"].get<std::string>();
            Id markerId = 0;
            const auto res = ctx.session.edit ("添加标记：" + text, ctx.actor, [&] (ProjectEditor& ed)
            {
                TimeMap tm (ed.view());
                markerId = ed.newId();
                ed.meta().markers.push_back ({ markerId, tm.fromBarBeat (bar, beat), text });
            }, optionalBaseRev (args));
            return editReply (res, { { "marker_id", markerId } });
        }
    });

    ops.push_back ({
        "remove_marker", "删除标记",
        "按标记 id 或唯一文本删除标记。",
        schemaObj ({
            { "marker", { { "type", Json::array ({ "integer", "string" }) }, { "description", "标记 id 或文本" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "marker" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const Json target = args["marker"];
            const auto res = ctx.session.edit ("删除标记", ctx.actor, [&] (ProjectEditor& ed)
            {
                auto& list = ed.meta().markers;
                if (target.is_number_integer() || target.is_number_unsigned())
                {
                    const Id id = static_cast<Id> (target.get<std::int64_t>());
                    if (std::erase_if (list, [id] (const Marker& m) { return m.id == id; }) == 0)
                        throw EditError ("找不到标记 id=" + std::to_string (id));
                }
                else
                {
                    const std::string text = target.get<std::string>();
                    std::size_t count = 0;
                    for (const auto& m : list)
                        if (m.text == text) ++count;
                    if (count == 0)
                        throw EditError ("找不到标记 \"" + text + "\"");
                    if (count > 1)
                        throw EditError ("标记文本 \"" + text + "\" 不唯一，请改用 id 删除");
                    std::erase_if (list, [&] (const Marker& m) { return m.text == text; });
                }
            }, optionalBaseRev (args));
            return editReply (res);
        }
    });

    ops.push_back ({
        "set_master", "设置总音量",
        "调整主输出增益（dB，范围 -60..12）。",
        schemaObj ({
            { "gain_db", { { "type", "number" }, { "minimum", -60.0 }, { "maximum", 12.0 }, { "description", "增益（dB）" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "gain_db" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const float gain = static_cast<float> (args["gain_db"].get<double>());
            const auto res = ctx.session.edit ("调整总音量", ctx.actor, [&] (ProjectEditor& ed)
            {
                ed.meta().masterGainDb = gain;
            }, optionalBaseRev (args));
            return editReply (res, { { "gain_db", gain } });
        }
    });

    // --------------------------------------------------------- tracks
    ops.push_back ({
        "add_track", "添加轨道",
        "新建轨道，可同时指定家族、音色、打击乐标志、插入位置和初始 NoteText 音符。",
        schemaObj ({
            { "name", { { "type", "string" }, { "minLength", 1 }, { "description", "轨名" } } },
            { "family", { { "type", "string" }, { "description", "乐器家族（省略则按轨名猜测）" } } },
            { "sound", soundSchema ("初始音色引用") },
            { "drum", { { "type", "boolean" }, { "description", "是否为打击乐轨，默认 false" } } },
            { "index", { { "type", "integer" }, { "minimum", 0 }, { "description", "插入位置下标（省略则追加到末尾）" } } },
            { "notes", { { "type", "string" }, { "description", "可选的 NoteText 初始音符文本" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "name" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const std::string name = args["name"].get<std::string>();
            const bool drum = args.value ("drum", false);
            const Family family = args.contains ("family")
                ? parseFamilyStrict (args["family"].get<std::string>())
                : guessFamily (name, 0, drum);
            std::optional<SoundRef> sound;
            if (args.contains ("sound"))
                sound = parseAndCheckSound (args["sound"], ctx.services);
            const int index = args.value ("index", -1);
            Id createdId = 0;
            std::size_t addedNotes = 0;

            const auto res = ctx.session.edit ("添加轨道：" + name, ctx.actor, [&] (ProjectEditor& ed)
            {
                Track& t = ed.addTrack (name, index);
                createdId = t.id;
                t.family = family;
                t.drum = drum;
                if (drum)
                    t.notation.clef = Clef::Percussion;
                if (sound)
                    t.arts[0].sound = *sound;
                if (args.contains ("notes"))
                {
                    const auto parsed = parseNotes (ed.view(), t, args["notes"].get<std::string>());
                    for (const auto& n : parsed)
                        ed.addNote (createdId, n);
                    addedNotes = parsed.size();
                }
            }, optionalBaseRev (args));
            return editReply (res, { { "track_id", createdId }, { "added_notes", addedNotes } });
        }
    });

    ops.push_back ({
        "remove_track", "删除轨道",
        "删除指定轨道及其全部音符与控制事件。",
        schemaObj ({
            { "track", trackRefSchema ("轨道 id 或名称") },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "track" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            Id removedId = 0;
            std::string removedName;
            const auto res = ctx.session.edit ("删除轨道", ctx.actor, [&] (ProjectEditor& ed)
            {
                removedId = resolveTrack (ed.view(), args["track"]);
                removedName = ed.view().findTrack (removedId)->name;
                ed.removeTrack (removedId);
            }, optionalBaseRev (args));
            return editReply (res, { { "track_id", removedId }, { "track_name", removedName } });
        }
    });

    ops.push_back ({
        "move_track", "移动轨道顺序",
        "将轨道移动到指定下标位置（从 0 开始）。",
        schemaObj ({
            { "track", trackRefSchema ("轨道 id 或名称") },
            { "index", { { "type", "integer" }, { "minimum", 0 }, { "description", "目标下标（0 为最前）" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "track", "index" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const int target = args["index"].get<int>();
            const auto res = ctx.session.edit ("移动轨道", ctx.actor, [&] (ProjectEditor& ed)
            {
                const Id id = resolveTrack (ed.view(), args["track"]);
                if (target >= static_cast<int> (ed.view().tracks.size()))
                    throw EditError ("index 越界：" + std::to_string (target) + "（当前轨道数 "
                                     + std::to_string (ed.view().tracks.size()) + "）");
                ed.moveTrack (id, target);
            }, optionalBaseRev (args));
            return editReply (res);
        }
    });

    ops.push_back ({
        "update_track", "更新轨道属性",
        "修改轨名、家族、颜色、打击乐标志或记谱提示。",
        schemaObj ({
            { "track", trackRefSchema ("轨道 id 或名称") },
            { "name", { { "type", "string" }, { "minLength", 1 }, { "description", "新轨名" } } },
            { "family", { { "type", "string" }, { "enum", Json::array ({ "winds", "bowed", "keys", "plucked", "drums", "brass", "strings", "guitar", "bass", "synth", "voice", "other" }) }, { "description", "乐器家族" } } },
            { "color", { { "type", Json::array ({ "string", "integer" }) }, { "description", "#RRGGBB 或 0xRRGGBB（0 为自动）" } } },
            { "drum", { { "type", "boolean" }, { "description", "是否为打击乐轨" } } },
            { "clef", { { "type", "string" }, { "enum", Json::array ({ "auto", "treble", "bass", "alto", "tenor", "treble8va", "treble8vb", "bass8vb", "percussion" }) }, { "description", "谱号：auto/treble/bass/alto/tenor/treble8va/treble8vb/bass8vb/percussion" } } },
            { "staves", { { "type", "integer" }, { "minimum", 0 }, { "maximum", 2 }, { "description", "谱表数：0 自动、1 单行、2 双行" } } },
            { "transpose", { { "type", "integer" }, { "minimum", -24 }, { "maximum", 24 }, { "description", "记谱移调半音数（如 F 圆号为 7）" } } },
            { "short_name", { { "type", "string" }, { "description", "乐谱简称" } } },
            { "include_in_score", { { "type", "boolean" }, { "description", "是否包含在导出的乐谱中" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "track" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const auto res = ctx.session.edit ("更新轨道属性", ctx.actor, [&] (ProjectEditor& ed)
            {
                const Id id = resolveTrack (ed.view(), args["track"]);
                Track& t = ed.track (id);
                if (args.contains ("name")) t.name = args["name"].get<std::string>();
                if (args.contains ("family")) t.family = parseFamilyStrict (args["family"].get<std::string>());
                if (args.contains ("color")) t.color = parseColorVal (args["color"]);
                if (args.contains ("drum")) t.drum = args["drum"].get<bool>();
                if (args.contains ("clef")) t.notation.clef = parseClef (args["clef"].get<std::string>());
                if (args.contains ("staves")) t.notation.staves = args["staves"].get<int>();
                if (args.contains ("transpose")) t.notation.transpose = args["transpose"].get<int>();
                if (args.contains ("short_name")) t.notation.shortName = args["short_name"].get<std::string>();
                if (args.contains ("include_in_score")) t.notation.include = args["include_in_score"].get<bool>();
            }, optionalBaseRev (args));
            return editReply (res);
        }
    });

    ops.push_back ({
        "set_sound", "设置轨道音色",
        "为轨道的指定技法（默认第 0 个）指定音色引用。",
        schemaObj ({
            { "track", trackRefSchema ("轨道 id 或名称") },
            { "sound", soundSchema ("音色引用") },
            { "articulation", { { "type", Json::array ({ "integer", "string" }) }, { "description", "技法索引或名称（默认 0）" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "track", "sound" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const SoundRef sound = parseAndCheckSound (args["sound"], ctx.services);
            const auto res = ctx.session.edit ("设置音色", ctx.actor, [&] (ProjectEditor& ed)
            {
                const Id id = resolveTrack (ed.view(), args["track"]);
                Track& t = ed.track (id);
                const std::size_t aIdx = args.contains ("articulation") ? resolveArticulation (t, args["articulation"]) : 0;
                t.arts[aIdx].sound = sound;
            }, optionalBaseRev (args));
            return editReply (res);
        }
    });

    ops.push_back ({
        "add_articulation", "添加技法",
        "为轨道新增一种演奏技法与音色。",
        schemaObj ({
            { "track", trackRefSchema ("轨道 id 或名称") },
            { "name", { { "type", "string" }, { "minLength", 1 }, { "description", "技法名称，如 轮指、pizz" } } },
            { "sound", soundSchema ("音色引用") },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "track", "name", "sound" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const std::string name = args["name"].get<std::string>();
            const SoundRef sound = parseAndCheckSound (args["sound"], ctx.services);
            std::size_t newIdx = 0;
            const auto res = ctx.session.edit ("添加技法：" + name, ctx.actor, [&] (ProjectEditor& ed)
            {
                const Id id = resolveTrack (ed.view(), args["track"]);
                Track& t = ed.track (id);
                if (t.arts.size() >= 255)
                    throw EditError ("每条轨道最多支持 255 个技法");
                Articulation a;
                a.name = name;
                a.sound = sound;
                newIdx = t.arts.size();
                t.arts.push_back (std::move (a));
            }, optionalBaseRev (args));
            return editReply (res, { { "articulation_index", newIdx } });
        }
    });

    ops.push_back ({
        "rename_articulation", "重命名技法",
        "修改轨道上某个技法的名称；顺序、音色和音符都不变。",
        schemaObj ({
            { "track", trackRefSchema ("轨道 id 或名称") },
            { "articulation", { { "type", Json::array ({ "integer", "string" }) }, { "description", "技法索引或当前名称" } } },
            { "name", { { "type", "string" }, { "minLength", 1 }, { "description", "新名称" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "track", "articulation", "name" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const std::string name = args["name"].get<std::string>();
            const auto res = ctx.session.edit ("重命名技法：" + name, ctx.actor, [&] (ProjectEditor& ed)
            {
                Track& t = ed.track (resolveTrack (ed.view(), args["track"]));
                t.arts[resolveArticulation (t, args["articulation"])].name = name;
            }, optionalBaseRev (args));
            return editReply (res);
        }
    });

    ops.push_back ({
        "remove_articulation", "删除技法",
        "删除轨道上的某个技法；若有音符或控制事件正在使用，需提供 move_to。",
        schemaObj ({
            { "track", trackRefSchema ("轨道 id 或名称") },
            { "articulation", { { "type", Json::array ({ "integer", "string" }) }, { "description", "要删除的技法索引或名称" } } },
            { "move_to", { { "type", Json::array ({ "integer", "string" }) }, { "description", "将正在使用的音符迁往的目标技法" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "track", "articulation" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            std::size_t movedNotes = 0;
            const auto res = ctx.session.edit ("删除技法", ctx.actor, [&] (ProjectEditor& ed)
            {
                const Id id = resolveTrack (ed.view(), args["track"]);
                Track& t = ed.track (id);
                if (t.arts.size() <= 1)
                    throw EditError ("轨道至少需要保留一个技法，无法删除最后一个技法");
                const std::size_t rm = resolveArticulation (t, args["articulation"]);

                std::size_t noteUsers = 0;
                std::size_t ctrlUsers = 0;
                for (const auto& n : t.notes) if (n.art == rm) ++noteUsers;
                for (const auto& c : t.controls) if (c.art == rm) ++ctrlUsers;

                std::optional<std::size_t> dst;
                if (args.contains ("move_to"))
                {
                    const std::size_t rawDst = resolveArticulation (t, args["move_to"]);
                    if (rawDst == rm)
                        throw EditError ("move_to 不能指向正在删除的技法本身");
                    dst = rawDst > rm ? rawDst - 1 : rawDst;
                }
                else if (noteUsers > 0 || ctrlUsers > 0)
                {
                    throw EditError ("技法正在被 " + std::to_string (noteUsers) + " 个音符和 "
                                     + std::to_string (ctrlUsers) + " 个控制事件使用，请指定 move_to");
                }

                t.arts.erase (t.arts.begin() + static_cast<std::ptrdiff_t> (rm));
                for (auto& n : t.notes)
                {
                    if (n.art == rm) { n.art = static_cast<std::uint8_t> (*dst); ++movedNotes; }
                    else if (n.art > rm) --n.art;
                }
                for (auto& c : t.controls)
                {
                    if (c.art == rm) c.art = static_cast<std::uint8_t> (*dst);
                    else if (c.art > rm) --c.art;
                }
            }, optionalBaseRev (args));
            return editReply (res, { { "moved_notes", movedNotes } });
        }
    });

    ops.push_back ({
        "set_mix", "调整轨道混音",
        "设置轨道音量（dB）、声像、混响发送、静音与独奏。",
        schemaObj ({
            { "track", trackRefSchema ("轨道 id 或名称") },
            { "gain_db", { { "type", "number" }, { "minimum", -60.0 }, { "maximum", 12.0 }, { "description", "音量（dB）" } } },
            { "pan", { { "type", "number" }, { "minimum", -1.0 }, { "maximum", 1.0 }, { "description", "声像（-1 左 .. +1 右）" } } },
            { "reverb", { { "type", "number" }, { "minimum", 0.0 }, { "maximum", 1.0 }, { "description", "混响发送（0..1）" } } },
            { "mute", { { "type", "boolean" }, { "description", "静音" } } },
            { "solo", { { "type", "boolean" }, { "description", "独奏" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "track" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const auto res = ctx.session.edit ("调整混音", ctx.actor, [&] (ProjectEditor& ed)
            {
                const Id id = resolveTrack (ed.view(), args["track"]);
                Track& t = ed.track (id);
                if (args.contains ("gain_db")) t.mix.gainDb = static_cast<float> (args["gain_db"].get<double>());
                if (args.contains ("pan")) t.mix.pan = static_cast<float> (args["pan"].get<double>());
                if (args.contains ("reverb")) t.mix.reverb = static_cast<float> (args["reverb"].get<double>());
                if (args.contains ("mute")) t.mix.mute = args["mute"].get<bool>();
                if (args.contains ("solo")) t.mix.solo = args["solo"].get<bool>();
            }, optionalBaseRev (args));
            return editReply (res);
        }
    });

    // --------------------------------------------------------- notes
    ops.push_back ({
        "write_notes", "写入音符文本",
        "解析 NoteText 并写入轨道。mode=\"replace\" 时必须提供 from_bar/to_bar，且所有新音符起点必须落在该范围内。",
        schemaObj ({
            { "track", trackRefSchema ("轨道 id 或名称") },
            { "text", { { "type", "string" }, { "description", "NoteText 格式音符文本" } } },
            { "mode", { { "type", "string" }, { "enum", Json::array ({ "add", "replace" }) }, { "description", "add 追加或 replace 替换" } } },
            { "from_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "替换起始小节（replace 模式必填）" } } },
            { "to_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "替换结束小节（replace 模式必填）" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "track", "text", "mode" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const std::string mode = args["mode"].get<std::string>();
            const bool isReplace = mode == "replace";
            if (isReplace && (! args.contains ("from_bar") || ! args.contains ("to_bar")))
                throw EditError ("mode=\"replace\" 时必须同时指定 from_bar 和 to_bar");

            std::size_t added = 0;
            std::size_t removed = 0;
            const auto res = ctx.session.edit (isReplace ? "替换音符" : "添加音符", ctx.actor, [&] (ProjectEditor& ed)
            {
                const Id id = resolveTrack (ed.view(), args["track"]);
                Track& t = ed.track (id);
                const auto parsed = parseNotes (ed.view(), t, args["text"].get<std::string>());

                if (isReplace)
                {
                    const auto [fromTick, toTick] = barRangeToTicks (ed.view(), args, false);
                    TimeMap tm (ed.view());
                    for (const auto& n : parsed)
                    {
                        if (n.start < fromTick || n.start >= toTick)
                            throw EditError ("replace 模式下音符起点 " + formatBarBeatStr (tm, n.start)
                                             + " 超出范围 [" + std::to_string (args["from_bar"].get<int>())
                                             + ", " + std::to_string (args["to_bar"].get<int>()) + "]");
                    }
                    removed = std::erase_if (t.notes, [fromTick, toTick] (const Note& n)
                    {
                        return n.start >= fromTick && n.start < toTick;
                    });
                }

                for (const auto& n : parsed)
                    ed.addNote (id, n);
                added = parsed.size();
            }, optionalBaseRev (args));
            return editReply (res, { { "added", added }, { "removed", removed } });
        }
    });

    ops.push_back ({
        "delete_notes", "删除音符",
        "按小节范围、音符 id 列表或音高列表删除音符（至少提供一项条件，多条件取交集）。",
        schemaObj ({
            { "track", trackRefSchema ("轨道 id 或名称") },
            { "from_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "起始小节（含）" } } },
            { "to_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "结束小节（含）" } } },
            { "ids", { { "type", "array" }, { "items", { { "type", "integer" }, { "minimum", 1 } } }, { "description", "音符 id 列表" } } },
            { "pitches", { { "type", "array" }, { "items", { { "type", Json::array ({ "integer", "string" }) } } }, { "description", "MIDI 音高或音名列表" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "track" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const bool hasRange = args.contains ("from_bar") || args.contains ("to_bar");
            const bool hasIds = args.contains ("ids");
            const bool hasPitches = args.contains ("pitches");
            if (! hasRange && ! hasIds && ! hasPitches)
                throw EditError ("delete_notes 至少需要提供 from_bar/to_bar、ids 或 pitches 之一");

            std::unordered_set<Id> idSet;
            if (hasIds)
                for (const auto& v : args["ids"]) idSet.insert (static_cast<Id> (v.get<std::uint64_t>()));

            std::unordered_set<int> pitchSet;
            if (hasPitches)
                for (const auto& v : args["pitches"]) pitchSet.insert (parsePitchParam (v));

            std::size_t removed = 0;
            const auto res = ctx.session.edit ("删除音符", ctx.actor, [&] (ProjectEditor& ed)
            {
                const Id id = resolveTrack (ed.view(), args["track"]);
                Tick fromTick = 0;
                Tick toTick = std::numeric_limits<Tick>::max();
                if (hasRange)
                    std::tie (fromTick, toTick) = barRangeToTicks (ed.view(), args, true);

                Track& t = ed.track (id);
                removed = std::erase_if (t.notes, [&] (const Note& n)
                {
                    if (hasRange && (n.start < fromTick || n.start >= toTick)) return false;
                    if (hasIds && ! idSet.contains (n.id)) return false;
                    if (hasPitches && ! pitchSet.contains (n.pitch)) return false;
                    return true;
                });
            }, optionalBaseRev (args));
            return editReply (res, { { "removed", removed } });
        }
    });

    ops.push_back ({
        "update_notes", "批量修改音符",
        "按 ids 或 from_bar/to_bar 选择音符，执行移调、改力度、平移、缩放时值或换技法。",
        schemaObj ({
            { "track", trackRefSchema ("轨道 id 或名称") },
            { "ids", { { "type", "array" }, { "items", { { "type", "integer" }, { "minimum", 1 } } }, { "description", "音符 id 列表" } } },
            { "from_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "起始小节（含）" } } },
            { "to_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "结束小节（含）" } } },
            { "transpose", { { "type", "integer" }, { "minimum", -127 }, { "maximum", 127 }, { "description", "移调半音数" } } },
            { "velocity_set", { { "type", "integer" }, { "minimum", 1 }, { "maximum", 127 }, { "description", "直接设置力度" } } },
            { "velocity_add", { { "type", "integer" }, { "minimum", -127 }, { "maximum", 127 }, { "description", "力度加减（限幅 1..127）" } } },
            { "velocity_scale", { { "type", "number" }, { "minimum", 0.01 }, { "maximum", 10.0 }, { "description", "力度缩放系数（限幅 1..127）" } } },
            { "shift_beats", { { "type", "number" }, { "description", "平移拍数" } } },
            { "length_scale", { { "type", "number" }, { "minimum", 0.01 }, { "maximum", 100.0 }, { "description", "时值缩放系数" } } },
            { "articulation", { { "type", Json::array ({ "integer", "string" }) }, { "description", "目标技法索引或名称" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "track" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const bool hasRange = args.contains ("from_bar") || args.contains ("to_bar");
            const bool hasIds = args.contains ("ids");
            if (! hasRange && ! hasIds)
                throw EditError ("update_notes 需要指定 ids 或 from_bar/to_bar");

            std::unordered_set<Id> idSet;
            if (hasIds)
                for (const auto& v : args["ids"]) idSet.insert (static_cast<Id> (v.get<std::uint64_t>()));

            std::size_t updated = 0;
            const auto res = ctx.session.edit ("修改音符", ctx.actor, [&] (ProjectEditor& ed)
            {
                const Id id = resolveTrack (ed.view(), args["track"]);
                TimeMap tm (ed.view());
                Tick fromTick = 0;
                Tick toTick = std::numeric_limits<Tick>::max();
                if (hasRange)
                    std::tie (fromTick, toTick) = barRangeToTicks (ed.view(), args, true);

                Track& t = ed.track (id);
                std::optional<std::uint8_t> newArt;
                if (args.contains ("articulation"))
                    newArt = static_cast<std::uint8_t> (resolveArticulation (t, args["articulation"]));

                for (auto& n : t.notes)
                {
                    if (hasRange && (n.start < fromTick || n.start >= toTick)) continue;
                    if (hasIds && ! idSet.contains (n.id)) continue;

                    if (args.contains ("transpose"))
                    {
                        const int np = static_cast<int> (n.pitch) + args["transpose"].get<int>();
                        if (np < 0 || np > 127)
                            throw EditError ("移调后音高越界：" + std::to_string (np) + "（可接受 0..127）");
                        n.pitch = static_cast<std::uint8_t> (np);
                    }
                    if (args.contains ("velocity_set"))
                        n.vel = static_cast<std::uint8_t> (args["velocity_set"].get<int>());
                    if (args.contains ("velocity_add"))
                        n.vel = static_cast<std::uint8_t> (std::clamp (static_cast<int> (n.vel) + args["velocity_add"].get<int>(), 1, 127));
                    if (args.contains ("velocity_scale"))
                        n.vel = static_cast<std::uint8_t> (std::clamp (static_cast<int> (std::llround (n.vel * args["velocity_scale"].get<double>())), 1, 127));
                    if (args.contains ("shift_beats"))
                    {
                        const int bar = tm.barAt (n.start);
                        const Tick shift = static_cast<Tick> (std::llround (args["shift_beats"].get<double>() * static_cast<double> (tm.beatTicks (bar))));
                        const Tick nextStart = n.start + shift;
                        if (nextStart < 0)
                            throw EditError ("平移后音符起点小于 0 tick");
                        n.start = nextStart;
                    }
                    if (args.contains ("length_scale"))
                        n.dur = std::max<Tick> (1, static_cast<Tick> (std::llround (n.dur * args["length_scale"].get<double>())));
                    if (newArt)
                        n.art = *newArt;
                    ++updated;
                }
            }, optionalBaseRev (args));
            return editReply (res, { { "updated", updated } });
        }
    });

    ops.push_back ({
        "quantize", "量化音符",
        "将指定轨道和范围的音符对齐到网格（如 \"1/16\"、\"1/8T\"），支持力度 strength、摇摆 swing 和结尾对齐 ends。",
        schemaObj ({
            { "tracks", { { "type", "array" }, { "minItems", 1 }, { "items", trackRefSchema ("轨道 id 或名称") }, { "description", "目标轨道列表" } } },
            { "from_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "起始小节（含）" } } },
            { "to_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "结束小节（含）" } } },
            { "grid", { { "type", "string" }, { "description", "网格步长，如 1/4、1/8、1/16、1/8T、1/16." } } },
            { "strength", { { "type", "number" }, { "minimum", 0.0 }, { "maximum", 1.0 }, { "description", "量化强度，默认 1.0" } } },
            { "ends", { { "type", "boolean" }, { "description", "是否同时量化音符结束位置，默认 false" } } },
            { "swing", { { "type", "number" }, { "minimum", 0.0 }, { "maximum", 0.5 }, { "description", "奇数格后移比例，默认 0" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "tracks", "grid" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const std::string gridStr = args["grid"].get<std::string>();
            const double strength = args.value ("strength", 1.0);
            const bool ends = args.value ("ends", false);
            const double swing = args.value ("swing", 0.0);
            std::size_t affected = 0;

            const auto res = ctx.session.edit ("量化 " + gridStr, ctx.actor, [&] (ProjectEditor& ed)
            {
                const Tick gridTicks = parseGrid (gridStr, ed.view().ppq);
                const auto [fromTick, toTick] = barRangeToTicks (ed.view(), args, true);
                TimeMap tm (ed.view());

                auto snapTick = [&] (Tick t) -> Tick
                {
                    const int bar = tm.barAt (t);
                    const Tick bs = tm.barStart (bar);
                    const Tick rel = t - bs;
                    const std::int64_t step = static_cast<std::int64_t> (std::llround (static_cast<double> (rel) / static_cast<double> (gridTicks)));
                    double target = static_cast<double> (bs + step * gridTicks);
                    if (swing > 0.0 && (step & 1) != 0)
                        target += swing * static_cast<double> (gridTicks);
                    return std::max<Tick> (0, static_cast<Tick> (std::llround (static_cast<double> (t) + (target - static_cast<double> (t)) * strength)));
                };

                std::vector<Id> ids;
                std::unordered_set<Id> seen;
                for (const auto& tref : args["tracks"])
                {
                    const Id id = resolveTrack (ed.view(), tref);
                    if (seen.insert (id).second)
                        ids.push_back (id);
                }
                for (Id id : ids)
                {
                    Track& t = ed.track (id);
                    for (auto& n : t.notes)
                    {
                        if (n.start < fromTick || n.start >= toTick) continue;
                        const Tick oldStart = n.start;
                        const Tick oldEnd = n.end();
                        const Tick newStart = snapTick (oldStart);
                        Tick newEnd = ends ? snapTick (oldEnd) : (newStart + n.dur);
                        if (newEnd <= newStart)
                            newEnd = newStart + 1;
                        if (newStart != oldStart || newEnd != oldEnd)
                        {
                            n.start = newStart;
                            n.dur = newEnd - newStart;
                            ++affected;
                        }
                    }
                }
            }, optionalBaseRev (args));
            return editReply (res, { { "quantized", affected } });
        }
    });

    ops.push_back ({
        "humanize", "人性化微调",
        "按固定随机种子对音符起点与力度做微幅抖动；相同 seed 结果完全一致。",
        schemaObj ({
            { "tracks", { { "type", "array" }, { "minItems", 1 }, { "items", trackRefSchema ("轨道 id 或名称") }, { "description", "目标轨道列表" } } },
            { "from_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "起始小节（含）" } } },
            { "to_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "结束小节（含）" } } },
            { "timing_beats", { { "type", "number" }, { "minimum", 0.0 }, { "maximum", 1.0 }, { "description", "最大时间偏移（拍），默认 0.02" } } },
            { "velocity", { { "type", "integer" }, { "minimum", 0 }, { "maximum", 64 }, { "description", "最大力度偏移，默认 6" } } },
            { "seed", { { "type", "integer" }, { "minimum", 0 }, { "description", "随机种子，默认 1" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "tracks" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const double timingBeats = args.value ("timing_beats", 0.02);
            const int velAmt = args.value ("velocity", 6);
            std::uint64_t rng = args.value ("seed", std::uint64_t { 1 });
            std::size_t affected = 0;

            const auto res = ctx.session.edit ("人性化微调", ctx.actor, [&] (ProjectEditor& ed)
            {
                const auto [fromTick, toTick] = barRangeToTicks (ed.view(), args, true);
                TimeMap tm (ed.view());
                std::vector<Id> ids;
                std::unordered_set<Id> seen;
                for (const auto& tref : args["tracks"])
                {
                    const Id id = resolveTrack (ed.view(), tref);
                    if (seen.insert (id).second)
                        ids.push_back (id);
                }
                for (Id id : ids)
                {
                    Track& t = ed.track (id);
                    for (auto& n : t.notes)
                    {
                        if (n.start < fromTick || n.start >= toTick) continue;
                        if (timingBeats > 0.0)
                        {
                            const Tick maxOff = static_cast<Tick> (std::llround (timingBeats * static_cast<double> (tm.beatTicks (tm.barAt (n.start)))));
                            const Tick dt = static_cast<Tick> (std::llround (randUnit (rng) * static_cast<double> (maxOff)));
                            n.start = std::max<Tick> (0, n.start + dt);
                        }
                        if (velAmt > 0)
                        {
                            const int dv = static_cast<int> (std::llround (randUnit (rng) * static_cast<double> (velAmt)));
                            n.vel = static_cast<std::uint8_t> (std::clamp (static_cast<int> (n.vel) + dv, 1, 127));
                        }
                        ++affected;
                    }
                }
            }, optionalBaseRev (args));
            return editReply (res, { { "affected", affected } });
        }
    });

    ops.push_back ({
        "copy_notes", "复制音符片段",
        "将源轨道 [from_bar, to_bar] 的音符复制到目标轨道 at_bar 处，支持移调与 add/replace。",
        schemaObj ({
            { "from_track", trackRefSchema ("源轨道 id 或名称") },
            { "from_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "源起始小节（含）" } } },
            { "to_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "源结束小节（含）" } } },
            { "to_track", trackRefSchema ("目标轨道 id 或名称") },
            { "at_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "目标起始小节" } } },
            { "transpose", { { "type", "integer" }, { "minimum", -127 }, { "maximum", 127 }, { "description", "可选移调半音数" } } },
            { "mode", { { "type", "string" }, { "enum", Json::array ({ "add", "replace" }) }, { "description", "add 追加或 replace 覆盖" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "from_track", "from_bar", "to_bar", "to_track", "at_bar", "mode" })), false, false,
        [] (OpContext& ctx, const Json& args)
        {
            const int transpose = args.value ("transpose", 0);
            const bool isReplace = args["mode"].get<std::string>() == "replace";
            const int atBar = args["at_bar"].get<int>();
            std::size_t copied = 0;

            const auto res = ctx.session.edit ("复制音符", ctx.actor, [&] (ProjectEditor& ed)
            {
                const Id srcId = resolveTrack (ed.view(), args["from_track"]);
                const Id dstId = resolveTrack (ed.view(), args["to_track"]);
                const auto [fromTick, toTick] = barRangeToTicks (ed.view(), args, false);
                TimeMap tm (ed.view());
                const Tick dstStart = tm.barStart (atBar);
                const Tick dstEnd = dstStart + (toTick - fromTick);

                // Copy source notes before mutating destination (srcId may equal dstId).
                std::vector<Note> srcNotes;
                for (const auto& n : ed.view().findTrack (srcId)->notes)
                    if (n.start >= fromTick && n.start < toTick)
                        srcNotes.push_back (n);

                Track& dst = ed.track (dstId);
                if (isReplace)
                {
                    std::erase_if (dst.notes, [dstStart, dstEnd] (const Note& n)
                    {
                        return n.start >= dstStart && n.start < dstEnd;
                    });
                }

                const std::size_t dstArts = dst.arts.size();
                for (Note n : srcNotes)
                {
                    const int np = static_cast<int> (n.pitch) + transpose;
                    if (np < 0 || np > 127)
                        throw EditError ("复制移调后音高越界：" + std::to_string (np) + "（可接受 0..127）");
                    n.pitch = static_cast<std::uint8_t> (np);
                    n.start = dstStart + (n.start - fromTick);
                    if (n.art >= dstArts)
                        n.art = 0;
                    ed.addNote (dstId, n);
                    ++copied;
                }
            }, optionalBaseRev (args));
            return editReply (res, { { "copied", copied } });
        }
    });

    // --------------------------------------------------------- batch & history
    ops.push_back ({
        "batch", "原子批量执行命令",
        "在事务中按顺序执行多条修改命令（及 get_notes/analyze），全部成功则合并为一个撤销步骤；任意一步失败整体回滚。",
        schemaObj ({
            { "steps", {
                { "type", "array" },
                { "minItems", 1 },
                { "description", "待执行步骤数组" },
                { "items", schemaObj ({
                    { "op", { { "type", "string" }, { "minLength", 1 }, { "description", "命令名" } } },
                    { "args", { { "type", "object" }, { "description", "命令参数对象" } } }
                }, Json::array ({ "op" })) }
            } },
            { "dry_run", { { "type", "boolean" }, { "description", "仅试运行并返回统计与受影响轨道，不提交修改" } } },
            { "label", { { "type", "string" }, { "description", "合并后的撤销步骤标签" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "steps" })), false, false,
        [] (OpContext& ctx, const Json& args) -> Json
        {
            const auto baseRev = optionalBaseRev (args);
            const std::uint64_t curRev = ctx.session.revisionFor (ctx.actor);
            if (baseRev && *baseRev != curRev)
                throw EditError ("文档自 revision " + std::to_string (*baseRev) + " 起已变化（当前 revision 为 "
                                 + std::to_string (curRev) + "）");

            const bool dryRun = args.value ("dry_run", false);
            const std::string label = args.value ("label", std::string { "批量编辑" });
            const auto& steps = args["steps"];
            const auto baseSnap = ctx.session.projectFor (ctx.actor);

            Session scratch;
            scratch.replace (baseSnap, "batch");
            OpContext subCtx { scratch, ctx.services, Actor::user(), ctx.currentFile };

            Json results = Json::array();
            for (std::size_t i = 0; i < steps.size(); ++i)
            {
                const std::string stepOp = steps[i]["op"].get<std::string>();
                if (! batchAllowedOps().contains (stepOp))
                    throw EditError ("第 " + std::to_string (i + 1) + " 步（" + stepOp + "）不允许在 batch 中执行");
                const Json subArgs = steps[i].contains ("args") ? steps[i]["args"] : Json::object();
                Json r = runOp (subCtx, stepOp, subArgs);
                if (! r.value ("ok", false))
                    throw EditError ("第 " + std::to_string (i + 1) + " 步（" + stepOp + "）失败："
                                     + r.value ("error", std::string { "未知错误" }));
                r.erase ("revision"); // counts inside the scratch session; only the batch's own revision is real
                r.erase ("to_draft");
                results.push_back (std::move (r));
            }

            const auto finalSnap = scratch.project();
            const auto changedIds = changedTracks (*baseSnap, *finalSnap);
            const bool anyChange = ! sameContent (*baseSnap, *finalSnap);

            if (dryRun)
            {
                return {
                    { "revision", curRev },
                    { "changed", anyChange },
                    { "to_draft", false },
                    { "dry_run", true },
                    { "steps_run", steps.size() },
                    { "tracks", changedIds },
                    { "results", std::move (results) }
                };
            }

            const auto res = ctx.session.edit (label, ctx.actor, [&] (ProjectEditor& ed)
            {
                ed.meta() = *finalSnap;
            }, baseRev);
            return editReply (res, {
                { "steps_run", steps.size() },
                { "tracks", changedIds },
                { "results", std::move (results) }
            });
        }
    });

    ops.push_back ({
        "undo", "撤销上一步",
        "撤销上一步修改。Agent 在草稿模式下撤销草稿最后一步；直接模式下仅当最近一步为 Agent 所做时才允许。",
        schemaObj ({}), false, false,
        [] (OpContext& ctx, const Json&) -> Json
        {
            if (ctx.actor.kind == Actor::Kind::Agent)
            {
                if (ctx.session.agentMode() == AgentMode::Draft && ctx.session.hasDraft())
                {
                    const bool ok = ctx.session.undoDraft();
                    return { { "revision", ctx.session.revisionFor (ctx.actor) }, { "changed", ok }, { "to_draft", true } };
                }
                const auto idx = ctx.session.historyIndex();
                if (idx > 0 && ctx.session.history()[idx].actor.kind != Actor::Kind::Agent)
                    throw EditError ("无法撤销：最近一步修改是用户做的，Agent 只能撤销自己做的修改");
            }
            if (! ctx.session.undo())
                throw EditError ("没有可以撤销的修改");
            return { { "revision", ctx.session.revision() }, { "changed", true }, { "to_draft", false } };
        }
    });

    ops.push_back ({
        "redo", "重做下一步",
        "重做刚撤销的修改（仅主文档）。",
        schemaObj ({}), false, false,
        [] (OpContext& ctx, const Json&) -> Json
        {
            if (ctx.actor.kind == Actor::Kind::Agent && ctx.session.agentMode() == AgentMode::Draft && ctx.session.hasDraft())
                throw EditError ("草稿模式不支持 redo");
            if (! ctx.session.canRedo())
                throw EditError ("没有可以重做的修改");
            if (ctx.actor.kind == Actor::Kind::Agent
                && ctx.session.history()[ctx.session.historyIndex() + 1].actor.kind != Actor::Kind::Agent)
                throw EditError ("无法重做：下一步修改是用户做的，由用户决定是否重做");
            ctx.session.redo();
            return { { "revision", ctx.session.revision() }, { "changed", true }, { "to_draft", false } };
        }
    });

    ops.push_back ({
        "checkpoint", "命名检查点",
        "给当前历史状态命名，便于之后 restore_checkpoint 恢复。",
        schemaObj ({
            { "name", { { "type", "string" }, { "minLength", 1 }, { "description", "检查点名称" } } }
        }, Json::array ({ "name" })), false, false,
        [] (OpContext& ctx, const Json& args) -> Json
        {
            const std::string name = args["name"].get<std::string>();
            ctx.session.checkpoint (name);
            return { { "revision", ctx.session.revision() }, { "changed", false }, { "to_draft", false }, { "checkpoint", name } };
        }
    });

    ops.push_back ({
        "restore_checkpoint", "恢复检查点",
        "将文档恢复到指定检查点（作为一条新的可撤销步骤）。",
        schemaObj ({
            { "name", { { "type", "string" }, { "minLength", 1 }, { "description", "检查点名称" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "name" })), false, false,
        [] (OpContext& ctx, const Json& args) -> Json
        {
            const std::string name = args["name"].get<std::string>();
            const auto& hist = ctx.session.history();
            std::optional<std::size_t> found;
            for (std::size_t i = hist.size(); i-- > 0;)
            {
                if (hist[i].checkpoint == name)
                {
                    found = i;
                    break;
                }
            }
            if (! found)
                throw EditError ("找不到名为 \"" + name + "\" 的检查点");

            if (ctx.actor.kind == Actor::Kind::Agent && ctx.session.agentMode() == AgentMode::Draft)
            {
                const auto target = hist[*found].after;
                const auto res = ctx.session.edit ("恢复检查点：" + name, ctx.actor, [&] (ProjectEditor& ed)
                {
                    ed.meta() = *target;
                }, optionalBaseRev (args));
                return editReply (res, { { "checkpoint", name } });
            }

            if (const auto rev = optionalBaseRev (args); rev && *rev != ctx.session.revision())
                throw EditError ("文档自 revision " + std::to_string (*rev) + " 起已变化（当前 revision 为 "
                                 + std::to_string (ctx.session.revision()) + "），请重新读取后再恢复");
            const bool ok = ctx.session.restore (*found, ctx.actor);
            return { { "revision", ctx.session.revision() }, { "changed", ok }, { "to_draft", false }, { "checkpoint", name } };
        }
    });

    // --------------------------------------------------------- project files & MIDI
    ops.push_back ({
        "new_project", "新建空白工程",
        "替换当前文档为空白工程（Agent 在有未保存修改时会被拒绝）。",
        schemaObj ({}), false, false,
        [] (OpContext& ctx, const Json&) -> Json
        {
            ensureCleanForAgentReplace (ctx);
            ctx.session.replace (std::make_shared<Project>(), "新建工程");
            ctx.currentFile.clear();
            return { { "revision", ctx.session.revision() }, { "changed", true }, { "to_draft", false } };
        }
    });

    ops.push_back ({
        "open_project", "打开工程文件",
        "读取 .barline 工程文件并替换当前文档（Agent 在有未保存修改时会被拒绝）。",
        schemaObj ({
            { "path", { { "type", "string" }, { "minLength", 1 }, { "description", "工程文件路径" } } }
        }, Json::array ({ "path" })), false, false,
        [] (OpContext& ctx, const Json& args) -> Json
        {
            ensureCleanForAgentReplace (ctx);
            const auto path = utf8ToPath (args["path"].get<std::string>());
            const auto proj = loadProject (path);
            ctx.session.replace (proj, "打开工程");
            ctx.currentFile = path;
            return {
                { "revision", ctx.session.revision() },
                { "changed", true },
                { "to_draft", false },
                { "path", pathToUtf8 (path) },
                { "tracks", proj->tracks.size() },
                { "notes", proj->noteCount() }
            };
        }
    });

    ops.push_back ({
        "save_project", "保存工程文件",
        "将当前主工程保存为 .barline JSON 文件。",
        schemaObj ({
            { "path", { { "type", "string" }, { "minLength", 1 }, { "description", "另存为的完整路径，如 D:/music/song.barline；省略则保存到当前文件" } } },
            { "overwrite", overwriteProp() }
        }), false, false,
        [] (OpContext& ctx, const Json& args) -> Json
        {
            const auto path = args.contains ("path") ? utf8ToPath (args["path"].get<std::string>()) : ctx.currentFile;
            if (path.empty())
                throw EditError ("未指定保存路径，且当前工程尚未关联文件");
            if (path != ctx.currentFile)
                checkOverwrite (path, args);
            saveProject (*ctx.session.project(), path);
            ctx.session.markSaved();
            ctx.currentFile = path;
            return { { "revision", ctx.session.revision() }, { "changed", false }, { "to_draft", false }, { "path", pathToUtf8 (path) } };
        }
    });

    ops.push_back ({
        "import_midi", "导入 MIDI 文件",
        "mode=\"new\" 替换当前工程（Agent 在有未保存修改时会被拒绝）；mode=\"append\" 按当前工程 PPQ 换算并追加轨道。",
        schemaObj ({
            { "path", { { "type", "string" }, { "minLength", 1 }, { "description", "MIDI 文件路径" } } },
            { "mode", { { "type", "string" }, { "enum", Json::array ({ "new", "append" }) }, { "description", "new 新建工程或 append 追加轨道" } } },
            { "base_revision", baseRevProp() }
        }, Json::array ({ "path", "mode" })), false, false,
        [] (OpContext& ctx, const Json& args) -> Json
        {
            const auto path = utf8ToPath (args["path"].get<std::string>());
            const std::string mode = args["mode"].get<std::string>();
            MidiImportReport report;

            if (mode == "new")
            {
                ensureCleanForAgentReplace (ctx);
                ProjectPtr proj = importMidiFile (path, &report);
                if (proj->title.empty()) // most MIDI files carry no title, and a score needs one
                {
                    auto named = std::make_shared<Project> (*proj);
                    named->title = pathToUtf8 (path.stem());
                    proj = std::move (named);
                }
                ctx.session.replace (proj, "导入 MIDI");
                ctx.currentFile.clear();
                return {
                    { "revision", ctx.session.revision() },
                    { "changed", true },
                    { "to_draft", false },
                    { "tracks", proj->tracks.size() },
                    { "notes", proj->noteCount() },
                    { "ppq", proj->ppq },
                    { "warnings", report.warnings }
                };
            }

            const auto imported = importMidiFile (path, &report);
            std::size_t addedTracks = 0;
            std::size_t addedNotes = 0;
            const auto res = ctx.session.edit ("追加导入 MIDI", ctx.actor, [&] (ProjectEditor& ed)
            {
                const int srcPpq = imported->ppq;
                const int dstPpq = ed.view().ppq;
                for (const auto& srcPtr : imported->tracks)
                {
                    Track& dst = ed.addTrack (srcPtr->name);
                    dst.family = srcPtr->family;
                    dst.color = srcPtr->color;
                    dst.drum = srcPtr->drum;
                    dst.arts = srcPtr->arts;
                    dst.mix = srcPtr->mix;
                    dst.notation = srcPtr->notation;
                    dst.laneHeight = srcPtr->laneHeight;
                    for (const auto& c : srcPtr->controls)
                        dst.controls.push_back ({ scaleTick (c.tick, srcPpq, dstPpq), c.kind, c.value, c.art });
                    for (const auto& n : srcPtr->notes)
                    {
                        Note scaled = n;
                        scaled.start = std::max<Tick> (0, scaleTick (n.start, srcPpq, dstPpq));
                        scaled.dur = std::max<Tick> (1, scaleTick (n.dur, srcPpq, dstPpq));
                        ed.addNote (dst.id, scaled);
                        ++addedNotes;
                    }
                    ++addedTracks;
                }
            }, optionalBaseRev (args));
            return editReply (res, {
                { "tracks", addedTracks },
                { "notes", addedNotes },
                { "warnings", report.warnings }
            });
        }
    });

    ops.push_back ({
        "export_midi", "导出 MIDI 文件",
        "将当前工程导出为标准 MIDI Format 1 文件。",
        schemaObj ({
            { "path", { { "type", "string" }, { "minLength", 1 }, { "description", "完整路径，如 D:/music/song.mid" } } },
            { "overwrite", overwriteProp() }
        }, Json::array ({ "path" })), true, false,
        [] (OpContext& ctx, const Json& args) -> Json
        {
            const auto path = utf8ToPath (args["path"].get<std::string>());
            checkOverwrite (path, args);
            const auto proj = ctx.session.projectFor (ctx.actor);
            exportMidiFile (*proj, path);
            return { { "path", pathToUtf8 (path) }, { "tracks", proj->tracks.size() }, { "notes", proj->noteCount() } };
        }
    });

    // --------------------------------------------------------- external services
    ops.push_back ({
        "export_audio", "导出音频",
        "把整首或指定小节渲染成音频文件，可同时导出分轨。返回写出的文件、时长、响度和警告。",
        schemaObj ({
            { "path", { { "type", "string" }, { "minLength", 1 }, { "description", "完整路径，如 D:/music/song.wav" } } },
            { "format", { { "type", "string" }, { "enum", Json::array ({ "wav", "wav32", "flac", "mp3" }) }, { "description", "wav = 24 位（默认），wav32 = 32 位浮点，flac = 24 位无损，mp3 = 320 kbps" } } },
            { "sample_rate", { { "type", "integer" }, { "enum", Json::array ({ 44100, 48000, 96000 }) }, { "description", "采样率，默认 48000" } } },
            { "from_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "起始小节，默认 1" } } },
            { "to_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "结束小节（含），默认到结尾" } } },
            { "tracks", { { "type", "array" }, { "items", trackRefSchema ("轨道 id 或名称") }, { "description", "只导出这些轨（忽略静音和独奏）" } } },
            { "stems", { { "type", "boolean" }, { "description", "同时为每条轨写一个文件，文件名后加 _轨名" } } },
            { "normalize_db", { { "type", "number" }, { "minimum", -24 }, { "maximum", 0 }, { "description", "把混音的真峰值调到这个值（dBTP），如 -1；省略则不调整" } } },
            { "overwrite", overwriteProp() }
        }, Json::array ({ "path" })), true, false,
        [] (OpContext& ctx, const Json& args) { return forwardProjectService ("export_audio", ctx.services.exportAudio, ctx, args); },
        true
    });

    ops.push_back ({
        "export_score", "导出乐谱",
        "把工程排成五线谱或简谱并写成文件。总谱包含所选的全部轨；parts 为 true 时再为每条轨写一份分谱。简谱用首调记谱，小调写成关系大调（A 小调写 1=C）。",
        schemaObj ({
            { "path", { { "type", "string" }, { "minLength", 1 }, { "description", "完整路径，如 D:/music/song.pdf" } } },
            { "notation", { { "type", "string" }, { "enum", Json::array ({ "staff", "jianpu" }) }, { "description", "staff = 五线谱（默认），jianpu = 简谱" } } },
            { "format", { { "type", "string" }, { "enum", Json::array ({ "pdf", "svg", "musicxml" }) }, { "description", "默认 pdf；musicxml 只有五线谱，可在 MuseScore、Sibelius 等软件里打开" } } },
            { "tracks", { { "type", "array" }, { "items", trackRefSchema ("轨道 id 或名称") }, { "description", "只包含这些轨；省略则为全部参与制谱的轨" } } },
            { "parts", { { "type", "boolean" }, { "description", "同时导出分谱" } } },
            { "from_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "起始小节，默认 1" } } },
            { "to_bar", { { "type", "integer" }, { "minimum", 1 }, { "description", "结束小节（含），默认到结尾" } } },
            { "chord_symbols", { { "type", "boolean" }, { "description", "在谱上标注和弦" } } },
            { "fixed_do", { { "type", "boolean" }, { "description", "简谱改用固定调（1 永远是 C）" } } },
            { "overwrite", overwriteProp() }
        }, Json::array ({ "path" })), true, false,
        [] (OpContext& ctx, const Json& args)
        {
            if (args.value ("notation", "staff") == "jianpu" && args.value ("format", "pdf") == "musicxml")
                throw EditError ("简谱不能导出为 musicxml，请用 pdf 或 svg");
            return forwardProjectService ("export_score", ctx.services.exportScore, ctx, args);
        },
        true
    });

    ops.push_back ({
        "transport", "控制播放",
        "播放、停止、切换或跳到某个小节，让用户听到结果。只在程序窗口打开时可用；播放会发出声音，除非用户想听，不要主动播放。",
        schemaObj ({
            { "action", { { "type", "string" }, { "enum", Json::array ({ "play", "stop", "toggle", "seek" }) }, { "description", "动作" } } },
            { "bar", { { "type", "number" }, { "minimum", 1.0 }, { "description", "先跳到这个小节，如 17 或 17.5；seek 必填，play 可选" } } }
        }, Json::array ({ "action" })), true, false,
        [] (OpContext& ctx, const Json& args) { return forwardService ("transport", ctx.services.transport, args); }
    });

    ops.push_back ({
        "suggest_sound_download", "建议下载免费音源",
        "找不到合适的音色时，向用户建议从免费音源目录下载。你不能自己开始下载：程序会显示建议，由用户决定。",
        schemaObj ({
            { "query", { { "type", "string" }, { "minLength", 1 }, { "description", "乐器名，如 \"竖琴\" 或 \"harp\"" } } },
            { "reason", { { "type", "string" }, { "minLength", 1 }, { "description", "一句话说明为什么需要，会显示给用户" } } }
        }, Json::array ({ "query", "reason" })), true, false,
        [] (OpContext& ctx, const Json& args) { return forwardService ("suggest_sound_download", ctx.services.suggestDownload, args); }
    });

    // --------------------------------------------------------- user-only
    ops.push_back ({
        "set_agent_mode", "设置 Agent 编辑模式",
        "仅限用户调用：切换 direct（直接修改）或 draft（草稿分支）。",
        schemaObj ({
            { "mode", { { "type", "string" }, { "enum", Json::array ({ "direct", "draft" }) }, { "description", "Agent 模式" } } }
        }, Json::array ({ "mode" })), false, true,
        [] (OpContext& ctx, const Json& args) -> Json
        {
            const std::string m = args["mode"].get<std::string>();
            ctx.session.setAgentMode (m == "draft" ? AgentMode::Draft : AgentMode::Direct);
            return { { "revision", ctx.session.revision() }, { "changed", true }, { "to_draft", false }, { "mode", m } };
        }
    });

    ops.push_back ({
        "accept_draft", "采用 Agent 草稿",
        "仅限用户调用：按轨道单元合并当前草稿到主文档，有冲突时需用 take_draft/take_main 指定。",
        schemaObj ({
            { "take_draft", { { "type", "array" }, { "items", { { "type", "integer" }, { "minimum", 0 } } }, { "description", "冲突时采用草稿版本的单元 id（0 表示曲目级）" } } },
            { "take_main", { { "type", "array" }, { "items", { { "type", "integer" }, { "minimum", 0 } } }, { "description", "冲突时保留主文档版本的单元 id（0 表示曲目级）" } } }
        }), false, true,
        [] (OpContext& ctx, const Json& args) -> Json
        {
            std::vector<Id> takeDraft;
            std::vector<Id> takeMain;
            if (args.contains ("take_draft"))
                for (const auto& v : args["take_draft"]) takeDraft.push_back (static_cast<Id> (v.get<std::uint64_t>()));
            if (args.contains ("take_main"))
                for (const auto& v : args["take_main"]) takeMain.push_back (static_cast<Id> (v.get<std::uint64_t>()));
            ctx.session.acceptDraft (takeDraft, takeMain);
            return { { "revision", ctx.session.revision() }, { "changed", true }, { "to_draft", false } };
        }
    });

    ops.push_back ({
        "discard_draft", "放弃 Agent 草稿",
        "仅限用户调用：丢弃当前草稿分支。",
        schemaObj ({}), false, true,
        [] (OpContext& ctx, const Json&) -> Json
        {
            const bool had = ctx.session.hasDraft();
            ctx.session.discardDraft();
            return { { "revision", ctx.session.revision() }, { "changed", had }, { "to_draft", false } };
        }
    });

    return ops;
}

} // namespace

const std::vector<OpSpec>& allOps()
{
    static const std::vector<OpSpec> kOps = buildOps();
    return kOps;
}

const OpSpec* findOp (const std::string& name)
{
    for (const auto& op : allOps())
        if (op.name == name)
            return &op;
    return nullptr;
}

Json runOp (OpContext& ctx, const std::string& name, const Json& args)
{
    try
    {
        const OpSpec* op = findOp (name);
        if (! op)
            return { { "ok", false }, { "error", "未知命令：" + name } };

        if (op->userOnly && ctx.actor.kind == Actor::Kind::Agent)
            return { { "ok", false }, { "error", "命令 " + name + " 仅限用户调用，Agent 无权执行" } };

        if (! args.is_object())
            return { { "ok", false }, { "error", "参数必须是 JSON 对象，收到：" + jsonTypeName (args) } };

        validateSchema (args, op->schema, "");
        Json result = op->run (ctx, args);
        if (! result.is_object())
            result = Json { { "result", std::move (result) } };
        result["ok"] = true;
        return result;
    }
    catch (const EditError& e)
    {
        return { { "ok", false }, { "error", e.what() } };
    }
    catch (const std::exception& e)
    {
        return { { "ok", false }, { "error", e.what() } };
    }
}

} // namespace bl
