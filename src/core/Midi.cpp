#include "Midi.h"
#include "ProjectEditor.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <deque>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace bl
{

namespace
{

constexpr Tick kMaxSafeTick = (1LL << 50);

bool isValidUtf8 (std::span<const std::uint8_t> bytes)
{
    std::size_t i = 0;
    while (i < bytes.size())
    {
        const std::uint8_t b0 = bytes[i];
        if (b0 < 0x80)
        {
            ++i;
            continue;
        }
        if ((b0 & 0xE0) == 0xC0)
        {
            if (b0 < 0xC2 || i + 1 >= bytes.size()) return false;
            if ((bytes[i + 1] & 0xC0) != 0x80) return false;
            i += 2;
            continue;
        }
        if ((b0 & 0xF0) == 0xE0)
        {
            if (i + 2 >= bytes.size()) return false;
            const std::uint8_t b1 = bytes[i + 1];
            const std::uint8_t b2 = bytes[i + 2];
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) return false;
            if (b0 == 0xE0 && b1 < 0xA0) return false; // overlong
            if (b0 == 0xED && b1 >= 0xA0) return false; // surrogate
            i += 3;
            continue;
        }
        if ((b0 & 0xF8) == 0xF0)
        {
            if (b0 > 0xF4 || i + 3 >= bytes.size()) return false;
            const std::uint8_t b1 = bytes[i + 1];
            const std::uint8_t b2 = bytes[i + 2];
            const std::uint8_t b3 = bytes[i + 3];
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) return false;
            if (b0 == 0xF0 && b1 < 0x90) return false; // overlong
            if (b0 == 0xF4 && b1 > 0x8F) return false; // > U+10FFFF
            i += 4;
            continue;
        }
        return false;
    }
    return true;
}

#ifdef _WIN32
std::optional<std::string> decodeCodePage (std::span<const std::uint8_t> bytes, UINT cp)
{
    if (bytes.empty())
        return std::string {};
    if (bytes.size() > static_cast<std::size_t> (std::numeric_limits<int>::max()))
        return std::nullopt;
    const auto* ptr = reinterpret_cast<const char*> (bytes.data());
    const int srcLen = static_cast<int> (bytes.size());
    const int wLen = MultiByteToWideChar (cp, MB_ERR_INVALID_CHARS, ptr, srcLen, nullptr, 0);
    if (wLen <= 0)
        return std::nullopt;
    std::wstring wide (static_cast<std::size_t> (wLen), L'\0');
    if (MultiByteToWideChar (cp, MB_ERR_INVALID_CHARS, ptr, srcLen, wide.data(), wLen) <= 0)
        return std::nullopt;
    const int uLen = WideCharToMultiByte (CP_UTF8, 0, wide.data(), wLen, nullptr, 0, nullptr, nullptr);
    if (uLen <= 0)
        return std::nullopt;
    std::string utf8 (static_cast<std::size_t> (uLen), '\0');
    if (WideCharToMultiByte (CP_UTF8, 0, wide.data(), wLen, utf8.data(), uLen, nullptr, nullptr) <= 0)
        return std::nullopt;
    return utf8;
}
#endif

std::string decodeLatin1 (std::span<const std::uint8_t> bytes)
{
    std::string out;
    out.reserve (bytes.size() * 2);
    for (std::uint8_t b : bytes)
    {
        if (b < 0x80)
        {
            out.push_back (static_cast<char> (b));
        }
        else
        {
            out.push_back (static_cast<char> (0xC0 | (b >> 6)));
            out.push_back (static_cast<char> (0x80 | (b & 0x3F)));
        }
    }
    return out;
}

std::string toLowerAscii (const std::string& s)
{
    std::string out = s;
    for (char& ch : out)
        ch = static_cast<char> (std::tolower (static_cast<unsigned char> (ch)));
    return out;
}

bool containsAny (const std::string& s, std::initializer_list<const char*> needles)
{
    for (const char* n : needles)
        if (s.find (n) != std::string::npos)
            return true;
    return false;
}

std::string trimTrailingNulls (std::span<const std::uint8_t> data)
{
    std::size_t end = data.size();
    while (end > 0 && data[end - 1] == 0)
        --end;
    return decodeText (data.subspan (0, end));
}

std::uint16_t readBE16 (std::span<const std::uint8_t> b, std::size_t pos)
{
    return static_cast<std::uint16_t> ((static_cast<std::uint16_t> (b[pos]) << 8) | b[pos + 1]);
}

std::uint32_t readBE32 (std::span<const std::uint8_t> b, std::size_t pos)
{
    return (static_cast<std::uint32_t> (b[pos]) << 24)
         | (static_cast<std::uint32_t> (b[pos + 1]) << 16)
         | (static_cast<std::uint32_t> (b[pos + 2]) << 8)
         | static_cast<std::uint32_t> (b[pos + 3]);
}

void writeBE16 (std::vector<std::uint8_t>& out, std::uint16_t v)
{
    out.push_back (static_cast<std::uint8_t> ((v >> 8) & 0xFF));
    out.push_back (static_cast<std::uint8_t> (v & 0xFF));
}

void writeBE32 (std::vector<std::uint8_t>& out, std::uint32_t v)
{
    out.push_back (static_cast<std::uint8_t> ((v >> 24) & 0xFF));
    out.push_back (static_cast<std::uint8_t> ((v >> 16) & 0xFF));
    out.push_back (static_cast<std::uint8_t> ((v >> 8) & 0xFF));
    out.push_back (static_cast<std::uint8_t> (v & 0xFF));
}

void writeVlq (std::vector<std::uint8_t>& out, std::uint64_t value)
{
    std::uint8_t buf[10] {};
    std::size_t n = 0;
    buf[n++] = static_cast<std::uint8_t> (value & 0x7F);
    while ((value >>= 7) > 0)
        buf[n++] = static_cast<std::uint8_t> ((value & 0x7F) | 0x80);
    while (n > 0)
        out.push_back (buf[--n]);
}

std::uint32_t readVlq (std::span<const std::uint8_t> data, std::size_t& pos, const char* context)
{
    std::uint32_t value = 0;
    for (int i = 0; i < 4; ++i)
    {
        if (pos >= data.size())
            throw EditError (std::string ("MIDI 文件损坏：读取 ") + context + " 时提前到达轨道末尾");
        const std::uint8_t byte = data[pos++];
        value = (value << 7) | (byte & 0x7F);
        if ((byte & 0x80) == 0)
            return value;
    }
    throw EditError (std::string ("MIDI 文件损坏：") + context + " 变长整数超过 4 字节");
}

