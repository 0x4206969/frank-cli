#include "cli/context_view.hpp"
#include <windows.h>
#include <format>

namespace fh::cli {
Json saved_context_stats(const fs::path& session) {
    auto checkpoint = Json::parse(read_file(session / ".state/transcript.last_good.json"));
    const auto& items = checkpoint.at(checkpoint.contains("candidate") ? "candidate" : "items");
    auto meta = Json::parse(read_file(session / ".state/meta.json"));
    if (!items.is_array() || !meta.is_object()) throw std::runtime_error("Invalid context checkpoint.");
    return context_stats(items, meta);
}

std::string format_context(const Json& stats) {
    auto bytes = stats.at("item_bytes").get<size_t>();
    auto tokens = stats.at("last_input_tokens").get<int64_t>();
    auto text = std::format("Working context: {} items, {} bytes | {} edits{}\nLast provider input: {}\n",
        stats.at("items").get<size_t>(), bytes, stats.at("edits").get<int64_t>(),
        stats.at("pending").get<bool>() ? " (pending validation)" : "",
        tokens ? std::to_string(tokens) + " tokens" : "unknown");
    for (const auto& [key, group] : stats.at("categories").items()) {
        auto count = group.at("bytes").get<size_t>();
        text += std::format("  {:<14} {:>5} items {:>10} B   {:>5.1f}%\n", key,
            group.at("items").get<size_t>(), count, bytes ? 100.0 * count / bytes : 0.0);
    }
    if (!stats.at("paired").get<bool>()) text += "Warning: unmatched tool call or result. Inspect the transcript.\n";
    text += std::format("Local trim: {} older outputs, {} text bytes reclaimable.\n",
        stats.at("trim_candidates").get<size_t>(), stats.at("trim_text_bytes").get<size_t>());
    if (stats.at("trim_candidates").get<size_t>())
        text += std::format("  Unchanged prefix: {} complete items ({} B). Later cache reuse may be lost.\n",
            stats.at("trim_prefix_items").get<size_t>(), stats.at("trim_prefix_bytes").get<size_t>());
    return text;
}

void edit_transcript(const fs::path& session) {
    std::wstring dir(MAX_PATH, L'\0');
    auto size = GetSystemDirectoryW(dir.data(), static_cast<UINT>(dir.size()));
    if (!size || size >= dir.size()) throw std::runtime_error("Cannot locate Windows Notepad.");
    dir.resize(size);
    auto exe = fs::path(dir) / L"notepad.exe";
    std::wstring cmd = L"\"" + exe.native() + L"\" \"" + (session / L"transcript.json").native() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &process))
        throw std::runtime_error("Could not open Notepad. Edit " + utf8(session / "transcript.json"));
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
}
} // namespace fh::cli
