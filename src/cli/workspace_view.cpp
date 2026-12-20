#include "cli/workspace_view.hpp"
#include "cli/history.hpp"
#include <algorithm>
#include <charconv>
#include <format>
#include <iomanip>
#include <sstream>
#include <windows.h>
#include <wincrypt.h>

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

namespace {
using Words = std::vector<std::string>;
Words arguments(const std::string& text) {
    Words out;
    std::istringstream input(text);
    while (input >> std::ws && !input.eof()) {
        std::string word;
        if (!(input >> std::quoted(word)) || word.empty()) throw std::invalid_argument("Quote paths with spaces and use / separators.");
        out.push_back(word);
    }
    return out;
}
std::string layer(const std::string& s) {
    for (auto allowed : {"head","staged","working","base","ours","theirs"}) if (s == allowed) return s;
    throw std::invalid_argument("Select head, staged, working, base, ours or theirs.");
}
struct Comparison {
    std::string a, b, path, from = "working", to = "working";
    explicit Comparison(const Words& args) {
        if (args.size() < 2) throw std::invalid_argument("diff ID ID [PATH] [--from STATE] [--to STATE]");
        a = args[0]; b = args[1];
        for (size_t i = 2; i < args.size(); ++i) {
            auto& word = args[i];
            if ((word == "--from" || word == "--to") && i+1 < args.size())
                (word == "--from" ? from : to) = layer(args[++i]);
            else if (!word.starts_with("--") && path.empty()) path = word;
            else throw std::invalid_argument("Invalid comparison option.");
        }
    }
    Changes run(const Workspace& ws) const { return ws.historical(a,b,path,from,to); }
};
std::string summary(const Checkpoint& p) {
    if (p.git.empty()) return "";
    if (!p.git.value("available",false)) return "  non-Git";
    return std::format("  {} {}  {} files · {} raw changes{}", p.git.value("detached",false) ? "detached" : p.git.value("branch",""),
        p.git.value("unborn",false) ? "unborn" : p.git.value("head","").substr(0,8),p.files,p.git.value("changed_paths",0),
        p.git.value("partial",false) ? " (partial)" : "");
}
std::string base64(const std::string& bytes) {
    auto data = reinterpret_cast<const BYTE*>(bytes.data());
    auto count = static_cast<DWORD>(bytes.size());
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    DWORD size{};
    if (!CryptBinaryToStringA(data,count,flags,nullptr,&size)) throw std::runtime_error("Cannot encode binary data.");
    std::string text(size,'\0');
    if (!CryptBinaryToStringA(data,count,flags,text.data(),&size)) throw std::runtime_error("Cannot encode binary data.");
    text.resize(size);
    return text;
}
std::string show(const Workspace& ws, const Words& args, bool json) {
    if (args.size() < 2) throw std::invalid_argument("show ID PATH [--STATE] [--lines FIRST:LAST]");
    std::string state = "working";
    size_t first = 0, last = 0;
    for (size_t i = 2; i < args.size(); ++i) {
        if (args[i] == "--lines" && i+1 < args.size()) {
            const auto& range = args[++i];
            auto colon = range.find(':');
            if (colon == range.npos) throw std::invalid_argument("Use --lines FIRST:LAST.");
            first = number(range.substr(0,colon)); last = number(range.substr(colon+1));
            if (last < first) throw std::invalid_argument("Reversed line range.");
        } else if (args[i].starts_with("--")) state = layer(args[i].substr(2));
        else throw std::invalid_argument("Invalid show option.");
    }
    auto files = ws.inventory(args[0]);
    if (!files.contains(args[1]) || !files.at(args[1]).contains(state) || !files.at(args[1]).at(state).contains("hash"))
        throw std::runtime_error("Missing or unavailable snapshot file version.");
    auto hash = files.at(args[1]).at(state).at("hash").get<std::string>();
    auto bytes = ws.contents(hash);
    bool binary = bytes.find('\0') != bytes.npos;
    if (!binary) try { (void)widen(bytes); } catch (const std::runtime_error&) { binary = true; }
    if (binary && first) throw std::invalid_argument("Line ranges require UTF-8 text.");
    if (binary && !json) return "Binary file; use --json for base64 bytes.\n";
    Json row = {{"id",ws.point(args[0]).id},{"path",args[1]},{"state",state},{"hash",hash},{"bytes",bytes.size()}};
    if (first) {
        size_t start = 0, end = 0;
        for (size_t i = 1; i <= last && end < bytes.size(); ++i) {
            end = bytes.find('\n',end);
            end = end == bytes.npos ? bytes.size() : end+1;
            if (i < first) start = end;
        }
        if (start == bytes.size()) throw std::invalid_argument("Range starts beyond end of file.");
        bytes = bytes.substr(start,end-start);
        row["first_line"] = first;
    }
    if (!json) return bytes;
    if (binary) row["base64"] = base64(bytes);
    else row["text"] = std::move(bytes);
    return row.dump()+"\n";
}
}

