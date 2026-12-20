#pragma once
#include "cli/settings.hpp"

namespace fh::cli {
Json performance(const fs::path& session);
std::string format_performance(const Json& report);
Json benchmark(const Args& a);
Json regressions(const Json& baseline, const Json& measured);
std::string format_benchmark(const Json& report);
} // namespace fh::cli
