// Reading and writing .barline project files (JSON, UTF-8, one note per compact array so that diffs stay readable).
#pragma once

#include "Model.h"

#include <filesystem>
#include <nlohmann/json.hpp>

namespace bl
{

using Json = nlohmann::json;

inline constexpr int kFormatVersion = 1;

Json projectToJson (const Project&);
// Throws EditError with a readable message for damaged or newer files. Unknown fields are ignored.
ProjectPtr projectFromJson (const Json&);

void saveProject (const Project&, const std::filesystem::path&); // writes to a temporary file first, then renames
ProjectPtr loadProject (const std::filesystem::path&);

} // namespace bl
