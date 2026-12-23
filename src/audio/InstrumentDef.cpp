#include "InstrumentDef.h"

#include "core/Model.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <fstream>
#include <map>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace bl
{
namespace
{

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

std::string trim (std::string_view sv)
{
    while (! sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n'))
        sv.remove_prefix (1);
    while (! sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n'))
        sv.remove_suffix (1);
    return std::string (sv);
}

std::string normalizeSlashes (std::string s)
{
    std::replace (s.begin(), s.end(), '\\', '/');
    return s;
}

bool isIdentChar (char ch)
{
    return std::isalnum (static_cast<unsigned char> (ch)) || ch == '_';
}

bool isIdentStart (char ch)
{
    return std::isalpha (static_cast<unsigned char> (ch)) || ch == '_';
}

bool isAudioExtension (const std::filesystem::path& path)
{
    const auto ext = toLowerAscii (pathToUtf8 (path.extension()));
    return ext == ".wav" || ext == ".aif" || ext == ".aiff" || ext == ".flac"
           || ext == ".ogg" || ext == ".mp3" || ext == ".ncw";
}

std::optional<int> parseIntStrict (std::string_view sv)
{
    const auto trimmed = trim (sv);
    if (trimmed.empty())
        return {};
    int value = 0;
    const auto* begin = trimmed.data();
    const auto* end = begin + trimmed.size();
    const auto res = std::from_chars (begin, end, value);
    if (res.ec != std::errc {} || res.ptr != end)
        return {};
    return value;
}

std::optional<double> parseDouble (std::string_view sv)
{
    const auto s = trim (sv);
    if (s.empty())
        return {};
    char* end = nullptr;
    const double val = std::strtod (s.c_str(), &end);
    if (end == s.c_str() || ! std::isfinite (val))
        return {};
    return val;
}

std::optional<int> parseSfzNote (const std::string& raw)
{
    const auto s = trim (raw);
    if (auto i = parseIntStrict (s))
        return (*i >= 0 && *i <= 127) ? i : std::nullopt;
    return parsePitch (s);
}

std::string readTextFile (const std::filesystem::path& path)
{
    std::ifstream in (path, std::ios::binary);
    if (! in)
        throw EditError ("无法打开 SFZ 文件：" + pathToUtf8 (path));
    std::ostringstream ss;
    ss << in.rdbuf();
    auto text = ss.str();
    if (text.size() >= 3 && static_cast<unsigned char> (text[0]) == 0xEF
        && static_cast<unsigned char> (text[1]) == 0xBB && static_cast<unsigned char> (text[2]) == 0xBF)
    {
        text.erase (0, 3);
    }
    return text;
}

std::string stripComment (std::string_view line)
{
    bool inQuote = false;
    for (std::size_t i = 0; i < line.size(); ++i)
    {
        if (line[i] == '"')
            inQuote = ! inQuote;
        else if (! inQuote && line[i] == '/' && i + 1 < line.size() && line[i + 1] == '/')
            return std::string (line.substr (0, i));
    }
    return std::string (line);
}

std::string applyDefines (std::string line, const std::vector<std::pair<std::string, std::string>>& defines)
{
    for (const auto& [key, val] : defines)
    {
        if (key.empty())
            continue;
        std::size_t pos = 0;
        while ((pos = line.find (key, pos)) != std::string::npos)
        {
            line.replace (pos, key.size(), val);
            pos += val.size();
        }
    }
    return line;
}

struct SfzState
{
    std::string sample;
    int loKey = 0;
    int hiKey = 127;
    int pitchKeycenter = 60;
    bool pitchKeycenterFromSample = false;
    int loVel = 1;
    int hiVel = 127;
    int seqLength = 1;
    int seqPosition = 1;
    double loRand = 0.0;
    double hiRand = 1.0;
    double tuneCents = 0.0;
    double transpose = 0.0;
    double keyTrack = 100.0;
    float volumeDb = 0.0f;
    float amplitudePct = 100.0f;
    float pan = 0.0f;
    float velTrack = 1.0f;
    std::int64_t offset = 0;
    std::int64_t end = -1;
    LoopMode loop = LoopMode::FromFile;
    std::int64_t loopStart = -1;
    std::int64_t loopEnd = -1;
    float delay = 0.0f;
    float attack = 0.0f;
    float hold = 0.0f;
    float decay = 0.0f;
    float sustain = 1.0f;
    float release = 0.05f;
    int group = 0;
    int offBy = 0;
    float cutoff = 0.0f;
    float resonanceDb = 0.0f;
    bool highpass = false;
    bool releaseTrigger = false;
    bool hasSwLast = false;
    int swLast = -1;
    std::map<int, int> loCc;
    std::map<int, int> hiCc;
};

struct SfzCandidate
{
    Region region;
    bool pitchFromSample = false;
    double tuneCents = 0.0;
    double transpose = 0.0;
    bool hasSwLast = false;
    int swLast = -1;
    std::map<int, int> loCc;
    std::map<int, int> hiCc;
};

struct SfzParser
{
    std::filesystem::path rootDir;
    std::string defaultPath;
    int noteOffset = 0;
    int octaveOffset = 0;
    std::array<int, 128> defaultCc {};
    std::vector<std::pair<std::string, std::string>> defines;

    SfzState globalState;
    SfzState masterState;
    SfzState groupState;
    SfzState regionState;
    bool hasMaster = false;
    bool hasGroup = false;
    enum class Section { None, Control, Global, Master, Group, Region, Ignored };
    Section section = Section::None;
    bool inRegion = false;

    int swDefault = -1;
    int firstSwLast = -1;
    std::vector<int> swKeys; // keyswitch keys excluded from playable range calculation
    std::vector<SfzCandidate> candidates;
    std::vector<std::string> warnings;
    std::unordered_set<std::string> warnedKeys;
    std::unordered_set<std::string> activeIncludes;

    SfzParser()
    {
        defaultCc.fill (0);
        defaultCc[7] = 100;
        defaultCc[10] = 64;
        defaultCc[11] = 127;
    }

    void warnOnce (const std::string& key, const std::string& message)
    {
        if (warnedKeys.insert (key).second)
            warnings.push_back (message);
    }

    int keyOffset() const { return noteOffset + octaveOffset * 12; }

    void addDefine (const std::string& key, const std::string& val)
    {
        for (auto& [k, v] : defines)
        {
            if (k == key)
            {
                v = val;
                return;
            }
        }
        defines.emplace_back (key, val);
        std::sort (defines.begin(), defines.end(),
                   [] (const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
    }

    std::filesystem::path resolveSamplePath (const std::string& rawSample) const
    {
        std::string combined = normalizeSlashes (rawSample);
        auto rel = utf8ToPath (combined);
        if (rel.is_absolute())
            return rel;
        if (! defaultPath.empty())
        {
            auto prefix = normalizeSlashes (defaultPath);
            if (! prefix.empty() && prefix.back() != '/')
                prefix.push_back ('/');
            combined = prefix + combined;
        }
        return (rootDir / utf8ToPath (combined)).lexically_normal();
    }

    void flushRegion()
    {
        if (! inRegion)
            return;
        inRegion = false;

        const auto& s = regionState;
        if (s.sample.empty())
            return;
        if (toLowerAscii (s.sample) == "*silence")
            return;

        const auto samplePath = resolveSamplePath (s.sample);
        if (! std::filesystem::exists (samplePath))
        {
            warnOnce ("missing:" + pathToUtf8 (samplePath),
                      "找不到 SFZ 引用的采样文件：" + pathToUtf8 (samplePath));
            return;
        }

        SfzCandidate cand;
        auto& r = cand.region;
        r.file = samplePath;
        r.loKey = std::clamp (s.loKey, 0, 127);
        r.hiKey = std::clamp (s.hiKey, 0, 127);
        if (r.loKey > r.hiKey)
            std::swap (r.loKey, r.hiKey);
        r.loVel = std::clamp (s.loVel, 0, 127);
        r.hiVel = std::clamp (s.hiVel, 0, 127);
        if (r.loVel > r.hiVel)
            std::swap (r.loVel, r.hiVel);

        r.rootKey = static_cast<double> (s.pitchKeycenter) - s.tuneCents / 100.0 - s.transpose;
        r.keyTrack = s.keyTrack;
        r.rrCount = std::max (1, s.seqLength);
        r.rrIndex = std::clamp (s.seqPosition - 1, 0, r.rrCount - 1);
        r.loRand = std::clamp (s.loRand, 0.0, 1.0);
        r.hiRand = std::clamp (s.hiRand, 0.0, 1.0);

        const float ampDb = (s.amplitudePct <= 0.0f) ? -120.0f : (20.0f * std::log10 (s.amplitudePct / 100.0f));
        r.gainDb = s.volumeDb + ampDb;
        r.pan = std::clamp (s.pan, -1.0f, 1.0f);
        r.velTrack = std::clamp (s.velTrack, 0.0f, 1.0f);
        r.start = std::max<std::int64_t> (0, s.offset);
        r.end = s.end;
        r.delay = std::max (0.0f, s.delay);
        r.attack = std::max (0.0f, s.attack);
        r.hold = std::max (0.0f, s.hold);
        r.decay = std::max (0.0f, s.decay);
        r.sustain = std::clamp (s.sustain, 0.0f, 1.0f);
        r.release = std::max (0.001f, s.release);
        r.loop = s.loop;
        r.loopStart = s.loopStart;
        r.loopEnd = s.loopEnd;
        r.group = s.group;
        r.offBy = s.offBy;
        r.cutoff = std::max (0.0f, s.cutoff);
        r.resonanceDb = s.resonanceDb;
        r.highpass = s.highpass;
        r.releaseTrigger = s.releaseTrigger;

        cand.pitchFromSample = s.pitchKeycenterFromSample;
        cand.tuneCents = s.tuneCents;
        cand.transpose = s.transpose;
        cand.hasSwLast = s.hasSwLast;
        cand.swLast = s.swLast;
        cand.loCc = s.loCc;
        cand.hiCc = s.hiCc;
        candidates.push_back (std::move (cand));
    }

    SfzState* currentState()
    {
        switch (section)
        {
            case Section::Global: return &globalState;
            case Section::Master: return &masterState;
            case Section::Group:  return &groupState;
            case Section::Region: return &regionState;
            default:              return nullptr;
        }
    }

    void handleHeader (const std::string& rawName)
    {
        const auto name = toLowerAscii (rawName);
        if (name == "control")
        {
            flushRegion();
            section = Section::Control;
        }
        else if (name == "global")
        {
            flushRegion();
            globalState = SfzState {};
            hasMaster = false;
            hasGroup = false;
            section = Section::Global;
        }
        else if (name == "master")
        {
            flushRegion();
            masterState = globalState;
            hasMaster = true;
            hasGroup = false;
            section = Section::Master;
        }
        else if (name == "group")
        {
            flushRegion();
            groupState = hasMaster ? masterState : globalState;
            hasGroup = true;
            section = Section::Group;
        }
        else if (name == "region")
        {
            flushRegion();
            regionState = hasGroup ? groupState : (hasMaster ? masterState : globalState);
            section = Section::Region;
            inRegion = true;
        }
        else
        {
            flushRegion();
            section = Section::Ignored;
            warnOnce ("section:" + name, "不支持的 SFZ 段落：<" + name + ">");
        }
    }

    static bool parseIndexedCc (const std::string& op, std::string_view prefix, int& ccIndex)
    {
        if (! op.starts_with (prefix) || op.size() <= prefix.size())
            return false;
        if (auto idx = parseIntStrict (std::string_view (op).substr (prefix.size())))
        {
            if (*idx >= 0 && *idx < 128)
            {
                ccIndex = *idx;
                return true;
            }
        }
        return false;
    }

    void handleControlOpcode (const std::string& op, const std::string& val)
    {
        int cc = 0;
        if (op == "default_path")
            defaultPath = normalizeSlashes (val);
        else if (op == "note_offset")
        {
            if (auto v = parseIntStrict (val))
                noteOffset = *v;
        }
        else if (op == "octave_offset")
        {
            if (auto v = parseIntStrict (val))
                octaveOffset = *v;
        }
        else if (parseIndexedCc (op, "set_cc", cc))
        {
            if (auto v = parseIntStrict (val))
                defaultCc[static_cast<std::size_t> (cc)] = std::clamp (*v, 0, 127);
        }
        else if (parseIndexedCc (op, "set_hdcc", cc))
        {
            if (auto v = parseDouble (val))
                defaultCc[static_cast<std::size_t> (cc)] = std::clamp (static_cast<int> (std::lround (*v * 127.0)), 0, 127);
        }
        else if (op.starts_with ("label_cc") || op == "hint_ram_based" || op == "hint_stealing")
        {
            // Metadata hints have no playback effect.
        }
        else
        {
            warnOnce ("op:" + op, "不支持的 SFZ 指令：" + op);
        }
    }

    void handleOpcode (const std::string& rawOp, const std::string& rawVal)
    {
        if (section == Section::Ignored)
            return;

        const auto op = toLowerAscii (rawOp);
        std::string val = trim (rawVal);
        if (val.size() >= 2 && val.front() == '"' && val.back() == '"')
            val = val.substr (1, val.size() - 2);

        if (section == Section::Control)
        {
            handleControlOpcode (op, val);
            return;
        }

        SfzState* st = currentState();
        if (! st)
            return;

        int cc = 0;
        if (op == "sample")
            st->sample = val;
        else if (op == "key")
        {
            if (auto n = parseSfzNote (val))
            {
                const int k = std::clamp (*n + keyOffset(), 0, 127);
                st->loKey = k;
                st->hiKey = k;
                st->pitchKeycenter = k;
                st->pitchKeycenterFromSample = false;
            }
        }
        else if (op == "lokey")
        {
            if (auto n = parseSfzNote (val))
                st->loKey = std::clamp (*n + keyOffset(), 0, 127);
        }
        else if (op == "hikey")
        {
            if (auto n = parseSfzNote (val))
                st->hiKey = std::clamp (*n + keyOffset(), 0, 127);
        }
        else if (op == "pitch_keycenter")
        {
            if (toLowerAscii (val) == "sample")
                st->pitchKeycenterFromSample = true;
            else if (auto n = parseSfzNote (val))
            {
                st->pitchKeycenter = *n + keyOffset();
                st->pitchKeycenterFromSample = false;
            }
        }
        else if (op == "lovel")
        {
            if (auto v = parseIntStrict (val))
                st->loVel = *v;
        }
        else if (op == "hivel")
        {
            if (auto v = parseIntStrict (val))
                st->hiVel = *v;
        }
        else if (op == "seq_length")
        {
            if (auto v = parseIntStrict (val))
                st->seqLength = std::max (1, *v);
        }
        else if (op == "seq_position")
        {
            if (auto v = parseIntStrict (val))
                st->seqPosition = std::max (1, *v);
        }
        else if (op == "lorand")
        {
            if (auto v = parseDouble (val))
                st->loRand = *v;
        }
        else if (op == "hirand")
        {
            if (auto v = parseDouble (val))
                st->hiRand = *v;
        }
        else if (op == "tune" || op == "pitch")
        {
            if (auto v = parseDouble (val))
                st->tuneCents = *v;
        }
        else if (op == "transpose")
        {
            if (auto v = parseDouble (val))
                st->transpose = *v;
        }
        else if (op == "pitch_keytrack")
        {
            if (auto v = parseDouble (val))
                st->keyTrack = *v;
        }
        else if (op == "volume" || op == "global_volume" || op == "master_volume" || op == "group_volume")
        {
            if (auto v = parseDouble (val))
                st->volumeDb = static_cast<float> (*v);
        }
        else if (op == "amplitude")
        {
            if (auto v = parseDouble (val))
                st->amplitudePct = static_cast<float> (*v);
        }
        else if (op == "pan")
        {
            if (auto v = parseDouble (val))
                st->pan = static_cast<float> (*v / 100.0);
        }
        else if (op == "amp_veltrack")
        {
            if (auto v = parseDouble (val))
                st->velTrack = static_cast<float> (*v / 100.0);
        }
        else if (op == "offset")
        {
            if (auto v = parseIntStrict (val))
                st->offset = *v;
        }
        else if (op == "end")
        {
            if (auto v = parseIntStrict (val))
                st->end = *v;
        }
        else if (op == "loop_mode")
        {
            const auto m = toLowerAscii (val);
            if (m == "no_loop") st->loop = LoopMode::None;
            else if (m == "one_shot") st->loop = LoopMode::OneShot;
            else if (m == "loop_continuous") st->loop = LoopMode::Continuous;
            else if (m == "loop_sustain") st->loop = LoopMode::Sustain;
            else warnOnce ("loop_mode:" + m, "不支持的 SFZ 循环模式：" + m);
        }
        else if (op == "loop_start" || op == "loopstart")
        {
            if (auto v = parseIntStrict (val))
                st->loopStart = *v;
        }
        else if (op == "loop_end" || op == "loopend")
        {
            if (auto v = parseIntStrict (val))
                st->loopEnd = *v;
        }
        else if (op == "ampeg_delay")
        {
            if (auto v = parseDouble (val))
                st->delay = static_cast<float> (*v);
        }
        else if (op == "ampeg_attack")
        {
            if (auto v = parseDouble (val))
                st->attack = static_cast<float> (*v);
        }
        else if (op == "ampeg_hold")
        {
            if (auto v = parseDouble (val))
                st->hold = static_cast<float> (*v);
        }
        else if (op == "ampeg_decay")
        {
            if (auto v = parseDouble (val))
                st->decay = static_cast<float> (*v);
        }
        else if (op == "ampeg_sustain")
        {
            if (auto v = parseDouble (val))
                st->sustain = static_cast<float> (*v / 100.0);
        }
        else if (op == "ampeg_release")
        {
            if (auto v = parseDouble (val))
                st->release = static_cast<float> (*v);
        }
        else if (op == "group")
        {
            if (auto v = parseIntStrict (val))
                st->group = *v;
        }
        else if (op == "off_by")
        {
            if (auto v = parseIntStrict (val))
                st->offBy = *v;
        }
        else if (op == "trigger")
        {
            const auto t = toLowerAscii (val);
            if (t == "attack" || t == "first")
                st->releaseTrigger = false;
            else if (t == "release" || t == "release_key")
                st->releaseTrigger = true;
            else
                warnOnce ("trigger:" + t, "不支持的 SFZ 触发模式：" + t);
        }
        else if (op == "cutoff")
        {
            if (auto v = parseDouble (val))
                st->cutoff = static_cast<float> (*v);
        }
        else if (op == "resonance")
        {
            if (auto v = parseDouble (val))
                st->resonanceDb = static_cast<float> (*v);
        }
        else if (op == "fil_type")
        {
            const auto f = toLowerAscii (val);
            if (f == "lpf_1p" || f == "lpf_2p" || f == "lpf_4p" || f == "lpf_6p" || f == "lpf_2p_sv")
                st->highpass = false;
            else if (f == "hpf_1p" || f == "hpf_2p" || f == "hpf_4p" || f == "hpf_6p" || f == "hpf_2p_sv")
                st->highpass = true;
            else
                warnOnce ("fil_type:" + f, "不支持的 SFZ 滤波器类型：" + f);
        }
        else if (op == "sw_lokey" || op == "sw_hikey")
        {
            if (auto n = parseSfzNote (val))
                swKeys.push_back (std::clamp (*n + keyOffset(), 0, 127));
        }
        else if (op == "sw_default")
        {
            if (auto n = parseSfzNote (val))
                swDefault = std::clamp (*n + keyOffset(), 0, 127);
        }
        else if (op == "sw_last")
        {
            if (auto n = parseSfzNote (val))
            {
                const int k = std::clamp (*n + keyOffset(), 0, 127);
                st->hasSwLast = true;
                st->swLast = k;
                if (firstSwLast < 0)
                    firstSwLast = k;
            }
        }
        else if (op == "sw_label" || op == "group_label" || op == "sw_up" || op == "sw_down" || op == "sw_previous")
        {
            // Accepted without warning; only the default keyswitch articulation is imported.
        }
        else if (parseIndexedCc (op, "locc", cc) || parseIndexedCc (op, "on_locc", cc))
        {
            if (auto v = parseIntStrict (val))
                st->loCc[cc] = *v;
        }
        else if (parseIndexedCc (op, "hicc", cc) || parseIndexedCc (op, "on_hicc", cc))
        {
            if (auto v = parseIntStrict (val))
                st->hiCc[cc] = *v;
        }
        else
        {
            warnOnce ("op:" + op, "不支持的 SFZ 指令：" + op);
        }
    }

    static bool startsNextOpcode (std::string_view line, std::size_t pos)
    {
        if (pos == 0 || (line[pos - 1] != ' ' && line[pos - 1] != '\t'))
            return false;
        if (! isIdentStart (line[pos]))
            return false;
        std::size_t i = pos;
        while (i < line.size() && isIdentChar (line[i]))
            ++i;
        return i < line.size() && line[i] == '=';
    }

    void parseLine (const std::string& rawLine, const std::filesystem::path& currentDir, int depth)
    {
        const std::string uncommented = trim (stripComment (rawLine));
        if (uncommented.empty())
            return;

        if (uncommented.starts_with ("#define") && uncommented.size() > 7
            && (uncommented[7] == ' ' || uncommented[7] == '\t'))
        {
            const std::string rest = trim (std::string_view (uncommented).substr (7));
            std::size_t sp = 0;
            while (sp < rest.size() && rest[sp] != ' ' && rest[sp] != '\t')
                ++sp;
            const std::string key = rest.substr (0, sp);
            // Expand existing defines only in the value so re-defining a symbol does not rewrite its name.
            const std::string val = trim (applyDefines (rest.substr (sp), defines));
            if (! key.empty())
                addDefine (key, val);
            return;
        }

        std::string line = trim (applyDefines (uncommented, defines));
        if (line.empty())
            return;

        if (line.starts_with ("#include"))
        {
            if (line.size() > 8 && (line[8] == ' ' || line[8] == '\t'))
            {
                std::string inc = trim (std::string_view (line).substr (8));
                if (inc.size() >= 2 && inc.front() == '"' && inc.back() == '"')
                    inc = inc.substr (1, inc.size() - 2);
                const auto incPath = (currentDir / utf8ToPath (normalizeSlashes (inc))).lexically_normal();
                if (depth >= 16)
                {
                    warnOnce ("incdepth:" + pathToUtf8 (incPath), "SFZ #include 嵌套过深：" + pathToUtf8 (incPath));
                    return;
                }
                if (! std::filesystem::exists (incPath))
                {
                    warnOnce ("incmiss:" + pathToUtf8 (incPath), "找不到 SFZ #include 文件：" + pathToUtf8 (incPath));
                    return;
                }
                parseFile (incPath, depth + 1);
                return;
            }
        }

        std::size_t pos = 0;
        while (pos < line.size())
        {
            while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t'))
                ++pos;
            if (pos >= line.size())
                break;

            if (line[pos] == '<')
            {
                const auto close = line.find ('>', pos + 1);
                if (close == std::string::npos)
                    break;
                handleHeader (line.substr (pos + 1, close - pos - 1));
                pos = close + 1;
                continue;
            }

            if (isIdentStart (line[pos]))
            {
                std::size_t eq = pos;
                while (eq < line.size() && isIdentChar (line[eq]))
                    ++eq;
                if (eq < line.size() && line[eq] == '=')
                {
                    const std::string op = line.substr (pos, eq - pos);
                    std::size_t valStart = eq + 1;
                    std::size_t scan = valStart;
                    bool inQuote = false;
                    while (scan < line.size())
                    {
                        if (line[scan] == '"')
                        {
                            inQuote = ! inQuote;
                            ++scan;
                            continue;
                        }
                        if (! inQuote && (line[scan] == '<' || startsNextOpcode (line, scan)))
                            break;
                        ++scan;
                    }
                    handleOpcode (op, line.substr (valStart, scan - valStart));
                    pos = scan;
                    continue;
                }
            }

            ++pos;
        }
    }

    void parseFile (const std::filesystem::path& path, int depth)
    {
        std::error_code ec;
        const auto canon = std::filesystem::weakly_canonical (path, ec);
        const auto key = pathToUtf8 (ec ? path.lexically_normal() : canon);
        if (! activeIncludes.insert (key).second)
        {
            warnOnce ("inccycle:" + key, "检测到 SFZ #include 循环引用：" + key);
            return;
        }

        const auto text = readTextFile (path);
        const auto dir = path.parent_path();
        std::size_t start = 0;
        while (start <= text.size())
        {
            const auto nl = text.find ('\n', start);
            const auto end = (nl == std::string::npos) ? text.size() : nl;
            parseLine (text.substr (start, end - start), dir, depth);
            if (nl == std::string::npos)
                break;
            start = nl + 1;
        }
        activeIncludes.erase (key);
    }

    bool matchesDefaultCc (const SfzCandidate& cand) const
    {
        for (const auto& [cc, lo] : cand.loCc)
            if (defaultCc[static_cast<std::size_t> (cc)] < lo)
                return false;
        for (const auto& [cc, hi] : cand.hiCc)
            if (defaultCc[static_cast<std::size_t> (cc)] > hi)
                return false;
        return true;
    }
};

bool isAsciiAlphaNum (char c)
{
    return std::isalnum (static_cast<unsigned char> (c)) != 0;
}

std::optional<int> parseNoteNameFromStem (const std::string& stem)
{
    static constexpr int kSteps[] { 9, 11, 0, 2, 4, 5, 7 }; // a..g
    for (std::size_t i = 0; i < stem.size(); ++i)
    {
        if (i > 0 && isAsciiAlphaNum (stem[i - 1]))
            continue;

        const char raw = stem[i];
        const char letter = static_cast<char> (std::tolower (static_cast<unsigned char> (raw)));
        if (letter < 'a' || letter > 'g')
            continue;

        std::size_t pos = i + 1;
        int accidental = 0;
        if (pos < stem.size() && stem[pos] == '#') { accidental = 1; ++pos; }
        else if (pos < stem.size() && stem[pos] == 'b') { accidental = -1; ++pos; }
        else if (stem.compare (pos, 3, "\xE2\x99\xAF") == 0) { accidental = 1; pos += 3; } // ♯
        else if (stem.compare (pos, 3, "\xE2\x99\xAD") == 0) { accidental = -1; pos += 3; } // ♭

        if (pos >= stem.size())
            continue;

        bool negative = false;
        if (stem[pos] == '-')
        {
            // Only treat '-' as a negative sign for octave -1 (MIDI 0..11).
            if (pos + 1 < stem.size() && stem[pos + 1] == '1')
            {
                negative = true;
                ++pos;
            }
            else
            {
                continue;
            }
        }

        if (! std::isdigit (static_cast<unsigned char> (stem[pos])))
            continue;
        const int octaveDigit = stem[pos] - '0';
        ++pos;
        if (pos < stem.size() && isAsciiAlphaNum (stem[pos]))
            continue;

        const int octave = negative ? -octaveDigit : octaveDigit;
        const int pitch = kSteps[letter - 'a'] + accidental + (octave + 1) * 12;
        if (pitch >= 0 && pitch <= 127)
            return pitch;
    }
    return {};
}

bool isExcludedNumberPrefix (const std::string& stem, std::size_t numStart)
{
    if (numStart == 0)
        return false;
    std::size_t j = numStart;
    if (stem[j - 1] == ' ' || stem[j - 1] == '_' || stem[j - 1] == '-')
        --j;
    std::size_t end = j;
    while (j > 0 && std::isalpha (static_cast<unsigned char> (stem[j - 1])))
        --j;
    const auto prefix = toLowerAscii (stem.substr (j, end - j));
    return prefix == "v" || prefix == "vel" || prefix == "vl" || prefix == "rr"
           || prefix == "take" || prefix == "track" || prefix == "tk" || prefix == "ch" || prefix == "no";
}

std::optional<int> parseMidiNumberFromStem (const std::string& stem)
{
    std::optional<int> lastMatch;
    std::size_t i = 0;
    while (i < stem.size())
    {
        if (! std::isdigit (static_cast<unsigned char> (stem[i])))
        {
            ++i;
            continue;
        }
        const std::size_t start = i;
        while (i < stem.size() && std::isdigit (static_cast<unsigned char> (stem[i])))
            ++i;
        if (start > 0 && std::isalpha (static_cast<unsigned char> (stem[start - 1])))
            continue;
        if (i < stem.size() && std::isalpha (static_cast<unsigned char> (stem[i])))
            continue;
        if (isExcludedNumberPrefix (stem, start))
            continue;

        int value = 0;
        const auto res = std::from_chars (stem.data() + start, stem.data() + i, value);
        if (res.ec == std::errc {} && value >= 21 && value <= 108)
            lastMatch = value;
    }
    return lastMatch;
}

std::optional<int> parseDynamicRank (const std::string& stem)
{
    const auto lower = toLowerAscii (stem);
    std::size_t i = 0;
    while (i < lower.size())
    {
        if (! isAsciiAlphaNum (lower[i]))
        {
            ++i;
            continue;
        }
        const std::size_t start = i;
        while (i < lower.size() && isAsciiAlphaNum (lower[i]))
            ++i;
        const auto tok = lower.substr (start, i - start);
        if (tok == "ppp") return 0;
        if (tok == "pp") return 1;
        if (tok == "p") return 2;
        if (tok == "mp") return 3;
        if (tok == "mf") return 4;
        if (tok == "f") return 5;
        if (tok == "ff") return 6;
        if (tok == "fff") return 7;
        for (std::string_view pfx : { "vel", "vl", "v" })
        {
            if (tok.starts_with (pfx) && tok.size() > pfx.size())
            {
                if (auto n = parseIntStrict (std::string_view (tok).substr (pfx.size())))
                    if (*n >= 1 && *n <= 127)
                        return 100 + *n;
            }
        }
    }
    return {};
}

} // namespace

InstrumentPtr parseSfz (const std::filesystem::path& path)
{
    if (! std::filesystem::exists (path))
        throw EditError ("找不到 SFZ 文件：" + pathToUtf8 (path));

    SfzParser parser;
    parser.rootDir = path.parent_path();
    parser.parseFile (path, 0);
    parser.flushRegion();

    int activeSw = parser.swDefault >= 0 ? parser.swDefault : parser.firstSwLast;

    auto def = std::make_shared<InstrumentDef>();
    def->name = pathToUtf8 (path.stem());
    def->warnings = std::move (parser.warnings);

    int minKey = 127;
    int maxKey = 0;
    for (auto& cand : parser.candidates)
    {
        if (activeSw >= 0 && cand.hasSwLast && cand.swLast != activeSw)
            continue;
        if (! parser.matchesDefaultCc (cand))
            continue;

        if (cand.pitchFromSample)
        {
            try
            {
                const auto sample = loadSample (cand.region.file, 0.5);
                if (sample->rootKey >= 0)
                    cand.region.rootKey = static_cast<double> (sample->rootKey) - cand.tuneCents / 100.0 - cand.transpose;
                else
                {
                    const auto est = estimatePitch (*sample);
                    if (est.confidence >= 0.5)
                        cand.region.rootKey = est.midi - cand.tuneCents / 100.0 - cand.transpose;
                }
            }
            catch (const EditError& e)
            {
                def->warnings.push_back (e.what());
            }
        }

        minKey = std::min (minKey, cand.region.loKey);
        maxKey = std::max (maxKey, cand.region.hiKey);
        def->regions.push_back (std::move (cand.region));
    }

    if (def->regions.empty())
        throw EditError ("SFZ 文件中没有可播放的采样区域：" + pathToUtf8 (path));

    def->lowKey = minKey;
    def->highKey = maxKey;
    return def;
}

InstrumentPtr instrumentFromFiles (const std::vector<std::filesystem::path>& inputs, std::optional<bool> percussive)
{
    auto def = std::make_shared<InstrumentDef>();
    std::vector<std::filesystem::path> files;

    for (const auto& p : inputs)
    {
        std::error_code ec;
        if (! std::filesystem::exists (p, ec))
        {
            def->warnings.push_back ("找不到文件或文件夹：" + pathToUtf8 (p));
            continue;
        }
        if (std::filesystem::is_directory (p, ec))
        {
            std::vector<std::filesystem::path> found;
            for (const auto& entry : std::filesystem::recursive_directory_iterator (p, ec))
            {
                if (entry.is_regular_file (ec) && isAudioExtension (entry.path()))
                    found.push_back (entry.path());
            }
            std::sort (found.begin(), found.end(),
                       [] (const auto& a, const auto& b) { return pathToUtf8 (a) < pathToUtf8 (b); });
            files.insert (files.end(), found.begin(), found.end());
        }
        else if (isAudioExtension (p))
        {
            files.push_back (p);
        }
        else
        {
            def->warnings.push_back ("已跳过不支持的音频文件：" + pathToUtf8 (p));
        }
    }

    if (files.empty())
        throw EditError ("没有找到可用的音频采样文件");

    if (inputs.size() == 1)
    {
        std::error_code ec;
        def->name = std::filesystem::is_directory (inputs[0], ec)
                        ? pathToUtf8 (inputs[0].filename())
                        : pathToUtf8 (inputs[0].stem());
    }
    else
    {
        def->name = pathToUtf8 (files.front().stem());
    }

    struct FileInfo
    {
        std::filesystem::path path;
        std::string stem;
        std::optional<double> pitch;
        std::optional<int> midiCandidate;
        std::optional<int> dynamicRank;
    };

    std::vector<FileInfo> infos;
    infos.reserve (files.size());
    std::size_t unresolvedCount = 0;
    std::size_t midiCandidateCount = 0;

    for (const auto& f : files)
    {
        FileInfo info;
        info.path = f;
        info.stem = pathToUtf8 (f.stem());
        info.dynamicRank = parseDynamicRank (info.stem);

        if (percussive != true)
        {
            try
            {
                if (toLowerAscii (pathToUtf8 (f.extension())) == ".wav")
                {
                    const auto head = loadSample (f, 0.05);
                    if (head->rootKey >= 0 && head->rootKey <= 127)
                        info.pitch = static_cast<double> (head->rootKey);
                }
            }
            catch (const EditError& e)
            {
                def->warnings.push_back (e.what());
            }

            if (! info.pitch)
                info.pitch = parseNoteNameFromStem (info.stem);

            if (! info.pitch)
            {
                ++unresolvedCount;
                info.midiCandidate = parseMidiNumberFromStem (info.stem);
                if (info.midiCandidate)
                    ++midiCandidateCount;
            }
        }

        infos.push_back (std::move (info));
    }

    // Only interpret bare numbers in 21..108 as MIDI keys when most unresolved files carry one.
    if (percussive != true && unresolvedCount > 0 && midiCandidateCount * 2 > unresolvedCount)
    {
        for (auto& info : infos)
            if (! info.pitch && info.midiCandidate)
                info.pitch = static_cast<double> (*info.midiCandidate);
    }

    if (percussive != true)
    {
        for (auto& info : infos)
        {
            if (info.pitch)
                continue;
            try
            {
                const auto sample = loadSample (info.path, 0.6);
                const auto est = estimatePitch (*sample);
                if (est.confidence >= 0.5 && est.midi >= 12.0 && est.midi <= 120.0)
                    info.pitch = est.midi;
            }
            catch (const EditError& e)
            {
                def->warnings.push_back (e.what());
            }
        }
    }

    std::size_t pitchedCount = 0;
    for (const auto& info : infos)
        if (info.pitch)
            ++pitchedCount;

    const bool isPercussive = percussive.has_value() ? *percussive : (pitchedCount * 2 < infos.size());
    def->percussive = isPercussive;

    if (isPercussive)
    {
        int key = 36;
        for (const auto& info : infos)
        {
            if (key > 127)
                break;
            Region r;
            r.file = info.path;
            r.loKey = key;
            r.hiKey = key;
            r.rootKey = static_cast<double> (key);
            r.keyTrack = 0.0;
            r.loop = LoopMode::OneShot;
            r.release = 0.05f;
            def->regions.push_back (std::move (r));
            def->keyNames.emplace_back (key, info.stem);
            ++key;
        }
        def->lowKey = 36;
        def->highKey = std::max (36, key - 1);
        return def;
    }

    std::map<int, std::vector<const FileInfo*>> byKey;
    for (const auto& info : infos)
    {
        if (! info.pitch)
            continue;
        const int key = std::clamp (static_cast<int> (std::lround (*info.pitch)), 0, 127);
        byKey[key].push_back (&info);
    }

    if (byKey.empty())
        throw EditError ("无法从采样文件中识别出任何音高");

    std::vector<int> keys;
    keys.reserve (byKey.size());
    for (const auto& [k, _] : byKey)
        keys.push_back (k);

    for (std::size_t ki = 0; ki < keys.size(); ++ki)
    {
        const int key = keys[ki];
        const int loKey = (ki == 0) ? std::max (0, key - 12) : ((keys[ki - 1] + key) / 2 + 1);
        const int hiKey = (ki + 1 == keys.size()) ? std::min (127, key + 12) : ((key + keys[ki + 1]) / 2);

        auto& group = byKey[key];
        std::map<int, std::vector<const FileInfo*>> layers;
        bool allHaveDynamics = true;
        for (const auto* item : group)
        {
            if (item->dynamicRank)
                layers[*item->dynamicRank].push_back (item);
            else
                allHaveDynamics = false;
        }

        if (allHaveDynamics && layers.size() >= 2)
        {
            const std::size_t layerCount = layers.size();
            std::size_t li = 0;
            for (const auto& [_, members] : layers)
            {
                const int loVel = (li == 0) ? 1 : static_cast<int> (std::lround (static_cast<double> (li) * 127.0 / layerCount)) + 1;
                const int hiVel = (li + 1 == layerCount) ? 127 : static_cast<int> (std::lround (static_cast<double> (li + 1) * 127.0 / layerCount));
                for (std::size_t ri = 0; ri < members.size(); ++ri)
                {
                    Region r;
                    r.file = members[ri]->path;
                    r.loKey = loKey;
                    r.hiKey = hiKey;
                    r.loVel = std::clamp (loVel, 1, 127);
                    r.hiVel = std::clamp (std::max (loVel, hiVel), 1, 127);
                    r.rootKey = *members[ri]->pitch;
                    r.rrIndex = static_cast<int> (ri);
                    r.rrCount = static_cast<int> (members.size());
                    r.release = 0.15f;
                    r.loop = LoopMode::FromFile;
                    def->regions.push_back (std::move (r));
                }
                ++li;
            }
        }
        else
        {
            for (std::size_t ri = 0; ri < group.size(); ++ri)
            {
                Region r;
                r.file = group[ri]->path;
                r.loKey = loKey;
                r.hiKey = hiKey;
                r.loVel = 1;
                r.hiVel = 127;
                r.rootKey = *group[ri]->pitch;
                r.rrIndex = static_cast<int> (ri);
                r.rrCount = static_cast<int> (group.size());
                r.release = 0.15f;
                r.loop = LoopMode::FromFile;
                def->regions.push_back (std::move (r));
            }
        }
    }

    def->lowKey = std::max (0, keys.front() - 12);
    def->highKey = std::min (127, keys.back() + 12);
    return def;
}

} // namespace bl
