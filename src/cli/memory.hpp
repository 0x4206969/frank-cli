#pragma once
#include "fh.hpp"

namespace fh::cli {
std::string memory_command(const fs::path& home, const fs::path& cwd, const std::string& command);
std::string recall_memory(const fs::path& home, const fs::path& cwd, const std::string& query,
                          bool include_history, const std::string& exclude_session = {});
Json ranked_history(const fs::path& home, const fs::path& cwd, const std::vector<std::string>& words);
}
