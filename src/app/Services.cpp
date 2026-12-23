#include "Services.h"

#include "core/Analysis.h"
#include "core/Paths.h"
#include "notation/ScoreRender.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>

namespace bl
{

namespace
{

template <typename T>
T value (const Json& args, const char* key, T fallback)
{
    const auto it = args.find (key);
    return it != args.end() && ! it->is_null() ? it->get<T>() : fallback;
}

double round1 (double v) { return std::round (v * 10.0) / 10.0; }
double toDb (double amplitude) { return amplitude > 1e-6 ? 20.0 * std::log10 (amplitude) : -120.0; }

std::vector<Id> trackIds (const Json& args)
{
    std::vector<Id> out;
    if (const auto it = args.find ("tracks"); it != args.end())
        for (const auto& t : *it)
            out.push_back (t.get<Id>()); // runOp has already resolved names to ids
    return out;
}

std::filesystem::path outputPath (const Json& args, const std::string& extension)
{
    auto path = fromUtf8 (args.at ("path").get<std::string>());
    if (! path.is_absolute())
        throw EditError ("path 必须是完整路径：" + toUtf8 (path));
    if (path.extension().empty())
        path += extension;
    std::error_code ec;
    if (std::filesystem::is_directory (path, ec))
        throw EditError ("path 是一个文件夹，请写出文件名：" + toUtf8 (path));
    if (! value (args, "overwrite", false) && std::filesystem::exists (path, ec))
        throw EditError ("文件已存在：" + toUtf8 (path) + "。换个名字，或传 overwrite: true 覆盖。");
    std::filesystem::create_directories (path.parent_path(), ec);
    return path;
}

void refuseOverwrite (const Project& p, const Json& args, const std::filesystem::path& path, bool extras)
{
    if (value (args, "overwrite", false) || ! extras)
        return; // outputPath() has checked the file itself
    if (const auto existing = existingOutputs (p, path, true); ! existing.empty())
        throw EditError ("文件已存在：" + toUtf8 (existing.front()) + "。换个名字，或传 overwrite: true 覆盖。");
}

std::pair<Tick, Tick> barRange (const Project& p, const Json& args)
{
    const TimeMap map (p);
    const int from = value (args, "from_bar", 1);
    const Tick start = map.barStart (from);
    if (! args.contains ("to_bar"))
        return { start, p.endTick() };
    const int to = args["to_bar"].get<int>();
    if (to < from)
        throw EditError ("to_bar（" + std::to_string (to) + "）不能小于 from_bar（" + std::to_string (from) + "）");
    return { start, map.barStart (to + 1) };
}

Json soundJson (const SoundInfo& s)
{
    Json j { { "library", s.ref.library }, { "preset", s.ref.preset }, { "name", s.name }, { "source", s.source },
             { "family", familyName (s.family) }, { "low", pitchName (s.low) }, { "high", pitchName (s.high) } };
    if (! s.articulation.empty())
        j["articulation"] = s.articulation;
    if (s.drum)
        j["drum"] = true;
    return j;
}

// Keeps the newest files only, so that previews do not pile up.
std::filesystem::path nextPreviewFile()
{
    const auto dir = Settings::home() / "previews";
    std::filesystem::create_directories (dir);
    std::vector<std::filesystem::directory_entry> files;
    int highest = 0;
    for (const auto& e : std::filesystem::directory_iterator (dir))
        if (e.path().extension() == ".wav")
        {
            files.push_back (e);
            highest = std::max (highest, std::atoi (e.path().stem().string().c_str()));
        }
    std::sort (files.begin(), files.end(), [] (const auto& a, const auto& b)
    {
        return std::atoi (a.path().stem().string().c_str()) > std::atoi (b.path().stem().string().c_str());
    });
    std::error_code ec;
    for (std::size_t i = 19; i < files.size(); ++i)
        std::filesystem::remove (files[i], ec);
    return dir / (std::to_string (highest + 1) + ".wav");
}

Json loudnessJson (const LoudnessReport& r)
{
    return { { "lufs", round1 (r.integratedLufs) }, { "true_peak_db", round1 (r.truePeakDb) }, { "rms_db", round1 (r.rmsDb) } };
}

} // namespace

std::filesystem::path stemPath (const Project& p, Id track, const std::filesystem::path& target)
{
    const auto legal = [] (const Track& t)
    {
        const auto name = juce::File::createLegalFileName (juce::String::fromUTF8 (t.name.c_str())).trim();
        return name.isEmpty() ? juce::String ("track") : name;
    };
    int sameName = 0;
    for (const auto& t : p.tracks)
    {
        const auto name = legal (*t);
        const auto wanted = p.findTrack (track);
        if (! wanted || ! name.equalsIgnoreCase (legal (*wanted)))
            continue;
        ++sameName;
        if (t->id == track)
            return target.parent_path() / fromUtf8 (toUtf8 (target.stem()) + "_" + name.toStdString()
                                                    + (sameName > 1 ? " " + std::to_string (sameName) : "") + toUtf8 (target.extension()));
    }
    return target;
}

std::vector<std::filesystem::path> existingOutputs (const Project& p, const std::filesystem::path& target, bool extras)
{
    std::vector<std::filesystem::path> found;
    std::error_code ec;
    if (std::filesystem::exists (target, ec))
        found.push_back (target);
    if (! extras)
        return found;

    // Letters and digits only: the writers replace different characters that file names cannot have.
    const auto plain = [] (const std::string& text)
    {
        std::string out;
        for (const char c : text)
            if (static_cast<unsigned char> (c) >= 0x80 || std::isalnum (static_cast<unsigned char> (c)))
                out.push_back (static_cast<char> (std::tolower (static_cast<unsigned char> (c))));
        return out;
    };
    const auto prefix = toUtf8 (target.stem()) + "_";
    for (std::filesystem::directory_iterator it (target.parent_path(), ec), end; ! ec && it != end; it.increment (ec))
    {
        const auto name = toUtf8 (it->path().stem());
        if (toUtf8 (it->path().extension()) != toUtf8 (target.extension()) || ! name.starts_with (prefix))
            continue;
        const auto rest = plain (name.substr (prefix.size()));
        const auto isPage = rest.find_first_not_of ("0123456789") == std::string::npos;
        if (isPage || std::any_of (p.tracks.begin(), p.tracks.end(), [&] (const auto& t) { return ! t->name.empty() && rest.starts_with (plain (t->name)); }))
            found.push_back (it->path());
    }
    return found;
}

Json renderPreviewOp (const Project& p, const SoundBank& bank, const Json& args, const std::function<bool (double)>& progress)
{
    RenderOptions options;
    std::tie (options.from, options.to) = barRange (p, args);
    options.tracks = trackIds (args);
    options.stems = true;

    const TimeMap map (p);
    const double seconds = map.tickToSeconds (static_cast<double> (options.to)) - map.tickToSeconds (static_cast<double> (options.from));
    if (seconds > 180.0)
        throw EditError ("一次最多试听 180 秒，这个范围有 " + std::to_string (static_cast<int> (seconds)) + " 秒，请缩小小节范围。");

    const auto result = renderProject (p, bank, options, progress);
    const auto file = nextPreviewFile();
    writeAudio (result.mix, file, AudioFormat::Wav24, std::nan (""));

    const auto loudness = measureLoudness (result.mix);
    Json out { { "path", toUtf8 (file) }, { "seconds", round1 (static_cast<double> (result.mix.left.size()) / result.mix.sampleRate) },
               { "mix", loudnessJson (loudness) } };
    auto warnings = Json::array();
    for (const auto& w : result.warnings)
        warnings.push_back (w);
    if (loudness.truePeakDb > -0.1)
        warnings.push_back ("总音量过载：真峰值 " + std::to_string (round1 (loudness.truePeakDb)).substr (0, 5) + " dB，会削波。降低总音量或最响的轨。");

    auto tracks = Json::array();
    for (const auto& [id, audio] : result.stems)
    {
        const auto track = p.findTrack (id);
        if (track == nullptr)
            continue;
        double peak = 0.0, sum = 0.0;
        for (std::size_t i = 0; i < audio.left.size(); ++i)
        {
            const double l = audio.left[i], r = audio.right[i];
            peak = std::max ({ peak, std::abs (l), std::abs (r) });
            sum += 0.5 * (l * l + r * r);
        }
        const double rms = audio.left.empty() ? 0.0 : std::sqrt (sum / static_cast<double> (audio.left.size()));

        int notes = 0;
        std::set<int> outside;
        for (const auto& n : track->notes)
        {
            if (n.start < options.from || n.start >= options.to)
                continue;
            ++notes;
            if (const auto info = bank.info (track->arts.at (n.art).sound); info && (n.pitch < info->low || n.pitch > info->high))
                outside.insert (n.pitch);
        }
        if (notes == 0)
            continue;
        tracks.push_back ({ { "track", id }, { "name", track->name }, { "notes", notes }, { "peak_db", round1 (toDb (peak)) }, { "rms_db", round1 (toDb (rms)) } });
        if (peak < 1e-4)
            warnings.push_back ("“" + track->name + "”在这个范围有 " + std::to_string (notes) + " 个音符，但没有声音。");
        if (! outside.empty())
        {
            std::string list;
            for (int pitch : outside)
                list += (list.empty() ? "" : "、") + pitchName (pitch);
            warnings.push_back ("“" + track->name + "”有音符超出音色的音域：" + list);
        }
    }
    out["tracks"] = std::move (tracks);
    out["warnings"] = std::move (warnings);
    return out;
}

Services::Services (Settings s) : settings (std::move (s))
{
    std::error_code ec;
    if (const auto file = resourceDir() / "catalog.json"; std::filesystem::exists (file, ec))
        catalog_ = loadCatalog (file);

    installer_ = std::make_unique<Installer> (settings.soundDir / "Packs", HttpSettings { settings.proxy });
    bank_ = std::make_unique<SoundBank> (bankConfig());
}

Services::~Services() = default;

void Services::apply()
{
    settings.save();
    installer_->setHttpSettings (HttpSettings { settings.proxy });
    bank_->setConfig (bankConfig());
}

SoundBankConfig Services::bankConfig() const
{
    SoundBankConfig c;
    c.resources = resourceDir();
    c.kongRoot = settings.kongRoot;
    c.userDir = settings.soundDir;
    c.soundFonts = settings.soundFonts;

    std::error_code ec;
    c.defaultSoundFont = settings.defaultSoundFont;
    if (c.defaultSoundFont.empty() || ! std::filesystem::exists (c.defaultSoundFont, ec))
    {
        c.defaultSoundFont.clear();
        // The packaged program has one SoundFont in Sounds/; any General MIDI file placed there works.
        for (const auto& e : std::filesystem::directory_iterator (executableDir() / "Sounds", ec))
            if (e.path().extension() == ".sf3" || e.path().extension() == ".sf2")
                c.defaultSoundFont = e.path();
    }

    for (const auto& installed : installer_->installed())
        for (std::size_t i = 0; i < installed.pack.open.size(); ++i)
        {
            const auto& open = installed.pack.open[i];
            const auto file = installed.folder / fromUtf8 (open.path);
            if (installed.pack.kind == SoundPack::Kind::SoundFont)
                c.soundFonts.push_back (file);
            else
                c.packSounds.push_back ({ installed.pack.id + "/" + std::to_string (i), installed.pack.name, installed.pack.collection,
                                          open.articulation, installed.pack.family, file });
        }
    return c;
}

OpServices Services::ops()
{
    OpServices o;
    o.renderPreview = [this] (const Project& p, const Json& args) { return renderPreviewOp (p, *bank_, args, [this] (double) { return ! cancelled_.load(); }); };
    o.soundExists = [this] (const SoundRef& ref) { return bank_->info (ref).has_value(); };

    o.searchSounds = [this] (const Json& args)
    {
        std::optional<Family> family;
        if (args.contains ("family"))
            family = familyFromName (args["family"].get<std::string>());
        const auto library = value (args, "library", std::string());
        const auto limit = static_cast<std::size_t> (value (args, "limit", 30));

        auto sounds = Json::array();
        std::size_t total = 0;
        for (const auto& s : bank_->search (value (args, "query", std::string()), family, 10000))
        {
            if (! library.empty() && s.ref.library != library)
                continue;
            if (++total <= limit)
                sounds.push_back (soundJson (s));
        }
        return Json { { "total", total }, { "sounds", std::move (sounds) } };
    };

    o.exportAudio = [this] (const Project& p, const Json& args)
    {
        const auto format = value (args, "format", std::string ("wav"));
        const auto kind = format == "flac" ? AudioFormat::Flac24 : format == "mp3" ? AudioFormat::Mp3_320
                        : format == "wav32" ? AudioFormat::Wav32Float : AudioFormat::Wav24;
        const std::string extension = format == "wav32" ? ".wav" : "." + format;
        const auto path = outputPath (args, extension);
        refuseOverwrite (p, args, path, value (args, "stems", false));

        RenderOptions options;
        std::tie (options.from, options.to) = barRange (p, args);
        options.tracks = trackIds (args);
        options.sampleRate = value (args, "sample_rate", 48000);
        options.stems = value (args, "stems", false);
        const auto result = renderProject (p, *bank_, options, [this] (double) { return ! cancelled_.load(); });

        auto files = Json::array();
        writeAudio (result.mix, path, kind, value (args, "normalize_db", std::nan ("")));
        files.push_back (toUtf8 (path));
        for (const auto& [id, audio] : result.stems)
            if (p.findTrack (id))
            {
                const auto stem = stemPath (p, id, path);
                writeAudio (audio, stem, kind, std::nan (""));
                files.push_back (toUtf8 (stem));
            }
        return Json { { "files", std::move (files) }, { "seconds", round1 (static_cast<double> (result.mix.left.size()) / result.mix.sampleRate) },
                      { "mix", loudnessJson (measureLoudness (result.mix)) }, { "warnings", result.warnings } };
    };

    o.exportScore = [] (const Project& p, const Json& args)
    {
        ScoreExport e;
        const auto format = value (args, "format", std::string ("pdf"));
        e.kind = value (args, "notation", std::string ("staff")) == "jianpu" ? NotationKind::Jianpu : NotationKind::Staff;
        e.format = format == "svg" ? ScoreFormat::Svg : format == "musicxml" ? ScoreFormat::MusicXml : ScoreFormat::Pdf;
        e.parts = value (args, "parts", false);
        e.score.tracks = trackIds (args);
        e.score.fromBar = value (args, "from_bar", 1);
        e.score.toBar = value (args, "to_bar", -1);
        e.score.chordSymbols = value (args, "chord_symbols", false);
        e.jianpu.fixedDo = value (args, "fixed_do", false);

        auto files = Json::array();
        const auto path = outputPath (args, "." + format);
        refuseOverwrite (p, args, path, e.parts || e.format == ScoreFormat::Svg);
        for (const auto& f : exportScore (p, e, path))
            files.push_back (toUtf8 (f));
        return Json { { "files", std::move (files) } };
    };

    o.suggestDownload = [this] (const Json& args)
    {
        const auto query = args.at ("query").get<std::string>();
        const auto found = searchCatalog (catalog_, query);
        auto packs = Json::array();
        for (std::size_t i = 0; i < std::min<std::size_t> (found.size(), 8); ++i)
            packs.push_back ({ { "id", found[i].id }, { "name", found[i].name }, { "license", found[i].license },
                               { "megabytes", round1 (static_cast<double> (found[i].totalSize) / 1048576.0) } });
        if (! onSuggestion)
            throw EditError ("只有打开 Barline 窗口时才能建议下载，因为要由用户确认。");
        onSuggestion ({ found.empty() ? std::string() : found.front().id, query, args.at ("reason").get<std::string>(), {} });
        return Json { { "shown_to_user", true }, { "matches", std::move (packs) },
                      { "note", "已向用户显示建议。是否下载由用户决定，装好后可用 search_sounds 找到。" } };
    };
    return o;
}

} // namespace bl
