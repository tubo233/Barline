// Verovio wrapper: MusicXML -> pages, and reading the engraved music back for verification.
#pragma once

#include "ScoreRender.h"

#include <functional>
#include <map>

namespace bl
{

using XmlNoteIds = std::map<std::string, std::vector<Id>>; // id attribute of a MusicXML <note> -> project note ids

// Optional caller-drawn header/footer chrome. When enabled, Verovio's own header/footer are turned off and the
// reserved margins keep engraved systems clear of the title block, running header and page number.
struct EngraveChrome
{
    bool enabled = false;
    double firstPageTopMm = 0.0;
    double otherPageTopMm = 0.0;
    double footerMm = 0.0;
    std::function<void (int page, int pageCount, Canvas&)> draw; // called inside beginPage/endPage
};

// Lays out the whole document. Throws EditError with Verovio's log if the data cannot be loaded.
// Verovio is not thread-safe across the process (global state), so all calls into it are serialised here.
std::unique_ptr<ScorePages> engraveMusicXml (const std::string& xml, const PageSetup&, const XmlNoteIds& = {},
                                             const EngraveChrome& = {});

struct EngravedNote
{
    std::string id;
    double onset = 0.0; // quarter notes from the start of the piece
    double duration = 0.0; // quarter notes, ties merged
    int midi = 60; // sounding pitch
};
// What Verovio understood, from its own timemap/MIDI output, sorted by onset then pitch. Used to prove that the printed
// score contains exactly the notes of the project.
std::vector<EngravedNote> readBack (const std::string& xml);

} // namespace bl
