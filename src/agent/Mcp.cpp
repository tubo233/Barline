#include "Mcp.h"
#include "AgentUtil.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <ostream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace bl
{

namespace
{

constexpr std::array<std::string_view, 4> kSupportedVersions { {
    "2024-11-05", "2025-03-26", "2025-06-18", "2025-11-25"
} };
constexpr std::string_view kNewestVersion = kSupportedVersions.back();

constexpr const char* kServerName = "barline";
constexpr const char* kServerVersion = "0.1.0";

// English instructions for AI clients (must stay <= 2000 characters).
constexpr std::string_view kInstructions =
    "Barline is a Windows DAW (MIDI arranging, custom sounds, staff/jianpu score export). "
    "Tools operate on the running Barline window if open, or on the project file directly.\n\n"
    "Workflow:\n"
    "1. Always call `get_overview` first to learn tracks (id/name), bars, tempo, time/key signatures, `revision`, and `agent_mode`.\n"
    "2. Inspect only the bars you need with `get_notes` and `analyze`.\n"
    "3. Pass `base_revision` on edits to avoid overwriting concurrent user changes.\n"
    "4. Group related edits into one `batch` call so they apply atomically as a single undo step (`dry_run: true` to preview).\n"
    "5. After editing, call `render_preview` (4-16 bars is ideal) to inspect loudness (LUFS), true peak, clipping, silent tracks, and out-of-range notes.\n\n"
    "Coordinates & NoteText format:\n"
    "- Bars and beats are 1-based (`1:1` is the start). Beats use the time signature denominator unit.\n"
    "- One note or chord per line: `<bar>:<beat> <pitch> <length_beats> [v<1..127>] [@<articulation>]`\n"
    "  Examples: `17:2.5 E5 0.5 v96`, `17:3 A3+C4+E4 1 v80 @pizz`, `18:1 G5 1/3`, `18:2 C4 120t`. "
    "Default velocity is 96; `#` starts a comment; blank lines are ignored.\n\n"
    "Modes & safety:\n"
    "- In `draft` mode, your edits go to a draft branch; the user compares and accepts or discards them. "
    "You cannot switch modes or accept/discard drafts.\n"
    "- If a suitable sound is missing, call `suggest_sound_download` — you can only suggest downloads, never start them.\n"
    "- Do not call `transport` to play audio unless the user asks to listen.\n"
    "- Error messages are returned in Chinese from the core command table.";

struct ToolText
{
    const char* title;
    const char* description;
    std::unordered_map<std::string_view, const char*> props;
    bool destructive = false;
    bool idempotent = false;
};

const std::unordered_map<std::string_view, ToolText>& englishToolDocs()
{
    static const std::unordered_map<std::string_view, ToolText> kDocs {
        { "get_overview", {
            "Get Project Overview",
            "Return title, revision, bar count, duration (s), tempos, time/key signatures, markers, agent_mode, draft status, and per-track summaries (id, name, family, note count, pitch range, articulations, mix, active bars). Call this first.",
            {}, false, true
        } },
        { "get_notes", {
            "Get Notes",
            "Read notes on one track within [from_bar, to_bar] (inclusive, 1-based) as compact NoteText, e.g. '17:2.5 E5 0.5 v96'. Set with_ids=true to append '#id' for update_notes/delete_notes (disables chord merging).",
            {
                { "track", "Track numeric id or name (unique substring allowed)" },
                { "from_bar", "First bar to read (1-based, inclusive)" },
                { "to_bar", "Last bar to read (1-based, inclusive)" },
                { "with_ids", "Append '#id' to each line and do not merge chords (default false)" },
                { "max_lines", "Maximum output lines (1..20000, default 2000)" }
            }, false, true
        } },
        { "analyze", {
            "Analyze Project",
            "Estimate key (Krumhansl), half-bar chord symbols, and per-track statistics (range, max polyphony, notes/bar, active bars) over a bar range. Example: {from_bar: 1, to_bar: 16}.",
            {
                { "from_bar", "Start bar (1-based, inclusive, default 1)" },
                { "to_bar", "End bar (1-based, inclusive, default end of song)" },
                { "tracks", "Optional list of track ids or names to analyze" }
            }, false, true
        } },
        { "get_history", {
            "Get History",
            "Return recent undo history entries (index, revision, label, actor, unix_time, checkpoint, tracks) and current history index.",
            {
                { "limit", "Maximum entries to return (1..500, default 50)" }
            }, false, true
        } },
        { "search_sounds", {
            "Search Sounds",
            "Search installed sounds to obtain {library, preset} for set_sound/add_track/add_articulation. Supports Chinese and English keywords (all words must match); empty query lists all. Returns playable range low/high.",
            {
                { "query", "Search keywords, e.g. 'violin pizzicato' or '长笛'" },
                { "family", "Filter by instrument family" },
                { "library", "Filter by library id, e.g. 'sf2:default'" },
                { "limit", "Max results (1..200, default 30)" }
            }, false, true
        } },
        { "render_preview", {
            "Render Preview",
            "Render bars to a WAV preview and return measurements: overall LUFS, true peak (dBTP), per-track peak/RMS, out-of-range notes, silent tracks, and clipping warnings. Max 180 s; 4-16 bars recommended.",
            {
                { "from_bar", "Start bar (1-based, inclusive)" },
                { "to_bar", "End bar (1-based, inclusive)" },
                { "tracks", "Optional list of track ids/names (ignores mute/solo); omit for full mix" }
            }, false, true
        } },
        { "screenshot", {
            "Take Screenshot",
            "Capture an image of the open Barline window (window, timeline, piano_roll, mixer, or score). Only available when the GUI window is running.",
            {
                { "view", "Area to capture: window (default), timeline, piano_roll, mixer, or score" }
            }, false, true
        } },
        { "set_song", {
            "Set Song Metadata",
            "Update title, subtitle, composer, or arranger metadata.",
            {
                { "title", "Song title" },
                { "subtitle", "Song subtitle" },
                { "composer", "Composer name" },
                { "arranger", "Arranger name" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, true
        } },
        { "set_tempo", {
            "Set Tempo",
            "Add or update a tempo change in BPM (quarter notes per minute, 1..999) at bar:beat (both 1-based). Example: {bar: 17, bpm: 120}.",
            {
                { "bar", "Bar number (1-based)" },
                { "beat", "Beat number (1-based, default 1)" },
                { "bpm", "Tempo in BPM (1..999)" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, true
        } },
        { "remove_tempo", {
            "Remove Tempo",
            "Remove a tempo event at bar:beat (cannot remove the initial tempo at 1:1).",
            {
                { "bar", "Bar number (1-based)" },
                { "beat", "Beat number (1-based, default 1)" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, true, false
        } },
        { "set_time_signature", {
            "Set Time Signature",
            "Set or update the time signature at the start of a bar (1-based). Example: {bar: 1, num: 3, den: 4}.",
            {
                { "bar", "Bar number (1-based)" },
                { "num", "Numerator (1..32)" },
                { "den", "Denominator (1, 2, 4, 8, 16, 32, or 64)" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, true
        } },
        { "set_key", {
            "Set Key Signature",
            "Set or update the key signature at the start of a bar (1-based). Examples: 'C', 'Am', 'Bb major', 'F# minor'.",
            {
                { "bar", "Bar number (1-based)" },
                { "key", "Key name, e.g. 'C', 'Am', 'Bb major', 'F# minor'" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, true
        } },
        { "add_marker", {
            "Add Marker",
            "Add a section or cue marker at bar:beat (both 1-based). Example: {bar: 9, text: 'Chorus'}.",
            {
                { "bar", "Bar number (1-based)" },
                { "beat", "Beat number (1-based, default 1)" },
                { "text", "Marker label text" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, false
        } },
        { "remove_marker", {
            "Remove Marker",
            "Remove a marker by numeric id or unique text.",
            {
                { "marker", "Marker id or unique text" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, true, false
        } },
        { "set_master", {
            "Set Master Gain",
            "Set master output gain in dB (-60..12). Example: {gain_db: -1.5}.",
            {
                { "gain_db", "Master gain in dB (-60..12)" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, true
        } },
        { "add_track", {
            "Add Track",
            "Create a new track with optional family, sound {library, preset}, drum flag, insertion index (0-based), and initial NoteText notes.",
            {
                { "name", "Track name" },
                { "family", "Instrument family (auto-guessed from name if omitted)" },
                { "sound", "Initial sound reference {library, preset}" },
                { "drum", "True for percussion/drum track (default false)" },
                { "index", "0-based insert index (appends if omitted)" },
                { "notes", "Optional initial notes in NoteText format" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, false
        } },
        { "remove_track", {
            "Remove Track",
            "Delete a track and all its notes and control events.",
            {
                { "track", "Track numeric id or name" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, true, false
        } },
        { "move_track", {
            "Move Track",
            "Move a track to a 0-based index in the track list.",
            {
                { "track", "Track numeric id or name" },
                { "index", "Target 0-based track index" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, true
        } },
        { "update_track", {
            "Update Track",
            "Update track name, family, color (#RRGGBB or integer, 0=auto), drum flag, or notation hints (clef, staves, transpose semitones, short_name, include_in_score).",
            {
                { "track", "Track numeric id or name" },
                { "name", "New track name" },
                { "family", "Instrument family" },
                { "color", "Hex '#RRGGBB' or integer 0..0xFFFFFF (0 for auto)" },
                { "drum", "True for drum/percussion track" },
                { "clef", "Clef: auto, treble, bass, alto, tenor, treble8va, treble8vb, bass8vb, or percussion" },
                { "staves", "Staff count: 0 auto, 1 single, 2 grand staff" },
                { "transpose", "Written transposition in semitones (-24..24, e.g. 7 for horn in F)" },
                { "short_name", "Abbreviated score label" },
                { "include_in_score", "Include track in exported scores" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, true
        } },
        { "set_sound", {
            "Set Sound",
            "Assign a {library, preset} sound to a track articulation (index 0 by default). Use search_sounds to find valid references.",
            {
                { "track", "Track numeric id or name" },
                { "sound", "Sound reference {library, preset}" },
                { "articulation", "Articulation index or name (default 0)" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, true
        } },
        { "add_articulation", {
            "Add Articulation",
            "Add a playing articulation (e.g. 'pizz' or '轮指') with a sound {library, preset} to a track.",
            {
                { "track", "Track numeric id or name" },
                { "name", "Articulation name" },
                { "sound", "Sound reference {library, preset}" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, false
        } },
        { "rename_articulation", {
            "Rename Articulation",
            "Rename an articulation of a track. Its position, sound and notes stay as they are.",
            {
                { "track", "Track numeric id or name" },
                { "articulation", "Articulation index or current name" },
                { "name", "New name" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, false
        } },
        { "remove_articulation", {
            "Remove Articulation",
            "Remove an articulation from a track. If notes or controls still reference it, provide move_to.",
            {
                { "track", "Track numeric id or name" },
                { "articulation", "Articulation index or name to remove" },
                { "move_to", "Target articulation index or name for existing notes/controls" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, true, false
        } },
        { "set_mix", {
            "Set Track Mix",
            "Set track gain_db (-60..12 dB), pan (-1 left .. +1 right), reverb send (0..1), mute, or solo.",
            {
                { "track", "Track numeric id or name" },
                { "gain_db", "Track gain in dB (-60..12)" },
                { "pan", "Stereo pan (-1.0 left .. +1.0 right)" },
                { "reverb", "Reverb send (0.0..1.0)" },
                { "mute", "Mute state" },
                { "solo", "Solo state" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, true
        } },
        { "write_notes", {
            "Write Notes",
            "Parse NoteText and add or replace notes on a track. Example text: '1:1 C4 1 v90\\n1:2 E4+G4 1'. For mode='replace', both from_bar and to_bar are required and all note starts must fall within [from_bar, to_bar].",
            {
                { "track", "Track numeric id or name" },
                { "text", "Notes in NoteText format (one note/chord per line)" },
                { "mode", "'add' to append, or 'replace' to clear [from_bar, to_bar] first" },
                { "from_bar", "Start bar (1-based, inclusive; required for replace)" },
                { "to_bar", "End bar (1-based, inclusive; required for replace)" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, true, false
        } },
        { "delete_notes", {
            "Delete Notes",
            "Delete notes matching the intersection of the given filters: from_bar/to_bar, ids, and/or pitches (at least one required).",
            {
                { "track", "Track numeric id or name" },
                { "from_bar", "Start bar (1-based, inclusive)" },
                { "to_bar", "End bar (1-based, inclusive)" },
                { "ids", "List of note ids from get_notes(with_ids=true)" },
                { "pitches", "List of MIDI pitches (0..127) or pitch names (e.g. 'C4', 'F#3')" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, true, true
        } },
        { "update_notes", {
            "Update Notes",
            "Modify notes selected by ids or from_bar/to_bar: transpose (semitones), velocity_set/add/scale (clamped 1..127), shift_beats, length_scale, or articulation.",
            {
                { "track", "Track numeric id or name" },
                { "ids", "List of note ids" },
                { "from_bar", "Start bar (1-based, inclusive)" },
                { "to_bar", "End bar (1-based, inclusive)" },
                { "transpose", "Semitone offset (-127..127)" },
                { "velocity_set", "Exact velocity (1..127)" },
                { "velocity_add", "Velocity delta (-127..127, clamped 1..127)" },
                { "velocity_scale", "Velocity multiplier (0.01..10.0, clamped 1..127)" },
                { "shift_beats", "Time offset in beats" },
                { "length_scale", "Duration multiplier (0.01..100.0)" },
                { "articulation", "Target articulation index or name" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, false
        } },
        { "quantize", {
            "Quantize Notes",
            "Snap note starts (and optionally ends) to a rhythmic grid such as '1/4', '1/8', '1/16', '1/8T', or '1/16.'. Example: {tracks: [1], grid: '1/16', strength: 0.8}.",
            {
                { "tracks", "Non-empty list of track ids or names" },
                { "from_bar", "Start bar (1-based, inclusive)" },
                { "to_bar", "End bar (1-based, inclusive)" },
                { "grid", "Grid step: e.g. '1/4', '1/8', '1/16', '1/8T', '1/16.'" },
                { "strength", "Snap strength (0.0..1.0, default 1.0)" },
                { "ends", "Also snap note end positions (default false)" },
                { "swing", "Delay odd grid steps by this fraction (0.0..0.5, default 0)" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, true
        } },
        { "humanize", {
            "Humanize Notes",
            "Apply deterministic pseudo-random timing (beats) and velocity jitter. Same seed always yields identical results.",
            {
                { "tracks", "Non-empty list of track ids or names" },
                { "from_bar", "Start bar (1-based, inclusive)" },
                { "to_bar", "End bar (1-based, inclusive)" },
                { "timing_beats", "Max timing offset in beats (0.0..1.0, default 0.02)" },
                { "velocity", "Max velocity offset (0..64, default 6)" },
                { "seed", "RNG seed (>= 0, default 1)" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, false, true
        } },
        { "copy_notes", {
            "Copy Notes",
            "Copy notes from [from_bar, to_bar] on from_track to at_bar on to_track, with optional semitone transpose and mode ('add' or 'replace').",
            {
                { "from_track", "Source track id or name" },
                { "from_bar", "Source start bar (1-based, inclusive)" },
                { "to_bar", "Source end bar (1-based, inclusive)" },
                { "to_track", "Destination track id or name" },
                { "at_bar", "Destination start bar (1-based)" },
                { "transpose", "Optional semitone transpose (-127..127)" },
                { "mode", "'add' to append or 'replace' target span" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, true, false
        } },
        { "batch", {
            "Batch Edit",
            "Run multiple editing steps (plus get_notes/analyze) atomically; all succeed as a single undo step, or all roll back on error. Set dry_run=true to preview affected tracks without committing.",
            {
                { "steps", "Ordered array of {op, args} steps" },
                { "dry_run", "Preview without committing changes (default false)" },
                { "label", "Undo step label" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, true, false
        } },
        { "undo", {
            "Undo",
            "Undo the previous step. In draft mode, undoes the last draft step; in direct mode, agents may only undo their own last edit.",
            {}, false, false
        } },
        { "redo", {
            "Redo",
            "Redo the next undone step on the main document (not supported for drafts; agents may only redo their own edits).",
            {}, false, false
        } },
        { "checkpoint", {
            "Create Checkpoint",
            "Attach a name to the current history state so you can restore it later with restore_checkpoint.",
            {
                { "name", "Checkpoint name" }
            }, false, true
        } },
        { "restore_checkpoint", {
            "Restore Checkpoint",
            "Restore the document to a named checkpoint as a new undoable step.",
            {
                { "name", "Checkpoint name" },
                { "base_revision", "Expected revision for optimistic concurrency" }
            }, true, false
        } },
        { "new_project", {
            "New Project",
            "Replace the current document with an empty project (refused for agents if there are unsaved changes).",
            {}, true, false
        } },
        { "open_project", {
            "Open Project",
            "Load a .barline project file (refused for agents if there are unsaved changes).",
            {
                { "path", "Path to the .barline project file" }
            }, true, false
        } },
        { "save_project", {
            "Save Project",
            "Save the main project as a .barline JSON file. Omit path to save to the current file; set overwrite=true to replace an existing different file.",
            {
                { "path", "Destination path, e.g. 'D:/music/song.barline' (optional if already associated)" },
                { "overwrite", "Overwrite if destination file already exists (default false)" }
            }, true, true
        } },
        { "import_midi", {
            "Import MIDI",
            "Import a MIDI file: mode='new' replaces the project (refused if dirty for agents), mode='append' scales ticks to the current PPQ and appends tracks.",
            {
                { "path", "Path to the .mid file" },
                { "mode", "'new' to replace project, or 'append' to add tracks" },
                { "base_revision", "Expected revision for optimistic concurrency (append mode)" }
            }, true, false
        } },
        { "export_midi", {
            "Export MIDI",
            "Export the current project as a Standard MIDI File (Format 1).",
            {
                { "path", "Destination path, e.g. 'D:/music/song.mid'" },
                { "overwrite", "Overwrite if destination exists (default false)" }
            }, true, true
        } },
        { "export_audio", {
            "Export Audio",
            "Render the full song or a bar range to audio (wav 24-bit default, wav32, flac, mp3 320 kbps), optionally with per-track stems and peak normalization (dBTP).",
            {
                { "path", "Destination path, e.g. 'D:/music/song.wav'" },
                { "format", "Format: wav (default), wav32, flac, or mp3" },
                { "sample_rate", "Sample rate in Hz: 44100, 48000 (default), or 96000" },
                { "from_bar", "Start bar (1-based, default 1)" },
                { "to_bar", "End bar (1-based, inclusive, default song end)" },
                { "tracks", "Optional list of track ids/names (ignores mute/solo)" },
                { "stems", "Also write one file per track with '_<track>' suffix" },
                { "normalize_db", "Normalize true peak to dBTP (-24..0, e.g. -1)" },
                { "overwrite", "Overwrite if destination exists (default false)" }
            }, true, true
        } },
        { "export_score", {
            "Export Score",
            "Typeset the project as staff notation or jianpu (numbered notation) and export to pdf (default), svg, or musicxml (staff only).",
            {
                { "path", "Destination path, e.g. 'D:/music/song.pdf'" },
                { "notation", "staff (default) or jianpu" },
                { "format", "pdf (default), svg, or musicxml (staff only)" },
                { "tracks", "Optional list of track ids/names to include" },
                { "parts", "Also export individual part scores" },
                { "from_bar", "Start bar (1-based, default 1)" },
                { "to_bar", "End bar (1-based, inclusive, default song end)" },
                { "chord_symbols", "Annotate chord symbols on the score" },
                { "fixed_do", "Use fixed-do for jianpu (1 = C)" },
                { "overwrite", "Overwrite if destination exists (default false)" }
            }, true, true
        } },
        { "transport", {
            "Control Playback",
            "Play, stop, toggle, or seek playback in the running Barline window. Produces audible sound; do not call play unless the user asks to listen.",
            {
                { "action", "Playback action: play, stop, toggle, or seek" },
                { "bar", "1-based bar position (e.g. 17 or 17.5); required for seek, optional for play" }
            }, false, false
        } },
        { "suggest_sound_download", {
            "Suggest Sound Download",
            "Suggest downloading a free sound pack when no suitable sound is installed. Agents cannot start downloads; the user decides.",
            {
                { "query", "Instrument name, e.g. 'harp' or '竖琴'" },
                { "reason", "One-sentence explanation shown to the user" }
            }, false, false
        } }
    };
    return kDocs;
}

void applyEnglishPropDescriptions (Json& schema, const ToolText& doc)
{
    if (! schema.is_object() || ! schema.contains ("properties") || ! schema["properties"].is_object())
        return;
    for (auto& [key, val] : schema["properties"].items())
    {
        if (val.is_object())
        {
            if (auto it = doc.props.find (key); it != doc.props.end())
                val["description"] = it->second;
        }
    }
    if (schema.contains ("properties") && schema["properties"].contains ("steps")
        && schema["properties"]["steps"].is_object()
        && schema["properties"]["steps"].contains ("items")
        && schema["properties"]["steps"]["items"].is_object()
        && schema["properties"]["steps"]["items"].contains ("properties"))
    {
        auto& itemProps = schema["properties"]["steps"]["items"]["properties"];
        if (itemProps.contains ("op") && itemProps["op"].is_object())
            itemProps["op"]["description"] = "Command name";
        if (itemProps.contains ("args") && itemProps["args"].is_object())
            itemProps["args"]["description"] = "Command arguments object";
    }
}

Json buildToolsList()
{
    Json tools = Json::array();
    const auto& docs = englishToolDocs();
    for (const auto& op : allOps())
    {
        if (op.userOnly)
            continue;

        Json schema = op.schema;
        std::string title = op.summary;
        std::string desc = op.summary + "\n" + op.description;
        bool destructive = ! op.readOnly;
        bool idempotent = op.readOnly;

        if (auto it = docs.find (op.name); it != docs.end())
        {
            title = it->second.title;
            desc = it->second.description;
            destructive = it->second.destructive;
            idempotent = it->second.idempotent;
            applyEnglishPropDescriptions (schema, it->second);
        }

        tools.push_back ({
            { "name", op.name },
            { "description", std::move (desc) },
            { "inputSchema", std::move (schema) },
            { "annotations", {
                { "title", std::move (title) },
                { "readOnlyHint", op.readOnly },
                { "destructiveHint", destructive },
                { "idempotentHint", idempotent },
                { "openWorldHint", false }
            } }
        });
    }
    return { { "tools", std::move (tools) } };
}

std::string negotiateVersion (const std::string& requested)
{
    for (const auto v : kSupportedVersions)
        if (requested == v)
            return requested;
    return std::string (kNewestVersion);
}

bool isValidId (const Json& id)
{
    return id.is_string() || id.is_number_integer() || id.is_number_unsigned() || id.is_number_float() || id.is_null();
}

Json jsonRpcResult (const Json& id, Json result)
{
    return {
        { "jsonrpc", "2.0" },
        { "id", id },
        { "result", std::move (result) }
    };
}

Json jsonRpcError (const Json& id, int code, const std::string& message)
{
    return {
        { "jsonrpc", "2.0" },
        { "id", id },
        { "error", {
            { "code", code },
            { "message", message }
        } }
    };
}

void extractImages (Json& textObj, Json& content)
{
    auto emitImage = [&content] (const Json& dataVal, const std::string& mime)
    {
        if (dataVal.is_string() && ! dataVal.get_ref<const std::string&>().empty())
        {
            content.push_back ({
                { "type", "image" },
                { "data", dataVal },
                { "mimeType", mime }
            });
        }
    };

    const std::string defaultMime = textObj.contains ("mime_type") && textObj["mime_type"].is_string()
        ? textObj["mime_type"].get<std::string>()
        : (textObj.contains ("mimeType") && textObj["mimeType"].is_string()
            ? textObj["mimeType"].get<std::string>()
            : std::string ("image/png"));

    for (const char* key : { "png_base64", "image_base64", "image", "png", "data" })
    {
        if (auto it = textObj.find (key); it != textObj.end() && it->is_string())
        {
            emitImage (*it, defaultMime);
            textObj.erase (it);
        }
    }

    if (auto it = textObj.find ("images"); it != textObj.end() && it->is_array())
    {
        for (const auto& item : *it)
        {
            if (item.is_object())
            {
                const std::string mime = item.value ("mimeType", item.value ("mime_type", defaultMime));
                if (item.contains ("data"))
                    emitImage (item["data"], mime);
                else if (item.contains ("png_base64"))
                    emitImage (item["png_base64"], mime);
                else if (item.contains ("base64"))
                    emitImage (item["base64"], mime);
            }
        }
        textObj.erase (it);
    }
}

Json formatToolCallResult (const std::string& toolName, const Json& res, bool includeStructured)
{
    if (! res.value ("ok", false))
    {
        return {
            { "isError", true },
            { "content", Json::array ({ {
                { "type", "text" },
                { "text", res.value ("error", std::string ("操作失败")) }
            } }) }
        };
    }

    Json content = Json::array();
    if (toolName == "get_notes")
    {
        content.push_back ({
            { "type", "text" },
            { "text", res.value ("text", std::string {}) }
        });
    }
    else if (toolName == "screenshot" || toolName == "render_preview")
    {
        Json meta = res;
        extractImages (meta, content);
        if (! meta.empty() || content.empty())
        {
            content.push_back ({
                { "type", "text" },
                { "text", meta.dump (-1, ' ', false, Json::error_handler_t::replace) }
            });
        }
    }
    else
    {
        content.push_back ({
            { "type", "text" },
            { "text", res.dump (-1, ' ', false, Json::error_handler_t::replace) }
        });
    }

    Json out {
        { "isError", false },
        { "content", std::move (content) }
    };
    if (includeStructured)
        out["structuredContent"] = res;
    return out;
}

} // namespace

int runMcpServer (std::istream& in, std::ostream& out, const McpOptions& options)
{
    std::mutex outMu;
    std::atomic<bool> outBroken { false };
    auto writeMsg = [&] (const Json& msg)
    {
        const std::string line = msg.dump (-1, ' ', false, Json::error_handler_t::replace);
        std::lock_guard<std::mutex> lk (outMu);
        if (! out)
        {
            outBroken.store (true);
            return;
        }
        out.write (line.data(), static_cast<std::streamsize> (line.size()));
        out.put ('\n');
        out.flush();
        if (! out)
            outBroken.store (true);
    };

    struct QueuedRequest
    {
        Json id;
        std::string method;
        Json params;
    };

    std::mutex queueMu;
    std::condition_variable queueCv;
    std::deque<QueuedRequest> queue;
    std::unordered_set<std::string> cancelledIds;
    bool eof = false;

    std::string negotiatedVersion = std::string (kNewestVersion);
    std::string clientName = "mcp";
    std::unique_ptr<Backend> backend;

    auto ensureConnected = [&]() -> Backend*
    {
        if (! backend && options.connect)
            backend = options.connect (clientName);
        return backend.get();
    };

    auto invokeBackend = [&] (const std::string& op, const Json& args) -> Json
    {
        Backend* b = ensureConnected();
        if (! b)
            return { { "ok", false }, { "error", "无法连接到 Barline 后端" }, { "code", "unreachable" } };
        Json res = b->call (op, args);
        if (! res.value ("ok", false) && res.value ("code", "") == "unreachable")
        {
            // Force a fresh connect() on the next call (e.g. if the app starts or restarts later).
            backend.reset();
        }
        return res;
    };

    auto handleRequest = [&] (const QueuedRequest& req) -> Json
    {
        const std::string& method = req.method;
        const Json& params = req.params;

        if (method == "initialize")
        {
            if (params.is_object())
            {
                if (auto vit = params.find ("protocolVersion"); vit != params.end() && vit->is_string())
                    negotiatedVersion = negotiateVersion (vit->get<std::string>());
                if (auto cit = params.find ("clientInfo"); cit != params.end() && cit->is_object())
                {
                    if (auto nit = cit->find ("name"); nit != cit->end() && nit->is_string() && ! nit->get<std::string>().empty())
                        clientName = nit->get<std::string>();
                }
            }

            return jsonRpcResult (req.id, {
                { "protocolVersion", negotiatedVersion },
                { "capabilities", {
                    { "tools", { { "listChanged", false } } },
                    { "resources", { { "subscribe", false }, { "listChanged", false } } }
                } },
                { "serverInfo", {
                    { "name", kServerName },
                    { "version", kServerVersion }
                } },
                { "instructions", std::string (kInstructions) }
            });
        }

        if (method == "tools/list")
            return jsonRpcResult (req.id, buildToolsList());

        if (method == "tools/call")
        {
            if (! params.is_object() || ! params.contains ("name") || ! params["name"].is_string())
                return jsonRpcError (req.id, -32602, "Invalid params: missing tool name");

            const std::string name = params["name"].get<std::string>();
            Json args = Json::object();
            if (auto ait = params.find ("arguments"); ait != params.end() && ! ait->is_null())
            {
                if (! ait->is_object())
                    return jsonRpcError (req.id, -32602, "Invalid params: arguments must be an object");
                args = *ait;
            }

            const OpSpec* spec = findOp (name);
            if (spec && spec->userOnly)
            {
                const Json errRes { { "ok", false }, { "error", "命令 " + name + " 仅限用户调用，Agent 无权执行" } };
                return jsonRpcResult (req.id, formatToolCallResult (name, errRes, false));
            }
            if (! spec)
            {
                const Json errRes { { "ok", false }, { "error", "未知命令：" + name } };
                return jsonRpcResult (req.id, formatToolCallResult (name, errRes, false));
            }

            const Json res = invokeBackend (name, args);
            const bool includeStructured = negotiatedVersion >= "2025-06-18";
            return jsonRpcResult (req.id, formatToolCallResult (name, res, includeStructured));
        }

        if (method == "resources/list")
        {
            return jsonRpcResult (req.id, {
                { "resources", Json::array ({
                    {
                        { "uri", "barline://guide" },
                        { "name", "Barline Agent Guide" },
                        { "description", "Guide for reading, editing, and arranging Barline projects (Chinese)" },
                        { "mimeType", "text/markdown" }
                    },
                    {
                        { "uri", "barline://project/overview" },
                        { "name", "Project Overview" },
                        { "description", "Overview JSON of the currently open project" },
                        { "mimeType", "application/json" }
                    }
                }) }
            });
        }

        if (method == "resources/templates/list")
            return jsonRpcResult (req.id, { { "resourceTemplates", Json::array() } });

        if (method == "resources/read")
        {
            if (! params.is_object() || ! params.contains ("uri") || ! params["uri"].is_string())
                return jsonRpcError (req.id, -32602, "Invalid params: missing uri");

            const std::string uri = params["uri"].get<std::string>();
            if (uri == "barline://guide")
            {
                try
                {
                    if (options.guide.empty())
                        return jsonRpcError (req.id, -32002, "Guide file path is not configured");
                    const std::string text = agent::readTextFileUtf8 (options.guide);
                    return jsonRpcResult (req.id, {
                        { "contents", Json::array ({ {
                            { "uri", uri },
                            { "mimeType", "text/markdown" },
                            { "text", text }
                        } }) }
                    });
                }
                catch (const std::exception& e)
                {
                    return jsonRpcError (req.id, -32002, e.what());
                }
            }

            if (uri == "barline://project/overview")
            {
                const Json res = invokeBackend ("get_overview", Json::object());
                if (! res.value ("ok", false))
                    return jsonRpcError (req.id, -32002, res.value ("error", std::string ("无法获取工程总览")));
                return jsonRpcResult (req.id, {
                    { "contents", Json::array ({ {
                        { "uri", uri },
                        { "mimeType", "application/json" },
                        { "text", res.dump (-1, ' ', false, Json::error_handler_t::replace) }
                    } }) }
                });
            }

            return jsonRpcError (req.id, -32002, "Resource not found: " + uri);
        }

        return jsonRpcError (req.id, -32601, "Method not found: " + method);
    };

    std::thread worker ([&]
    {
        for (;;)
        {
            QueuedRequest req;
            std::string cancelKey;
            {
                std::unique_lock<std::mutex> lk (queueMu);
                queueCv.wait (lk, [&] { return ! queue.empty() || eof || outBroken.load(); });
                if (outBroken.load() || (queue.empty() && eof))
                    break;
                req = std::move (queue.front());
                queue.pop_front();
                cancelKey = req.id.dump();
                if (cancelledIds.erase (cancelKey) > 0)
                    continue; // cancelled before execution began
            }

            Json response = handleRequest (req);

            bool wasCancelled = false;
            {
                std::lock_guard<std::mutex> lk (queueMu);
                if (cancelledIds.erase (cancelKey) > 0)
                    wasCancelled = true;
            }
            if (! wasCancelled)
                writeMsg (response);
        }
    });

    std::string line;
    while (! outBroken.load() && std::getline (in, line))
    {
        if (! line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.find_first_not_of (" \t\r\n") == std::string::npos)
            continue;

        if (! agent::checkJsonDepth (line, agent::kMaxJsonDepth))
        {
            writeMsg (jsonRpcError (nullptr, -32600, "Invalid Request: JSON nesting depth exceeds 64"));
            continue;
        }

        Json msg;
        try
        {
            msg = Json::parse (line);
        }
        catch (const Json::exception&)
        {
            writeMsg (jsonRpcError (nullptr, -32700, "Parse error"));
            continue;
        }

        // Batch arrays and non-objects are rejected.
        if (! msg.is_object())
        {
            writeMsg (jsonRpcError (nullptr, -32600, "Invalid Request"));
            continue;
        }

        const bool hasId = msg.contains ("id");
        const Json id = hasId ? msg["id"] : Json (nullptr);
        if (hasId && ! isValidId (id))
        {
            writeMsg (jsonRpcError (nullptr, -32600, "Invalid Request: invalid id"));
            continue;
        }

        if (! msg.contains ("jsonrpc") || ! msg["jsonrpc"].is_string() || msg["jsonrpc"].get<std::string>() != "2.0"
            || ! msg.contains ("method") || ! msg["method"].is_string())
        {
            if (hasId)
                writeMsg (jsonRpcError (id, -32600, "Invalid Request"));
            else
                writeMsg (jsonRpcError (nullptr, -32600, "Invalid Request"));
            continue;
        }

        const std::string method = msg["method"].get<std::string>();
        const Json params = msg.contains ("params") ? msg["params"] : Json::object();

        // Notifications never receive a response.
        if (! hasId)
        {
            if (method == "notifications/cancelled" && params.is_object() && params.contains ("requestId")
                && isValidId (params["requestId"]))
            {
                std::lock_guard<std::mutex> lk (queueMu);
                cancelledIds.insert (params["requestId"].dump());
            }
            continue;
        }

        if (params.is_null() || (! params.is_object() && ! params.is_array() && msg.contains ("params")))
        {
            writeMsg (jsonRpcError (id, -32602, "Invalid params"));
            continue;
        }

        // Answer ping immediately on the reader thread even while a tool call blocks the worker.
        if (method == "ping")
        {
            writeMsg (jsonRpcResult (id, Json::object()));
            continue;
        }

        {
            std::lock_guard<std::mutex> lk (queueMu);
            queue.push_back ({ id, method, params });
        }
        queueCv.notify_one();
    }

    {
        std::lock_guard<std::mutex> lk (queueMu);
        eof = true;
    }
    queueCv.notify_all();
    worker.join();
    return 0;
}

} // namespace bl
