#pragma once
#include "fh.hpp"

namespace fh {
std::string digest(std::string_view bytes);
std::string unique_id();
int64_t unix_ms();
void private_home(const fs::path& home);
void ensure_dir(const fs::path& dir);
void append_log(const fs::path& path, const Json& event);
fs::path local_path(const fs::path& path);
fs::path extended_local_path(const fs::path& path);
} // namespace fh
