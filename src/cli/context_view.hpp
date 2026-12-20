#pragma once
#include "core/context.hpp"

namespace fh::cli {
std::string format_context(const Json& stats);
Json saved_context_stats(const fs::path& session);
void edit_transcript(const fs::path& session);
} // namespace fh::cli
