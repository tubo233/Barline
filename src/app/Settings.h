// User preferences, stored as JSON in %APPDATA%/Barline/settings.json ($BARLINE_HOME overrides the directory).
#pragma once

#include "core/ProjectFile.h"
#include "core/Session.h"

namespace bl
{

struct Settings
{
    std::filesystem::path soundDir; // downloaded sounds; default: Documents/Barline/Sounds
    std::filesystem::path kongRoot; // Kong Audio folder, empty = not used
    std::filesystem::path defaultSoundFont; // empty = the bundled one
    std::vector<std::filesystem::path> soundFonts; // added by the user
    std::string proxy; // see HttpSettings
    AgentMode agentMode = AgentMode::Direct;
    bool agentAccess = true; // whether the pipe server runs at all
    std::vector<std::filesystem::path> recentFiles; // newest first, at most 12
    Json audioDevice; // JUCE device state as a string
    Json window; // sizes and open panels
    bool autosave = true; // a recovery copy every 2 minutes in <home>/recovery

    static std::filesystem::path home();
    static Settings load(); // defaults if missing; a damaged file is renamed to settings.bad.json
    void save() const; // atomic
    void addRecent (const std::filesystem::path&);
};

} // namespace bl
