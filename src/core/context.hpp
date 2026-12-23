#pragma once
#include "core/agent.hpp"
#include <vector>

namespace fh {
struct TrimPlan {
    Json items;
    size_t trimmed = 0, bytes_saved = 0;
};
// Stats are for compact JSON, not the pretty-printed disk file or a tokenizer.
Json context_stats(const Json& items, const Json& meta);
TrimPlan trim_outputs(const Json& items);
void recall_output(ISessionStore& store, const fs::path& session, std::string_view id, size_t index);
bool paired_calls(const Json& items);
std::string save_context(const fs::path& session, const Json& items, std::string_view reason);
std::vector<std::string> context_history(const fs::path& session);
Json load_context(const fs::path& session, std::string_view id);
Json summary_request(const Options& opts, std::string_view content);
class Timeline;
void compact_context(ISessionStore& store, const Options& opts, IProvider& provider, std::stop_token stop,
                     Timeline& timeline, bool overflow = false);
// Apply a specific provider rejection to a copy; archive the original for rollback.
bool repair_context(ISessionStore& store, std::string_view rejection);
void compact_context(ISessionStore& store, const Options& opts, IProvider& provider, std::stop_token stop,
                     const Sink& emit = {});
} // namespace fh