struct ArtKey
{
    int port = 0;
    int channel = 0;
    int bank = 0;
    int program = 0;
    auto operator<=> (const ArtKey&) const = default;
};

struct ChannelState
{
    int bankMsb = 0;
    int bankLsb = 0;
    int program = 0;
    int bank() const { return bankMsb * 128 + bankLsb; }
};

struct OpenNote
{
    Tick start = 0;
    std::uint8_t vel = 64;
    ArtKey art;
};

struct RawNote
{
    Tick start = 0;
    Tick dur = 1;
    std::uint8_t pitch = 60;
    std::uint8_t vel = 64;
    std::uint8_t offVel = 64;
    ArtKey art;
};

struct RawControl
{
    Tick tick = 0;
    std::int16_t kind = 0;
    std::int16_t value = 0;
    ArtKey art;
};

struct RawMixCC
{
    Tick tick = 0;
    int kind = 0; // 7 or 10
    int value = 0;
    ArtKey art;
};

struct ParsedTrack
{
    std::string name;
    std::vector<RawNote> notes;
    std::vector<RawControl> controls;
    std::vector<RawMixCC> mixCcs;
    int unclosedNotes = 0;
};

std::string pathToUtf8 (const std::filesystem::path& p)
{
    const auto u8 = p.u8string();
    return { reinterpret_cast<const char*> (u8.data()), u8.size() };
}

NotationHints guessNotation (const std::string& trackName, Family family, bool drum)
{
    NotationHints h;
    const std::string lower = toLowerAscii (trackName);

    if (drum || family == Family::Drums)
    {
        h.clef = Clef::Percussion;
        return h;
    }

    if (containsAny (trackName, { "圆号（F）", "圆号(F)", "圆号（f）", "圆号(f)" })
        || containsAny (lower, { "horn in f", "f horn", "french horn in f" }))
    {
        h.transpose = 7;
    }

    if (containsAny (trackName, { "中胡", "中提琴" }) || containsAny (lower, { "zhonghu", "viola" }))
    {
        h.clef = Clef::Alto;
    }
    else if (containsAny (trackName, { "电吉他", "木吉他", "古典吉他", "民谣吉他", "吉他" })
             || containsAny (lower, { "electric guitar", "guitar" }))
    {
        h.clef = Clef::Treble8vb;
    }
    else if (family == Family::Bass
             || containsAny (trackName, { "贝斯", "贝司", "低音提琴" })
             || containsAny (lower, { "double bass", "contrabass", "electric bass" }))
    {
        h.clef = Clef::Bass8vb;
    }

    if (containsAny (trackName, { "钢琴" }) || containsAny (lower, { "piano" }))
        h.staves = 2;

    return h;
}

float cc7ToGainDb (int cc7)
{
    if (cc7 <= 0)
        return -60.0f;
    return static_cast<float> (std::clamp (40.0 * std::log10 (static_cast<double> (cc7) / 100.0), -60.0, 12.0));
}

int gainDbToCc7 (float gainDb)
{
    if (gainDb <= -60.0f)
        return 0;
    const double v = 100.0 * std::pow (10.0, static_cast<double> (gainDb) / 40.0);
    return std::clamp (static_cast<int> (std::llround (v)), 0, 127);
}

float cc10ToPan (int cc10)
{
    return static_cast<float> (std::clamp ((static_cast<double> (cc10) - 64.0) / 63.0, -1.0, 1.0));
}

int panToCc10 (float pan)
{
    return std::clamp (static_cast<int> (std::llround (static_cast<double> (pan) * 63.0 + 64.0)), 0, 127);
}

TrackPtr finalizeParsedTrack (ParsedTrack& pt, Id trackId, Id& nextNoteId, const SoundChooser& chooser)
{
    auto track = std::make_shared<Track>();
    track->id = trackId;
    track->name = pt.name;

    std::size_t ch9Count = 0;
    for (const auto& n : pt.notes)
        if (n.art.channel == 9)
            ++ch9Count;
    track->drum = ! pt.notes.empty() && ch9Count == pt.notes.size();

    // Assign articulation indices in order of first note use.
    std::map<ArtKey, std::uint8_t> artMap;
    Tick firstNoteTick = std::numeric_limits<Tick>::max();
    for (const auto& n : pt.notes)
    {
        firstNoteTick = std::min (firstNoteTick, n.start);
        if (! artMap.contains (n.art) && track->arts.size() < 255)
        {
            const auto idx = static_cast<std::uint8_t> (track->arts.size());
            artMap.emplace (n.art, idx);
            Articulation a;
            a.midiProgram = n.art.program;
            a.midiBank = n.art.bank;
            a.midiChannel = n.art.channel;
            a.sound = chooser ? chooser (track->name, a.midiBank, a.midiProgram, track->drum) : SoundRef {};
            track->arts.push_back (std::move (a));
        }
    }
    if (track->arts.empty())
    {
        Articulation a;
        a.sound = chooser ? chooser (track->name, 0, 0, track->drum) : SoundRef {};
        track->arts.push_back (std::move (a));
    }
    else if (track->arts.size() > 1)
    {
        std::set<std::string> usedNames;
        for (std::size_t i = 0; i < track->arts.size(); ++i)
        {
            auto& a = track->arts[i];
            std::string candidate = "p" + std::to_string (a.midiProgram);
            if (! usedNames.insert (candidate).second)
                candidate = "a" + std::to_string (i);
            usedNames.insert (candidate);
            a.name = candidate;
        }
    }

    const int primaryProgram = track->arts.front().midiProgram;
    track->family = guessFamily (track->name, primaryProgram, track->drum);
    track->notation = guessNotation (track->name, track->family, track->drum);

    // CC7/CC10 at or before the first note populate Mix; later ones become ControlEvents.
    for (const auto& cc : pt.mixCcs)
    {
        if (cc.tick <= firstNoteTick)
        {
            if (cc.kind == 7)
                track->mix.gainDb = cc7ToGainDb (cc.value);
            else if (cc.kind == 10)
                track->mix.pan = cc10ToPan (cc.value);
        }
        else
        {
            const auto it = artMap.find (cc.art);
            const std::uint8_t artIdx = it != artMap.end() ? it->second : 0;
            track->controls.push_back ({ cc.tick, static_cast<std::int16_t> (cc.kind),
                                         static_cast<std::int16_t> (cc.value), artIdx });
        }
    }

    for (const auto& rc : pt.controls)
    {
        const auto it = artMap.find (rc.art);
        const std::uint8_t artIdx = it != artMap.end() ? it->second : 0;
        track->controls.push_back ({ rc.tick, rc.kind, rc.value, artIdx });
    }
    std::stable_sort (track->controls.begin(), track->controls.end(),
                      [] (const ControlEvent& a, const ControlEvent& b) { return a.tick < b.tick; });

    track->notes.reserve (pt.notes.size());
    for (const auto& rn : pt.notes)
    {
        const auto it = artMap.find (rn.art);
        const std::uint8_t artIdx = it != artMap.end() ? it->second : 0;
        Note n;
        n.id = nextNoteId++;
        n.start = rn.start;
        n.dur = std::max<Tick> (1, rn.dur);
        n.pitch = rn.pitch;
        n.vel = std::max<std::uint8_t> (1, rn.vel);
        n.offVel = rn.offVel;
        n.art = artIdx;
        track->notes.push_back (n);
    }
    std::sort (track->notes.begin(), track->notes.end(),
               [] (const Note& a, const Note& b)
               {
                   if (a.start != b.start) return a.start < b.start;
                   if (a.pitch != b.pitch) return a.pitch < b.pitch;
                   return a.id < b.id;
               });

    return track;
}

