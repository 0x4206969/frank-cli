#pragma once
#include "fh.hpp"

namespace fh {
std::string_view prompt_template();
std::string freehand_prompt(const fs::path& session, std::string_view api);
std::string_view fixed_control_prompt();
} // namespace fh
