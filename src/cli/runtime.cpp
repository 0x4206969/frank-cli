#include "cli/runtime.hpp"
#include "core/interactive.hpp"
#include "core/prompt.hpp"
#include "win32/files.hpp"
#include <format>

namespace fh::cli {
fs::path project_instruction_file(const fs::path& cwd) {
    for (auto file : {"AGENTS.md", "CLAUDE.md"}) {
        if (fs::is_regular_file(cwd / file)) return cwd / file;
    }
    return {};
}

std::string describe_runtime(const Options& o, const Args& args, const fs::path& cwd,
                             std::string_view recall, int64_t trim) {
    const bool fresh = o.session.empty();
    const bool progress = request_prompt(o).progress;
    const bool standard = fresh || o.instructions == freehand_prompt(o.session, o.api);
    const auto source = o.control_window ? "fixed control (read-only)" :
        standard ? "Microsoft FreeHand 6c7f58f (base)" : "saved (legacy or custom)";
    std::string prefix = "none (follow-up; prior context retained)";
    if (fresh) {
        prefix = "off";
        if (!o.paper && !args.no_project_context) {
            prefix = "working directory";
            if (trusted(args.home, cwd)) {
                auto file = project_instruction_file(cwd);
                if (!file.empty()) prefix += " + " + utf8(file.filename());
            }
        }
    }
    return std::format("Runtime: {} | {} | {}\nSystem prompt: {}\n"
        "Transcript: {} | Tool: Git Bash{}{}\nFirst-message prefix: {}\n"
        "Auto-trim: {} | Memory recall: {} | Workspace snapshots: {}\n"
        "Host progress reminders: {} | Verbosity: {} | Summaries: {} | Meter: {}\n"
        "Host: action timings and terminal rendering | Workers and /improve: explicit only\n",
        fresh ? "new session preview" : utf8(o.session.filename()), o.paper ? "paper" : "development", o.api,
        source, o.control_window ? "fixed" : o.paper ? "editable native array" : "editable items object",
        o.paper ? "" : " + description", o.control_window ? " + view_image" : "", prefix,
        !o.paper && trim > 0 ? std::to_string(trim) + " tokens" : "off", o.paper ? "off" : recall,
        !o.paper && !args.no_snapshots ? "on" : "off", progress ? "on" : "off",
        progress ? o.verbosity : "off", o.control_window ? "90% control" : "manual",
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
