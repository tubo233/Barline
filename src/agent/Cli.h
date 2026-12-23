// The barline-cli program.
#pragma once

#include "Backend.h"

#include <iosfwd>
#include <vector>

namespace bl
{

// barline-cli                                   short help
// barline-cli ops [--json]                      all commands (or their JSON schemas)
// barline-cli help <op>                         one command in detail
// barline-cli <op> [--key value]... [--args JSON | --args @file | --args -] [--file song.barline] [--pretty | --text]
// barline-cli mcp [--file song.barline]         MCP server on stdio
// barline-cli status                            whether the program runs and what it has open
//
// --key-name maps to key_name; values are converted according to the op's schema (numbers, booleans, arrays as
// "a,b,c" or JSON, objects as JSON; "--text @notes.txt" reads a file). Works for user-only ops as well: whoever runs the
// command line without --client is the user; with --client NAME (or $BARLINE_CLIENT) changes count as that agent's.
// Output: JSON on stdout; errors as text on stderr. Exit codes: 0 ok, 1 op failed, 2 wrong usage, 3 program not reachable.
int runCli (const std::vector<std::string>& args, std::istream& in, std::ostream& out, std::ostream& err, OpServices& services,
            const std::filesystem::path& guide);

} // namespace bl
