#include "Sample.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <list>
#include <unordered_map>

namespace bl
{
namespace
{

constexpr double kPi = 3.14159265358979323846;
constexpr std::uint32_t kNcwMagic = 0xD69EA801u;
constexpr std::uint32_t kNcwBlockTag = 0x3E9A0C16u;
constexpr std::size_t kNcwBlockFrames = 512;
constexpr std::size_t kDefaultCacheLimit = 512ull * 1024ull * 1024ull;

std::string pathToUtf8 (const std::filesystem::path& path)
{
    const auto u8 = path.u8string();
    return std::string (reinterpret_cast<const char*> (u8.data()), u8.size());
}

std::string lowerExtension (const std::filesystem::path& path)
{
    auto ext = pathToUtf8 (path.extension());
    for (auto& ch : ext)
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char> (ch - 'A' + 'a');
    return ext;
}

std::uint16_t readU16Le (const std::uint8_t* p)
{
    return static_cast<std::uint16_t> (p[0]) | (static_cast<std::uint16_t> (p[1]) << 8);
}

std::int16_t readI16Le (const std::uint8_t* p)
{
    return static_cast<std::int16_t> (readU16Le (p));
}

std::uint32_t readU32Le (const std::uint8_t* p)
{
    return static_cast<std::uint32_t> (p[0])
           | (static_cast<std::uint32_t> (p[1]) << 8)
           | (static_cast<std::uint32_t> (p[2]) << 16)
           | (static_cast<std::uint32_t> (p[3]) << 24);
}

std::int32_t readI32Le (const std::uint8_t* p)
{
    return static_cast<std::int32_t> (readU32Le (p));
}

std::uint64_t readU64LeSafe (std::span<const std::uint8_t> bytes, std::size_t offset)
{
    if (offset + 8 <= bytes.size())
    {
        std::uint64_t v = 0;
        std::memcpy (&v, bytes.data() + offset, 8);
        return v;
    }

    std::uint64_t v = 0;
    const std::size_t avail = offset < bytes.size() ? bytes.size() - offset : 0;
    for (std::size_t k = 0; k < avail && k < 8; ++k)
        v |= static_cast<std::uint64_t> (bytes[offset + k]) << (k * 8);
    return v;
}

struct NcwSubblock
{
    std::array<std::int32_t, kNcwBlockFrames> samples {};
    std::int16_t flags = 0;
    std::size_t sizeBytes = 0;
};

NcwSubblock decodeNcwSubblock (std::span<const std::uint8_t> bytes, std::size_t pos, std::uint16_t fileBits)
{
    if (pos > bytes.size() || bytes.size() - pos < 16)
        throw EditError ("NCW 数据块头被截断");

    const std::uint32_t tag = readU32Le (bytes.data() + pos);
    if (tag != kNcwBlockTag)
        throw EditError ("NCW 数据块标记无效");

    const std::int32_t base = readI32Le (bytes.data() + pos + 4);
    const std::int16_t b = readI16Le (bytes.data() + pos + 8);
    const std::int16_t flags = readI16Le (bytes.data() + pos + 10);

    const int width = (b == 0) ? static_cast<int> (fileBits)
                               : (b == -32768 ? 0 : std::abs (static_cast<int> (b)));
    if (width < 1 || width > 32)
        throw EditError ("NCW 数据块位宽超出 1..32 范围");

    const std::size_t payloadBytes = static_cast<std::size_t> (width) * (kNcwBlockFrames / 8);
    if (bytes.size() - pos - 16 < payloadBytes)
        throw EditError ("NCW 数据块载荷被截断");

    std::array<std::int32_t, kNcwBlockFrames> nums {};
    const std::size_t dataStart = pos + 16;

    if (width == 32)
    {
        for (std::size_t i = 0; i < kNcwBlockFrames; ++i)
            nums[i] = readI32Le (bytes.data() + dataStart + i * 4);
    }
    else
    {
        const std::uint32_t mask = (1u << width) - 1u;
        const std::uint32_t signBit = 1u << (width - 1);
        for (std::size_t i = 0; i < kNcwBlockFrames; ++i)
        {
            const std::size_t bitOffset = i * static_cast<std::size_t> (width);
            const std::size_t byteOffset = dataStart + (bitOffset >> 3);
            const unsigned bitShift = static_cast<unsigned> (bitOffset & 7);
            const std::uint64_t word = readU64LeSafe (bytes, byteOffset);
            const std::uint32_t raw = static_cast<std::uint32_t> (word >> bitShift) & mask;
            nums[i] = static_cast<std::int32_t> (raw ^ signBit) - static_cast<std::int32_t> (signBit);
        }
    }

    NcwSubblock out;
    out.flags = flags;
    out.sizeBytes = 16 + payloadBytes;

    if (b > 0)
    {
        out.samples[0] = base;
        std::uint32_t acc = static_cast<std::uint32_t> (base);
        for (std::size_t i = 1; i < kNcwBlockFrames; ++i)
        {
            // Wrap in unsigned arithmetic to match Kontakt's 32-bit two's-complement accumulator without UB.
            acc += static_cast<std::uint32_t> (nums[i - 1]);
            out.samples[i] = static_cast<std::int32_t> (acc);
        }
    }
    else
    {
        out.samples = nums;
    }

    return out;
}

float ncwWordToFloat (std::int32_t word, std::uint16_t fileBits, std::int16_t flags, double invScale)
{
    if (fileBits == 32 && (flags & 2) != 0)
        return std::bit_cast<float> (word);
    return static_cast<float> (static_cast<double> (word) * invScale);
}

void readWavSmplChunk (const std::filesystem::path& path, SampleData& sample)
{
    std::ifstream in (path, std::ios::binary);
    if (! in)
        return;

    char riffHeader[12];
    if (! in.read (riffHeader, 12))
        return;
    if (std::memcmp (riffHeader, "RIFF", 4) != 0 || std::memcmp (riffHeader + 8, "WAVE", 4) != 0)
        return;

    char chunkHeader[8];
    while (in.read (chunkHeader, 8))
    {
        const std::uint32_t chunkSize = readU32Le (reinterpret_cast<const std::uint8_t*> (chunkHeader + 4));
        if (std::memcmp (chunkHeader, "smpl", 4) == 0)
        {
            if (chunkSize < 36 || chunkSize > 1024 * 1024)
                return;

            std::vector<std::uint8_t> data (chunkSize);
            if (! in.read (reinterpret_cast<char*> (data.data()), static_cast<std::streamsize> (chunkSize)))
                return;

            const std::uint32_t unityNote = readU32Le (data.data() + 12);
            if (unityNote <= 127)
                sample.rootKey = static_cast<int> (unityNote);

            const std::uint32_t loopCount = readU32Le (data.data() + 28);
            if (loopCount > 0 && chunkSize >= 36 + 24)
            {
                const std::int64_t start = static_cast<std::int64_t> (readU32Le (data.data() + 36 + 8));
                const std::int64_t end = static_cast<std::int64_t> (readU32Le (data.data() + 36 + 12));
                if (end > start && end <= sample.frames()) // some editors store the end one frame too far
                {
                    sample.loopStart = start;
                    sample.loopEnd = std::min (end, sample.frames() - 1);
                }
            }
            return;
        }

        const std::uint64_t skip = static_cast<std::uint64_t> (chunkSize) + (chunkSize & 1u);
        in.seekg (static_cast<std::streamoff> (skip), std::ios::cur);
        if (! in)
            return;
    }
}

SamplePtr loadWithJuce (const std::filesystem::path& path, double maxSeconds)
{
    static std::mutex managerMutex;
    static juce::AudioFormatManager manager;
    static bool initialized = false;

    const auto utf8 = pathToUtf8 (path);
    const juce::File file (juce::String::fromUTF8 (utf8.c_str(), static_cast<int> (utf8.size())));

    std::unique_ptr<juce::AudioFormatReader> reader;
    {
        std::lock_guard lock (managerMutex);
        if (! initialized)
        {
            manager.registerBasicFormats();
            initialized = true;
        }
        reader.reset (manager.createReaderFor (file));
    }

    if (! reader)
        throw EditError ("无法读取音频文件：" + utf8);
    if (reader->sampleRate <= 0.0 || reader->numChannels == 0 || reader->lengthInSamples <= 0)
        throw EditError ("音频文件为空或格式无效：" + utf8);

    std::int64_t frames = reader->lengthInSamples;
    if (maxSeconds > 0.0)
    {
        const auto limit = static_cast<std::int64_t> (std::ceil (maxSeconds * reader->sampleRate));
        frames = std::min (frames, std::max<std::int64_t> (0, limit));
    }
    if (frames <= 0)
        throw EditError ("音频文件没有可解码的采样帧：" + utf8);

    const bool stereo = reader->numChannels >= 2;
    auto data = std::make_shared<SampleData>();
    data->rate = reader->sampleRate;
    data->left.resize (static_cast<std::size_t> (frames));
    if (stereo)
        data->right.resize (static_cast<std::size_t> (frames));

    constexpr std::int64_t kChunk = 65536;
    std::int64_t done = 0;
    while (done < frames)
    {
        const int n = static_cast<int> (std::min (kChunk, frames - done));
        float* dests[2] {
            data->left.data() + done,
            stereo ? (data->right.data() + done) : nullptr
        };
        if (! reader->read (dests, stereo ? 2 : 1, done, n))
            throw EditError ("解码音频文件失败：" + utf8);
        done += n;
    }

    if (lowerExtension (path) == ".wav")
        readWavSmplChunk (path, *data);

    return data;
}

void fft (std::vector<std::complex<double>>& buf, bool inverse)
{
    const std::size_t n = buf.size();
    for (std::size_t i = 1, j = 0; i < n; ++i)
    {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap (buf[i], buf[j]);
    }

    const double sign = inverse ? 1.0 : -1.0;
    for (std::size_t len = 2; len <= n; len <<= 1)
    {
        const double ang = sign * 2.0 * kPi / static_cast<double> (len);
        const std::complex<double> wLen (std::cos (ang), std::sin (ang));
        for (std::size_t i = 0; i < n; i += len)
        {
            std::complex<double> w (1.0, 0.0);
            const std::size_t half = len >> 1;
            for (std::size_t k = 0; k < half; ++k)
            {
                const auto u = buf[i + k];
                const auto v = buf[i + k + half] * w;
                buf[i + k] = u + v;
                buf[i + k + half] = u - v;
                w *= wLen;
            }
        }
    }

    if (inverse)
    {
        const double invN = 1.0 / static_cast<double> (n);
        for (auto& x : buf)
            x *= invN;
    }
}

std::vector<double> monoEnvelope (const SampleData& sample, double windowSeconds, double& outMaxAll)
{
    const std::size_t n = sample.left.size();
    std::vector<double> env (n, 0.0);
    outMaxAll = 0.0;
    if (n == 0 || sample.rate <= 0.0)
        return env;

    const std::size_t win = static_cast<std::size_t> (std::max (1.0, std::round (windowSeconds * sample.rate)));
    const bool stereo = ! sample.right.empty() && sample.right.size() == n;
    std::vector<double> prefix (n + 1, 0.0);
    for (std::size_t i = 0; i < n; ++i)
    {
        const double l = sample.left[i];
        const double p = stereo ? (0.5 * (l * l + static_cast<double> (sample.right[i]) * sample.right[i])) : (l * l);
        prefix[i + 1] = prefix[i] + p;
    }

    const std::size_t half = win / 2;
    for (std::size_t i = 0; i < n; ++i)
    {
        const std::size_t lo = i > half ? i - half : 0;
        const std::size_t hi = std::min (n, lo + win);
        const double meanSq = (prefix[hi] - prefix[lo]) / static_cast<double> (hi - lo);
        const double rms = std::sqrt (std::max (0.0, meanSq));
        env[i] = rms;
        if (rms > outMaxAll)
            outMaxAll = rms;
    }
    return env;
}

} // namespace

SamplePtr decodeNcw (std::span<const std::uint8_t> bytes, double maxSeconds)
{
    if (bytes.size() < 32)
        throw EditError ("NCW 文件头过短");

    if (readU32Le (bytes.data()) != kNcwMagic)
        throw EditError ("不是有效的 NCW 文件（魔数不匹配）");

    const std::uint16_t channels = readU16Le (bytes.data() + 8);
    const std::uint16_t bits = readU16Le (bytes.data() + 10);
    const std::uint32_t rate = readU32Le (bytes.data() + 12);
    const std::uint32_t totalFrames = readU32Le (bytes.data() + 16);
    const std::uint32_t tableOffset = readU32Le (bytes.data() + 20);
    const std::uint32_t dataOffset = readU32Le (bytes.data() + 24);

    if (channels != 1 && channels != 2)
        throw EditError ("不支持的 NCW 声道数：" + std::to_string (channels));
    if (bits < 1 || bits > 32)
        throw EditError ("不支持的 NCW 位深：" + std::to_string (bits));
    if (rate == 0 || rate > 384000)
        throw EditError ("不支持的 NCW 采样率：" + std::to_string (rate));
    if (tableOffset > dataOffset || dataOffset > bytes.size() || dataOffset - tableOffset < 8)
        throw EditError ("NCW 块索引表偏移无效");

    const std::size_t tableEntries = (dataOffset - tableOffset) / 4;
    const std::size_t tableBlocks = tableEntries - 1;

    std::int64_t framesToDecode = totalFrames;
    if (maxSeconds > 0.0)
    {
        const auto limit = static_cast<std::int64_t> (std::ceil (maxSeconds * static_cast<double> (rate)));
        framesToDecode = std::min<std::int64_t> (framesToDecode, std::max<std::int64_t> (0, limit));
    }

    const std::size_t blocksNeeded = static_cast<std::size_t> ((framesToDecode + static_cast<std::int64_t> (kNcwBlockFrames) - 1)
                                                               / static_cast<std::int64_t> (kNcwBlockFrames));
    if (blocksNeeded > tableBlocks)
        throw EditError ("NCW 块索引表长度不足");

    auto out = std::make_shared<SampleData>();
    out->rate = static_cast<double> (rate);
    out->left.resize (static_cast<std::size_t> (framesToDecode));
    if (channels == 2)
        out->right.resize (static_cast<std::size_t> (framesToDecode));

    const double invScale = 1.0 / std::ldexp (1.0, static_cast<int> (bits) - 1);

    for (std::size_t bi = 0; bi < blocksNeeded; ++bi)
    {
        const std::uint32_t relOffset = readU32Le (bytes.data() + tableOffset + bi * 4);
        if (relOffset > bytes.size() - dataOffset)
            throw EditError ("NCW 块偏移越界");
        const std::size_t blockPos = static_cast<std::size_t> (dataOffset) + relOffset;

        const NcwSubblock s0 = decodeNcwSubblock (bytes, blockPos, bits);
        const std::size_t frameBase = bi * kNcwBlockFrames;
        const std::size_t count = std::min (kNcwBlockFrames, static_cast<std::size_t> (framesToDecode) - frameBase);

        if (channels == 1)
        {
            for (std::size_t i = 0; i < count; ++i)
                out->left[frameBase + i] = ncwWordToFloat (s0.samples[i], bits, s0.flags, invScale);
        }
        else
        {
            if (s0.sizeBytes > bytes.size() - blockPos)
                throw EditError ("NCW 右声道子块偏移越界");
            const NcwSubblock s1 = decodeNcwSubblock (bytes, blockPos + s0.sizeBytes, bits);
            const bool midSide = (s0.flags & 1) != 0;

            if (midSide && bits == 32 && (s0.flags & 2) != 0)
            {
                for (std::size_t i = 0; i < count; ++i)
                {
                    const float m = std::bit_cast<float> (s0.samples[i]);
                    const float s = std::bit_cast<float> (s1.samples[i]);
                    out->left[frameBase + i] = m + s;
                    out->right[frameBase + i] = m - s;
                }
            }
            else if (midSide)
            {
                for (std::size_t i = 0; i < count; ++i)
                {
                    const double m = static_cast<double> (s0.samples[i]);
                    const double s = static_cast<double> (s1.samples[i]);
                    out->left[frameBase + i] = static_cast<float> ((m + s) * invScale);
                    out->right[frameBase + i] = static_cast<float> ((m - s) * invScale);
                }
            }
            else
            {
                for (std::size_t i = 0; i < count; ++i)
                {
                    out->left[frameBase + i] = ncwWordToFloat (s0.samples[i], bits, s0.flags, invScale);
                    out->right[frameBase + i] = ncwWordToFloat (s1.samples[i], bits, s1.flags, invScale);
                }
            }
        }
    }

    return out;
}

SamplePtr loadSample (const std::filesystem::path& path, double maxSeconds)
{
    const auto utf8 = pathToUtf8 (path);
    if (! std::filesystem::exists (path))
        throw EditError ("找不到音频文件：" + utf8);

    if (lowerExtension (path) == ".ncw")
    {
        std::ifstream in (path, std::ios::binary | std::ios::ate);
        if (! in)
            throw EditError ("无法打开 NCW 文件：" + utf8);

        const auto fileSize = in.tellg();
        if (fileSize < 32)
            throw EditError ("NCW 文件过短：" + utf8);

        in.seekg (0, std::ios::beg);

        // When only reading the beginning, read just the header, block index table, and needed blocks from disk.
        if (maxSeconds > 0.0)
        {
            std::uint8_t header[32];
            if (! in.read (reinterpret_cast<char*> (header), 32))
                throw EditError ("无法读取 NCW 文件头：" + utf8);
            if (readU32Le (header) != kNcwMagic)
                throw EditError ("不是有效的 NCW 文件：" + utf8);

            const std::uint32_t rate = readU32Le (header + 12);
            const std::uint32_t totalFrames = readU32Le (header + 16);
            const std::uint32_t tableOffset = readU32Le (header + 20);
            const std::uint32_t dataOffset = readU32Le (header + 24);
            if (rate > 0 && rate <= 384000 && tableOffset <= dataOffset
                && dataOffset <= static_cast<std::uint64_t> (fileSize) && dataOffset - tableOffset >= 8)
            {
                const std::size_t tableBlocks = (dataOffset - tableOffset) / 4 - 1;
                const auto limit = static_cast<std::int64_t> (std::ceil (maxSeconds * static_cast<double> (rate)));
                const std::int64_t wantFrames = std::min<std::int64_t> (totalFrames, std::max<std::int64_t> (0, limit));
                const std::size_t blocksNeeded = static_cast<std::size_t> (
                    (wantFrames + static_cast<std::int64_t> (kNcwBlockFrames) - 1) / static_cast<std::int64_t> (kNcwBlockFrames));
                if (blocksNeeded <= tableBlocks)
                {
                    std::vector<std::uint8_t> tableBytes (dataOffset);
                    in.seekg (0, std::ios::beg);
                    if (! in.read (reinterpret_cast<char*> (tableBytes.data()), static_cast<std::streamsize> (dataOffset)))
                        throw EditError ("无法读取 NCW 索引表：" + utf8);
                    const std::uint32_t endRel = readU32Le (tableBytes.data() + tableOffset + blocksNeeded * 4);
                    const std::uint64_t totalRead = std::min<std::uint64_t> (
                        static_cast<std::uint64_t> (fileSize),
                        static_cast<std::uint64_t> (dataOffset) + endRel);
                    if (totalRead >= dataOffset)
                    {
                        tableBytes.resize (static_cast<std::size_t> (totalRead));
                        if (totalRead > dataOffset)
                        {
                            if (! in.read (reinterpret_cast<char*> (tableBytes.data() + dataOffset),
                                           static_cast<std::streamsize> (totalRead - dataOffset)))
                                throw EditError ("无法读取 NCW 数据：" + utf8);
                        }
                        try
                        {
                            return decodeNcw (tableBytes, maxSeconds);
                        }
                        catch (const EditError& e)
                        {
                            throw EditError (std::string (e.what()) + "：" + utf8);
                        }
                    }
                }
            }
            in.seekg (0, std::ios::beg);
        }

        std::vector<std::uint8_t> bytes (static_cast<std::size_t> (fileSize));
        if (! in.read (reinterpret_cast<char*> (bytes.data()), fileSize))
            throw EditError ("读取 NCW 文件失败：" + utf8);
        try
        {
            return decodeNcw (bytes, maxSeconds);
        }
        catch (const EditError& e)
        {
            throw EditError (std::string (e.what()) + "：" + utf8);
        }
    }

    return loadWithJuce (path, maxSeconds);
}

struct SampleCache::Impl
{
    struct Entry
    {
        std::string key;
        SamplePtr sample;
        std::size_t bytes = 0;
    };

