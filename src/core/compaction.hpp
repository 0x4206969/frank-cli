#pragma once
#include "fh.hpp"
#include <optional>

namespace fh::compaction {
// Index ranges in the source transcript, not rewritten copies. History is
// [start, history_end), the split task [history_end, cut), the rest is kept.
struct Plan {
    size_t start, history_end, cut;
    std::string previous;
};
extern const std::string_view system_prompt, prefix, suffix;
size_t estimate(const Json& value);
std::optional<Plan> prepare(const Json& items, size_t keep_tokens = 20'000);
std::string prompt(const Json& items, std::string_view api, std::string_view previous, bool split);
bool overflow(unsigned status, std::string_view code, std::string_view lower_body);
} // namespace fh::compaction
