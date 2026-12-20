#pragma once
#include "core/workspace.hpp"
#include "cli/terminal.hpp"

namespace fh::cli {
struct FileDiff {
    size_t added = 0, removed = 0;
    std::vector<std::string> lines;
    std::string note;
};
FileDiff line_diff(std::string_view a, std::string_view b);
std::string workspace_history(const Workspace& ws, std::vector<std::string> args, bool json, const std::string& current);
void workspace_command(Workspace& workspace, const std::string& cmd, const std::string& arg,
                       const TerminalReply::Paint& print, const std::function<std::string()>& input);
} // namespace fh::cli