int log2ExactOrNearest (int den)
{
    int p = 0;
    int v = 1;
    while (v < den && p < 6)
    {
        v <<= 1;
        ++p;
    }
    return p;
}

struct ExportEvent
{
    Tick tick = 0;
    int order = 0;
    int art = -1;
    std::uint32_t seq = 0;
    std::vector<std::uint8_t> rawMetaOrMidi;
    bool isChannel = false;
    int port = 0;
    int channel = 0;
    int bank = 0;
    int program = 0;
};

void pushBankAndProgram (std::vector<std::uint8_t>& out, Tick& lastTick, Tick tick,
                         int& curPort, int& curBankMsb, int& curBankLsb, int& curProg,
                         int port, int channel, int bank, int program)
{
    auto emitDelta = [&] (Tick t)
    {
        writeVlq (out, static_cast<std::uint64_t> (std::max<Tick> (0, t - lastTick)));
        lastTick = std::max (lastTick, t);
    };

    if (port != curPort)
    {
        emitDelta (tick);
        out.push_back (0xFF);
        out.push_back (0x21);
        out.push_back (0x01);
        out.push_back (static_cast<std::uint8_t> (port & 0x7F));
        curPort = port;
    }

    const int msb = (bank >> 7) & 0x7F;
    const int lsb = bank & 0x7F;
    if (msb != curBankMsb)
    {
        emitDelta (tick);
        out.push_back (static_cast<std::uint8_t> (0xB0 | (channel & 0x0F)));
        out.push_back (0x00);
        out.push_back (static_cast<std::uint8_t> (msb));
        curBankMsb = msb;
    }
    if (lsb != curBankLsb)
    {
        emitDelta (tick);
        out.push_back (static_cast<std::uint8_t> (0xB0 | (channel & 0x0F)));
        out.push_back (0x20);
        out.push_back (static_cast<std::uint8_t> (lsb));
        curBankLsb = lsb;
    }
    if (program != curProg)
    {
        emitDelta (tick);
        out.push_back (static_cast<std::uint8_t> (0xC0 | (channel & 0x0F)));
        out.push_back (static_cast<std::uint8_t> (program & 0x7F));
        curProg = program;
    }
}

void writeChunk (std::vector<std::uint8_t>& file, const char tag[4], const std::vector<std::uint8_t>& data)
{
    file.insert (file.end(), tag, tag + 4);
    writeBE32 (file, static_cast<std::uint32_t> (data.size()));
    file.insert (file.end(), data.begin(), data.end());
}

void pushMetaEvent (std::vector<ExportEvent>& events, std::uint32_t& seq, Tick tick, int order,
                    std::uint8_t metaType, const std::vector<std::uint8_t>& payload)
{
    ExportEvent ev;
    ev.tick = tick;
    ev.order = order;
    ev.seq = seq++;
    ev.rawMetaOrMidi.push_back (0xFF);
    ev.rawMetaOrMidi.push_back (metaType);
    writeVlq (ev.rawMetaOrMidi, payload.size());
    ev.rawMetaOrMidi.insert (ev.rawMetaOrMidi.end(), payload.begin(), payload.end());
    events.push_back (std::move (ev));
}

} // namespace

SoundRef defaultSoundChooser (const std::string&, int bank, int program, bool drum)
{
    const int effBank = drum ? 128 : bank;
    return { "sf2:default", std::to_string (effBank) + ":" + std::to_string (program) };
}

std::string decodeText (std::span<const std::uint8_t> bytes)
{
    if (bytes.empty())
        return {};
    if (isValidUtf8 (bytes))
        return { reinterpret_cast<const char*> (bytes.data()), bytes.size() };

#ifdef _WIN32
    if (auto gb = decodeCodePage (bytes, 54936))
        return *gb;
    if (auto sjis = decodeCodePage (bytes, 932))
        return *sjis;
#endif

    return decodeLatin1 (bytes);
}

