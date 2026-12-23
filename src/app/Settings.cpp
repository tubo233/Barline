#include "Settings.h"

#include "core/Paths.h"

#include <juce_core/juce_core.h>

#include <fstream>

namespace bl
{

namespace
{

std::filesystem::path specialFolder (juce::File::SpecialLocationType type)
{
    return fromUtf8 (juce::File::getSpecialLocation (type).getFullPathName().toStdString());
}

std::string text (const Json& j, const char* key)
{
    const auto it = j.find (key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::vector<std::filesystem::path> paths (const Json& j, const char* key)
{
    std::vector<std::filesystem::path> out;
    if (const auto it = j.find (key); it != j.end() && it->is_array())
        for (const auto& e : *it)
            if (e.is_string())
                out.push_back (fromUtf8 (e.get<std::string>()));
    return out;
}

Json toJson (const std::vector<std::filesystem::path>& list)
{
    auto out = Json::array();
    for (const auto& p : list)
        out.push_back (toUtf8 (p));
    return out;
}

} // namespace

std::filesystem::path Settings::home()
{
    if (const char* env = std::getenv ("BARLINE_HOME"); env != nullptr && *env != 0)
        return fromUtf8 (env);
    return specialFolder (juce::File::userApplicationDataDirectory) / "Barline";
}

Settings Settings::load()
{
    Settings s;
    s.soundDir = std::getenv ("BARLINE_HOME") != nullptr
                     ? home() / "Sounds"
                     : specialFolder (juce::File::userDocumentsDirectory) / "Barline" / "Sounds";

    const auto file = home() / "settings.json";
    std::error_code ec;
    if (! std::filesystem::exists (file, ec))
        return s;

    Json j;
    {
        std::ifstream in (file, std::ios::binary);
        j = Json::parse (in, nullptr, false);
    }
    if (! j.is_object())
    {
        std::filesystem::rename (file, home() / "settings.bad.json", ec);
        return s;
    }

    if (const auto dir = text (j, "sound_dir"); ! dir.empty())
        s.soundDir = fromUtf8 (dir);
    s.kongRoot = fromUtf8 (text (j, "kong_root"));
    s.defaultSoundFont = fromUtf8 (text (j, "default_soundfont"));
    s.soundFonts = paths (j, "soundfonts");
    s.proxy = text (j, "proxy");
    s.agentMode = text (j, "agent_mode") == "draft" ? AgentMode::Draft : AgentMode::Direct;
    if (const auto it = j.find ("agent_access"); it != j.end() && it->is_boolean())
        s.agentAccess = it->get<bool>();
    if (const auto it = j.find ("autosave"); it != j.end() && it->is_boolean())
        s.autosave = it->get<bool>();
    s.recentFiles = paths (j, "recent_files");
    if (s.recentFiles.size() > 12)
        s.recentFiles.resize (12);
    if (const auto it = j.find ("audio_device"); it != j.end())
        s.audioDevice = *it;
    if (const auto it = j.find ("window"); it != j.end() && it->is_object())
        s.window = *it;
    return s;
}

void Settings::save() const
{
    const Json j {
        { "sound_dir", toUtf8 (soundDir) },
        { "kong_root", toUtf8 (kongRoot) },
        { "default_soundfont", toUtf8 (defaultSoundFont) },
        { "soundfonts", toJson (soundFonts) },
        { "proxy", proxy },
        { "agent_mode", agentMode == AgentMode::Draft ? "draft" : "direct" },
        { "agent_access", agentAccess },
        { "autosave", autosave },
        { "recent_files", toJson (recentFiles) },
        { "audio_device", audioDevice },
        { "window", window },
    };

    std::error_code ec;
    std::filesystem::create_directories (home(), ec);
    const auto target = home() / "settings.json";
    const auto temp = home() / "settings.json.tmp";
    {
        std::ofstream out (temp, std::ios::binary | std::ios::trunc);
        out << j.dump (2, ' ', false, Json::error_handler_t::replace) << '\n';
        out.flush();
        if (! out)
            throw EditError ("无法保存设置：" + toUtf8 (temp));
    }
    std::filesystem::rename (temp, target, ec); // replaces the old file
    if (ec)
        throw EditError ("无法保存设置：" + toUtf8 (target));
}

void Settings::addRecent (const std::filesystem::path& file)
{
    std::erase (recentFiles, file);
    recentFiles.insert (recentFiles.begin(), file);
    if (recentFiles.size() > 12)
        recentFiles.resize (12);
}

} // namespace bl
