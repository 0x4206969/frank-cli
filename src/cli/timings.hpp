#pragma once
#include "fh.hpp"

namespace fh::cli {
std::string timing_line(const Json& event);
void read_timeline(const fs::path& session, bool latest, const Sink& show);
} // namespace fh::cli
