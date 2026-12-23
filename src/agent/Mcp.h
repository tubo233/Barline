// Model Context Protocol server over stdio (newline-delimited JSON-RPC 2.0). Tools are the ops of core/Ops.h.
#pragma once

#include "Backend.h"

#include <iosfwd>

namespace bl
{

// * Protocol versions 2024-11-05, 2025-03-26, 2025-06-18 and 2025-11-25: answers with the client's version if supported,
//   otherwise with the newest.
// * tools/list: every op that is not userOnly; description = summary + description; annotations readOnlyHint,
//   destructiveHint, idempotentHint, openWorldHint=false, title.
// * tools/call: result as text content (compact JSON; get_notes returns its text block unescaped) and, from 2025-06-18 on,
//   structuredContent; ok=false becomes isError=true with the message, not a protocol error.
//   screenshot and render_preview: images are returned as image content, audio as a file path plus the measurements.
// * resources: barline://guide (docs/AGENT.md), barline://project/overview. prompts: none.
// * initialize returns `instructions`: a short introduction for agents (workflow, note text format, revisions, drafts).
// * The client's name (clientInfo.name) becomes the actor name in the history.
// * Requests are answered in order, except ping and cancellation while a tool call is running.
// * Nothing but protocol messages is ever written to stdout. Ends when stdin closes.
struct McpOptions
{
    std::function<std::unique_ptr<Backend> (const std::string& client)> connect; // called at the first tool call, and again after a failure
    std::filesystem::path guide; // docs/AGENT.md
};
int runMcpServer (std::istream& in, std::ostream& out, const McpOptions&);

} // namespace bl
