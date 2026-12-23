#include "win32/process.hpp"
#include "core/prompt.hpp"
#include "cli/history.hpp"
#include "cli/update.hpp"
#include "win32/files.hpp"
#include <windows.h>
#include <sstream>
#include <vector>

namespace fh::cli {
namespace {
fs::path archive(const fs::path& dir) { return dir / "log/history.jsonl"; }

Json legacy(const fs::path& dir) {
    Json rows = Json::array();
    auto checkpoint = dir / ".state/transcript.last_good.json";
    if (!fs::exists(checkpoint)) return rows;
    auto state = Json::parse(read_file(checkpoint));
    for (const auto& item : state.at("items")) {
        if (!item.is_object() || item.value("type", "") != "message" || !item.contains("content")) continue;
        auto role = item.value("role", "");
        if (role != "user" && role != "assistant") continue;
        std::string text;
        for (const auto& part : item.at("content"))
            if (part.is_object() && part.contains("text") && part.at("text").is_string()) text += part.at("text").get<std::string>();
        if (role == "user") {
            // Avoid copying the host-injected project instructions into the archive.
            if (rows.empty() && text.starts_with("Working directory: ") && fs::exists(dir / "task.md"))
                text = read_file(dir / "task.md");
            rows.push_back({{"task", text}, {"reply", ""}, {"status", "imported"}});
        } else if (!rows.empty() && !text.empty()) rows.back()["reply"] = text;
    }
    return rows;
}

} // namespace

std::string excerpt(std::string text, size_t limit) {
    for (auto& c : text) if (static_cast<unsigned char>(c) < 32) c = ' ';
    if (text.size() <= limit) return text;
    while (limit && (text[limit] & 0xc0) == 0x80) --limit;
    return text.substr(0, limit) + "…";
}

Json history(const fs::path& dir) {
    if (!fs::exists(archive(dir))) return legacy(dir);
    Json rows = Json::array();
    std::istringstream input(read_file(archive(dir)));
    std::string line;
    while (std::getline(input, line)) {
        auto row = Json::parse(line, nullptr, false);
        if (!row.is_object() || !row.contains("task") || !row["task"].is_string() ||
            !row.contains("reply") || !row["reply"].is_string()) continue;
        rows.push_back(std::move(row));
    }
    return rows;
}

void import_history(const fs::path& dir) {
    if (fs::exists(archive(dir))) return;
    std::string data;
    for (const auto& row : legacy(dir)) data += row.dump() + "\n";
    atomic_write(archive(dir), data);
}

void record_exchange(const Config& cfg, const std::string& task, const Result& result, int64_t turn, const Json& evidence) {
    const auto& o = cfg.opts;
    Json row = {{"time_ms", unix_ms()}, {"turn", turn}, {"model", o.model},
        {"thinking", o.thinking}, {"task", task}, {"reply", result.summary}, {"status", result.status}};
    if (evidence.is_object()) row["workspace"] = evidence;
    append_log(archive(o.session), row);
}

void restart_host(const Args& a, const fs::path& cwd, std::string target, const std::string& session, bool handshake) {
    fs::path exe;
    if (target.empty()) {
        exe = running_exe();
    } else {
        if (target.size() >= 2 && target.front() == '"' && target.back() == '"') target = target.substr(1, target.size()-2);
        exe = local_path(fs::canonical(widen(target)));
        if ((exe.filename() != L"frank.exe" && exe.filename() != L"fhwin.exe") || !fs::is_regular_file(exe)) throw std::invalid_argument("Specify a trusted frank.exe build.");
    }
    std::wstring command = quote_argument(exe.native()) + L" --home " + quote_argument(a.home.native());
    if (!session.empty()) command += L" --resume " + quote_argument(widen(session));
    else command += L" --new";
    if (a.project_context) command += L" --project-context";
    if (a.no_snapshots) command += L" --no-snapshots";
    if (a.direct_bash) command += L" --direct-bash";
    if (!a.bash.empty()) command += L" --bash " + quote_argument(a.bash.native());
    for (const auto& [key, val] : a.flags.items()) {
        std::string flag = key;
        if (key == "paper") { if (val == true) command += L" --paper"; continue; }
        if (key == "api_base") flag = "api-base";
        else if (key == "api_key_env") flag = "api-key-env";
        else if (key == "max_cost_usd") flag = "max-cost";
        else if (key == "max_turns") flag = "max-turns";
        else if (key == "bash_timeout_s") flag = "timeout";
        auto arg = val.is_string() ? val.get<std::string>() : val.dump();
        if (key == "prices") arg = arg.substr(1, arg.size()-2);
        command += L" --" + widen(flag) + L" " + quote_argument(widen(arg));
    }
    // Never propagate --allow-host-exec, which authorizes only this invocation.
    std::unique_ptr<void,decltype(&CloseHandle)> event(nullptr,CloseHandle);
    if (handshake) {
        auto nonce = widen(unique_id());
        command += L" --handoff " + nonce;
        event.reset(CreateEventW(nullptr,TRUE,FALSE,(L"Local\\fhwin-" + nonce).c_str()));
        if (!event || GetLastError() == ERROR_ALREADY_EXISTS) throw std::runtime_error("Cannot create restart event.");
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE,
                        nullptr, cwd.c_str(), &si, &process))
        throw std::runtime_error("Cannot start frank (Windows error " + std::to_string(GetLastError()) + ").");
    CloseHandle(process.hThread);
    std::unique_ptr<void,decltype(&CloseHandle)> child(process.hProcess,CloseHandle);
    if (handshake) {
        HANDLE handles[] = {event.get(),child.get()};
        if (WaitForMultipleObjects(2,handles,FALSE,30000) != WAIT_OBJECT_0)
            throw std::runtime_error("Successor did not confirm startup. Staying here. Check /update status or /update rollback.");
    }
}

