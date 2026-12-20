#pragma once
#include "cli/settings.hpp"

namespace fh::cli {
// No authentication, session creation or network access for inspection.
fs::path project_instruction_file(const fs::path& cwd);
Options preview_runtime(const Args& args, const fs::path& cwd);
std::string describe_runtime(const Options& opts, const Args& args, const fs::path& cwd,
                             std::string_view recall, int64_t trim);
fs::path migrate_prompt(Options& opts, bool active);
} // namespace fh::cli
