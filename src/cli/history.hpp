#pragma once
#include "cli/settings.hpp"

namespace fh::cli {
// Stored separately from the editable provider transcript. Never replay these
// records as instructions or commands; the session store owns continuation.
Json history(const fs::path& dir);
void import_history(const fs::path& dir);
void record_exchange(const Config& cfg, const std::string& task, const Result& result, int64_t turn);
std::string excerpt(std::string text, size_t limit);
void restart_host(const Args& a, const fs::path& cwd, std::string target, const std::string& session);
} // namespace fh::cli