Family guessFamily (const std::string& trackName, int program, bool drum)
{
    if (drum)
        return Family::Drums;

    const std::string lower = toLowerAscii (trackName);

    // Order matters: check specific multi-word instruments before shorter substrings.
    if (containsAny (lower, { "bassoon", "bass clarinet", "english horn", "alto sax", "tenor sax",
                              "baritone sax", "soprano sax", "sax", "flute", "piccolo", "dizi",
                              "xiao", "sheng", "suona", "guanzi", "bawu", "hulusi", "clarinet",
                              "oboe", "recorder", "woodwind", "ocarina", "shakuhachi", "pan flute",
                              "bagpipe", "whistle" })
        || containsAny (trackName, { "竹笛", "梆笛", "曲笛", "洞箫", "排箫", "唢呐", "管子", "巴乌",
                                     "葫芦丝", "长笛", "短笛", "单簧管", "黑管", "双簧管", "英国管",
                                     "巴松", "大管", "萨克斯", "木管", "笛", "箫", "笙", "埙" }))
        return Family::Winds;

    if (containsAny (lower, { "bass drum", "drum", "perc", "timpani", "snare", "kick", "cymbal",
                              "gong", "taiko", "tambourine", "woodblock", "hi-hat", "hihat" })
        || containsAny (trackName, { "大鼓", "堂鼓", "排鼓", "战鼓", "定音鼓", "军鼓", "架子鼓",
                                     "打击乐", "打击", "梆子", "木鱼", "铙", "钹", "锣", "碰铃", "鼓" }))
        return Family::Drums;

    if (containsAny (lower, { "double bass", "contrabass", "upright bass", "acoustic bass",
                              "electric bass", "fretless bass", "slap bass", "synth bass",
                              "bass guitar", "sub bass", "bass" })
        && ! containsAny (lower, { "bass trombone" })
        || containsAny (trackName, { "贝斯", "贝司", "低音提琴", "低音吉他", "电贝斯", "大贝斯", "拨弦低音" }))
        return Family::Bass;

    if (containsAny (lower, { "vocal", "voice", "choir", "chorus", "soprano", "tenor",
                              "baritone", "opera", "chant", "humming", "sing" })
        || containsAny (trackName, { "人声", "合唱", "独唱", "女高", "女中", "女低", "男高", "男中", "男低", "戏腔" }))
        return Family::Voice;

    if (containsAny (lower, { "supersaw", "super saw", "synth", "pluck", "pad", "lead", "arp" })
        || containsAny (trackName, { "合成器", "合成" }))
        return Family::Synth;

    if (containsAny (lower, { "french horn", "horn", "trumpet", "trombone", "tuba", "cornet",
                              "flugelhorn", "euphonium", "brass" })
        || containsAny (trackName, { "圆号", "法国号", "小号", "长号", "大号", "铜管", "次中音号", "上低音号", "短号" }))
        return Family::Brass;

    if (containsAny (lower, { "erhu", "zhonghu", "gaohu", "banhu", "jinghu", "gehu", "matouqin",
                              "morin khuur", "fiddle" })
        || containsAny (trackName, { "二胡", "中胡", "高胡", "板胡", "京胡", "革胡", "低胡", "马头琴", "坠胡", "四胡" }))
        return Family::Bowed;

    if (containsAny (lower, { "violin", "viola", "cello", "violoncello", "string", "ensemble" })
        || containsAny (trackName, { "小提琴", "中提琴", "大提琴", "弦乐", "提琴" }))
        return Family::Strings;

    if (containsAny (lower, { "harpsichord", "piano", "organ", "accordion", "celesta", "clavinet",
                              "rhodes", "wurli", "keyboard", "keys", "glockenspiel", "vibraphone",
                              "marimba", "xylophone" })
        || containsAny (trackName, { "钢琴", "电钢琴", "电钢", "羽管键琴", "管风琴", "风琴", "手风琴",
                                     "钢片琴", "钟琴", "马林巴", "颤音琴", "键盘" }))
        return Family::Keys;

    if (containsAny (lower, { "guitar", "ukulele", "gtr" })
        || containsAny (trackName, { "电吉他", "木吉他", "古典吉他", "民谣吉他", "吉他", "尤克里里" }))
        return Family::Guitar;

    if (containsAny (lower, { "pipa", "sanxian", "yangqin", "guzheng", "zheng", "guqin",
                              "ruan", "liuqin", "yueqin", "harp", "konghou", "mandolin",
                              "banjo", "lute", "koto", "shamisen", "sitar", "biwa",
                              "dulcimer", "zither", "kalimba" })
        || containsAny (trackName, { "琵琶", "三弦", "扬琴", "古筝", "古琴", "中阮", "大阮", "小阮",
                                     "柳琴", "月琴", "竖琴", "箜篌", "曼陀林", "班卓", "鲁特", "弹拨",
                                     "筝", "阮" }))
        return Family::Plucked;

    // Fallback to GM program grouping.
    const int p = std::clamp (program, 0, 127);
    if (p <= 23) return Family::Keys;
    if (p <= 31) return Family::Guitar;
    if (p <= 39) return Family::Bass;
    if (p == 43) return Family::Bass;
    if (p == 46) return Family::Plucked;
    if (p == 47) return Family::Drums;
    if (p <= 51) return Family::Strings;
    if (p <= 55) return Family::Voice;
    if (p <= 63) return Family::Brass;
    if (p <= 79) return Family::Winds;
    if (p <= 103) return Family::Synth;
    if (p == 109 || p == 111) return Family::Winds;
    if (p == 110) return Family::Bowed;
    if (p <= 108) return Family::Plucked;
    if (p <= 119) return Family::Drums;
    return Family::Other;
}

