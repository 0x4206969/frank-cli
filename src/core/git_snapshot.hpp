#pragma once
#include "win32/git.hpp"
#include <map>

namespace fh {
using FileTree = std::map<std::string,std::string>;
constexpr size_t snapshot_file_limit = 16 << 20, snapshot_total_limit = 256 << 20, snapshot_count_limit = 50000;

// Paths are relative to the project, even in a subdirectory of a checkout.
// A missing stage means absent; a present stage without a digest is unavailable.
struct GitCapture {
    Json summary = Json::object(), files = Json::object();
};
GitCapture capture_git(const GitReader& reader, const FileTree& working, size_t working_bytes,
                       const std::function<bool(const std::string&)>& eligible,
                       const std::function<std::string(std::string_view)>& store,
                       const std::function<void()>& recheck);
}
