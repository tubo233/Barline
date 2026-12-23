#include "SoundBank.h"
#include "GmNames.h"

#include "KongLibrary.h"
#include "core/Midi.h"
#include "core/Paths.h"

#include <fluidsynth.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <shared_mutex>
#include <sstream>
#include <unordered_map>

namespace bl
{
namespace
{

// Calibrated so GM SoundFont mixes stay clean without clipping (score18 18-track TP < -1 dBTP)
// while individual notes sit near Kong/SamplerSource normalised levels.
constexpr float kFluidDefaultGain = 0.35f;
constexpr double kFluidMinSampleRate = 8000.0;
constexpr double kFluidMaxSampleRate = 96000.0;
constexpr int kFluidPolyphony = 64;
constexpr double kNormTargetLinear = 0.1; // -20 dBFS, as loud as the General MIDI sounds, matching KongLibrary.cpp
constexpr double kMaxNormBoostDb = 24.0;
constexpr double kMaxNormCutDb = -24.0;

// FluidSynth shares decoded samples between instances, but counts the users of a sample outside its own lock. Everything
// that loads or releases samples (selecting a preset, deleting a synth) therefore happens under this mutex. Reading the
// list of presets does not touch samples because of synth.dynamic-sample-loading, so files can be parsed in parallel.
std::mutex gFluidLifecycleMutex;
std::once_flag gFluidLogOnce;

void installFluidLogSilence()
{
    std::call_once (gFluidLogOnce, []
    {
        for (int level : { FLUID_PANIC, FLUID_ERR, FLUID_WARN, FLUID_INFO, FLUID_DBG })
            fluid_set_log_function (level, nullptr, nullptr);
        // The first synth fills FluidSynth's global tables.
        auto* settings = new_fluid_settings();
        delete_fluid_synth (new_fluid_synth (settings));
        delete_fluid_settings (settings);
    });
}

std::string toLowerAscii (std::string s)
{
    for (char& ch : s)
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char> (ch - 'A' + 'a');
    return s;
}

std::string canonicalPathKey (const std::filesystem::path& path)
{
    std::error_code ec;
    const auto canon = std::filesystem::weakly_canonical (path, ec);
    auto u8 = (ec ? path.lexically_normal() : canon).generic_u8string();
    std::string key (reinterpret_cast<const char*> (u8.data()), u8.size());
#ifdef _WIN32
    key = toLowerAscii (std::move (key));
#endif
    return key;
}

std::string genericUtf8 (const std::filesystem::path& path)
{
    const auto u8 = path.generic_u8string();
    return std::string (reinterpret_cast<const char*> (u8.data()), u8.size());
}

bool parseBankProgram (const std::string& preset, int& outBank, int& outProgram)
{
    const auto colon = preset.find (':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= preset.size())
        return false;
    if (preset.find (':', colon + 1) != std::string::npos)
        return false;

    int bank = -1;
    int program = -1;
    const auto r1 = std::from_chars (preset.data(), preset.data() + colon, bank);
    const auto r2 = std::from_chars (preset.data() + colon + 1, preset.data() + preset.size(), program);
    if (r1.ec != std::errc {} || r1.ptr != preset.data() + colon)
        return false;
    if (r2.ec != std::errc {} || r2.ptr != preset.data() + preset.size())
        return false;
    if (bank < 0 || bank > 16383 || program < 0 || program > 127)
        return false;

    outBank = bank;
    outProgram = program;
    return true;
}

std::string refKey (const SoundRef& ref)
{
    return ref.library + '\n' + ref.preset;
}

std::string soundFontSourceName (const std::filesystem::path& path, bool isDefault)
{
    const auto stem = toUtf8 (path.stem());
    if (! stem.empty())
        return stem;
    return isDefault ? "默认音色库" : "SoundFont";
}

std::vector<std::pair<int, std::string>> gmDrumKeyNames()
{
    static const std::vector<std::pair<int, std::string>> kNames {
        { 35, "低音大鼓 2" }, { 36, "低音大鼓" }, { 37, "边击" }, { 38, "军鼓" },
        { 39, "拍手" }, { 40, "电军鼓" }, { 41, "低落地桶鼓" }, { 42, "闭合踩镲" },
        { 43, "高落地桶鼓" }, { 44, "踩踏踩镲" }, { 45, "低桶鼓" }, { 46, "开放踩镲" },
        { 47, "中低桶鼓" }, { 48, "中高桶鼓" }, { 49, "碎音镲" }, { 50, "高桶鼓" },
        { 51, "叮叮镲" }, { 52, "中国镲" }, { 53, "镲帽" }, { 54, "铃鼓" },
        { 55, "水镲" }, { 56, "牛铃" }, { 57, "碎音镲 2" }, { 58, "颤音棒" },
        { 59, "叮叮镲 2" }, { 60, "高邦戈" }, { 61, "低邦戈" }, { 62, "闷康加" },
        { 63, "高康加" }, { 64, "低康加" }, { 65, "高廷巴" }, { 66, "低廷巴" },
        { 67, "高阿戈戈" }, { 68, "低阿戈戈" }, { 69, "卡巴萨" }, { 70, "沙锤" },
        { 71, "短哨" }, { 72, "长哨" }, { 73, "短刮瓜" }, { 74, "长刮瓜" },
        { 75, "响棒" }, { 76, "高木鱼" }, { 77, "低木鱼" }, { 78, "闷库伊卡" },
        { 79, "开库伊卡" }, { 80, "闷三角铁" }, { 81, "开三角铁" }
    };
    return kNames;
}

const char* familyChineseName (Family f)
{
    switch (f)
    {
        case Family::Winds:   return "吹管 管乐";
        case Family::Bowed:   return "拉弦";
        case Family::Keys:    return "键盘";
        case Family::Plucked: return "弹拨";
        case Family::Drums:   return "打击乐 鼓";
        case Family::Brass:   return "铜管";
        case Family::Strings: return "弦乐";
        case Family::Guitar:  return "吉他";
        case Family::Bass:    return "贝斯 低音";
        case Family::Synth:   return "合成器";
        case Family::Voice:   return "人声 合唱";
        case Family::Other:   return "其他";
    }
    return "其他";
}

std::vector<std::string> splitQueryWords (const std::string& query)
{
    std::vector<std::string> words;
    std::string cur;
    std::size_t i = 0;
    while (i < query.size())
    {
        const unsigned char c = static_cast<unsigned char> (query[i]);
        const bool isAsciiSpace = std::isspace (c) != 0;
        const bool isFullwidthSpace = (i + 2 < query.size()
                                       && static_cast<unsigned char> (query[i]) == 0xE3
                                       && static_cast<unsigned char> (query[i + 1]) == 0x80
                                       && static_cast<unsigned char> (query[i + 2]) == 0x80);
        if (isAsciiSpace || isFullwidthSpace)
        {
            if (! cur.empty())
            {
                words.push_back (toLowerAscii (std::move (cur)));
                cur.clear();
            }
            i += isFullwidthSpace ? 3 : 1;
            continue;
        }
        cur.push_back (query[i]);
        ++i;
    }
    if (! cur.empty())
        words.push_back (toLowerAscii (std::move (cur)));
    return words;
}

const std::vector<std::vector<std::string>>& synonymGroups()
{
    static const std::vector<std::vector<std::string>> kGroups {
        { "竹笛", "笛子", "曲笛", "梆笛", "dizi", "qudi", "bangdi", "bamboo flute", "flute" },
        { "长笛", "flute", "concert flute" },
        { "短笛", "piccolo" },
        { "竖笛", "recorder" },
        { "箫", "洞箫", "xiao" },
        { "笙", "sheng" },
        { "唢呐", "suona" },
        { "管子", "guanzi" },
        { "巴乌", "bawu" },
        { "葫芦丝", "hulusi" },
        { "埙", "xun", "ocarina" },
        { "二胡", "胡琴", "erhu", "huqin" },
        { "中胡", "zhonghu" },
        { "高胡", "gaohu" },
        { "板胡", "banhu" },
        { "京胡", "jinghu" },
        { "马头琴", "matouqin", "morin khuur", "morin" },
        { "琵琶", "pipa" },
        { "三弦", "sanxian" },
        { "扬琴", "yangqin", "dulcimer" },
        { "古筝", "筝", "guzheng", "zither" },
        { "古琴", "琴", "guqin" },
        { "柳琴", "liuqin" },
        { "编钟", "bianzhong", "chime", "bells" },
        { "钢琴", "piano", "grand piano", "acoustic grand" },
        { "电钢", "电钢琴", "epiano", "electric piano", "rhodes", "wurli" },
        { "羽管键琴", "大键琴", "harpsichord" },
        { "风琴", "管风琴", "organ" },
        { "手风琴", "accordion" },
        { "口琴", "harmonica" },
        { "小提琴", "violin" },
        { "中提琴", "viola" },
        { "大提琴", "cello", "violoncello" },
        { "低音提琴", "倍大提琴", "contrabass", "double bass", "upright bass" },
        { "弦乐", "弦乐组", "strings", "string ensemble" },
        { "竖琴", "harp" },
        { "吉他", "木吉他", "电吉他", "guitar", "acoustic guitar", "electric guitar" },
        { "贝斯", "电贝斯", "低音吉他", "bass", "electric bass" },
        { "小号", "trumpet" },
        { "长号", "trombone" },
        { "圆号", "法国号", "horn", "french horn" },
        { "大号", "tuba" },
        { "铜管", "brass" },
        { "萨克斯", "萨克斯风", "sax", "saxophone" },
        { "双簧管", "oboe" },
        { "英国管", "english horn" },
        { "巴松", "大管", "bassoon" },
        { "单簧管", "黑管", "clarinet" },
        { "定音鼓", "timpani" },
        { "打击乐", "鼓", "鼓组", "民族打击乐", "drum", "drums", "drum kit", "percussion", "perc" },
        { "锣", "gong", "luo" },
        { "钹", "镲", "cymbal", "bo" },
        { "木琴", "xylophone" },
        { "马林巴", "marimba" },
        { "颤音琴", "vibraphone", "vibes" },
        { "钟琴", "glockenspiel" },
        { "管钟", "tubular bells" },
        { "人声", "合唱", "声乐", "choir", "voice", "vocal", "ahh", "ooh" },
        { "合成", "合成器", "synth", "pad", "lead" },
        { "长音", "持续", "sus", "sustain", "legato", "long" },
        { "短音", "断奏", "stac", "staccato", "short" },
        { "拨奏", "pizz", "pizzicato" },
        { "颤音", "震音", "trem", "tremolo", "trill", "flutter", "花舌" },
        { "轮指", "轮音", "roll" },
        { "揉弦", "vib", "vibrato" },
    };
    return kGroups;
}

bool containsSubstring (const std::string& haystackLower, const std::string& needleLower)
{
    return ! needleLower.empty() && haystackLower.find (needleLower) != std::string::npos;
}

int scoreWordAgainstSound (const std::string& word, const std::string& nameLower, const std::string& sourceLower,
                           const std::string& artLower, const std::string& familyLower, const std::string& idLower)
{
    if (nameLower == word)
        return 100;
    if (nameLower.starts_with (word))
        return 75;
    if (containsSubstring (nameLower, word))
        return 60;
    if (containsSubstring (artLower, word))
        return 35;
    if (containsSubstring (familyLower, word))
        return 30;
    if (containsSubstring (sourceLower, word))
        return 25;
    if (containsSubstring (idLower, word))
        return 20;

    // Expand through bilingual synonym groups.
    for (const auto& group : synonymGroups())
    {
        bool wordInGroup = false;
        for (const auto& term : group)
        {
            if (term == word || (word.size() >= 2 && containsSubstring (term, word))
                || (term.size() >= 2 && containsSubstring (word, term)))
            {
                wordInGroup = true;
                break;
            }
        }
        if (! wordInGroup)
            continue;

        for (const auto& term : group)
        {
            if (term == word)
                continue;
            if (containsSubstring (nameLower, term))
                return 45;
            if (containsSubstring (artLower, term))
                return 25;
            if (containsSubstring (familyLower, term))
                return 18;
        }
    }
    return 0;
}

struct SoundFontIndex
{
    std::filesystem::path path;
    std::string sourceName;
    bool isDefault = false;
    struct Preset
    {
        int bank = 0;
        int program = 0;
        std::string name;
    };
    std::vector<Preset> presets;
};

struct AnchorSynth
{
    fluid_settings_t* settings = nullptr;
    fluid_synth_t* synth = nullptr;
    int sfontId = FLUID_FAILED;

    ~AnchorSynth()
    {
        std::lock_guard lock (gFluidLifecycleMutex);
        if (synth)
            delete_fluid_synth (synth);
        if (settings)
            delete_fluid_settings (settings);
    }
};

std::pair<std::shared_ptr<AnchorSynth>, SoundFontIndex> loadAndIndexSoundFont (const std::filesystem::path& path,
                                                                               bool isDefault)
{
    installFluidLogSilence();
    std::error_code ec;
    if (path.empty() || ! std::filesystem::is_regular_file (path, ec))
        return { nullptr, {} };

    const auto utf8 = toUtf8 (path);
    auto anchor = std::make_shared<AnchorSynth>();
    SoundFontIndex index;
    index.path = path;
    index.sourceName = soundFontSourceName (path, isDefault);
    index.isDefault = isDefault;

    anchor->settings = new_fluid_settings();
    if (! anchor->settings)
        return { nullptr, {} };

    fluid_settings_setint (anchor->settings, "synth.reverb.active", 0);
    fluid_settings_setint (anchor->settings, "synth.chorus.active", 0);
    fluid_settings_setint (anchor->settings, "synth.threadsafe-api", 0);
    fluid_settings_setint (anchor->settings, "synth.cpu-cores", 1);
    fluid_settings_setint (anchor->settings, "synth.polyphony", 1);
    fluid_settings_setint (anchor->settings, "synth.audio-channels", 1);
    fluid_settings_setint (anchor->settings, "synth.audio-groups", 1);
    fluid_settings_setnum (anchor->settings, "synth.sample-rate", 48000.0);
    fluid_settings_setint (anchor->settings, "synth.dynamic-sample-loading", 1); // the list of presets is all we need

    anchor->synth = new_fluid_synth (anchor->settings);
    if (! anchor->synth)
        return { nullptr, {} };

    anchor->sfontId = fluid_synth_sfload (anchor->synth, utf8.c_str(), 0);
    if (anchor->sfontId == FLUID_FAILED)
        return { nullptr, {} };

    fluid_sfont_t* sfont = fluid_synth_get_sfont_by_id (anchor->synth, anchor->sfontId);
    if (! sfont)
        return { nullptr, {} };

    fluid_sfont_iteration_start (sfont);
    while (fluid_preset_t* preset = fluid_sfont_iteration_next (sfont))
    {
        const char* rawName = fluid_preset_get_name (preset);
        index.presets.push_back (SoundFontIndex::Preset {
            fluid_preset_get_banknum (preset),
            fluid_preset_get_num (preset),
            rawName ? std::string (rawName) : std::string {}
        });
    }

    std::sort (index.presets.begin(), index.presets.end(),
               [] (const auto& a, const auto& b)
               {
                   if (a.bank != b.bank) return a.bank < b.bank;
                   return a.program < b.program;
               });

    return { std::move (anchor), std::move (index) };
}

std::filesystem::path resolveKongPatchFolder (const std::filesystem::path& root, const std::string& patchId)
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
        auto candidate = root / fromUtf8 ("Chinee " + top) / fromUtf8 (rest + " Samples");
        std::error_code ec;
        if (std::filesystem::is_directory (candidate, ec))
            return candidate;
    }