std::string workspace_history(const Workspace& ws, Words args, bool json, const std::string& current) {
    if (args.empty()) throw std::invalid_argument("Use workspace snapshots, files, show, diff, changes or filehistory.");
    auto op = args.front(); args.erase(args.begin());
    if (op == "show") return show(ws,args,json);
    std::string out;
    auto emit = [&](const Json& row) { out += row.dump()+"\n"; };
    if (op == "snapshots" || op == "changes") {
        std::string session;
        if (!args.empty()) {
            if (args.size() != 2 || args[0] != "--session") throw std::invalid_argument("Use --session ID or --session current.");
            session = args[1] == "current" ? current : args[1];
            if (session.empty()) throw std::invalid_argument("No current session selected.");
        }
        for (auto& p : ws.snapshots()) {
            if (!session.empty() && p.session != session) continue;
            if (op == "snapshots") {
                if (json) emit(p);
                else out += p.id+"  "+p.kind+"  "+p.session+summary(p)+"\n";
            } else if (!p.before.empty()) {
                for (auto& ch : ws.historical(p.before,p.id,"","working","working"))
                    emit({{"id",p.id},{"before",p.before},{"session",p.session},{"path",ch.name},
                          {"change",std::string(1,ch.kind())},{"old",ch.before},{"new",ch.after}});
            }
        }
    } else if (op == "files" && args.size()==1) {
        auto files = ws.inventory(args[0]);
        for (auto& [path,file] : files.items()) {
            file["path"] = path;
            if (json) emit(file);
            else out += std::format("{:1}{:1}  {}{}\n",file.value("index_change",""),file.value("working_change",""),path,
                file.contains("renamed_from") ? " ← " + file.value("renamed_from","") : "");
        }
    } else if (op == "filehistory" && args.size()==1) {
        for (auto& row : ws.file_history(args[0])) {
            if (json) emit(row);
            else {
                auto& file = row.at("file");
                out += std::format("{}  {}  {} {}\n",row.value("id",""),row.value("session",""),row.value("change",""),
                    file.is_null() ? "" : file.value("index_change","")+file.value("working_change",""));
            }
        }
    } else if (op == "diff") {
        for (auto& ch : Comparison(args).run(ws)) {
            auto d = line_diff(ws.contents(ch.before),ws.contents(ch.after));
            if (json) emit({{"path",ch.name},{"change",std::string(1,ch.kind())},{"old",ch.before},{"new",ch.after},
                            {"added",d.added},{"removed",d.removed},{"note",d.note},{"lines",d.lines}});
            else {
                out += std::format("{} {} +{} -{} {}\n",ch.kind(),ch.name,d.added,d.removed,d.note);
                for (auto& line : d.lines) out += line;
            }
            if (out.size() > 32 << 20) throw std::runtime_error("Restrict diff to a path.");
        }
    } else throw std::invalid_argument("Use workspace snapshots, files ID, show ID PATH, diff A B, changes or filehistory PATH.");
    return out;
}

void workspace_command(Workspace& ws, const std::string& cmd, const std::string& arg,
                       const TerminalReply::Paint& print, const std::function<std::string()>& input) {
    auto args = arguments(arg);
    if (cmd == "/filehistory" || (cmd == "/snapshot" && !args.empty() && arg != "git")) {
        if (cmd == "/filehistory") args.insert(args.begin(),"filehistory");
        auto text = workspace_history(ws,args,false,{});
        if (!text.ends_with('\n')) text += '\n';
        print(text,Ink::normal);
        return;
    }
    auto ask = [&](std::string text) { print(text, Ink::warning); return input(); };
    auto confirm = [&](const Changes& list) {
        for (auto& ch : list) print(std::format("  {}  {}{}\n", ch.kind(), ch.name,
            ch.independent ? "  [changed since last capture]" : ""), ch.independent ? Ink::warning : Ink::heading);
        if (cmd == "/restore" && args.size()==1) print("Full checkpoint restore also replaces independent changes and deletes files marked D.\n", Ink::warning);
        return ask(std::format("Apply {} file changes across this project? A backup will be saved. Type yes: ", list.size())) == "yes";
    };
    if (cmd == "/snapshot") {
        auto point = ws.save();
        print(std::format("Saved workspace: {} ({} excluded entries){}\n", point.id, ws.skipped(), summary(point)), Ink::accent);
    } else if (cmd == "/snapshots") {
        const auto& points = ws.snapshots();
        size_t end = points.size();
        if (!end) print("No workspace snapshots.\n", Ink::muted);
        while (end) {
            auto start = end > 12 ? end-12 : 0;
            for (size_t i = end; i-- > start;) {
                auto& p = points[i];
                auto time = std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds(p.time_ms)};
                print(std::format("  {}  {:%F %T} UTC  {:8}  {}{}\n", p.id.substr(0,12), time, p.kind, p.session.substr(0,8), summary(p)), Ink::heading);
            }
            auto val = ask("Snapshot ID to compare, n for older, Enter to close: ");
            if (val.empty()) break;
            if (val == "n") end = start;
            else { workspace_command(ws, "/diff", val, print, input); break; }
        }
    } else if (cmd == "/undo" || cmd == "/redo" || cmd == "/restore") {
        bool applied;
        if (cmd != "/restore") applied = ws.undo(arg.empty() ? 1 : number(arg), cmd == "/redo", confirm);
        else if (args.size() > 1) applied = ws.restore_files(args[0],{args.begin()+1,args.end()},confirm);
        else applied = ws.restore(arg, confirm);
        print(applied ? "Workspace updated. Conversation unchanged.\n" : "No changes applied.\n", Ink::accent);
    } else {
        auto list = args.size() >= 2 ? Comparison(args).run(ws) : ws.diff(arg);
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
