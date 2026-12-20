#pragma once
#include "fh.hpp"

namespace fh::cli {
// Read directly from the console, outside the normal line editor and its history.
// Empty Enter, Escape and Ctrl+C cancel the prompt.
std::string read_secret(std::stop_token stop = {});
void save_secret(const fs::path& home, const std::string& key);
std::string load_secret(const fs::path& home);
bool has_secret(const fs::path& home);
void forget_secret(const fs::path& home);

void save_profile(const fs::path& home, const Json& value);
Json load_profile(const fs::path& home);
bool has_profile(const fs::path& home);
void forget_profile(const fs::path& home);
} // namespace fh::cli