    auto fallback = root / fromUtf8 (id + " Samples");
    std::error_code ec;
    if (std::filesystem::is_directory (fallback, ec))
        return fallback;

    return {};
}

struct NormInfo
{
    bool ok = false;
    float gainDb = 0.0f;
    std::int64_t start = 0;
    std::int64_t lead = 0;
};

NormInfo measureFileForKit (const std::filesystem::path& path)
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

        const std::size_t win = static_cast<std::size_t> (std::max (1.0, std::round (0.054 * sample->rate)));
        std::vector<double> prefix (n + 1, 0.0);
        double peak = 0.0;
        for (std::size_t i = 0; i < n; ++i)
        {
            const double l = sample->left[i];
            const double r = stereo ? static_cast<double> (sample->right[i]) : l;
            peak = std::max (peak, std::max (std::abs (l), std::abs (r)));
            prefix[i + 1] = prefix[i] + (stereo ? 0.5 * (l * l + r * r) : l * l);
        }

        double maxRms = 0.0;
        if (n <= win)
        {
            maxRms = std::sqrt (prefix[n] / static_cast<double> (n));
        }
        else
        {
            for (std::size_t i = 0; i + win <= n; ++i)
            {
                const double rms = std::sqrt ((prefix[i + win] - prefix[i]) / static_cast<double> (win));
                maxRms = std::max (maxRms, rms);
            }
        }