ProjectPtr importMidi (std::span<const std::uint8_t> bytes, MidiImportReport* report, const SoundChooser& chooser)
{
    if (bytes.size() < 14)
        throw EditError ("MIDI 文件太短（至少需要 14 字节文件头）");
    if (bytes[0] != 'M' || bytes[1] != 'T' || bytes[2] != 'h' || bytes[3] != 'd')
        throw EditError ("MIDI 文件头标识无效（需要 MThd）");

    const std::uint32_t headerLen = readBE32 (bytes, 4);
    if (headerLen < 6 || headerLen > bytes.size() - 8)
        throw EditError ("MIDI 文件头长度无效：" + std::to_string (headerLen));

    const std::uint16_t rawFormat = readBE16 (bytes, 8);
    if (rawFormat > 2)
        throw EditError ("不支持的 MIDI 格式：" + std::to_string (rawFormat) + "（仅支持 0、1、2）");
    const int format = rawFormat == 2 ? 1 : static_cast<int> (rawFormat);

    const std::uint16_t numTracks = readBE16 (bytes, 10);
    const std::uint16_t division = readBE16 (bytes, 12);
    if ((division & 0x8000) != 0)
        throw EditError ("不支持 SMPTE 时间格式的 MIDI 文件（仅支持 PPQ 节拍划分）");
    if (division == 0)
        throw EditError ("MIDI 文件 PPQ 不能为 0");

    std::size_t pos = 8 + headerLen;
    if (numTracks > (bytes.size() - pos) / 8)
        throw EditError ("MIDI 文件头声明的轨道数超过文件大小：" + std::to_string (numTracks));

    if (report)
    {
        report->format = rawFormat;
        report->ppq = division;
        report->warnings.clear();
    }

    auto project = std::make_shared<Project>();
    project->ppq = division;
    project->tempos.clear();
    project->timeSigs.clear();

    std::vector<ParsedTrack> parsedTracks;
    std::map<int, ParsedTrack> format0Tracks;
    std::string conductorTitle;
    Id nextMarkerId = 1;

    for (std::uint16_t trackIdx = 0; trackIdx < numTracks; ++trackIdx)
    {
        if (bytes.size() - pos < 8)
            throw EditError ("MIDI 文件截断：无法读取轨道 " + std::to_string (trackIdx + 1) + " 的块头");
        if (bytes[pos] != 'M' || bytes[pos + 1] != 'T' || bytes[pos + 2] != 'r' || bytes[pos + 3] != 'k')
            throw EditError ("MIDI 轨道块标识无效（需要 MTrk），轨道 " + std::to_string (trackIdx + 1));
        const std::uint32_t chunkLen = readBE32 (bytes, pos + 4);
        pos += 8;
        if (chunkLen > bytes.size() - pos)
            throw EditError ("MIDI 轨道块长度超出文件末尾：轨道 " + std::to_string (trackIdx + 1));

        const auto chunk = bytes.subspan (pos, chunkLen);
        pos += chunkLen;

        // Per-track MIDI state: never shared across MTrk chunks.
        std::map<std::pair<int, int>, ChannelState> states;
        std::map<std::tuple<int, int, int>, std::deque<OpenNote>> openNotes;
        ParsedTrack pt;
        int currentPort = 0;
        std::uint8_t runningStatus = 0;
        Tick tick = 0;
        std::size_t tp = 0;
        bool seenEndOfTrack = false;
        bool seenNoteInTrack = false;

        auto ensureDataBytes = [&] (std::size_t need)
        {
            if (need > chunk.size() - tp)
                throw EditError ("MIDI 文件损坏：轨道 " + std::to_string (trackIdx + 1) + " 的事件数据截断");
        };

        auto targetTrack = [&] (int ch) -> ParsedTrack&
        {
            if (format == 0)
                return format0Tracks[ch];
            return pt;
        };

        while (tp < chunk.size())
        {
            const std::uint32_t delta = readVlq (chunk, tp, "delta time");
            if (tick > kMaxSafeTick - static_cast<Tick> (delta))
                throw EditError ("MIDI 文件损坏：tick 溢出");
            tick += static_cast<Tick> (delta);

            if (tp >= chunk.size())
                throw EditError ("MIDI 文件损坏：轨道 " + std::to_string (trackIdx + 1) + " 缺少状态字节");

            std::uint8_t status = chunk[tp];
            if (status >= 0x80)
            {
                ++tp;
                if (status < 0xF0)
                    runningStatus = status;
                else if (status <= 0xF7 || status == 0xFF)
                    runningStatus = 0;
            }
            else
            {
                if (runningStatus == 0)
                    throw EditError ("MIDI 文件损坏：轨道 " + std::to_string (trackIdx + 1) + " 出现无效的 running status");
                status = runningStatus;
            }

            if (status == 0xFF)
            {
                ensureDataBytes (1);
                const std::uint8_t metaType = chunk[tp++];
                const std::uint32_t metaLen = readVlq (chunk, tp, "meta length");
                ensureDataBytes (metaLen);
                const auto data = chunk.subspan (tp, metaLen);
                tp += metaLen;

                if (metaType == 0x03)
                {
                    const std::string name = trimTrailingNulls (data);
                    if (pt.name.empty() && ! name.empty())
                        pt.name = name;
                }
                else if (metaType == 0x06)
                {
                    project->markers.push_back ({ nextMarkerId++, tick, trimTrailingNulls (data) });
                }
                else if (metaType == 0x21 && metaLen >= 1)
                {
                    const int newPort = data[0] & 0x7F;
                    // Some exporters (e.g. MuseScore) emit channel setup before FF 21 at tick 0.
                    if (tick == 0 && ! seenNoteInTrack && newPort != currentPort)
                    {
                        std::vector<std::pair<int, ChannelState>> toCopy;
                        for (const auto& [key, val] : states)
                            if (key.first == currentPort && ! states.contains ({ newPort, key.second }))
                                toCopy.emplace_back (key.second, val);
                        for (const auto& [chNum, val] : toCopy)
                            states.emplace (std::pair<int, int> { newPort, chNum }, val);
                    }
                    currentPort = newPort;
                }
                else if (metaType == 0x2F)
                {
                    seenEndOfTrack = true;
                    break;
                }
                else if (metaType == 0x51)
                {
                    if (metaLen != 3)
                    {
                        if (report)
                            report->warnings.push_back ("轨道 " + std::to_string (trackIdx + 1) + "：忽略长度异常的速度事件");
                    }
                    else
                    {
                        const std::uint32_t usPerQuarter = (static_cast<std::uint32_t> (data[0]) << 16)
                            | (static_cast<std::uint32_t> (data[1]) << 8)
                            | static_cast<std::uint32_t> (data[2]);
                        if (usPerQuarter == 0)
                        {
                            if (report)
                                report->warnings.push_back ("轨道 " + std::to_string (trackIdx + 1) + "：忽略为 0 的速度值");
                        }
                        else
                        {
                            project->tempos.push_back ({ tick, 60000000.0 / static_cast<double> (usPerQuarter) });
                        }
                    }
                }
                else if (metaType == 0x58 && metaLen >= 2)
                {
                    const int num = data[0];
                    const int exp = data[1];
                    if (num >= 1 && exp <= 6)
                        project->timeSigs.push_back ({ tick, num, 1 << exp });
                    else if (report)
                        report->warnings.push_back ("轨道 " + std::to_string (trackIdx + 1) + "：忽略无效的拍号事件");
                }
                else if (metaType == 0x59 && metaLen >= 2)
                {
                    const int fifths = static_cast<std::int8_t> (data[0]);
                    if (fifths >= -7 && fifths <= 7)
                        project->keySigs.push_back ({ tick, fifths, data[1] != 0 });
                    else if (report)
                        report->warnings.push_back ("轨道 " + std::to_string (trackIdx + 1) + "：忽略无效的调号事件");
                }
                continue;
            }

            if (status == 0xF0 || status == 0xF7)
            {
                const std::uint32_t sysLen = readVlq (chunk, tp, "SysEx length");
                ensureDataBytes (sysLen);
                tp += sysLen;
                continue;
            }

            if (status >= 0xF0)
            {
                if (status == 0xF1 || status == 0xF3) { ensureDataBytes (1); ++tp; }
                else if (status == 0xF2) { ensureDataBytes (2); tp += 2; }
                continue;
            }

            const std::uint8_t msg = status & 0xF0;
            const int ch = status & 0x0F;
            auto& st = states[{ currentPort, ch }];
            const ArtKey curKey { currentPort, ch, st.bank(), st.program };

            auto closeNote = [&] (int pitch, std::uint8_t offVel)
            {
                auto it = openNotes.find ({ currentPort, ch, pitch });
                if (it == openNotes.end() || it->second.empty())
                    return;
                const OpenNote on = it->second.front();
                it->second.pop_front();
                const Tick dur = std::max<Tick> (1, tick - on.start);
                targetTrack (ch).notes.push_back ({ on.start, dur, static_cast<std::uint8_t> (pitch),
                                                    on.vel, offVel, on.art });
            };

            if (msg == 0x80)
            {
                ensureDataBytes (2);
                const int pitch = chunk[tp++] & 0x7F;
                const std::uint8_t offVel = chunk[tp++] & 0x7F;
                closeNote (pitch, offVel);
            }
            else if (msg == 0x90)
            {
                ensureDataBytes (2);
                const int pitch = chunk[tp++] & 0x7F;
                const std::uint8_t vel = chunk[tp++] & 0x7F;
                if (vel == 0)
                {
                    closeNote (pitch, 64);
                }
                else
                {
                    seenNoteInTrack = true;
                    openNotes[{ currentPort, ch, pitch }].push_back ({ tick, vel, curKey });
                }
            }
            else if (msg == 0xA0)
            {
                ensureDataBytes (2);
                tp += 2;
            }
            else if (msg == 0xB0)
            {
                ensureDataBytes (2);
                const int cc = chunk[tp++] & 0x7F;
                const int val = chunk[tp++] & 0x7F;
                if (cc == 0)
                    st.bankMsb = val;
                else if (cc == 32)
                    st.bankLsb = val;
                else if (cc == 7 || cc == 10)
                    targetTrack (ch).mixCcs.push_back ({ tick, cc, val, curKey });
                else
                    targetTrack (ch).controls.push_back ({ tick, static_cast<std::int16_t> (cc),
                                                           static_cast<std::int16_t> (val), curKey });
            }
            else if (msg == 0xC0)
            {
                ensureDataBytes (1);
                st.program = chunk[tp++] & 0x7F;
            }
            else if (msg == 0xD0)
            {
                ensureDataBytes (1);
                const int pressure = chunk[tp++] & 0x7F;
                targetTrack (ch).controls.push_back ({ tick, ControlEvent::kPressure,
                                                       static_cast<std::int16_t> (pressure), curKey });
            }
            else if (msg == 0xE0)
            {
                ensureDataBytes (2);
                const int lsb = chunk[tp++] & 0x7F;
                const int msb = chunk[tp++] & 0x7F;
                const int bend = ((msb << 7) | lsb) - 8192;
                targetTrack (ch).controls.push_back ({ tick, ControlEvent::kPitchBend,
                                                       static_cast<std::int16_t> (bend), curKey });
            }
        }

        if (! seenEndOfTrack && report)
            report->warnings.push_back ("轨道 " + std::to_string (trackIdx + 1) + "：缺少结束事件 (FF 2F 00)");

        // Close dangling note-on events at the track's final tick.
        for (auto& [key, queue] : openNotes)
        {
            const auto [portNum, ch, pitch] = key;
            (void) portNum;
            while (! queue.empty())
            {
                const OpenNote on = queue.front();
                queue.pop_front();
                const Tick dur = std::max<Tick> (1, tick - on.start);
                auto& dst = targetTrack (ch);
                dst.notes.push_back ({ on.start, dur, static_cast<std::uint8_t> (pitch), on.vel, 64, on.art });
                ++dst.unclosedNotes;
            }
        }

        if (format == 0)
        {
            if (conductorTitle.empty() && ! pt.name.empty())
                conductorTitle = pt.name;
        }
        else if (! pt.notes.empty())
        {
            if (pt.unclosedNotes > 0 && report)
                report->warnings.push_back ("轨道 " + std::to_string (trackIdx + 1) + "："
                                            + std::to_string (pt.unclosedNotes)
                                            + " 个音符没有结束事件，已在轨道末尾收尾");
            parsedTracks.push_back (std::move (pt));
        }
        else if (conductorTitle.empty() && ! pt.name.empty())
        {
            conductorTitle = pt.name;
        }
    }

    if (format == 0)
    {
        for (auto& [ch, pt] : format0Tracks)
        {
            if (pt.notes.empty())
                continue;
            if (pt.name.empty())
                pt.name = conductorTitle.empty() ? ("轨道 " + std::to_string (ch + 1)) : (conductorTitle + " " + std::to_string (ch + 1));
            if (pt.unclosedNotes > 0 && report)
                report->warnings.push_back ("通道 " + std::to_string (ch + 1) + "："
                                            + std::to_string (pt.unclosedNotes)
                                            + " 个音符没有结束事件，已在轨道末尾收尾");
            parsedTracks.push_back (std::move (pt));
        }
    }

    project->title = conductorTitle;

    // Normalize conductor meta lists.
    std::stable_sort (project->tempos.begin(), project->tempos.end(),
                      [] (const TempoEvent& a, const TempoEvent& b) { return a.tick < b.tick; });
    std::vector<TempoEvent> cleanTempos;
    for (const auto& t : project->tempos)
    {
        if (! cleanTempos.empty() && cleanTempos.back().tick == t.tick)
            cleanTempos.back() = t;
        else
            cleanTempos.push_back (t);
    }
    if (cleanTempos.empty())
        cleanTempos.push_back ({ 0, 120.0 });
    else if (cleanTempos.front().tick > 0)
        cleanTempos.insert (cleanTempos.begin(), { 0, cleanTempos.front().bpm });
    project->tempos = std::move (cleanTempos);

    std::stable_sort (project->timeSigs.begin(), project->timeSigs.end(),
                      [] (const TimeSigEvent& a, const TimeSigEvent& b) { return a.tick < b.tick; });
    std::vector<TimeSigEvent> cleanSigs;
    for (const auto& s : project->timeSigs)
    {
        if (! cleanSigs.empty() && cleanSigs.back().tick == s.tick)
            cleanSigs.back() = s;
        else
            cleanSigs.push_back (s);
    }
    if (cleanSigs.empty())
        cleanSigs.push_back ({ 0, 4, 4 });
    else if (cleanSigs.front().tick > 0)
        cleanSigs.insert (cleanSigs.begin(), { 0, 4, 4 });
    project->timeSigs = std::move (cleanSigs);

    std::stable_sort (project->keySigs.begin(), project->keySigs.end(),
                      [] (const KeySigEvent& a, const KeySigEvent& b) { return a.tick < b.tick; });
    std::vector<KeySigEvent> cleanKeys;
    for (const auto& k : project->keySigs)
    {
        if (! cleanKeys.empty() && cleanKeys.back().tick == k.tick)
            cleanKeys.back() = k;
        else
            cleanKeys.push_back (k);
    }
    project->keySigs = std::move (cleanKeys);

    std::stable_sort (project->markers.begin(), project->markers.end(),
                      [] (const Marker& a, const Marker& b) { return a.tick < b.tick; });

    Id nextId = nextMarkerId;
    for (auto& pt : parsedTracks)
    {
        const Id trackId = nextId++;
        project->tracks.push_back (finalizeParsedTrack (pt, trackId, nextId, chooser));
    }
    project->nextId = nextId;
    return project;
}

