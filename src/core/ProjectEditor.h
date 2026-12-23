// Mutable view used while building the next snapshot. Copies a track only when it is actually modified.
#pragma once

#include "Model.h"

#include <map>
#include <stdexcept>

namespace bl
{

// Thrown by editor functions and ops for invalid input. The message is shown to users and agents: say what is wrong,
// with the offending value, and what would be accepted.
struct EditError : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

class ProjectEditor
{
public:
    explicit ProjectEditor (ProjectPtr base);

    const Project& view() const { return *work_; } // reflects edits made so far
    Project& meta() { return *work_; } // for title, tempos, markers, ... ; do not touch `tracks` through this

    Track& track (Id); // copy-on-write access; throws EditError if missing
    Track& addTrack (std::string name, int index = -1); // new id, one empty articulation; -1 = append
    void removeTrack (Id);
    void moveTrack (Id, int newIndex);
    Id newId() { return work_->nextId++; }

    // Adds a note with a fresh id (note.id is ignored) and returns it. Validates ranges.
    Id addNote (Id trackId, Note);

    // Sorts and validates everything that was touched and returns the finished snapshot. Tracks whose content ended up
    // identical keep their old pointer; if nothing changed at all, returns the base pointer.
    ProjectPtr finish();

private:
    ProjectPtr base_;
    std::shared_ptr<Project> work_;
    std::map<Id, std::shared_ptr<Track>> open_;
};

} // namespace bl