        const double ref = std::max (maxRms, 0.122 * peak);
        if (ref > 1e-6)
        {
            const double gainDb = 20.0 * std::log10 (kNormTargetLinear / ref);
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

InstrumentPtr buildKongKit (const std::filesystem::path& kongRoot, const Json& preset)
{
    auto def = std::make_shared<InstrumentDef>();
    def->name = preset.value ("name", preset.value ("id", std::string ("民族打击乐")));
    def->percussive = true;
    def->lowKey = std::clamp (preset.value ("low", 36), 0, 127);
    def->highKey = std::clamp (preset.value ("high", 127), 0, 127);

    const float release = preset.value ("release", 0.35f);
    const float globalGainDb = preset.value ("gain_db", 0.0f);

    for (const auto& entry : preset.at ("kit"))
    {
        if (! entry.is_object())
            continue;
        const int key = std::clamp (entry.value ("key", -1), 0, 127);
        if (key < 0)
            continue;
        const std::string keyName = entry.value ("name", std::string {});
        const std::string patchId = entry.value ("patch", std::string {});
        const std::string fileName = entry.value ("file", std::string {});
        const auto folder = resolveKongPatchFolder (kongRoot, patchId);
        if (folder.empty())
        {
            def->warnings.push_back ("找不到打击乐文件夹：" + patchId);
            continue;
        }
        const auto filePath = folder / fromUtf8 (fileName);
        std::error_code ec;
        if (! std::filesystem::is_regular_file (filePath, ec))
        {
            def->warnings.push_back ("找不到打击乐采样：" + fileName);
            continue;
        }

        const auto norm = measureFileForKit (filePath);
        Region r;
        r.file = filePath;
        r.loKey = key;
        r.hiKey = key;
        r.rootKey = static_cast<double> (key);
        r.keyTrack = 0.0;
        r.loop = LoopMode::OneShot;
        r.release = release;
        r.gainDb = (norm.ok ? norm.gainDb : 0.0f) + globalGainDb;
        r.start = norm.ok ? norm.start : 0;
        r.lead = norm.ok ? norm.lead : 0;
        def->regions.push_back (std::move (r));
        def->keyNames.emplace_back (key, keyName);
    }

    if (def->regions.empty())
        throw EditError ("Kong 打击乐预设没有可用采样：" + def->name);

    return def;
}

std::string sanitizeId (const std::string& name)
{
    std::string out;
    out.reserve (name.size());
    for (unsigned char c : name)
    {
        if (std::isalnum (c))
            out.push_back (static_cast<char> (std::tolower (c)));
        else if (c == '-' || c == '_' || c == ' ')
        {
            if (! out.empty() && out.back() != '_')
                out.push_back ('_');
        }
    }
    while (! out.empty() && out.back() == '_')
        out.pop_back();
    if (out.empty())
        out = "inst";
    if (out.size() > 24)
        out.resize (24);
    return out;
}

std::string makeUniqueUserId (const std::filesystem::path& dir, const std::string& name)
{
    const std::string base = sanitizeId (name);
    std::random_device rd;
    std::mt19937 gen (rd());
    std::uniform_int_distribution<std::uint32_t> dist (0, 0xFFFFFFFFu);

    for (int attempt = 0; attempt < 64; ++attempt)
    {
        char hex[9] {};
        std::snprintf (hex, sizeof (hex), "%08x", dist (gen));
        const std::string candidate = base + "_" + hex;
        std::error_code ec;
        if (! std::filesystem::exists (dir / fromUtf8 (candidate + ".json"), ec))
            return candidate;
    }
    throw EditError ("无法生成唯一的用户音色 ID");
}

void writeFileAtomic (const std::filesystem::path& path, const std::string& contents)
{
    std::error_code ec;
    if (! path.parent_path().empty())
        std::filesystem::create_directories (path.parent_path(), ec);
    if (ec)
        throw EditError ("无法创建目录：" + toUtf8 (path.parent_path()));

    const auto tmp = path.parent_path() / (path.filename().native() + L".tmp");
    {
        std::ofstream out (tmp, std::ios::binary | std::ios::trunc);
        if (! out)
            throw EditError ("无法写入文件：" + toUtf8 (tmp));
        out.write (contents.data(), static_cast<std::streamsize> (contents.size()));
        out.flush();
        if (! out)
            throw EditError ("写入文件失败：" + toUtf8 (tmp));
    }

    std::filesystem::rename (tmp, path, ec);
    if (ec)
    {
        std::error_code rmEc;
        std::filesystem::remove (path, rmEc);
        ec.clear();
        std::filesystem::rename (tmp, path, ec);
        if (ec)
        {
            std::filesystem::remove (tmp, rmEc);
            throw EditError ("替换文件失败：" + toUtf8 (path));
        }
    }
}

struct UserInstrumentEntry
{
    std::string id;
    std::string name;
    Family family = Family::Other;
    std::optional<bool> percussive;
    std::vector<std::filesystem::path> files;
    std::filesystem::path jsonPath;
};

struct SearchBlob
{
    SoundInfo info;
    std::string nameLower;
    std::string sourceLower;
    std::string artLower;
    std::string familyLower;
    std::string idLower;
};

} // namespace

// ------------------------------------------------------------------ FluidSource

struct FluidSource::Impl
{
    struct ActiveNote
    {
        std::uint32_t handle = 0;
        int pitch = -1;
        bool used = false;
    };