ProjectPtr importMidiFile (const std::filesystem::path& path, MidiImportReport* report, const SoundChooser& chooser)
{
    std::ifstream in (path, std::ios::binary | std::ios::ate);
    if (! in)
        throw EditError ("无法打开 MIDI 文件：" + pathToUtf8 (path));
    const auto endPos = in.tellg();
    if (endPos < 0)
        throw EditError ("无法读取 MIDI 文件大小：" + pathToUtf8 (path));
    in.seekg (0, std::ios::beg);
    std::vector<std::uint8_t> data (static_cast<std::size_t> (endPos));
    if (! data.empty() && ! in.read (reinterpret_cast<char*> (data.data()), static_cast<std::streamsize> (data.size())))
        throw EditError ("读取 MIDI 文件失败：" + pathToUtf8 (path));
    return importMidi (data, report, chooser);
}

std::vector<std::uint8_t> exportMidi (const Project& project)
{
    const int ppq = std::clamp (project.ppq, 1, 32767);
    std::vector<std::uint8_t> file;
    file.insert (file.end(), { 'M', 'T', 'h', 'd' });
    writeBE32 (file, 6);
    writeBE16 (file, 1);
    writeBE16 (file, static_cast<std::uint16_t> (1 + project.tracks.size()));
    writeBE16 (file, static_cast<std::uint16_t> (ppq));

    // Track 0: conductor track (title, tempos, time signatures, key signatures, markers).
    {
        std::vector<ExportEvent> events;
        std::uint32_t seq = 0;

        if (! project.title.empty())
            pushMetaEvent (events, seq, 0, 0, 0x03,
                           std::vector<std::uint8_t> (project.title.begin(), project.title.end()));

        for (const auto& t : project.tempos)
        {
            const std::uint32_t us = static_cast<std::uint32_t> (
                std::clamp<std::int64_t> (std::llround (60000000.0 / std::max (1.0, t.bpm)), 1, 0xFFFFFF));
            pushMetaEvent (events, seq, std::max<Tick> (0, t.tick), 1, 0x51,
                           { static_cast<std::uint8_t> ((us >> 16) & 0xFF),
                             static_cast<std::uint8_t> ((us >> 8) & 0xFF),
                             static_cast<std::uint8_t> (us & 0xFF) });
        }

        for (const auto& s : project.timeSigs)
        {
            pushMetaEvent (events, seq, std::max<Tick> (0, s.tick), 2, 0x58,
                           { static_cast<std::uint8_t> (std::clamp (s.num, 1, 255)),
                             static_cast<std::uint8_t> (log2ExactOrNearest (s.den)),
                             24, 8 });
        }

        for (const auto& k : project.keySigs)
        {
            pushMetaEvent (events, seq, std::max<Tick> (0, k.tick), 3, 0x59,
                           { static_cast<std::uint8_t> (static_cast<std::int8_t> (std::clamp (k.fifths, -7, 7))),
                             static_cast<std::uint8_t> (k.minor ? 1 : 0) });
        }

        for (const auto& m : project.markers)
            pushMetaEvent (events, seq, std::max<Tick> (0, m.tick), 4, 0x06,
                           std::vector<std::uint8_t> (m.text.begin(), m.text.end()));

        std::stable_sort (events.begin(), events.end(),
                          [] (const ExportEvent& a, const ExportEvent& b)
                          {
                              if (a.tick != b.tick) return a.tick < b.tick;
                              if (a.order != b.order) return a.order < b.order;
                              return a.seq < b.seq;
                          });

        std::vector<std::uint8_t> data;
        Tick lastTick = 0;
        for (const auto& ev : events)
        {
            writeVlq (data, static_cast<std::uint64_t> (ev.tick - lastTick));
            lastTick = ev.tick;
            data.insert (data.end(), ev.rawMetaOrMidi.begin(), ev.rawMetaOrMidi.end());
        }
        data.insert (data.end(), { 0x00, 0xFF, 0x2F, 0x00 });
        writeChunk (file, "MTrk", data);
    }

    // Assign unique (port, channel) slots across tracks so players that flatten channels stay separated.
    std::set<std::pair<int, int>> usedSlots;
    auto allocateMelodic = [&] (int preferred) -> std::pair<int, int>
    {
        if (preferred >= 0 && preferred <= 15 && preferred != 9 && ! usedSlots.contains ({ 0, preferred }))
        {
            usedSlots.insert ({ 0, preferred });
            return { 0, preferred };
        }
        for (int port = 0; port < 128; ++port)
        {
            for (int ch = 0; ch < 16; ++ch)
            {
                if (ch == 9) continue;
                if (! usedSlots.contains ({ port, ch }))
                {
                    usedSlots.insert ({ port, ch });
                    return { port, ch };
                }
            }
        }
        return { 0, 0 };
    };

    auto allocateDrum = [&]() -> std::pair<int, int>
    {
        for (int port = 0; port < 128; ++port)
        {
            if (! usedSlots.contains ({ port, 9 }))
            {
                usedSlots.insert ({ port, 9 });
                return { port, 9 };
            }
        }
        return { 0, 9 };
    };

    for (const auto& tp : project.tracks)
    {
        const auto& t = *tp;
        std::vector<std::pair<int, int>> artSlots (std::max<std::size_t> (1, t.arts.size()));
        if (t.drum)
        {
            const auto slot = allocateDrum();
            std::fill (artSlots.begin(), artSlots.end(), slot);
        }
        else
        {
            std::map<int, std::pair<int, int>> assignedByOrigCh;
            for (std::size_t i = 0; i < t.arts.size(); ++i)
            {
                const int origCh = t.arts[i].midiChannel;
                if (origCh >= 0 && origCh <= 15 && origCh != 9)
                {
                    if (auto it = assignedByOrigCh.find (origCh); it != assignedByOrigCh.end())
                        artSlots[i] = it->second;
                    else
                    {
                        const auto slot = allocateMelodic (origCh);
                        assignedByOrigCh.emplace (origCh, slot);
                        artSlots[i] = slot;
                    }
                }
                else
                {
                    if (auto it = assignedByOrigCh.find (-1); it != assignedByOrigCh.end())
                        artSlots[i] = it->second;
                    else
                    {
                        const auto slot = allocateMelodic (-1);
                        assignedByOrigCh.emplace (-1, slot);
                        artSlots[i] = slot;
                    }
                }
            }
        }

        std::vector<ExportEvent> events;
        std::uint32_t seq = 0;
        const auto primarySlot = artSlots.front();

        if (primarySlot.first > 0)
            pushMetaEvent (events, seq, 0, 0, 0x21, { static_cast<std::uint8_t> (primarySlot.first & 0x7F) });

        if (! t.name.empty())
            pushMetaEvent (events, seq, 0, 1, 0x03, std::vector<std::uint8_t> (t.name.begin(), t.name.end()));

        // Emit track Mix CC7/CC10 at tick 0 when non-default so round-trip restores volume and pan.
        const int cc7 = gainDbToCc7 (t.mix.gainDb);
        const int cc10 = panToCc10 (t.mix.pan);
        if (cc7 != 100)
        {
            ExportEvent ev;
            ev.tick = 0;
            ev.order = 3;
            ev.seq = seq++;
            ev.rawMetaOrMidi = { static_cast<std::uint8_t> (0xB0 | primarySlot.second), 7, static_cast<std::uint8_t> (cc7) };
            events.push_back (std::move (ev));
        }
        if (cc10 != 64)
        {
            ExportEvent ev;
            ev.tick = 0;
            ev.order = 3;
            ev.seq = seq++;
            ev.rawMetaOrMidi = { static_cast<std::uint8_t> (0xB0 | primarySlot.second), 10, static_cast<std::uint8_t> (cc10) };
            events.push_back (std::move (ev));
        }

        for (const auto& c : t.controls)
        {
            const std::size_t aIdx = c.art < t.arts.size() ? c.art : 0;
            const auto& art = t.arts.empty() ? Articulation {} : t.arts[aIdx];
            const auto slot = artSlots[aIdx];
            ExportEvent ev;
            ev.tick = std::max<Tick> (0, c.tick);
            ev.order = 4;
            ev.art = static_cast<int> (aIdx);
            ev.seq = seq++;
            ev.isChannel = true;
            ev.port = slot.first;
            ev.channel = slot.second;
            ev.bank = art.midiBank;
            ev.program = art.midiProgram;
            if (c.kind == ControlEvent::kPitchBend)
            {
                const int raw = std::clamp (c.value + 8192, 0, 16383);
                ev.rawMetaOrMidi = { static_cast<std::uint8_t> (0xE0 | slot.second),
                                     static_cast<std::uint8_t> (raw & 0x7F),
                                     static_cast<std::uint8_t> ((raw >> 7) & 0x7F) };
            }
            else if (c.kind == ControlEvent::kPressure)
            {
                ev.rawMetaOrMidi = { static_cast<std::uint8_t> (0xD0 | slot.second),
                                     static_cast<std::uint8_t> (std::clamp<int> (c.value, 0, 127)) };
            }
            else
            {
                ev.rawMetaOrMidi = { static_cast<std::uint8_t> (0xB0 | slot.second),
                                     static_cast<std::uint8_t> (c.kind & 0x7F),
                                     static_cast<std::uint8_t> (std::clamp<int> (c.value, 0, 127)) };
            }
            events.push_back (std::move (ev));
        }

        for (const auto& n : t.notes)
        {
            const std::size_t aIdx = n.art < t.arts.size() ? n.art : 0;
            const auto& art = t.arts.empty() ? Articulation {} : t.arts[aIdx];
            const auto slot = artSlots[aIdx];
            const Tick start = std::max<Tick> (0, n.start);
            const Tick end = start + std::max<Tick> (1, n.dur);

            ExportEvent on;
            on.tick = start;
            on.order = 5;
            on.art = static_cast<int> (aIdx);
            on.seq = seq++;
            on.isChannel = true;
            on.port = slot.first;
            on.channel = slot.second;
            on.bank = art.midiBank;
            on.program = art.midiProgram;
            on.rawMetaOrMidi = { static_cast<std::uint8_t> (0x90 | slot.second),
                                 static_cast<std::uint8_t> (n.pitch & 0x7F),
                                 static_cast<std::uint8_t> (std::clamp<int> (n.vel, 1, 127)) };
            events.push_back (std::move (on));

            ExportEvent off;
            off.tick = end;
            off.order = 2; // Note-off before note-on at identical ticks so repeated pitches pair cleanly.
            off.art = static_cast<int> (aIdx);
            off.seq = seq++;
            off.rawMetaOrMidi = { static_cast<std::uint8_t> (0x80 | slot.second),
                                  static_cast<std::uint8_t> (n.pitch & 0x7F),
                                  static_cast<std::uint8_t> (n.offVel & 0x7F) };
            events.push_back (std::move (off));
        }

        std::stable_sort (events.begin(), events.end(),
                          [] (const ExportEvent& a, const ExportEvent& b)
                          {
                              if (a.tick != b.tick) return a.tick < b.tick;
                              if (a.order != b.order) return a.order < b.order;
                              if (a.art != b.art) return a.art < b.art;
                              return a.seq < b.seq;
                          });

        std::vector<std::uint8_t> data;
        Tick lastTick = 0;
        int curPort = primarySlot.first;
        std::map<std::pair<int, int>, std::tuple<int, int, int>> chanState; // (bankMsb, bankLsb, prog)

        for (const auto& ev : events)
        {
            if (ev.isChannel)
            {
                auto& [msb, lsb, prog] = chanState.try_emplace ({ ev.port, ev.channel }, 0, 0, -1).first->second;
                pushBankAndProgram (data, lastTick, ev.tick, curPort, msb, lsb, prog,
                                    ev.port, ev.channel, ev.bank, ev.program);
            }
            writeVlq (data, static_cast<std::uint64_t> (ev.tick - lastTick));
            lastTick = ev.tick;
            data.insert (data.end(), ev.rawMetaOrMidi.begin(), ev.rawMetaOrMidi.end());
        }

        data.insert (data.end(), { 0x00, 0xFF, 0x2F, 0x00 });
        writeChunk (file, "MTrk", data);
    }

    return file;
}

void exportMidiFile (const Project& project, const std::filesystem::path& path)
{
    const auto bytes = exportMidi (project);
    const auto parent = path.parent_path();
    std::error_code ec;
    if (! parent.empty() && ! std::filesystem::exists (parent, ec))
        throw EditError ("导出目录不存在：" + pathToUtf8 (parent));

    std::ofstream out (path, std::ios::binary | std::ios::trunc);
    if (! out)
        throw EditError ("无法创建 MIDI 文件：" + pathToUtf8 (path));
    out.write (reinterpret_cast<const char*> (bytes.data()), static_cast<std::streamsize> (bytes.size()));
    out.flush();
    if (! out)
        throw EditError ("写入 MIDI 文件失败：" + pathToUtf8 (path));
}

} // namespace bl
