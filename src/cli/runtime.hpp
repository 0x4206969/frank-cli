#pragma once
#include "cli/settings.hpp"

namespace fh::cli {
// No authentication, session creation or network access for inspection.
std::string with_project_context(const fs::path& home, const fs::path& cwd, std::string task, bool trust);
Options preview_runtime(const Args& args, const fs::path& cwd);
std::string describe_runtime(const Options& opts, const Args& args, const fs::path& cwd);
fs::path migrate_prompt(Options& opts, bool active);
} // namespace fh::cli
