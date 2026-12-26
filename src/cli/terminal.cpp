#include "cli/terminal.hpp"
#include <algorithm>

namespace fh::cli {
namespace {
using Paint = TerminalReply::Paint;
using View = std::string_view;
Ink diff(View line, Ink fallback) {
    if (line.starts_with("@@") || line.starts_with("diff --git ") || line.starts_with("+++ ") || line.starts_with("--- ")) return Ink::heading;
    if (line.starts_with('+')) return Ink::accent;
    if (line.starts_with('-')) return Ink::error;
    return fallback;
}
void highlight(View line, View language, const Paint& paint) {
    if (language == "diff" || language == "patch") { paint(line, diff(line, Ink::code)); return; }
    bool hash = language == "py" || language == "python" || language == "bash" || language == "sh" || language == "powershell";
    bool slash = language == "cpp" || language == "c++" || language == "c" || language == "js" ||
                 language == "javascript" || language == "ts" || language == "typescript" || language == "rust";
    if (!hash && !slash && language != "json") { paint(line, Ink::code); return; }
    static constexpr View keywords[] = {"auto","class","const","def","else","export","false","False","for","from","fn",
        "function","if","import","in","int","let","new","null","None","return","static","struct","true","True","var","void","while"};
    constexpr View chars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
    size_t i = 0, plain = 0;
    while (i < line.size()) {
        size_t begin = i;
        Ink ink;
        if ((hash && line[i] == '#') || (slash && line.substr(i).starts_with("//"))) {
            ink = Ink::muted; i = line.size();
        } else if (line[i] == '"' || line[i] == '\'') {
            auto quote = line[i++];
            while (i < line.size()) {
                if (line[i] == '\\' && i+1 < line.size()) { i += 2; continue; }
                if (line[i++] == quote) break;
            }
            ink = Ink::accent;
        } else if (chars.find(line[i]) != View::npos) {
            while (i < line.size() && chars.find(line[i]) != View::npos) ++i;
            if (std::find(std::begin(keywords), std::end(keywords), line.substr(begin, i-begin)) == std::end(keywords)) continue;
            ink = Ink::heading;
        } else { ++i; continue; }
        if (begin > plain) paint(line.substr(plain, begin-plain), Ink::code);
        paint(line.substr(begin, i-begin), ink);
        plain = i;
    }
    if (plain < line.size()) paint(line.substr(plain), Ink::code);
}
void table(View line, const Paint& paint) {
    bool divider = line.find_first_not_of(" |:-\r") == View::npos && line.find('-') != View::npos;
    while (!line.empty()) {
        auto pipe = line.find('|');
        auto cell = line.substr(0, pipe);
        if (divider) {
            std::string rule;
            for ([[maybe_unused]] auto c : cell) rule += "─";
            paint(rule, Ink::muted);
        } else if (!cell.empty()) paint(cell, Ink::normal);
        if (pipe == View::npos) break;
        paint(divider ? "┼" : "│", Ink::heading);
        line.remove_prefix(pipe+1);
    }
}
} // namespace

void render_tool(View text, const TerminalReply::Paint& paint) {
    while (!text.empty()) {
        auto pos = text.find('\n');
        auto line = text.substr(0, pos);
        paint(line, diff(line, Ink::normal));
        paint("\n", Ink::normal);
        if (pos == View::npos) break;
        text.remove_prefix(pos+1);
    }
}

void TerminalReply::delta(std::string_view text) {
    received_ += text;
    render(text, false);
}

void TerminalReply::finish(std::string_view reply) {
    // JSON-only providers may send no deltas; some streams omit a suffix.
    if (reply.starts_with(received_)) {
        delta(reply.substr(received_.size()));
    } else if (!reply.empty()) {
        finish();
        paint_("Final response:\n", Ink::muted);
        delta(reply);
    }
    render({}, true);
    if (!received_.empty() && received_.back() != '\n') paint_("\n", Ink::normal);
    received_.clear();
    start_ = true;
    language_.clear();
    fenced_ = heading_ = strong_ = code_ = false;
}

void TerminalReply::render(std::string_view text, bool flush) {
    if (!styled_) {
        if (!text.empty()) paint_(text, Ink::normal);
        return;
    }
    // A buffered row already has no newline. Search only the new bytes even
    // when a long code or table row arrives in thousands of small deltas.
    const auto buffered = pending_.size();
    pending_ += text;
    std::string_view s(pending_);
    while (!s.empty()) {
        if (s.front() == '\n') {
            paint_("\n", Ink::normal);
            start_ = true;
            heading_ = strong_ = code_ = false;
            s.remove_prefix(1);
            continue;
        }
        if (start_) {
            if (!flush && s.size() < 3 && std::string_view("```").starts_with(s)) break;
            if (fenced_ || s.starts_with("```") || s.starts_with('|')) {
                auto end = s.find('\n', s.data() == pending_.data() ? buffered : 0);
                if (end == s.npos && !flush) break;
                auto row = s.substr(0, end);
                if (row.starts_with("```")) {
                    fenced_ = !fenced_;
                    language_ = row.substr(3);
                    paint_(row, Ink::muted);
                } else if (fenced_) highlight(row, language_, paint_);
                else table(row, paint_);
                s.remove_prefix(row.size());
                continue;
            } else {
                size_t hashes = 0;
                while (hashes < 6 && hashes < s.size() && s[hashes] == '#') ++hashes;
                if (!flush && (hashes == s.size() || s == "-" || s == "*")) break;
                if (hashes && hashes < s.size() && s[hashes] == ' ') {
                    heading_ = true;
                    s.remove_prefix(hashes + 1);
                } else if (s.starts_with("- ") || s.starts_with("* ")) {
                    paint_("• ", Ink::accent);
                    s.remove_prefix(2);
                }
            }
            start_ = false;
            if (s.empty() || s.front() == '\n') continue;
        }
        if (s.front() == '`') {
            code_ = !code_;
            s.remove_prefix(1);
            continue;
        }
        if (!code_) {
            if (!flush && s == "*") break;
            if (s.starts_with("**")) {
                strong_ = !strong_;
                s.remove_prefix(2);
                continue;
            }
        }
        auto ink = code_ ? Ink::code :
                   heading_ ? Ink::heading : strong_ ? Ink::strong : Ink::normal;
        auto end = s.find_first_of(code_ ? "`\n" : "`*\n", 1);
        auto span = s.substr(0, end);
        paint_(span, ink);
        s.remove_prefix(span.size());
    }
    // On MSVC even erase(0, 0) can move the entire buffered row.
    if (pending_.size() != s.size()) pending_.erase(0, pending_.size() - s.size());
}
} // namespace fh::cli