    std::filesystem::path soundFontPath;
    std::string soundFontUtf8;
    int bank = 0;
    int program = 0;

    fluid_settings_t* settings = nullptr;
    fluid_synth_t* synth = nullptr;
    int sfontId = FLUID_FAILED;
    double sampleRate = 48000.0;
    int maxBlock = 512;

    std::vector<float> scratchL;
    std::vector<float> scratchR;

    std::array<ActiveNote, 256> activeNotes {};
    std::array<int, 128> pitchCounts {};
    std::size_t writeCursor = 0;

    Impl (const std::filesystem::path& path, int b, int p)
        : soundFontPath (path), soundFontUtf8 (toUtf8 (path)), bank (b), program (p)
    {
        installFluidLogSilence();
        std::error_code ec;
        if (soundFontPath.empty() || ! std::filesystem::is_regular_file (soundFontPath, ec))
            throw EditError ("找不到 SoundFont 文件：" + soundFontUtf8);
        if (bank < 0 || bank > 16383 || program < 0 || program > 127)
            throw EditError ("SoundFont 音色编号超出范围：" + std::to_string (bank) + ":" + std::to_string (program));

        createSynth (sampleRate);
        scratchL.assign (static_cast<std::size_t> (std::max (maxBlock, 256)), 0.0f);
        scratchR.assign (static_cast<std::size_t> (std::max (maxBlock, 256)), 0.0f);
    }

    ~Impl()
    {
        destroySynth();
    }

    void destroySynth()
    {
        std::lock_guard lock (gFluidLifecycleMutex);
        if (synth)
        {
            delete_fluid_synth (synth);
            synth = nullptr;
        }
        if (settings)
        {
            delete_fluid_settings (settings);
            settings = nullptr;
        }
        sfontId = FLUID_FAILED;
    }

    void applyChannelDefaults()
    {
        if (! synth)
            return;
        fluid_synth_cc (synth, 0, 1, 0);
        // Match SamplerSource default CC7=127 so unity tracks share identical controller gain.
        fluid_synth_cc (synth, 0, 7, 127);
        fluid_synth_cc (synth, 0, 10, 64);
        fluid_synth_cc (synth, 0, 11, 127);
        fluid_synth_cc (synth, 0, 64, 0);
        fluid_synth_cc (synth, 0, 65, 0);
        fluid_synth_cc (synth, 0, 66, 0);
        fluid_synth_cc (synth, 0, 67, 0);
        fluid_synth_cc (synth, 0, 91, 0);
        fluid_synth_cc (synth, 0, 93, 0);
        fluid_synth_cc (synth, 0, 100, 127);
        fluid_synth_cc (synth, 0, 101, 127);
        fluid_synth_pitch_wheel_sens (synth, 0, 2);
        fluid_synth_pitch_bend (synth, 0, 8192);
        fluid_synth_channel_pressure (synth, 0, 0);
    }

    void clearNoteTable()
    {
        activeNotes.fill (ActiveNote {});
        pitchCounts.fill (0);
        writeCursor = 0;
    }

    void createSynth (double sr)
    {
        const double clampedSr = std::clamp (sr, kFluidMinSampleRate, kFluidMaxSampleRate);
        destroySynth();

        settings = new_fluid_settings();
        if (! settings)
            throw EditError ("无法初始化 FluidSynth 设置");

        fluid_settings_setint (settings, "synth.reverb.active", 0);
        fluid_settings_setint (settings, "synth.chorus.active", 0);
        fluid_settings_setint (settings, "synth.threadsafe-api", 0);
        fluid_settings_setint (settings, "synth.cpu-cores", 1);
        fluid_settings_setint (settings, "synth.polyphony", kFluidPolyphony);
        fluid_settings_setint (settings, "synth.audio-channels", 1);
        fluid_settings_setint (settings, "synth.audio-groups", 1);
        fluid_settings_setint (settings, "synth.min-note-length", 0);
        fluid_settings_setnum (settings, "synth.sample-rate", clampedSr);
        fluid_settings_setnum (settings, "synth.gain", kFluidDefaultGain);
        // Decode only the samples of our own preset; a whole SF3 file takes seconds. They are loaded by program_select
        // below, which only ever runs here, never on the audio thread.
        fluid_settings_setint (settings, "synth.dynamic-sample-loading", 1);

        synth = new_fluid_synth (settings);
        if (! synth)
        {
            delete_fluid_settings (settings);
            settings = nullptr;
            throw EditError ("无法创建 FluidSynth 合成器实例");
        }

        sfontId = fluid_synth_sfload (synth, soundFontUtf8.c_str(), 0);
        if (sfontId == FLUID_FAILED)
        {
            delete_fluid_synth (synth);
            delete_fluid_settings (settings);
            synth = nullptr;
            settings = nullptr;
            throw EditError ("无法加载 SoundFont 文件：" + soundFontUtf8);
        }

        fluid_sfont_t* sfont = fluid_synth_get_sfont_by_id (synth, sfontId);
        if (! sfont || ! fluid_sfont_get_preset (sfont, bank, program))
        {
            delete_fluid_synth (synth);
            delete_fluid_settings (settings);
            synth = nullptr;
            settings = nullptr;
            sfontId = FLUID_FAILED;
            throw EditError ("SoundFont 中找不到预设 " + std::to_string (bank) + ":" + std::to_string (program)
                             + "（" + soundFontUtf8 + "）");
        }

        const std::lock_guard lock (gFluidLifecycleMutex);
        fluid_synth_reverb_on (synth, -1, 0);
        fluid_synth_chorus_on (synth, -1, 0);
        fluid_synth_set_interp_method (synth, -1, FLUID_INTERP_4THORDER);
        fluid_synth_set_channel_type (synth, 0, bank == 128 ? CHANNEL_TYPE_DRUM : CHANNEL_TYPE_MELODIC);
        if (fluid_synth_program_select (synth, 0, sfontId, bank, program) != FLUID_OK)
        {
            delete_fluid_synth (synth);
            delete_fluid_settings (settings);
            synth = nullptr;
            settings = nullptr;
            sfontId = FLUID_FAILED;
            throw EditError ("无法选择 SoundFont 预设 " + std::to_string (bank) + ":" + std::to_string (program));
        }

        sampleRate = clampedSr;
        clearNoteTable();
        applyChannelDefaults();
    }
};

FluidSource::FluidSource (const std::filesystem::path& soundFont, int bank, int program)
    : impl_ (std::make_unique<Impl> (soundFont, bank, program))
{
}

FluidSource::~FluidSource() = default;

void FluidSource::prepare (double sampleRate, int maxBlock)
{
    if (sampleRate <= 0.0 || ! std::isfinite (sampleRate))
        sampleRate = 48000.0;
    const double clampedSr = std::clamp (sampleRate, kFluidMinSampleRate, kFluidMaxSampleRate);
    const int safeBlock = std::max (maxBlock, 256);

    if (std::abs (clampedSr - impl_->sampleRate) > 1e-3)
        impl_->createSynth (clampedSr);
    else
        reset();

    impl_->maxBlock = safeBlock;
    if (static_cast<int> (impl_->scratchL.size()) < safeBlock)
    {
        impl_->scratchL.assign (static_cast<std::size_t> (safeBlock), 0.0f);
        impl_->scratchR.assign (static_cast<std::size_t> (safeBlock), 0.0f);
    }
}

void FluidSource::noteOn (std::uint32_t handle, int pitch, int velocity, std::uint32_t /*ordinal*/)
{
    if (! impl_->synth)
        return;
    if (velocity <= 0)
    {
        noteOff (handle);
        return;
    }
    if (pitch < 0 || pitch > 127)
        return;

    auto& notes = impl_->activeNotes;
    std::size_t slot = notes.size();
    for (std::size_t i = 0; i < notes.size(); ++i)
    {
        if (! notes[i].used)
        {
            slot = i;
            break;
        }
    }
    if (slot == notes.size())
    {
        slot = impl_->writeCursor % notes.size();
        ++impl_->writeCursor;
        const int oldPitch = notes[slot].pitch;
        if (oldPitch >= 0 && oldPitch < 128 && impl_->pitchCounts[static_cast<std::size_t> (oldPitch)] > 0)
        {
            if (--impl_->pitchCounts[static_cast<std::size_t> (oldPitch)] == 0)
                fluid_synth_noteoff (impl_->synth, 0, oldPitch);
        }
    }

    notes[slot] = { handle, pitch, true };
    ++impl_->pitchCounts[static_cast<std::size_t> (pitch)];
    fluid_synth_noteon (impl_->synth, 0, pitch, std::clamp (velocity, 1, 127));
}

void FluidSource::noteOff (std::uint32_t handle)
{
    if (! impl_->synth)
        return;
    for (auto& entry : impl_->activeNotes)
    {
        if (entry.used && entry.handle == handle)
        {
            const int pitch = entry.pitch;
            entry = {};
            if (pitch >= 0 && pitch < 128 && impl_->pitchCounts[static_cast<std::size_t> (pitch)] > 0)
            {
                if (--impl_->pitchCounts[static_cast<std::size_t> (pitch)] == 0)
                    fluid_synth_noteoff (impl_->synth, 0, pitch);
            }
            return;
        }
    }
}

void FluidSource::control (int kind, int value)
{
    if (! impl_->synth)
        return;

    if (kind == ControlEvent::kPitchBend)
    {
        fluid_synth_pitch_bend (impl_->synth, 0, std::clamp (value + 8192, 0, 16383));
        return;
    }
    if (kind == ControlEvent::kPressure)
    {
        fluid_synth_channel_pressure (impl_->synth, 0, std::clamp (value, 0, 127));
        return;
    }
    if (kind < 0 || kind > 127)
        return;

    if (kind == 0 || kind == 32)
        return;
    if (kind == 120)
    {
        impl_->clearNoteTable();
        fluid_synth_all_sounds_off (impl_->synth, 0);
        return;
    }
    if (kind == 123)
    {
        allNotesOff();
        return;
    }
    // Internal reverb/chorus are disabled in favour of HallReverb.
    if (kind == 91 || kind == 93)
        return;

    fluid_synth_cc (impl_->synth, 0, kind, std::clamp (value, 0, 127));
}

void FluidSource::allNotesOff()
{
    if (! impl_->synth)
        return;
    impl_->clearNoteTable();
    fluid_synth_cc (impl_->synth, 0, 64, 0);
    fluid_synth_all_notes_off (impl_->synth, 0);
}

void FluidSource::reset()
{
    if (! impl_->synth)
        return;
    impl_->clearNoteTable();
    fluid_synth_all_sounds_off (impl_->synth, 0);
    impl_->applyChannelDefaults();
}

void FluidSource::render (float* left, float* right, int frames)
{
    if (! impl_->synth || ! left || frames <= 0)
        return;

    const int chunkCap = static_cast<int> (impl_->scratchL.size());
    int offset = 0;
    while (offset < frames)
    {
        const int n = std::min (chunkCap, frames - offset);
        fluid_synth_write_float (impl_->synth, n,
                                 impl_->scratchL.data(), 0, 1,
                                 impl_->scratchR.data(), 0, 1);
        for (int i = 0; i < n; ++i)
        {
            left[offset + i] += impl_->scratchL[static_cast<std::size_t> (i)];
            if (right)
                right[offset + i] += impl_->scratchR[static_cast<std::size_t> (i)];
        }
        offset += n;
    }
}

bool FluidSource::active() const
{
    return impl_->synth && fluid_synth_get_active_voice_count (impl_->synth) > 0;
}

// ------------------------------------------------------------------ SoundBank

struct SoundBank::Impl
{
    struct IndexedState
    {
        SoundBankConfig config;
        std::vector<SearchBlob> entries;
        std::unordered_map<std::string, std::size_t> byRef;

