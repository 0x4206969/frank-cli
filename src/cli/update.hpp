#pragma once
#include "fh.hpp"

namespace fh::cli {
fs::path running_exe();
fs::path source_root();
fs::path active_build(const fs::path& root, bool& handshake);
void run_update(const fs::path& root, std::string_view action);
void acknowledge_restart(const std::string& id);
}
