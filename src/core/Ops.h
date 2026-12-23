// The command table. Everything the user interface, the command line and MCP agents can do to a document goes through
// here, so all three have the same abilities, validation, undo behaviour and attribution.
#pragma once

#include "ProjectFile.h"
#include "Session.h"

namespace bl
{

// Services that live outside the core (audio rendering, sounds, notation, app window). Null entries mean "not available
// in this process"; ops that need them then fail with a clear message. Filled in by the application / CLI.
struct OpServices
{
    // args and results are the JSON of the corresponding op
    std::function<Json (const Project&, const Json& args)> renderPreview; // render_preview
    std::function<Json (const Json& args)> searchSounds; // search_sounds
    std::function<bool (const SoundRef&)> soundExists;
    std::function<Json (const Project&, const Json& args)> exportAudio; // export_audio
    std::function<Json (const Project&, const Json& args)> exportScore; // export_score
    std::function<Json (const Json& args)> screenshot; // screenshot
    std::function<Json (const Json& args)> transport; // transport
    std::function<Json (const Json& args)> suggestDownload; // suggest_sound_download
};

struct OpContext
{
    Session& session;
    OpServices& services;
    Actor actor;
    std::filesystem::path currentFile; // may be updated by open/save ops
};

struct OpSpec
{
    std::string name; // snake_case, also the MCP tool name and the CLI sub-command
    std::string summary; // one line
    std::string description; // for agents: when to use it, units, limits, an example
    Json schema; // JSON Schema of the arguments (type object, additionalProperties false)
    bool readOnly = false; // does not change the document
    bool userOnly = false; // never offered to agents (accept_draft, set_agent_mode)
    std::function<Json (OpContext&, const Json& args)> run;
    bool writesFiles = false; // creates files, although the document stays as it is
};

const std::vector<OpSpec>& allOps();
const OpSpec* findOp (const std::string& name);

// Validates args against the schema (types, required, enum, minimum/maximum, unknown keys), runs the op and returns
// {"ok":true, ...result} or {"ok":false,"error":"..."}; never throws.
Json runOp (OpContext&, const std::string& name, const Json& args);

} // namespace bl
