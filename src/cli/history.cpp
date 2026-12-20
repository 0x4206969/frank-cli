#include "cli/history.hpp"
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

// Standard Windows argv escaping, including spaces and trailing backslashes.
std::wstring quote(std::wstring_view value) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (auto c : value) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(c == L'"' ? 2*slashes+1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(2*slashes, L'\\');
    return out + L'"';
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

void record_exchange(const Config& cfg, const std::string& task, const Result& result, int64_t turn) {
    const auto& o = cfg.opts;
    append_log(archive(o.session), {{"time_ms", unix_ms()}, {"turn", turn}, {"model", o.model},
        {"thinking", o.thinking}, {"task", task}, {"reply", result.summary}, {"status", result.status}});
}

void restart_host(const Args& a, const fs::path& cwd, std::string target, const std::string& session) {
    fs::path exe;
    if (target.empty()) {
        std::wstring path(32768, L'\0');
        auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (!length || length >= path.size()) throw std::runtime_error("Cannot locate fhwin.exe.");
        path.resize(length);
        exe = path;
    } else {
        if (target.size() >= 2 && target.front() == '"' && target.back() == '"') target = target.substr(1, target.size()-2);
        exe = local_path(fs::canonical(widen(target)));
        if (exe.filename() != L"fhwin.exe" || !fs::is_regular_file(exe)) throw std::invalid_argument("Specify a trusted fhwin.exe build.");
    }
    std::wstring command = quote(exe.native()) + L" --home " + quote(a.home.native());
    if (!session.empty()) command += L" --resume " + quote(widen(session));
    else command += L" --new";
    if (!a.bash.empty()) command += L" --bash " + quote(a.bash.native());
    for (const auto& [key, val] : a.flags.items()) {
        std::string flag = key;
        if (key == "api_base") flag = "api-base";
        else if (key == "api_key_env") flag = "api-key-env";
        else if (key == "max_cost_usd") flag = "max-cost";
        else if (key == "max_turns") flag = "max-turns";
        else if (key == "bash_timeout_s") flag = "timeout";
        auto arg = val.is_string() ? val.get<std::string>() : val.dump();
        if (key == "prices") arg = arg.substr(1, arg.size()-2);
        command += L" --" + widen(flag) + L" " + quote(widen(arg));
    }
    // Never propagate --allow-host-exec, which authorizes only this invocation.
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE,
                        nullptr, cwd.c_str(), &si, &process))
        throw std::runtime_error("Cannot start fhwin (Windows error " + std::to_string(GetLastError()) + ").");
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
}
} // namespace fh::cli
