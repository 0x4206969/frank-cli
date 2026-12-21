#include "cli/runtime.hpp"
#include "core/prompt.hpp"
#include "win32/files.hpp"
#include <format>

namespace fh::cli {
namespace {
std::vector<fs::path> instruction_files(const fs::path& home, const fs::path& cwd, bool trust) {
    std::vector<fs::path> files;
    if (fs::is_regular_file(home / "AGENTS.md")) files.push_back(home / "AGENTS.md");
    if (!trust) return files;
    // Include ancestors only within the nearest Git repository (including worktrees).
    std::vector<fs::path> dirs;
    for (auto dir = cwd;; dir = dir.parent_path()) {
        dirs.push_back(dir);
        if (fs::exists(dir / ".git")) break;
        if (dir == dir.root_path()) { dirs.resize(1); break; }
    }
    for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) {
        for (auto name : {"AGENTS.md", "CLAUDE.md"}) {
            auto file = *it / name;
            if (!fs::is_regular_file(file) || fs::is_symlink(file)) continue;
            if (file != home / "AGENTS.md") files.push_back(file);
            break;
        }
    }
    return files;
}
} // namespace

std::string with_project_context(const fs::path& home, const fs::path& cwd, std::string task, bool trust) {
    std::string context = "Working directory: " + utf8(cwd) + "\n";
    size_t remaining = 160000;
    for (auto& path : instruction_files(home,cwd,trust)) {
        if (fs::file_size(path) > remaining) throw std::runtime_error("Combined instructions exceed 160 KB.");
        auto contents = read_file(path);
        if (contents.size() > remaining) throw std::runtime_error("Combined instructions exceed 160 KB.");
        remaining -= contents.size();
        context += "Project instructions from " + utf8(path) + ":\n" + contents + "\n";
    }
    return context + "\n" + task;
}

std::string describe_runtime(const Options& o, const Args& args, const fs::path& cwd) {
    const bool fresh = o.session.empty();
    const bool standard = fresh || o.instructions == freehand_prompt(o.session, o.api);
    const auto source = o.control_window ? "fixed control (read-only)" :
        standard ? "Microsoft FreeHand 200c7d9586 (base)" : "saved (legacy or custom)";
    std::string prefix = "none (follow-up; prior context retained)";
    if (fresh) {
        prefix = "off";
        if (!o.paper && args.project_context) {
            prefix = "working directory";
            for (auto& file : instruction_files(args.home,cwd,trusted(args.home, cwd)))
                prefix += " + " + utf8(file);
        }
    }
    std::string summaries = "manual + overflow recovery";
    if (o.control_window) summaries = "90% control";
    else if (auto limit = o.context.limit())
        summaries += std::format(" + {} above {} tokens (keep ~{})", o.context.enabled ? "automatic" : "fallback",limit,o.context.keep);
    return std::format("Runtime: {} | {} | {}\nSystem prompt: {}\n"
        "Transcript: {} | Tool: Git Bash{}{}\nFirst-message prefix: {}\n"
        "Workspace snapshots: {} | Summaries: {} | Meter: {}\n",
        fresh ? "new session preview" : utf8(o.session.filename()), o.paper ? "paper" : "development", o.api,
        source, o.control_window ? "fixed" : o.paper ? "editable native array" : "editable items object",
        o.paper ? "" : " + description", o.control_window ? " + view_image" : "", prefix,
        !o.paper && !args.no_snapshots ? "before first command" : "off",
        summaries,
        o.control_window ? "host only" : "model-visible");
}

fs::path migrate_prompt(Options& o, bool active) {
    if (o.session.empty() || o.control_window) throw std::invalid_argument("Select a non-control session first.");
    const auto& dir = o.session;
    auto replacement = freehand_prompt(dir, o.api);
    if (o.instructions == replacement) return {};
    // Do not recover a staged turn as a side effect of changing instructions.
    if (!active && fs::exists(dir / ".state/pending.json"))
        throw std::runtime_error("Resume the interrupted turn before migration.");
    auto writer = active ? nullptr : open_session(dir, {}, o.paper ? o.api : "");
    const auto path = dir / "prompt.md";
    if (read_file(path) != o.instructions)
        throw std::runtime_error("Saved prompt changed; reopen the session before migration.");
    auto backup = dir / ".state" / ("prompt-" + unique_id() + ".md");
    atomic_write(backup, o.instructions, true);
    atomic_write(path, replacement);
    o.instructions.swap(replacement);
    return backup;
}
} // namespace fh::cli