        std::filesystem::path defaultSfPath;
        bool hasDefaultSf = false;
        std::vector<SoundFontIndex::Preset> defaultSfPresets;
        std::unordered_map<std::string, std::filesystem::path> sfByLibrary;
        std::vector<std::shared_ptr<AnchorSynth>> anchors;

        bool kongValid = false;
        std::filesystem::path kongRoot;
        std::unordered_map<std::string, Json> kongPresets;
        std::unordered_map<std::string, KongPatch> kongPatches;

        std::unordered_map<std::string, PackSound> packs;
        std::unordered_map<std::string, UserInstrumentEntry> users;
    };

    mutable std::shared_mutex mutex;
    std::shared_ptr<const IndexedState> state;
    std::unordered_map<std::string, std::weak_ptr<const InstrumentDef>> kongCache;
    std::mutex kongCacheMutex;
    std::function<void()> changeCallback;

    explicit Impl (SoundBankConfig cfg)
    {
        state = buildState (std::move (cfg), {});
    }

    static std::shared_ptr<IndexedState> buildState (SoundBankConfig cfg,
                                                     const std::shared_ptr<const IndexedState>& previous)
    {
        auto next = std::make_shared<IndexedState>();
        next->config = cfg;

        auto appendInfo = [&] (SoundInfo info, std::string idLower = {})
        {
            const std::string key = refKey (info.ref);
            if (next->byRef.contains (key))
                return;
            SearchBlob blob;
            blob.nameLower = toLowerAscii (info.name);
            blob.sourceLower = toLowerAscii (info.source);
            blob.artLower = toLowerAscii (info.articulation);
            blob.familyLower = toLowerAscii (std::string (familyName (info.family)) + " " + familyChineseName (info.family));
            blob.idLower = idLower.empty() ? toLowerAscii (info.ref.preset) : std::move (idLower);
            blob.info = std::move (info);
            next->byRef.emplace (key, next->entries.size());
            next->entries.push_back (std::move (blob));
        };

        // 1. Default SoundFont ("sf2:default")
        std::string defaultCanon;
        if (! cfg.defaultSoundFont.empty())
        {
            auto [anchor, idx] = loadAndIndexSoundFont (cfg.defaultSoundFont, true);
            if (anchor)
            {
                defaultCanon = canonicalPathKey (cfg.defaultSoundFont);
                next->hasDefaultSf = true;
                next->defaultSfPath = cfg.defaultSoundFont;
                next->defaultSfPresets = idx.presets;
                next->sfByLibrary.emplace ("sf2:default", cfg.defaultSoundFont);
                next->anchors.push_back (std::move (anchor));

                const auto drumKeys = gmDrumKeyNames();
                // A default SoundFont may hold anything. Only a full first bank follows the General MIDI numbering.
                const bool generalMidi = std::count_if (idx.presets.begin(), idx.presets.end(),
                                                        [] (const auto& preset) { return preset.bank == 0; }) >= 100;
                for (const auto& preset : idx.presets)
                {
                    const bool drum = (preset.bank == 128);
                    SoundInfo info;
                    info.ref = { "sf2:default", std::to_string (preset.bank) + ":" + std::to_string (preset.program) };
                    info.name = preset.name.empty() ? ("Program " + std::to_string (preset.program)) : preset.name;
                    info.source = idx.sourceName;
                    info.family = guessFamily (info.name, preset.program, drum);
                    if (generalMidi && (preset.bank == 0 || drum))
                        if (const auto chinese = drum ? gmDrumKitName (preset.program) : gmProgramName (preset.program); ! chinese.empty())
                            info.name = preset.name.empty() ? chinese : chinese + " " + preset.name;
                    info.drum = drum;
                    if (drum)
                        info.keyNames = drumKeys;
                    appendInfo (std::move (info));
                }
            }
        }

        // 2. Additional SoundFonts ("sf2:<path>")
        for (const auto& sfPath : cfg.soundFonts)
        {
            if (sfPath.empty())
                continue;
            const auto canon = canonicalPathKey (sfPath);
            if (! defaultCanon.empty() && canon == defaultCanon)
                continue;

            auto [anchor, idx] = loadAndIndexSoundFont (sfPath, false);
            if (! anchor)
                continue;
            const std::string lib = "sf2:" + genericUtf8 (sfPath);
            next->sfByLibrary.emplace (lib, sfPath);
            next->anchors.push_back (std::move (anchor));

            const auto drumKeys = gmDrumKeyNames();
            for (const auto& preset : idx.presets)
            {
                const bool drum = (preset.bank == 128);
                SoundInfo info;
                info.ref = { lib, std::to_string (preset.bank) + ":" + std::to_string (preset.program) };
                info.name = preset.name.empty() ? ("Program " + std::to_string (preset.program)) : preset.name;
                info.source = idx.sourceName;
                info.family = guessFamily (info.name, preset.program, drum);
                info.drum = drum;
                if (drum)
                    info.keyNames = drumKeys;
                appendInfo (std::move (info));
            }
        }

        // 3. Kong Audio ("kong") — omitted completely when kongRoot is empty or invalid.
        if (! cfg.kongRoot.empty() && KongLibrary::looksValid (cfg.kongRoot))
        {
            const auto presetsPath = cfg.resources / "kong" / "presets.json";
            const auto mapPath = cfg.resources / "kong" / "map.json";
            std::error_code ec;
            if (std::filesystem::is_regular_file (presetsPath, ec) && std::filesystem::is_regular_file (mapPath, ec))
            {
                try
                {
                    std::ifstream pf (presetsPath, std::ios::binary);
                    std::ifstream mf (mapPath, std::ios::binary);
                    const Json presetsJson = Json::parse (pf);
                    const Json mapJson = Json::parse (mf);

                    if (presetsJson.is_array() && mapJson.is_array())
                    {
                        for (const auto& mj : mapJson)
                        {
                            try
                            {
                                KongPatch patch = kongPatchFromJson (mj);
                                next->kongPatches.emplace (patch.id, std::move (patch));
                            }
                            catch (const EditError&)
                            {
                            }
                        }

                        for (const auto& pj : presetsJson)
                        {
                            if (! pj.is_object() || ! pj.contains ("id") || ! pj["id"].is_string())
                                continue;
                            const std::string id = pj["id"].get<std::string>();
                            const bool isKit = pj.contains ("kit") && pj["kit"].is_array() && ! pj["kit"].empty();
                            if (! isKit)
                            {
                                const std::string patchId = pj.value ("patch", std::string {});
                                if (! next->kongPatches.contains (patchId))
                                    continue;
                                if (resolveKongPatchFolder (cfg.kongRoot, patchId).empty())
                                    continue;
                            }

                            SoundInfo info;
                            info.ref = { "kong", id };
                            info.name = pj.value ("name", id);
                            info.source = "Kong Audio";
                            info.family = familyFromName (pj.value ("family", std::string ("other")));
                            info.articulation = pj.value ("articulation", std::string {});
                            info.low = std::clamp (pj.value ("low", 0), 0, 127);
                            info.high = std::clamp (pj.value ("high", 127), 0, 127);
                            if (isKit)
                            {
                                info.drum = true;
                                for (const auto& item : pj["kit"])
                                {
                                    if (item.is_object() && item.contains ("key"))
                                        info.keyNames.emplace_back (item["key"].get<int>(),
                                                                    item.value ("name", std::string {}));
                                }
                            }
                            else
                            {
                                info.drum = (info.family == Family::Drums);
                            }

                            next->kongPresets.emplace (id, pj);
                            appendInfo (std::move (info), toLowerAscii (id));
                        }

                        next->kongValid = ! next->kongPresets.empty();
                        next->kongRoot = cfg.kongRoot;
                    }
                }
                catch (const std::exception&)
                {
                }
            }
        }

        // 4. Downloaded packs ("pack")
        for (const auto& ps : cfg.packSounds)
        {
            if (ps.id.empty() || ps.sfz.empty())
                continue;
            next->packs.emplace (ps.id, ps);

            SoundInfo info;
            info.ref = { "pack", ps.id };
            info.name = ps.name.empty() ? ps.id : ps.name;
            info.source = ps.source.empty() ? "音色包" : ps.source;
            info.family = ps.family;
            info.articulation = ps.articulation;
            info.drum = (ps.family == Family::Drums);
            try
            {
                const auto instrument = parseSfz (ps.sfz); // text only: the samples are loaded when a track uses them
                info.low = instrument->lowKey;
                info.high = instrument->highKey;
            }
            catch (const std::exception&)
            {
                // Still listed, so that using it explains what is wrong with the file.
            }
            appendInfo (std::move (info), toLowerAscii (ps.id));
        }

        // 5. User instruments ("user") from <userDir>/instruments/<id>.json
        if (! cfg.userDir.empty())
        {
            const auto instDir = cfg.userDir / "instruments";
            std::error_code ec;
            if (std::filesystem::is_directory (instDir, ec))
            {
                std::vector<std::filesystem::path> files;
                for (const auto& entry : std::filesystem::directory_iterator (instDir, ec))
                {
                    if (entry.is_regular_file() && toLowerAscii (toUtf8 (entry.path().extension())) == ".json")
                        files.push_back (entry.path());
                }
                std::sort (files.begin(), files.end());

                for (const auto& jp : files)
                {
                    try
                    {
                        std::ifstream in (jp, std::ios::binary);
                        const Json j = Json::parse (in);
                        if (! j.is_object() || ! j.contains ("files") || ! j["files"].is_array())
                            continue;

                        UserInstrumentEntry ue;
                        ue.id = j.value ("id", toUtf8 (jp.stem()));
                        ue.name = j.value ("name", ue.id);
                        ue.family = familyFromName (j.value ("family", std::string ("other")));
                        if (j.contains ("percussive") && j["percussive"].is_boolean())
                            ue.percussive = j["percussive"].get<bool>();
                        for (const auto& f : j["files"])
                            if (f.is_string())
                                ue.files.push_back (fromUtf8 (f.get<std::string>()));
                        ue.jsonPath = jp;

                        if (ue.id.empty() || ue.files.empty())
                            continue;

                        SoundInfo info;
                        info.ref = { "user", ue.id };
                        info.name = ue.name;
                        info.source = "我的音色";
                        info.family = ue.family;
                        info.drum = ue.percussive.value_or (ue.family == Family::Drums);
                        next->users.emplace (ue.id, std::move (ue));
                        appendInfo (std::move (info));
                    }
                    catch (const std::exception&)
                    {
                    }
                }
            }
        }

        (void) previous;
        return next;
    }

