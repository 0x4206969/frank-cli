#include "cli/workspace_view.hpp"
#include "cli/history.hpp"
#include <algorithm>
#include <charconv>
#include <format>

namespace fh::cli {
namespace {
using Lines = std::vector<std::string_view>;
Lines split(std::string_view text) {
    Lines lines;
    while (!text.empty()) {
        auto n = text.find('\n');
        n = n == text.npos ? text.size() : n+1;
        lines.push_back(text.substr(0,n));
        text.remove_prefix(n);
    }
    return lines;
}
size_t number(const std::string& text) {
    size_t n{};
    auto end = text.data()+text.size();
    auto r = std::from_chars(text.data(), end, n);
    if (r.ec != std::errc{} || r.ptr != end || n == 0) throw std::invalid_argument("Specify a positive number.");
    return n;
}
}

FileDiff line_diff(std::string_view a, std::string_view b) {
    FileDiff out;
    if (a.size()+b.size() > 1024*1024) { out.note = "large file"; return out; }
    try {
        if (a.find('\0') != a.npos || b.find('\0') != b.npos) throw std::runtime_error("binary");
        (void)widen(a); (void)widen(b);
    } catch (const std::runtime_error&) { out.note = "binary or non-UTF-8"; return out; }
    auto old = split(a), next = split(b);
    size_t start = 0, n = old.size(), m = next.size();
    while (start < n && start < m && old[start] == next[start]) ++start;
    while (start < n && start < m && old[n-1] == next[m-1]) { --n; --m; }
    // Bound the LCS table. For very large rewrites display the changed span
    // instead of spending quadratic time on the terminal preview.
    size_t rows = n-start+1, cols = m-start+1;
    std::vector<unsigned> lcs;
    if (rows*cols <= 2000000) {
        lcs.resize(rows*cols);
        for (size_t i = rows-1; i--;) for (size_t j = cols-1; j--;) {
            size_t k = i*cols+j;
            lcs[k] = old[start+i] == next[start+j] ? 1+lcs[k+cols+1] : std::max(lcs[k+cols],lcs[k+1]);
        }
    } else out.note = "changed span";
    auto add = [&](char sign, size_t i, std::string_view line) {
        if (out.lines.size() == 2000) { out.lines.push_back("… preview truncated\n"); return; }
        if (out.lines.size() > 2000) return;
        bool newline = line.ends_with('\n');
        if (newline) line.remove_suffix(1);
        bool cr = line.ends_with('\r');
        if (cr) line.remove_suffix(1);
        out.lines.push_back(std::format("{} {:>6} | {}{}\n", sign, i+1, excerpt(std::string(line), 500),
                            !newline ? " [no newline]" : cr ? " [CRLF]" : ""));
    };
    for (size_t i = start, j = start; i < n || j < m;) {
        size_t k = (i-start)*cols+j-start;
        if (!lcs.empty() && i < n && j < m && old[i] == next[j]) { ++i; ++j; }
        else if (i < n && (j == m || lcs.empty() || lcs[k+cols] >= lcs[k+1])) {
            add('-', i, old[i]); ++out.removed; ++i;
        } else { add('+', j, next[j]); ++out.added; ++j; }
    }
    return out;
}

void workspace_command(Workspace& ws, const std::string& cmd, const std::string& arg,
                       const TerminalReply::Paint& print, const std::function<std::string()>& input) {
    auto ask = [&](std::string text) { print(text, Ink::warning); return input(); };
    auto confirm = [&](const Changes& list) {
        for (auto& ch : list) print(std::format("  {}  {}{}\n", ch.kind(), ch.name,
            ch.independent ? "  [changed since last capture]" : ""), ch.independent ? Ink::warning : Ink::heading);
        if (cmd == "/restore") print("Full checkpoint restore also replaces independent changes and deletes files marked D.\n", Ink::warning);
        return ask(std::format("Apply {} file changes across this project? A backup will be saved. Type yes: ", list.size())) == "yes";
    };
    if (cmd == "/snapshot") {
        auto point = ws.save();
        print(std::format("Saved workspace: {} ({} excluded entries)\n", point.id, ws.skipped()), Ink::accent);
    } else if (cmd == "/snapshots") {
        const auto& points = ws.snapshots();
        size_t end = points.size();
        if (!end) print("No workspace snapshots.\n", Ink::muted);
        while (end) {
            auto start = end > 12 ? end-12 : 0;
            for (size_t i = end; i-- > start;) {
                auto& p = points[i];
                auto time = std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds(p.time_ms)};
                print(std::format("  {}  {:%F %T} UTC  {:8}  {}\n", p.id.substr(0,12), time, p.kind, p.session.substr(0,8)), Ink::heading);
            }
            auto val = ask("Snapshot ID to compare, n for older, Enter to close: ");
            if (val.empty()) break;
            if (val == "n") end = start;
            else { workspace_command(ws, "/diff", val, print, input); break; }
        }
    } else if (cmd == "/undo" || cmd == "/redo" || cmd == "/restore") {
        bool applied = cmd == "/restore" ? ws.restore(arg, confirm) : ws.undo(arg.empty() ? 1 : number(arg), cmd == "/redo", confirm);
        print(applied ? "Workspace updated. Conversation unchanged.\n" : "No changes applied.\n", Ink::accent);
    } else {
        auto list = ws.diff(arg);
        for (size_t i = 0; i < list.size(); ++i) {
            auto& ch = list[i];
            auto d = line_diff(ws.contents(ch.before), ws.contents(ch.after));
            print(std::format("  {:3} {}  {}  +{} -{} {}\n", i+1, ch.kind(), ch.name, d.added, d.removed, d.note), Ink::heading);
        }
        print(std::format("{} files changed.\n", list.size()), Ink::accent);
        if (cmd == "/changes" || list.empty()) return;
        size_t i = 0;
        while (i < list.size()) {
            auto& ch = list[i];
            auto d = line_diff(ws.contents(ch.before), ws.contents(ch.after));
            print(std::format("[{}/{}] {} {} {}\n", i+1, list.size(), ch.kind(), ch.name, d.note), Ink::strong);
            for (size_t j = 0; j < d.lines.size(); ++j) {
                if (j && j%25 == 0 && ask("Enter for more, s to skip file: ") != "") break;
                auto& row = d.lines[j];
                print(row, row.starts_with('+') ? Ink::accent : Ink::error);
            }
            auto choice = ask("n next · p previous · file number · Enter to close: ");
            if (choice.empty() || choice == "q") return;
            if (choice == "n") ++i;
            else if (choice == "p") { if (i) --i; }
            else i = number(choice)-1;
        }
    }
}
} // namespace fh::cli
