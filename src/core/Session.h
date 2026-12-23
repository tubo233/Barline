// The live document: current snapshot, history, drafts. Single-threaded: every call happens on the owner thread
// (the message thread in the app, the main thread in the command-line tool). Snapshots may be read from any thread.
#pragma once

#include "ProjectEditor.h"

#include <functional>
#include <string>

namespace bl
{

// Who made a change.
struct Actor
{
    enum class Kind : std::uint8_t { User, Agent };
    Kind kind = Kind::User;
    std::string name; // e.g. "claude-code"; empty for the user

    static Actor user() { return {}; }
    static Actor agent (std::string n) { return { Kind::Agent, std::move (n) }; }
};

struct HistoryEntry
{
    std::uint64_t revision = 0; // revision reached by this step
    std::string label; // short, in the user's language: "移调 +2：钢琴"
    Actor actor;
    std::int64_t unixTime = 0;
    std::vector<Id> tracks; // tracks added, removed or changed by this step
    ProjectPtr after;
    std::string checkpoint; // non-empty if the user or an agent named this state
};

enum class AgentMode : std::uint8_t { Direct, Draft };

struct TrackConflict
{
    Id track = 0;
    std::string name;
    std::string reason;
};

struct Change
{
    enum class What : std::uint8_t { Document, Drafts, Settings, Replaced }; // Replaced = new/open/import: reset views
    What what = What::Document;
    std::uint64_t revision = 0;
    Actor actor;
    std::vector<Id> tracks;
};

class Session
{
public:
    Session();

    // ---- main document
    ProjectPtr project() const { return head_; }
    std::uint64_t revision() const { return revision_; } // grows by 1 with every change of the main document, including undo
    bool dirty() const; // differs from the last saved state
    void markSaved();
    void markUnsaved() { saved_ = nullptr; } // for a recovered document, which exists in no file of the user's

    void replace (ProjectPtr, std::string label); // new document; clears history and draft

    using EditFn = std::function<void (ProjectEditor&)>;

    struct EditResult
    {
        std::uint64_t revision = 0; // main revision, or draft revision when the edit went to the draft
        bool changed = false;
        bool toDraft = false;
        std::vector<Id> tracks;
    };

    // Runs fn and commits the result as one undo step. If fn throws, nothing changes and the exception propagates.
    // Agent edits go to the draft when agentMode() == Draft (the draft is opened on the first edit).
    // baseRevision, if given, must equal revisionFor (actor), otherwise EditError("...changed since...") is thrown.
    // mergeKey: consecutive user edits with the same non-empty key (a mouse drag, a fader move) collapse into one step.
    EditResult edit (const std::string& label, const Actor&, const EditFn& fn,
                     std::optional<std::uint64_t> baseRevision = {}, const std::string& mergeKey = {});

    // Like edit but discards the result: returns the snapshot fn would have produced.
    ProjectPtr preview (const Actor&, const EditFn& fn) const;

    bool canUndo() const;
    bool canRedo() const;
    bool undo();
    bool redo();
    const std::vector<HistoryEntry>& history() const { return history_; } // [0] = initial state
    std::size_t historyIndex() const { return index_; } // current position in history()
    void checkpoint (const std::string& name); // names the current state
    bool restore (std::size_t historyIndex, const Actor& = Actor::user()); // jumps to any past state as a NEW undoable step

    // ---- agent draft: a private branch that the user compares with the main document, then accepts or discards
    AgentMode agentMode() const { return mode_; }
    void setAgentMode (AgentMode);

    bool hasDraft() const { return draft_.has_value(); }
    ProjectPtr draftProject() const; // nullptr without a draft
    std::uint64_t draftRevision() const;
    std::vector<std::string> draftSteps() const; // labels of the edits in the draft
    std::vector<Id> draftTracks() const; // tracks that differ from the draft's base

    // What an actor reads and edits: the draft for agents in Draft mode when one exists, otherwise the main document.
    ProjectPtr projectFor (const Actor&) const;
    std::uint64_t revisionFor (const Actor&) const;

    // Three-way merge by track against the draft's base. A track changed on both sides is a conflict unless both sides
    // are identical; song-level data (tempo, markers, ...) is treated as one more unit with track id 0.
    std::vector<TrackConflict> draftConflicts() const;
    // Applies the draft to the main document as one undo step and closes it. With conflicts it throws EditError unless
    // every conflicting unit is listed in takeDraft or takeMain. Only called from the user interface.
    void acceptDraft (const std::vector<Id>& takeDraft = {}, const std::vector<Id>& takeMain = {});
    void discardDraft();
    bool undoDraft(); // removes the last step of the draft

    // ---- notifications, called synchronously after the state has changed
    using Listener = std::function<void (const Change&)>;
    int addListener (Listener);
    void removeListener (int token);

private:
    struct Draft { ProjectPtr base; std::vector<HistoryEntry> steps; std::uint64_t revision; std::string by; };
    void commit (ProjectPtr next, const std::string& label, const Actor&, const std::string& mergeKey);
    void notify (const Change&);

    ProjectPtr head_;
    ProjectPtr saved_;
    std::uint64_t revision_ = 1;
    std::vector<HistoryEntry> history_;
    std::size_t index_ = 0;
    std::string lastMergeKey_;
    AgentMode mode_ = AgentMode::Direct;
    std::optional<Draft> draft_;
    std::vector<std::pair<int, Listener>> listeners_;
    int nextToken_ = 1;
};

// Tracks added, removed or changed between two snapshots (pointer comparison first, then content).
std::vector<Id> changedTracks (const Project& before, const Project& after);

} // namespace bl