    void replaceStateAndNotify (SoundBankConfig newCfg, bool clearKongCache)
    {
        std::shared_ptr<const IndexedState> prev;
        {
            std::shared_lock lock (mutex);
            prev = state;
        }
        auto next = buildState (std::move (newCfg), prev);

        std::function<void()> cb;
        {
            std::unique_lock lock (mutex);
            state = std::move (next);
            cb = changeCallback;
        }
        if (clearKongCache)
        {
            std::lock_guard clock (kongCacheMutex);
            kongCache.clear();
        }
        if (cb)
            cb();
    }

    std::shared_ptr<const IndexedState> snapshot() const
    {
        std::shared_lock lock (mutex);
        return state;
    }
};

SoundBank::SoundBank (SoundBankConfig cfg)
    : impl_ (std::make_unique<Impl> (std::move (cfg)))
{
}

SoundBank::~SoundBank() = default;

SoundBankConfig SoundBank::config() const
{
    return impl_->snapshot()->config;
}

void SoundBank::setConfig (SoundBankConfig cfg)
{
    const auto oldCfg = config();
    const bool clearKong = (canonicalPathKey (oldCfg.kongRoot) != canonicalPathKey (cfg.kongRoot))
                           || (canonicalPathKey (oldCfg.resources) != canonicalPathKey (cfg.resources));
    impl_->replaceStateAndNotify (std::move (cfg), clearKong);
}

std::vector<SoundInfo> SoundBank::all() const
{
    const auto st = impl_->snapshot();
    std::vector<SoundInfo> out;
    out.reserve (st->entries.size());
    for (const auto& blob : st->entries)
        out.push_back (blob.info);
    return out;
}

std::vector<SoundInfo> SoundBank::search (const std::string& query, std::optional<Family> family,
                                          std::size_t limit) const
{
    if (limit == 0)
        return {};

    const auto st = impl_->snapshot();
    const auto words = splitQueryWords (query);

    struct Ranked
    {
        int score = 0;
        std::size_t index = 0;
    };
    std::vector<Ranked> matches;

    for (std::size_t i = 0; i < st->entries.size(); ++i)
    {
        const auto& blob = st->entries[i];
        if (family.has_value() && blob.info.family != *family)
            continue;

        if (words.empty())
        {
            matches.push_back ({ 0, i });
            continue;
        }

        int total = 0;
        bool allMatched = true;
        for (const auto& word : words)
        {
            const int s = scoreWordAgainstSound (word, blob.nameLower, blob.sourceLower,
                                                 blob.artLower, blob.familyLower, blob.idLower);
            if (s == 0)
            {
                allMatched = false;
                break;
            }
            total += s;
        }
        if (allMatched)
            matches.push_back ({ total, i });
    }

    if (! words.empty())
    {
        std::stable_sort (matches.begin(), matches.end(),
                          [&] (const Ranked& a, const Ranked& b)
                          {
                              if (a.score != b.score)
                                  return a.score > b.score;
                              return st->entries[a.index].info.name < st->entries[b.index].info.name;
                          });
    }

    const std::size_t count = std::min (limit, matches.size());
    std::vector<SoundInfo> out;
    out.reserve (count);
    for (std::size_t i = 0; i < count; ++i)
        out.push_back (st->entries[matches[i].index].info);
    return out;
}

std::optional<SoundInfo> SoundBank::info (const SoundRef& ref) const
{
    if (ref.empty())
        return std::nullopt;

    const auto st = impl_->snapshot();
    if (auto it = st->byRef.find (refKey (ref)); it != st->byRef.end())
        return st->entries[it->second].info;

    // Also match alternative slash styles for explicit sf2:<path> references.
    if (ref.library.starts_with ("sf2:") && ref.library != "sf2:default")
    {
        const auto targetCanon = canonicalPathKey (fromUtf8 (ref.library.substr (4)));
        for (const auto& blob : st->entries)
        {
            if (blob.info.ref.preset == ref.preset && blob.info.ref.library.starts_with ("sf2:")
                && blob.info.ref.library != "sf2:default")
            {
                if (canonicalPathKey (fromUtf8 (blob.info.ref.library.substr (4))) == targetCanon)
                    return blob.info;
            }
        }
    }
    return std::nullopt;
}

std::string SoundBank::displayName (const SoundRef& ref) const
{
    if (ref.empty())
        return "未指定音色";
    if (const auto found = info (ref))
        return found->name;
    if (ref.preset.empty())
        return "缺失：" + ref.library;
    return "缺失：" + ref.library + " / " + ref.preset;
}

SoundRef SoundBank::chooseForImport (const std::string& trackName, int bank, int program, bool drum) const
{
    const auto st = impl_->snapshot();
    if (st->hasDefaultSf)
    {
        const int wantBank = drum ? 128 : bank;
        const SoundRef exact { "sf2:default", std::to_string (wantBank) + ":" + std::to_string (program) };
        if (st->byRef.contains (refKey (exact)))
            return exact;

        const SoundRef fallback { "sf2:default", std::to_string (drum ? 128 : 0) + ":" + std::to_string (drum ? 0 : program) };
        if (st->byRef.contains (refKey (fallback)))
            return fallback;
    }
    return defaultSoundChooser (trackName, bank, program, drum);
}

std::vector<SoundInfo> SoundBank::suggestionsFor (const Track& track) const
{
    const auto st = impl_->snapshot();
    std::string currentLib;
    if (! track.arts.empty())
        currentLib = track.arts.front().sound.library;

    const auto nameWords = splitQueryWords (track.name);
    struct Ranked
    {
        int score = 0;
        std::size_t index = 0;
    };
    std::vector<Ranked> matches;

    for (std::size_t i = 0; i < st->entries.size(); ++i)
    {
        const auto& blob = st->entries[i];
        if (! currentLib.empty() && blob.info.ref.library == currentLib)
            continue;
        if (blob.info.ref.library == "sf2:default")
            continue;
        if (blob.info.drum != track.drum)
            continue;

        int score = 0;
        if (blob.info.family == track.family && track.family != Family::Other)
            score += 40;
        for (const auto& word : nameWords)
            score += scoreWordAgainstSound (word, blob.nameLower, blob.sourceLower,
                                            blob.artLower, blob.familyLower, blob.idLower);

        if (score >= 40)
            matches.push_back ({ score, i });
    }

    std::stable_sort (matches.begin(), matches.end(),
                      [&] (const Ranked& a, const Ranked& b)
                      {
                          if (a.score != b.score)
                              return a.score > b.score;
                          return st->entries[a.index].info.name < st->entries[b.index].info.name;
                      });

    const std::size_t limit = std::min<std::size_t> (12, matches.size());
    std::vector<SoundInfo> out;
    out.reserve (limit);
    for (std::size_t i = 0; i < limit; ++i)
        out.push_back (st->entries[matches[i].index].info);
    return out;
}

std::unique_ptr<SoundSource> SoundBank::create (const SoundRef& ref, double sampleRate, int maxBlock) const
{
    if (ref.empty())
        throw EditError ("未指定音色");

    const auto st = impl_->snapshot();

    if (ref.library.starts_with ("sf2:"))
    {
        int bank = 0;
        int program = 0;
        if (! parseBankProgram (ref.preset, bank, program))
            throw EditError ("SoundFont 预设格式无效：" + ref.preset + "（需要 bank:program）");

        std::filesystem::path sfPath;
        if (ref.library == "sf2:default")
        {
            if (! st->hasDefaultSf)
                throw EditError ("未配置或无法加载默认 SoundFont");
            sfPath = st->defaultSfPath;
        }
        else if (auto it = st->sfByLibrary.find (ref.library); it != st->sfByLibrary.end())
        {
            sfPath = it->second;
        }
        else
        {
            sfPath = fromUtf8 (ref.library.substr (4));
        }

        auto src = std::make_unique<FluidSource> (sfPath, bank, program);
        src->prepare (sampleRate, maxBlock);
        return src;
    }

    if (ref.library == "kong")
    {
        if (! st->kongValid)
            throw EditError ("Kong 音色库未配置或不可用");
        const auto pit = st->kongPresets.find (ref.preset);
        if (pit == st->kongPresets.end())
            throw EditError ("找不到 Kong 预设：" + ref.preset);

        const Json preset = pit->second;
        const std::string cacheKey = canonicalPathKey (st->kongRoot) + "\n" + ref.preset;

        InstrumentPtr def;
        {
            std::lock_guard clock (impl_->kongCacheMutex);
            if (auto cit = impl_->kongCache.find (cacheKey); cit != impl_->kongCache.end())
                def = cit->second.lock();
        }

        if (! def)
        {
            const bool isKit = preset.contains ("kit") && preset["kit"].is_array() && ! preset["kit"].empty();
            if (isKit)
            {
                def = buildKongKit (st->kongRoot, preset);
            }
            else
            {
                const std::string patchId = preset.value ("patch", std::string {});
                const auto mapIt = st->kongPatches.find (patchId);
                if (mapIt == st->kongPatches.end())
                    throw EditError ("找不到 Kong 映射：" + patchId);
                KongLibrary lib (st->kongRoot);
                def = lib.build (mapIt->second, preset);
            }
            std::lock_guard clock (impl_->kongCacheMutex);
            impl_->kongCache[cacheKey] = def;
        }

        auto src = std::make_unique<SamplerSource> (def);
        src->prepare (sampleRate, maxBlock);
        return src;
    }

    if (ref.library == "pack")
    {
        const auto it = st->packs.find (ref.preset);
        if (it == st->packs.end())
            throw EditError ("找不到音色包预设：" + ref.preset);
        const auto sfzPath = it->second.sfz;
        auto def = parseSfz (sfzPath);
        auto src = std::make_unique<SamplerSource> (std::move (def));
        src->prepare (sampleRate, maxBlock);
        return src;
    }

    if (ref.library == "user")
    {
        const auto it = st->users.find (ref.preset);
        if (it == st->users.end())
            throw EditError ("找不到用户音色：" + ref.preset);
        const auto entry = it->second;
        InstrumentPtr def;
        if (entry.files.size() == 1 && toLowerAscii (toUtf8 (entry.files.front().extension())) == ".sfz")
            def = parseSfz (entry.files.front());
        else
            def = instrumentFromFiles (entry.files, entry.percussive);
        auto src = std::make_unique<SamplerSource> (std::move (def));
        src->prepare (sampleRate, maxBlock);
        return src;
    }

    throw EditError ("未知的音色来源：" + ref.library);
}

std::vector<SoundRef> SoundBank::addSoundFont (const std::filesystem::path& path)
{
    std::error_code ec;
    if (path.empty() || ! std::filesystem::is_regular_file (path, ec))
        throw EditError ("找不到 SoundFont 文件：" + toUtf8 (path));

    auto [anchor, idx] = loadAndIndexSoundFont (path, false);
    if (! anchor || idx.presets.empty())
        throw EditError ("无法读取 SoundFont 预设：" + toUtf8 (path));

    auto cfg = config();
    const auto targetCanon = canonicalPathKey (path);
    const bool exists = std::any_of (cfg.soundFonts.begin(), cfg.soundFonts.end(),
                                     [&] (const auto& p) { return canonicalPathKey (p) == targetCanon; });
    if (! exists)
        cfg.soundFonts.push_back (path);

    const std::string lib = "sf2:" + genericUtf8 (path);
    std::vector<SoundRef> refs;
    refs.reserve (idx.presets.size());
    for (const auto& p : idx.presets)
        refs.push_back ({ lib, std::to_string (p.bank) + ":" + std::to_string (p.program) });

    impl_->replaceStateAndNotify (std::move (cfg), false);
    return refs;
}

SoundRef SoundBank::addInstrument (const std::vector<std::filesystem::path>& filesOrFolderOrSfz,
                                   const std::string& name, Family family, std::optional<bool> percussive)
{
    auto cfg = config();
    if (cfg.userDir.empty())
        throw EditError ("未配置用户音色目录");
    if (filesOrFolderOrSfz.empty())
        throw EditError ("未提供任何采样文件或文件夹");

    // Validate before writing the definition file.
    InstrumentPtr def;
    if (filesOrFolderOrSfz.size() == 1
        && toLowerAscii (toUtf8 (filesOrFolderOrSfz.front().extension())) == ".sfz")
    {
        def = parseSfz (filesOrFolderOrSfz.front());
    }
    else
    {
        def = instrumentFromFiles (filesOrFolderOrSfz, percussive);
    }

    const auto instDir = cfg.userDir / "instruments";
    std::error_code ec;
    std::filesystem::create_directories (instDir, ec);
    if (ec)
        throw EditError ("无法创建用户音色目录：" + toUtf8 (instDir));

    const std::string id = makeUniqueUserId (instDir, name);
    const std::string display = name.empty() ? (def->name.empty() ? id : def->name) : name;

    Json filesJson = Json::array();
    for (const auto& f : filesOrFolderOrSfz)
    {
        std::error_code absEc;
        const auto abs = std::filesystem::absolute (f, absEc);
        filesJson.push_back (genericUtf8 (absEc ? f : abs));
    }

    Json j {
        { "id", id },
        { "name", display },
        { "family", familyName (family) },
        { "files", std::move (filesJson) },
    };
    if (percussive.has_value())
        j["percussive"] = *percussive;

    writeFileAtomic (instDir / fromUtf8 (id + ".json"), j.dump (2));
    impl_->replaceStateAndNotify (std::move (cfg), false);
    return { "user", id };
}

void SoundBank::removeInstrument (const SoundRef& ref)
{
    auto cfg = config();
    if (ref.library == "user")
    {
        if (cfg.userDir.empty())
            throw EditError ("未配置用户音色目录");
        const auto jsonPath = cfg.userDir / "instruments" / fromUtf8 (ref.preset + ".json");
        std::error_code ec;
        if (! std::filesystem::is_regular_file (jsonPath, ec))
            throw EditError ("找不到用户音色定义：" + ref.preset);
        std::filesystem::remove (jsonPath, ec);
        if (ec)
            throw EditError ("无法删除用户音色定义：" + ref.preset);
        impl_->replaceStateAndNotify (std::move (cfg), false);
        return;
    }

    if (ref.library.starts_with ("sf2:") && ref.library != "sf2:default")
    {
        const auto targetCanon = canonicalPathKey (fromUtf8 (ref.library.substr (4)));
        const auto oldSize = cfg.soundFonts.size();
        cfg.soundFonts.erase (std::remove_if (cfg.soundFonts.begin(), cfg.soundFonts.end(),
                                              [&] (const auto& p) { return canonicalPathKey (p) == targetCanon; }),
                              cfg.soundFonts.end());
        if (cfg.soundFonts.size() == oldSize)
            throw EditError ("找不到已添加的 SoundFont：" + ref.library);
        impl_->replaceStateAndNotify (std::move (cfg), false);
        return;
    }

    throw EditError ("只能移除用户添加的音色：" + ref.library);
}

void SoundBank::setChangeCallback (std::function<void()> cb)
{
    std::unique_lock lock (impl_->mutex);
    impl_->changeCallback = std::move (cb);
}

} // namespace bl