SessionInfo branch_session(const SessionInfo& parent, const fs::path& cwd, ISessionStore* active) {
    auto config = read_file(parent.dir / "config.json");
    auto saved = Json::parse(config);
    if (saved.contains("control_window")) throw std::runtime_error("A fixed-control trial cannot branch.");
    auto native = saved.value("paper", false) ? saved.value("wire", "responses") : "";
    auto lock = active ? nullptr : open_session(parent.dir, {}, native);
    auto& source = active ? *active : *lock;
    source.checkpoint();
    if (source.meta().value("edit_pending", false))
        throw std::runtime_error("Finish validation of the pending context edit before branching.");
    auto id = unique_id();
    auto dir = parent.dir.parent_path() / id;
    auto now = unix_ms();
    if (!fs::create_directory(dir)) throw std::runtime_error("Session ID collision.");
    ensure_dir(dir / ".state"); ensure_dir(dir / "log"); ensure_dir(dir / "log/outputs");
    auto bindings = parent.dir / ".state/mcp-names.json";
    if (fs::exists(bindings)) atomic_write(dir / ".state/mcp-names.json",read_file(bindings));
    atomic_write(dir / "config.json", config);
    atomic_write(dir / "task.md", read_file(parent.dir / "task.md"));
    atomic_write(dir / "prompt.md", freehand_prompt(dir, saved.value("wire", "responses")));
    {
        auto branch = open_session(dir, {}, native);
        for (const auto& item : source.items()) branch->append(item);
        // Preserve accumulated usage and budget, not the parent's checkpoint IDs.
        branch->meta() = source.meta();
        branch->meta().erase("context_snapshot");
        branch->meta().erase("generation");
        branch->meta()["updated_ms"] = now;
        branch->checkpoint();
    }
    std::string archive_data;
    for (const auto& row : history(parent.dir)) archive_data += row.dump() + "\n";
    atomic_write(archive(dir), archive_data);
    // Publish last so a partial fork is never offered by sessions().
    atomic_write(dir / "session.json", Json{{"id",id},{"parent",parent.id},{"cwd",utf8(cwd)},{"created_ms",now}}.dump());
    return {dir,id,now};
}
} // namespace fh::cli
