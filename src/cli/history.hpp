#pragma once
#include "cli/settings.hpp"

namespace fh::cli {
// Stored separately from the editable provider transcript. Never replay these
// records as instructions or commands; the session store owns continuation.
Json history(const fs::path& dir);
Json search_history(const fs::path& home, const fs::path& cwd, const std::string& query);
SessionInfo branch_session(const SessionInfo& parent, const fs::path& cwd, ISessionStore* active);
void import_history(const fs::path& dir);
void record_exchange(const Config& cfg, const std::string& task, const Result& result, int64_t turn, const Json& evidence = nullptr);
std::string excerpt(std::string text, size_t limit);
void restart_host(const Args& a, const fs::path& cwd, std::string target, const std::string& session, bool handshake = false);
} // namespace fh::cli
