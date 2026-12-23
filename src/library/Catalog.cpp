#include "Catalog.h"

#include "core/Paths.h"
#include "core/ProjectEditor.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

namespace bl
{
namespace
{

constexpr std::chrono::milliseconds kDefaultOnlineInterval { 5000 };

// Single list of commercial products, operating system soundbanks, and game franchises whose uploads are frequently
// mislabelled as public domain or CC0. Keep entries lowercase ASCII (or exact UTF-8).
struct KeywordRule
{
    const char* text;
    bool wordBoundary;
};

constexpr std::array<KeywordRule, 58> kUnclearSourceKeywords { {
    { "roland", false },
    { "yamaha", false },
    { "korg", false },
    { "casio", false },
    { "akai", true },
    { "ensoniq", false },
    { "e-mu", true },
    { "kurzweil", false },
    { "sound canvas", false },
    { "sc-55", true },
    { "sc-88", true },
    { "mt-32", true },
    { "jv-1080", true },
    { "xv-5080", true },
    { "syxg50", false },
    { "motif", true },
    { "tyros", false },
    { "triton", true },
    { "kronos", false },
    { "dx7", true },
    { "windows", false },
    { "microsoft gs", false },
    { "microsoft", false },
    { "gm.dls", false },
    { "kontakt", false },
    { "native instruments", false },
    { "omnisphere", false },
    { "spectrasonics", false },
    { "eastwest", false },
    { "spitfire", false },
    { "garageband", false },
    { "logic pro", false },
    { "fl studio", false },
    { "nintendo", false },
    { "super mario", false },
    { "mario", true },
    { "pokemon", false },
    { "pok\xC3\xA9mon", false },
    { "zelda", false },
    { "final fantasy", false },
    { "sonic", true },
    { "sega", true },
    { "capcom", false },
    { "konami", false },
    { "square enix", false },
    { "squaresoft", false },
    { "playstation", false },
    { "ps1", true },
    { "ps2", true },
    { "psx", true },
    { "snes", true },
    { "nes", true },
    { "n64", true },
    { "gameboy", false },
    { "game boy", false },
    { "gba", true },
    { "nds", true },
    { "earthbound", false },
} };

std::string toLowerAscii (std::string_view s)
{
    std::string out (s);
    for (char& c : out)
        c = static_cast<char> (std::tolower (static_cast<unsigned char> (c)));
    return out;
}

std::string trim (std::string_view s)
{
    std::size_t a = 0;
    std::size_t b = s.size();
    while (a < b && std::isspace (static_cast<unsigned char> (s[a])))
        ++a;
    while (b > a && std::isspace (static_cast<unsigned char> (s[b - 1])))
        --b;
    return std::string (s.substr (a, b - a));
}

bool isUnreserved (unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
           || c == '-' || c == '.' || c == '_' || c == '~';
}

std::string percentEncodeSegment (std::string_view seg)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve (seg.size());
    for (unsigned char c : seg)
    {
        if (isUnreserved (c))
        {
            out.push_back (static_cast<char> (c));
        }
        else
        {
            out.push_back ('%');
            out.push_back (kHex[(c >> 4) & 0x0F]);
            out.push_back (kHex[c & 0x0F]);
        }
    }
    return out;
}

std::string percentEncodePath (std::string_view path)
{
    std::string out;
    std::size_t pos = 0;
    while (pos <= path.size())
    {
        const auto slash = path.find ('/', pos);
        const auto seg = slash == std::string_view::npos ? path.substr (pos) : path.substr (pos, slash - pos);
        if (! out.empty())
            out.push_back ('/');
        out += percentEncodeSegment (seg);
        if (slash == std::string_view::npos)
            break;
        pos = slash + 1;
    }
    return out;
}

std::string percentDecode (std::string_view s)
{
    auto hexVal = [] (char c) -> int
    {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    std::string out;
    out.reserve (s.size());
    for (std::size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] == '%' && i + 2 < s.size())
        {
            const int hi = hexVal (s[i + 1]);
            const int lo = hexVal (s[i + 2]);
            if (hi >= 0 && lo >= 0)
            {
                out.push_back (static_cast<char> ((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back (s[i]);
    }
    return out;
}

bool isWordChar (unsigned char c)
{
    return std::isalnum (c) != 0;
}

bool containsKeyword (const std::string& lowerText, const KeywordRule& rule)
{
    const std::string_view needle = rule.text;
    std::size_t pos = 0;
    while ((pos = lowerText.find (needle, pos)) != std::string::npos)
    {
        if (! rule.wordBoundary)
            return true;
        const bool leftOk = (pos == 0) || ! isWordChar (static_cast<unsigned char> (lowerText[pos - 1]));
        const std::size_t end = pos + needle.size();
        const bool rightOk = (end == lowerText.size()) || ! isWordChar (static_cast<unsigned char> (lowerText[end]));
        if (leftOk && rightOk)
            return true;
        pos += 1;
    }
    return false;
}

bool matchesCommercialOrGameSource (const std::string& name, const std::string& description)
{
    const std::string hay = toLowerAscii (name + "\n" + description);
    for (const auto& rule : kUnclearSourceKeywords)
        if (containsKeyword (hay, rule))
            return true;
    return false;
}

const char* familyChineseName (Family f)
{
    switch (f)
    {
        case Family::Winds:   return "管乐 木管";
        case Family::Bowed:   return "拉弦";
        case Family::Keys:    return "键盘";
        case Family::Plucked: return "弹拨";
        case Family::Drums:   return "打击 打击乐 鼓";
        case Family::Brass:   return "铜管";
        case Family::Strings: return "弦乐";
        case Family::Guitar:  return "吉他";
        case Family::Bass:    return "贝斯 低音";
        case Family::Synth:   return "合成 合成器";
        case Family::Voice:   return "人声 合唱";
        case Family::Other:   return "其他 通用";
    }
    return "其他";
}

// Each inner vector is a bilingual synonym group used by searchCatalog.
const std::vector<std::vector<std::string>>& synonymGroups()
{
    static const std::vector<std::vector<std::string>> kGroups {
        { "piano", "钢琴", "三角钢琴", "立式钢琴", "grand piano", "upright piano", "steinway", "salamander" },
        { "harpsichord", "羽管键琴" },
        { "celesta", "celeste", "钢片琴" },
        { "organ", "管风琴", "pipe organ" },
        { "violin", "小提琴" },
        { "viola", "中提琴" },
        { "cello", "celli", "大提琴" },
        { "double bass", "contrabass", "basses", "低音提琴", "贝斯" },
        { "strings", "弦乐" },
        { "flute", "长笛", "笛", "笛子" },
        { "piccolo", "短笛" },
        { "alto flute", "中音长笛" },
        { "oboe", "双簧管" },
        { "cor anglais", "english horn", "英国管" },
        { "clarinet", "单簧管", "黑管" },
        { "bass clarinet", "低音单簧管" },
        { "bassoon", "巴松", "大管" },
        { "sax", "saxophone", "tenor sax", "萨克斯" },
        { "recorder", "竖笛" },
        { "ocarina", "陶笛" },
        { "harmonica", "口琴" },
        { "horn", "french horn", "圆号", "法国号" },
        { "trumpet", "小号" },
        { "trombone", "长号" },
        { "tuba", "大号" },
        { "brass", "铜管" },
        { "winds", "woodwinds", "木管", "管乐" },
        { "筝", "古筝", "越南筝", "dan tranh", "guzheng", "zither" },
        { "harp", "竖琴" },
        { "kalimba", "拇指琴", "卡林巴" },
        { "pipa", "琵琶" },
        { "erhu", "二胡" },
        { "guqin", "古琴" },
        { "guitar", "吉他" },
        { "choir", "chorus", "合唱", "人声" },
        { "marimba", "马林巴" },
        { "vibraphone", "颤音琴" },
        { "glockenspiel", "钟琴" },
        { "xylophone", "木琴" },
        { "tubular bells", "管钟" },
        { "timpani", "定音鼓" },
        { "percussion", "drums", "打击乐", "打击", "鼓" },
        { "gong", "锣", "大锣" },
        { "bongos", "邦戈", "邦戈鼓" },
        { "conga", "康加", "康加鼓" },
        { "darbuka", "达布卡", "达布卡鼓" },
        { "cajon", "卡洪", "卡洪鼓" },
        { "soundfont", "sf2", "sf3", "gm", "gs", "通用", "通用音色" },
        { "sustain", "长音" },
        { "staccato", "短音" },
        { "marcato", "重音" },
        { "pizzicato", "拨弦" },
        { "tremolo", "震音", "摇指" },
        { "legato", "连奏" },
        { "spiccato", "跳弓" },
        { "vibrato", "揉音", "颤音" },
        { "gliss", "glissando", "刮奏" },
    };
    return kGroups;
}

std::vector<std::string> splitQueryTokens (const std::string& query)
{
    std::vector<std::string> tokens;
    std::string cur;
    auto flush = [&]
    {
        if (! cur.empty())
        {
            tokens.push_back (toLowerAscii (cur));
            cur.clear();
        }
    };

    for (std::size_t i = 0; i < query.size(); ++i)
    {
        const unsigned char c = static_cast<unsigned char> (query[i]);
        // Treat UTF-8 full-width space (U+3000: E3 80 80) as a separator too.
        if (c == 0xE3 && i + 2 < query.size()
            && static_cast<unsigned char> (query[i + 1]) == 0x80
            && static_cast<unsigned char> (query[i + 2]) == 0x80)
        {
            flush();
            i += 2;
        }
        else if (std::isspace (c))
        {
            flush();
        }
        else
        {
            cur.push_back (static_cast<char> (c));
        }
    }
    flush();
    return tokens;
}

std::string buildSearchHaystack (const SoundPack& p)
{
    std::string hay;
    auto add = [&] (std::string_view s)
    {
        if (! s.empty())
        {
            hay.append (s);
            hay.push_back (' ');
        }
    };
    add (p.id);
    add (p.name);
    add (p.englishName);
    add (p.collection);
    add (p.author);
    add (familyName (p.family));
    add (familyChineseName (p.family));
    for (const auto& o : p.open)
        add (o.articulation);
    return toLowerAscii (hay);
}

// "harp" is a word of "concert harps", but not of "harpsichord". Chinese has no spaces, so any occurrence counts.
bool containsWord (const std::string& hay, const std::string& word)
{
    const auto letter = [&] (std::size_t i) { return i < hay.size() && std::isalnum (static_cast<unsigned char> (hay[i])) != 0; };
    if (word.empty() || static_cast<unsigned char> (word.front()) >= 0x80)
        return ! word.empty() && hay.find (word) != std::string::npos;
    for (auto at = hay.find (word); at != std::string::npos; at = hay.find (word, at + 1))
    {
        auto end = at + word.size();
        if (end < hay.size() && hay[end] == 's')
            ++end;
        if ((at == 0 || ! letter (at - 1)) && ! letter (end))
            return true;
    }
    return false;
}

bool tokenMatches (const std::string& hay, const std::string& token, bool wholeWords = false)
{
    if (wholeWords ? containsWord (hay, token) : hay.find (token) != std::string::npos)
        return true;

    for (const auto& group : synonymGroups())
    {
        const bool inGroup = std::any_of (group.begin(), group.end(), [&] (const std::string& term)
        {
            return term == token;
        });
        if (! inGroup)
            continue;
        for (const auto& term : group)
            if (containsWord (hay, term))
                return true;
    }
    return false;
}

std::string jsonStringOr (const nlohmann::json& j, const char* key, const std::string& fallback = {})
{
    const auto it = j.find (key);
    if (it == j.end() || it->is_null())
        return fallback;
    if (! it->is_string())
        throw EditError (std::string ("catalog.json 字段“") + key + "”必须是字符串。");
    return it->get<std::string>();
}

std::int64_t jsonInt64Or (const nlohmann::json& j, const char* key, std::int64_t fallback = 0)
{
    const auto it = j.find (key);
    if (it == j.end() || it->is_null())
        return fallback;
    if (! it->is_number_integer())
        throw EditError (std::string ("catalog.json 字段“") + key + "”必须是整数。");
    return it->get<std::int64_t>();
}

struct LicenseInfo
{
    std::string display;
    std::string termsNote;
    bool unclear = false;
};

LicenseInfo classifyLicense (const std::string& rawLicense)
{
    const std::string low = toLowerAscii (trim (rawLicense));
    if (low == "cc0")
        return { "CC0", "上传者标注为 CC0。", false };
    if (low == "public")
        return { "Public Domain", "上传者标注为公有领域。", false };
    if (low == "wtfpl")
        return { "WTFPL", "上传者标注为 WTFPL。", false };
    if (low == "by")
        return { "CC BY", "上传者标注为 CC BY（需署名）。", false };
    if (low == "by-3")
        return { "CC BY 3.0", "上传者标注为 CC BY 3.0（需署名）。", false };
    if (low == "by-sa")
        return { "CC BY-SA", "上传者标注为 CC BY-SA（需署名、相同方式共享）。", false };
    if (low == "by-nd")
        return { "CC BY-ND", "上传者标注为 CC BY-ND（需署名、禁止演绎）。", false };
    if (low == "by-nd-3")
        return { "CC BY-ND 3.0", "上传者标注为 CC BY-ND 3.0（需署名、禁止演绎）。", false };
    if (low == "by-nc")
        return { "CC BY-NC", "上传者标注为 CC BY-NC（仅限非商业使用）。", false };
    if (low == "gpl-v3")
        return { "GPL v3", "上传者标注为 GPL v3。", false };
    if (low == "copyright")
        return { "版权受限", "上传者标注为受版权保护，未经授权请勿商用。", true };
    if (low == "gray")
        return { "许可存疑（gray）", "站点标注许可存疑，来源可能受版权保护。", true };
    if (low == "various")
        return { "混合/未明确（various）", "包含多种或未明确说明的许可。", true };
    if (low.empty())
        return { "未注明许可", "上传者未填写许可信息。", true };
    return { rawLicense, "许可类型不明确（" + rawLicense + "）。", true };
}

std::string sanitizeOnlineId (std::string_view raw)
{
    std::string out = "ma-";
    for (unsigned char c : raw)
    {
        if (std::isalnum (c) || c == '-' || c == '_')
            out.push_back (static_cast<char> (std::tolower (c)));
        else
            out.push_back ('-');
    }
    if (out.size() > 64)
        out.resize (64);
    while (out.size() > 3 && (out.back() == '-' || out.back() == '.'))
        out.pop_back();
    if (out == "ma")
        out = "ma-item";
    return out;
}

std::string filenameFromUrl (const std::string& url, const std::string& id, const std::string& format)
{
    std::string path = url;
    const auto q = path.find_first_of ("?#");
    if (q != std::string::npos)
        path.erase (q);
    const auto slash = path.rfind ('/');
    std::string name = slash == std::string::npos ? std::string {} : percentDecode (path.substr (slash + 1));

    std::string clean;
    for (unsigned char c : name)
    {
        if (c < 0x20 || c == 0x7F || c == '/' || c == '\\' || c == ':' || c == '*'
            || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            clean.push_back ('_');
        else
            clean.push_back (static_cast<char> (c));
    }
    while (! clean.empty() && (clean.back() == ' ' || clean.back() == '.'))
        clean.pop_back();

    if (clean.empty() || clean == "." || clean == "..")
        clean = id + "." + format;

    const std::string low = toLowerAscii (clean);
    const bool hasKnownExt = low.ends_with (".sf2") || low.ends_with (".sf3") || low.ends_with (".sfz") || low.ends_with (".zip");
    if (! hasKnownExt)
        clean += "." + format;

    if (clean.size() > 120)
    {
        const auto dot = clean.rfind ('.');
        const std::string ext = dot == std::string::npos ? ("." + format) : clean.substr (dot);
        clean = id + ext;
    }
    return clean;
}

bool isHexSha256 (const std::string& s)
{
    if (s.size() != 64)
        return false;
    return std::all_of (s.begin(), s.end(), [] (unsigned char c)
    {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
}

struct CachedEntry
{
    SoundPack pack;
    bool unclear = false;
};

struct OnlineState
{
    std::mutex mu;
    OnlineSearchClock clock { kDefaultOnlineInterval, {}, {} };
    bool hasLastRequest = false;
    std::chrono::steady_clock::time_point lastRequest {};
    std::map<std::tuple<std::string, std::string, std::string>, std::vector<CachedEntry>> cache;
};

OnlineState& onlineState()
{
    static OnlineState s;
    return s;
}

void defaultSleepCancellable (std::chrono::milliseconds d, const std::atomic<bool>* cancel)
{
    const auto deadline = std::chrono::steady_clock::now() + d;
    while (true)
    {
        if (cancel != nullptr && cancel->load (std::memory_order_relaxed))
            throw HttpError (HttpError::Kind::Cancelled, 0, "已取消搜索。");
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            return;
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds> (deadline - now);
        std::this_thread::sleep_for (std::min (rem, std::chrono::milliseconds (50)));
    }
}

void waitForRateLimit (const std::atomic<bool>* cancel)
{
    while (true)
    {
        if (cancel != nullptr && cancel->load (std::memory_order_relaxed))
            throw HttpError (HttpError::Kind::Cancelled, 0, "已取消搜索。");

        std::chrono::milliseconds waitMs { 0 };
        std::function<void (std::chrono::milliseconds)> customSleep;
        {
            auto& st = onlineState();
            std::lock_guard<std::mutex> lk (st.mu);
            const auto now = st.clock.now ? st.clock.now() : std::chrono::steady_clock::now();
            if (! st.hasLastRequest || st.clock.minInterval <= std::chrono::milliseconds::zero()
                || now - st.lastRequest >= st.clock.minInterval)
            {
                st.lastRequest = now;
                st.hasLastRequest = true;
                return;
            }
            waitMs = std::chrono::duration_cast<std::chrono::milliseconds> (st.clock.minInterval - (now - st.lastRequest));
            customSleep = st.clock.sleep;
            if (customSleep)
            {
                // Advance reservation before unlocking so concurrent callers respect the gap too.
                st.lastRequest = st.lastRequest + st.clock.minInterval;
                st.hasLastRequest = true;
            }
        }

        if (customSleep)
        {
            customSleep (waitMs);
            if (cancel != nullptr && cancel->load (std::memory_order_relaxed))
                throw HttpError (HttpError::Kind::Cancelled, 0, "已取消搜索。");
            return;
        }
        defaultSleepCancellable (waitMs, cancel);
    }
}

OnlineResult filterCached (const std::vector<CachedEntry>& entries, bool includeUnclear)
{
    OnlineResult out;
    for (const auto& e : entries)
    {
        if (e.unclear && ! includeUnclear)
            ++out.hidden;
        else
            out.packs.push_back (e.pack);
    }
    return out;
}

std::string optionalStringField (const nlohmann::json& j, const char* key)
{
    const auto it = j.find (key);
    if (it == j.end() || it->is_null())
        return {};
    if (it->is_string())
        return it->get<std::string>();
    if (it->is_number_integer())
        return std::to_string (it->get<std::int64_t>());
    return {};
}

} // namespace

std::string SoundPack::fileUrl (const PackFile& f) const
{
    if (! f.url.empty())
        return f.url;
    if (repo.empty() || commit.empty() || f.path.empty())
        return {};
    return "https://raw.githubusercontent.com/" + repo + "/" + commit + "/" + percentEncodePath (f.path);
}

std::vector<SoundPack> loadCatalog (const std::filesystem::path& path)
{
    std::ifstream in (path, std::ios::binary);
    if (! in)
        throw EditError ("无法打开音源目录文件：" + toUtf8 (path));

    std::ostringstream ss;
    ss << in.rdbuf();
    const auto root = nlohmann::json::parse (ss.str(), nullptr, false);
    if (root.is_discarded() || ! root.is_object())
        throw EditError ("音源目录文件格式损坏（不是有效的 JSON 对象）：" + toUtf8 (path));

    const auto version = jsonInt64Or (root, "version", 0);
    if (version != 1)
        throw EditError ("不支持的音源目录版本：" + std::to_string (version));

    const auto packsIt = root.find ("packs");
    if (packsIt == root.end() || ! packsIt->is_array())
        throw EditError ("音源目录缺少 packs 数组。");

    std::vector<SoundPack> out;
    out.reserve (packsIt->size());
    std::set<std::string> seenIds;

    for (const auto& j : *packsIt)
    {
        if (! j.is_object())
            throw EditError ("音源目录中存在无效的条目（不是对象）。");

        SoundPack p;
        p.id = jsonStringOr (j, "id");
        p.name = jsonStringOr (j, "name");
        if (p.id.empty() || p.name.empty())
            throw EditError ("音源目录条目缺少 id 或 name。");
        if (! seenIds.insert (p.id).second)
            throw EditError ("音源目录存在重复的 id：" + p.id);

        p.englishName = jsonStringOr (j, "englishName");
        p.collection = jsonStringOr (j, "collection");
        p.author = jsonStringOr (j, "author");
        p.license = jsonStringOr (j, "license");
        p.licenseUrl = jsonStringOr (j, "licenseUrl");
        p.terms = jsonStringOr (j, "terms");
        p.page = jsonStringOr (j, "page");
        p.family = familyFromName (jsonStringOr (j, "family", "other"));

        const std::string kindStr = jsonStringOr (j, "kind");
        if (kindStr == "soundfont")
            p.kind = SoundPack::Kind::SoundFont;
        else if (kindStr == "sfz")
            p.kind = SoundPack::Kind::Sfz;
        else
            throw EditError ("音源 " + p.id + " 的 kind 无效：" + kindStr);

        p.repo = jsonStringOr (j, "repo");
        p.commit = jsonStringOr (j, "commit");

        const auto filesIt = j.find ("files");
        if (filesIt == j.end() || ! filesIt->is_array())
            throw EditError ("音源 " + p.id + " 缺少 files 数组。");

        std::int64_t sizeSum = 0;
        for (const auto& fj : *filesIt)
        {
            if (! fj.is_object())
                throw EditError ("音源 " + p.id + " 的 files 中存在无效项。");
            PackFile f;
            f.path = jsonStringOr (fj, "path");
            if (f.path.empty())
                throw EditError ("音源 " + p.id + " 存在空文件路径。");
            f.url = jsonStringOr (fj, "url");
            f.size = jsonInt64Or (fj, "size", 0);
            if (f.size < 0)
                throw EditError ("音源 " + p.id + " 的文件大小为负数：" + f.path);
            f.sha1 = jsonStringOr (fj, "sha1");
            f.sha256 = jsonStringOr (fj, "sha256");
            sizeSum += f.size;
            p.files.push_back (std::move (f));
        }

        if (const auto openIt = j.find ("open"); openIt != j.end())
        {
            if (! openIt->is_array())
                throw EditError ("音源 " + p.id + " 的 open 字段必须是数组。");
            for (const auto& oj : *openIt)
            {
                if (! oj.is_object())
                    throw EditError ("音源 " + p.id + " 的 open 中存在无效项。");
                const std::string openPath = jsonStringOr (oj, "path");
                if (openPath.empty())
                    throw EditError ("音源 " + p.id + " 的 open 存在空路径。");
                p.open.push_back ({ jsonStringOr (oj, "articulation"), openPath });
            }
        }

        p.totalSize = j.contains ("totalSize") ? jsonInt64Or (j, "totalSize", sizeSum) : sizeSum;
        if (p.totalSize < 0)
            throw EditError ("音源 " + p.id + " 的 totalSize 为负数。");
        p.curated = true;
        out.push_back (std::move (p));
    }

    return out;
}

std::vector<SoundPack> searchCatalog (const std::vector<SoundPack>& packs, const std::string& query, std::optional<Family> family)
{
    const auto tokens = splitQueryTokens (query);
    std::vector<SoundPack> out;
    std::size_t exact = 0; // packs that contain every token as a word come first
    for (const auto& p : packs)
    {
        if (family && p.family != *family)
            continue;
        if (tokens.empty())
        {
            out.push_back (p);
            continue;
        }
        const std::string hay = buildSearchHaystack (p);
        const bool allMatch = std::all_of (tokens.begin(), tokens.end(), [&] (const std::string& tok)
        {
            return tokenMatches (hay, tok);
        });
        if (! allMatch)
            continue;
        const bool words = std::all_of (tokens.begin(), tokens.end(), [&] (const std::string& tok) { return tokenMatches (hay, tok, true); });
        out.insert (words ? out.begin() + static_cast<std::ptrdiff_t> (exact++) : out.end(), p);
    }
    return out;
}

OnlineResult searchOnline (const Http& http, const OnlineSearch& search, const std::atomic<bool>* cancel,
                           const std::string& baseUrl)
{
    const std::string format = toLowerAscii (trim (search.format));
    if (format != "sf2" && format != "sf3" && format != "sfz")
        throw EditError ("在线搜索只支持 sf2、sf3 或 sfz 格式，当前为：" + search.format);

    std::string base = trim (baseUrl);
    while (! base.empty() && base.back() == '/')
        base.pop_back();
    const std::string queryTrimmed = trim (search.query);
    const auto cacheKey = std::make_tuple (base, toLowerAscii (queryTrimmed), format);

    {
        auto& st = onlineState();
        std::lock_guard<std::mutex> lk (st.mu);
        if (const auto it = st.cache.find (cacheKey); it != st.cache.end())
            return filterCached (it->second, search.includeUnclear);
    }

    waitForRateLimit (cancel);

    const std::string url = base + "/artifacts.json?q=" + percentEncodeSegment (queryTrimmed) + "&formats=" + percentEncodeSegment (format);
    const auto resp = http.get (url, 8 * 1024 * 1024, cancel);
    if (resp.status != 200)
    {
        if (resp.status == 429)
            throw HttpError (HttpError::Kind::Status, resp.status, "在线搜索请求过于频繁（429），请稍后再试。");
        throw HttpError (HttpError::Kind::Status, resp.status,
                         "在线搜索失败（状态码 " + std::to_string (resp.status) + "），请稍后重试。");
    }

    const auto root = nlohmann::json::parse (resp.body, nullptr, false);
    if (root.is_discarded() || ! root.is_array())
        throw HttpError (HttpError::Kind::Protocol, resp.status, "在线搜索返回的数据格式不正确，请稍后重试。");

    std::vector<CachedEntry> parsedEntries;
    parsedEntries.reserve (root.size());

    for (const auto& item : root)
    {
        if (! item.is_object())
            continue;

        bool matchesFormat = false;
        if (const auto fi = item.find ("formats"); fi != item.end() && fi->is_array())
        {
            for (const auto& fv : *fi)
            {
                if (fv.is_string() && toLowerAscii (fv.get<std::string>()) == format)
                {
                    matchesFormat = true;
                    break;
                }
            }
        }
        if (! matchesFormat)
            continue;

        const std::string rawId = optionalStringField (item, "id");
        const std::string name = optionalStringField (item, "name");
        if (rawId.empty() || name.empty())
            continue;

        const std::string author = optionalStringField (item, "author");
        const std::string rawLicense = optionalStringField (item, "license");
        const std::string fileUrl = optionalStringField (item, "file");
        const std::string fileHash = toLowerAscii (trim (optionalStringField (item, "file_hash")));
        const std::string moreInfo = optionalStringField (item, "more_info");
        const std::string pageUrl = optionalStringField (item, "url");
        const std::string description = optionalStringField (item, "description");

        const LicenseInfo lic = classifyLicense (rawLicense);
        const bool sourceSuspect = matchesCommercialOrGameSource (name, description);

        CachedEntry entry;
        entry.unclear = lic.unclear || sourceSuspect;

        SoundPack p;
        p.id = sanitizeOnlineId (rawId);
        p.name = name;
        p.englishName = name;
        p.collection = "musical-artifacts.com";
        p.author = author;
        p.statedLicense = rawLicense;
        p.license = lic.display;
        p.terms = "许可由上传者填写，未经核实。" + lic.termsNote;
        if (sourceSuspect)
            p.terms += " 名称或描述提及商业产品或游戏，可能涉及版权。";
        const std::string rawPage = ! moreInfo.empty() ? moreInfo : pageUrl;
        if (! rawPage.empty() && isAllowedUrl (rawPage))
            p.page = rawPage;
        p.kind = (format == "sfz") ? SoundPack::Kind::Sfz : SoundPack::Kind::SoundFont;
        p.family = Family::Other;
        p.curated = false;

        if (! fileUrl.empty() && isAllowedUrl (fileUrl))
        {
            PackFile f;
            f.path = filenameFromUrl (fileUrl, p.id, format);
            f.url = fileUrl;
            f.size = 0;
            if (isHexSha256 (fileHash))
                f.sha256 = fileHash;
            p.files.push_back (std::move (f));
            if (! toLowerAscii (p.files.front().path).ends_with (".zip"))
                p.open.push_back ({ "", p.files.front().path });
        }
        else
        {
            if (! moreInfo.empty() && isAllowedUrl (moreInfo))
                p.externalPage = moreInfo;
            else if (! pageUrl.empty() && isAllowedUrl (pageUrl))
                p.externalPage = pageUrl;
        }

        entry.pack = std::move (p);
        parsedEntries.push_back (std::move (entry));
    }

    {
        auto& st = onlineState();
        std::lock_guard<std::mutex> lk (st.mu);
        st.cache[cacheKey] = parsedEntries;
    }

    return filterCached (parsedEntries, search.includeUnclear);
}

void setOnlineSearchClockForTest (OnlineSearchClock clock)
{
    auto& st = onlineState();
    std::lock_guard<std::mutex> lk (st.mu);
    st.clock = std::move (clock);
    st.hasLastRequest = false;
    st.lastRequest = {};
}

void clearOnlineSearchCacheForTest()
{
    auto& st = onlineState();
    std::lock_guard<std::mutex> lk (st.mu);
    st.cache.clear();
    st.hasLastRequest = false;
    st.lastRequest = {};
}

} // namespace bl