    mutable std::mutex mutex;
    std::list<Entry> lru; // front = oldest, back = most recently used
    std::unordered_map<std::string, std::list<Entry>::iterator> map;
    std::size_t limitBytes = kDefaultCacheLimit;
    std::size_t totalBytes = 0;

    static std::string cacheKey (const std::filesystem::path& path)
    {
        std::error_code ec;
        auto canon = std::filesystem::weakly_canonical (path, ec);
        return pathToUtf8 (ec ? path.lexically_normal() : canon);
    }

    void evictLocked()
    {
        auto it = lru.begin();
        while (totalBytes > limitBytes && it != lru.end())
        {
            if (it->sample.use_count() == 1)
            {
                totalBytes -= it->bytes;
                map.erase (it->key);
                it = lru.erase (it);
            }
            else
            {
                ++it;
            }
        }
    }
};

SampleCache::SampleCache() : impl_ (std::make_shared<Impl>()) {}

SampleCache& SampleCache::instance()
{
    static SampleCache cache;
    return cache;
}

SamplePtr SampleCache::get (const std::filesystem::path& path)
{
    const auto key = Impl::cacheKey (path);
    {
        std::lock_guard lock (impl_->mutex);
        if (auto it = impl_->map.find (key); it != impl_->map.end())
        {
            impl_->lru.splice (impl_->lru.end(), impl_->lru, it->second);
            return it->second->sample;
        }
    }

    SamplePtr loaded = loadSample (path, 0.0);
    const std::size_t bytes = loaded->bytes();

    std::lock_guard lock (impl_->mutex);
    if (auto it = impl_->map.find (key); it != impl_->map.end())
    {
        impl_->lru.splice (impl_->lru.end(), impl_->lru, it->second);
        return it->second->sample;
    }

    impl_->lru.push_back (Impl::Entry { key, loaded, bytes });
    auto inserted = std::prev (impl_->lru.end());
    impl_->map.emplace (key, inserted);
    impl_->totalBytes += bytes;
    impl_->evictLocked();
    return loaded;
}

void SampleCache::setLimitBytes (std::size_t limit)
{
    std::lock_guard lock (impl_->mutex);
    impl_->limitBytes = limit;
    impl_->evictLocked();
}

std::size_t SampleCache::usedBytes() const
{
    std::lock_guard lock (impl_->mutex);
    return impl_->totalBytes;
}

std::int64_t findOnset (const SampleData& sample, double fraction)
{
    if (sample.left.empty() || sample.rate <= 0.0)
        return 0;

    double maxAll = 0.0;
    const auto env = monoEnvelope (sample, 0.003, maxAll);
    if (maxAll <= 0.0)
        return 0;

    const std::size_t firstWindow = std::min (env.size(),
                                              static_cast<std::size_t> (std::max (1.0, std::round (0.3 * sample.rate))));
    double maxEarly = 0.0;
    for (std::size_t i = 0; i < firstWindow; ++i)
        maxEarly = std::max (maxEarly, env[i]);

    const double peak = std::max (maxEarly, 0.12 * maxAll);
    const double threshold = peak * std::clamp (fraction, 0.0, 1.0);
    for (std::size_t i = 0; i < env.size(); ++i)
        if (env[i] >= threshold)
            return static_cast<std::int64_t> (i);
    return 0;
}

PitchEstimate estimatePitch (const SampleData& sample, double window)
{
    PitchEstimate none;
    const std::size_t nTotal = sample.left.size();
    if (nTotal < 64 || sample.rate <= 0.0 || window <= 0.0)
        return none;

    const bool stereo = ! sample.right.empty() && sample.right.size() == nTotal;
    const std::int64_t onset = findOnset (sample, 0.12);
    const std::size_t skip = static_cast<std::size_t> (std::round (0.018 * sample.rate));
    const std::size_t wantLen = static_cast<std::size_t> (std::max (64.0, std::round (window * sample.rate)));

    std::size_t start = static_cast<std::size_t> (onset) + skip;
    if (start >= nTotal || nTotal - start < std::min<std::size_t> (wantLen, static_cast<std::size_t> (0.04 * sample.rate)))
        start = static_cast<std::size_t> (onset);
    if (start >= nTotal)
        start = 0;

    const std::size_t n = std::min (wantLen, nTotal - start);
    if (n < 64)
        return none;

    std::vector<double> y (n);
    double mean = 0.0;
    for (std::size_t i = 0; i < n; ++i)
    {
        const double v = stereo ? (0.5 * (static_cast<double> (sample.left[start + i]) + sample.right[start + i]))
                                : static_cast<double> (sample.left[start + i]);
        y[i] = v;
        mean += v;
    }
    mean /= static_cast<double> (n);

    double sumSq = 0.0;
    for (double& v : y)
    {
        v -= mean;
        sumSq += v * v;
    }
    const double rms = std::sqrt (sumSq / static_cast<double> (n));
    if (rms < 1e-6)
        return none;

    std::size_t nfft = 1;
    while (nfft < n * 2)
        nfft <<= 1;

    std::vector<std::complex<double>> spec (nfft);
    for (std::size_t i = 0; i < n; ++i)
        spec[i] = { y[i], 0.0 };
    fft (spec, false);
    for (auto& c : spec)
        c = { c.real() * c.real() + c.imag() * c.imag(), 0.0 };
    fft (spec, true);

    std::vector<double> prefixSq (n + 1, 0.0);
    for (std::size_t i = 0; i < n; ++i)
        prefixSq[i + 1] = prefixSq[i] + y[i] * y[i];

    const std::size_t minLag = static_cast<std::size_t> (std::max (2.0, std::floor (sample.rate / 5200.0)));
    const std::size_t maxLag = std::min ({ n - 2,
                                           static_cast<std::size_t> (std::ceil (sample.rate / 24.0)),
                                           (n * 3) / 4 });
    if (maxLag <= minLag + 1)
        return none;

    std::vector<double> loss (maxLag + 2, 2.0);
    for (std::size_t lag = 1; lag <= maxLag + 1 && lag < n; ++lag)
    {
        const double acf = spec[lag].real();
        const double energy = prefixSq[n - lag] + (prefixSq[n] - prefixSq[lag]);
        loss[lag] = 1.0 - (2.0 * acf) / (energy + 1e-18);
    }

    // Skip the zeroth lobe centered at lag 0 (where NSDF stays positive) so low frequencies never lock to minLag.
    std::size_t searchStart = 1;
    while (searchStart <= maxLag && loss[searchStart] < 1.0)
        ++searchStart;
    searchStart = std::max (searchStart, minLag);
    if (searchStart > maxLag)
        return none;

    // McLeod key-maximum selection: take the deepest minimum in each region below loss = 1 (NSDF > 0)
    // and choose the first one close enough to the global minimum to avoid octave-down locking.
    struct Lobe { std::size_t lag; double loss; };
    std::vector<Lobe> lobes;
    bool inLobe = false;
    Lobe current { 0, 2.0 };
    for (std::size_t lag = searchStart; lag <= maxLag; ++lag)
    {
        if (loss[lag] < 1.0)
        {
            if (! inLobe)
            {
                inLobe = true;
                current = { lag, loss[lag] };
            }
            else if (loss[lag] < current.loss)
            {
                current = { lag, loss[lag] };
            }
        }
        else if (inLobe)
        {
            lobes.push_back (current);
            inLobe = false;
        }
    }
    if (inLobe)
        lobes.push_back (current);

    if (lobes.empty())
        return none;

    double bestLoss = 2.0;
    for (const auto& lobe : lobes)
        bestLoss = std::min (bestLoss, lobe.loss);

    const double threshold = 1.0 - 0.91 * (1.0 - bestLoss);
    Lobe chosen = lobes.front();
    for (const auto& lobe : lobes)
    {
        if (lobe.loss <= threshold)
        {
            chosen = lobe;
            break;
        }
    }

    double lag = static_cast<double> (chosen.lag);
    if (chosen.lag > 1 && chosen.lag + 1 < loss.size())
    {
        const double u = loss[chosen.lag - 1];
        const double v = loss[chosen.lag];
        const double w = loss[chosen.lag + 1];
        const double denom = u + w - 2.0 * v;
        if (denom > 1e-12)
            lag += std::clamp (0.5 * (u - w) / denom, -0.5, 0.5);
    }

    if (lag <= 0.0 || ! std::isfinite (lag))
        return none;

    const double freq = sample.rate / lag;
    if (freq < 20.0 || freq > 6000.0)
        return none;

    PitchEstimate out;
    out.midi = 69.0 + 12.0 * std::log2 (freq / 440.0);
    out.confidence = std::clamp (1.0 - chosen.loss, 0.0, 1.0);
    return out;
}

} // namespace bl
