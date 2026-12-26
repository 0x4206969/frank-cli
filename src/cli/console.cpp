#include "cli/console.hpp"
#include "cli/terminal.hpp"
#include "fh.hpp"
#include "cli/workspace_view.hpp"
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <format>
#include <initializer_list>
#include <utility>
#include <memory>

namespace fh::cli {
struct Palette {
    const wchar_t *accent, *success, *error, *muted, *mark, *rule;
    const wchar_t *text = L"\033[39m";
};

namespace {
HANDLE output() { return GetStdHandle(STD_ERROR_HANDLE); }
void print(std::wstring_view text) {
    DWORD n;
    WriteConsoleW(output(), text.data(), static_cast<DWORD>(text.size()), &n, nullptr);
}
void clear_rows(int y, int end, const CONSOLE_SCREEN_BUFFER_INFO& info) {
    if (y < 0 || y > end || y >= info.dwSize.Y) return;
    DWORD written;
    COORD start{0,static_cast<short>(y)};
    DWORD count = (std::min(end+1, int(info.dwSize.Y))-y) * DWORD(info.dwSize.X);
    FillConsoleOutputCharacterW(output(),L' ',count,start,&written);
    FillConsoleOutputAttribute(output(),info.wAttributes,count,start,&written);
}
struct Command { std::wstring_view name, hint; };
constexpr Command commands[] = {
    {L"/help", L"All commands"}, {L"/diff", L"Inspect changed lines"},
    {L"/tools", L"Toggle tool output · /tools last"}, {L"/model", L"Select a model"},
    {L"/thinking", L"Reasoning summaries"}, {L"/effort", L"Set reasoning effort"}, {L"/context", L"Working context"},
    {L"/history", L"Saved exchanges"}, {L"/handoff", L"Prepare a handoff"},
    {L"/restart", L"Restart Frank"}, {L"/update", L"Manage local builds"},
    {L"/memory", L"Project notes"}, {L"/mouse", L"Click controls · /mouse on or off"},
    {L"/browse", L"Browse the conversation"}, {L"/theme", L"Terminal colors"},
    {L"/resume", L"Continue a session"}, {L"/sessions", L"List sessions"},
    {L"/login", L"Sign in"}, {L"/logout", L"Sign out"}, {L"/new", L"New session"},
    {L"/branch", L"Branch this session"}, {L"/snapshot", L"Save a checkpoint"},
    {L"/snapshots", L"Browse checkpoints"}, {L"/filehistory", L"Saved file versions"},
    {L"/changes", L"File statistics"}, {L"/review", L"Review changes"},
    {L"/undo", L"Preview undo"}, {L"/redo", L"Preview redo"}, {L"/restore", L"Restore files"},
    {L"/prompt", L"Session prompt"}, {L"/runtime", L"Runtime settings"},
    {L"/performance", L"Session performance"}, {L"/persist", L"Project persistence"},
    {L"/quit", L"Close Frank"}, {L"/status", L"Account and usage"},
    {L"/timeline", L"Request timings"}, {L"/trust", L"Review execution permissions"}
};

// Slash search never scans files or model history. Prefer literal command names;
// only fall back to descriptions when no name starts with the query.
using Matches = std::vector<const Command*>;
Matches search_commands(std::wstring_view text) {
    Matches result;
    if (!text.starts_with(L'/') || text.size() > 64 || text.find_first_of(L" \t\n\r") != text.npos) return result;
    auto lower = [](wchar_t c) { return c >= L'A' && c <= L'Z' ? wchar_t(c+32) : c; };
    std::wstring query(text);
    for (auto& ch : query) ch = lower(ch);
    for (const auto& item : commands) {
        if (item.name == query) result.insert(result.begin(),&item);
        else if (item.name.starts_with(query)) result.push_back(&item);
    }
    if (!result.empty() || query.size() < 3) return result;
    for (const auto& item : commands) {
        auto hint = item.hint;
        if (std::search(hint.begin(),hint.end(),query.begin()+1,query.end(),
            [&](wchar_t c, wchar_t q) { return lower(c) == q; }) != hint.end()) result.push_back(&item);
    }
    return result;
}

// Only built-in palettes may introduce VT sequences. All other spans (including
// clipboard text, Git refs and provider descriptions) are treated as data.
// Give ordinary replies and editor text the same gray, independent of the shell foreground.
constexpr Palette titanium{
    .accent = L"\033[38;2;255;207;94m", .success = L"\033[38;2;122;204;164m",
    .error = L"\033[38;2;246;133;126m", .muted = L"\033[38;2;180;178;176m",
    .mark = L"\033[38;2;255;197;79m", .rule = L"\033[38;2;121;119;117m",
    .text = L"\033[38;2;226;223;217m"
};
constexpr Palette violet{
    .accent = L"\033[38;2;148;200;251m", .success = L"\033[38;2;135;223;189m",
    .error = L"\033[38;2;255;153;153m", .muted = L"\033[38;2;160;158;176m",
    .mark = L"\033[38;2;195;166;255m", .rule = L"\033[38;2;101;91;126m"
};
int columns() {
    CONSOLE_SCREEN_BUFFER_INFO info{};
    return GetConsoleScreenBufferInfo(output(), &info) ? std::max(1, info.srWindow.Right-info.srWindow.Left) : 79;
}
std::wstring clean(std::wstring_view s) {
    std::wstring result(s);
    for (auto& ch : result) if (ch < 32 || (ch >= 127 && ch < 160)) ch = L' ';
    return result;
}
} // namespace
int cells(wchar_t c) {
    if (IS_LOW_SURROGATE(c)) return 0;
    return IS_HIGH_SURROGATE(c) || (c >= 0x2e80 && c <= 0xa4cf) || (c >= 0xac00 && c <= 0xd7a3)
        || (c >= 0xf900 && c <= 0xfaff) || (c >= 0xff01 && c <= 0xff60) ? 2 : 1;
}
namespace {
int width(std::wstring_view s) {
    int n = 0;
    for (auto c : s) n += cells(c);
    return n;
}
struct Row {
    bool color;
    int left;
    std::wstring data;
    explicit Row(bool styled, int size = columns()) : color(styled), left(size) {}
    void tint(const wchar_t* code) { if (color) data += code; }
    void add(const wchar_t* code, std::wstring_view text, int reserve = 0) {
        if (left <= reserve) return;
        tint(code);
        size_t n = 0;
        for (auto c : text) {
            if (cells(c) > left-reserve) break;
            left -= cells(c); ++n;
        }
        data += clean(text.substr(0,n));
    }
    void clipped(const wchar_t* code, std::wstring_view text, int reserve = 0) {
        if (left <= reserve) return;
        bool shorten = width(text) > left-reserve;
        add(code,text,reserve+int(shorten));
        if (shorten) add(code,L"…");
    }
    void right(const wchar_t* code, std::wstring_view text) {
        int n = width(text);
        if (left < n+2) return;
        pad(n); add(code,text);
    }
    void pad(int reserve = 0) {
        if (left > reserve) { data.append(left-reserve,L' '); left = reserve; }
    }
    // Fill the gap, never part of a shortcut or button. No extra cells
    // when the label and the actions already use the available width.
    void rule(const Palette& p, int reserve = 0, bool leading = true) {
        int before = leading ? 2 : 0, after = reserve ? 2 : 0;
        int length = left-before-after-reserve;
        if (length < 4) return;
        data.append(before,L' ');
        tint(p.rule);
        data.append(length,L'─');
        left = reserve+after;
    }
    void shortcuts(const Palette& p, std::initializer_list<std::wstring_view> choices,
                   bool leading = true) {
        std::wstring_view hint;
        for (auto choice : choices) {
            if (width(choice)+2 <= left) { hint = choice; break; }
        }
        int n = width(hint);
        rule(p,n,leading);
        pad(n);
        while (!hint.empty()) {
            auto end = hint.find(L" · ");
            auto part = hint.substr(0,end);
            auto key = part.find(L' ');
            add(p.accent,part.substr(0,key));
            if (key != part.npos) add(p.muted,part.substr(key));
            if (end == hint.npos) break;
            add(p.rule,L" · ");
            hint.remove_prefix(end+3);
        }
    }
    // Append a reserved edge outside the content budget. This keeps the
    // border clear of input, completion labels and clickable controls.
    void edge(const wchar_t* code, std::wstring_view text) {
        pad(); tint(code); data += text;
    }
    void end(bool newline = true) {
        tint(L"\033[0m");
        if (newline) data += L'\n';
        print(data);
    }
};
// The roomier dock keeps the same draft baseline while work streams.
// Short windows give those rows back to the transcript and completion list.
bool roomy(int columns, int height) { return columns >= 52 && height >= 18; }
constexpr std::wstring_view editHint = L"Enter send · Shift+Enter newline";
constexpr std::wstring_view workHint = L"Enter steer · Ctrl+Q queue";
constexpr std::wstring_view workPlaceholder = L"› Steer Frank or queue a follow-up…";

// Register only complete, visible buttons, using the same cell budget as Row.
// First choice sits at the right edge; optional controls drop on narrow screens.
struct Buttons {
    struct Button { Action action; std::wstring_view label; };
    int limit, used = 0;
    std::vector<Button> items;
    explicit Buttons(int available) : limit(available) {}
    void add(Action action, std::wstring_view label) {
        int n = width(label) + (items.empty() ? 0 : 1);
        if (used+n <= limit) { items.push_back({action,label}); used += n; }
    }
    void draw(Row& row, int w, int y, const Palette& p, MouseMap& controls) const {
        if (!used) return;
        row.pad(used);
        for (auto it = items.rbegin(); it != items.rend(); ++it) {
            int x = w-row.left;
            bool hot = controls.hot({it->action});
            if (hot) row.tint(L"\033[7m");
            row.add(it->action == Action::stop ? p.error : p.accent,it->label);
            if (hot) row.tint(L"\033[27m");
            controls.add(y,x,w-row.left,{it->action});
            if (row.left) row.add(p.text,L" ");
        }
    }
};
// Frank's sunglasses portrait. Each terminal cell holds two vertical pixels.
void portrait(Row& row, int y, int size) {
    static constexpr std::string_view small[] = {
        "..444444444444..",
        ".44444000044444.",
        "4444005533004444",
        "4140353333330414",
        "4010333333320104",
        "1100000000000011",
        "4100550330550014",
        "0120500330500210",
        "4023000330003204",
        "4402333223333044",
        "4402333333003044",
        "4440230555030444",
        "4400023003200044",
        "0011042222401100",
        "0011004224001100",
        ".00010044001000."
    };
    static constexpr std::string_view medium[] = {
        ".........444444.........",
        "......444400004444......",
        ".....44000555300044.....",
        "....4403555533322044....",
        "...440355333333322044...",
        "..40403333333333320404..",
        "..40033333333333333004..",
        ".4010333333333333330104.",
        ".0110300000330000030110.",
        "401100000000000000001104",
        "400000551003300551000004",
        "402300510003300510003204",
        "402330000033330000033204",
        "440233333323323333332044",
        "444023333332233330032044",
        ".4402333300000005503044.",
        ".4440233305555550030444.",
        "..44002333000000320044..",
        "..40100233333333200104..",
        ".0011100022222200011100.",
        "001110004000000400011100",
        "011011104433334401110110",
        ".0011010044444400101100.",
        "....0000000440000000...."
    };
    static constexpr std::string_view large[] = {
        "............44444444............",
        ".........44444444444444.........",
        ".......444444000000444444.......",
        "......44440003555330004444......",
        ".....4440035555533322300444.....",
        "....444033555333333332230444....",
        "...44403355333333333332230444...",
        "..4044033333333333333322304404..",
        "..4000333333333333333332230004..",
        ".401003333333333333333332300104.",
        ".401103333333333333333332301104.",
        ".001003300000033330000002300100.",
        "40111000000000000000000000011104",
        "44010000155510000001555100001044",
        "44000200155100033001551000200044",
        "44023200151000033001510000232044",
        "44023230000000333320000003232044",
        "44402233000003333332000033220444",
        "44440233333333233332333333204444",
        "44444023333333322223330032044444",
        ".444402333333333333300303204444.",
        ".444440233300000000055302044444.",
        ".444444023230555555503020444444.",
        "..4444000233230000003200004444..",
        "..4440110023233333332000110444..",
        "...00011100222222220200111000...",
        ".001111100400000000004001111100.",
        "00111100004423333332440000111100",
        "01111011100442333324400111011110",
        "01111101100044443344000110111110",
        "..0011101100003443000011011100..",
        ".....0000000000440000000000....."
    };
    static constexpr const wchar_t* rgb[] = {
        L"33;29;39", L"81;73;88", L"210;122;75", L"242;168;114", L"255;206;60", L"255;249;228"
    };
    // Each size has its own highlights, lenses and grin. Resampling
    // these few pixels at terminal resolution loses the expression.
    auto pixels = size == 32 ? large : size == 24 ? medium : small;
    auto top = pixels[2*y], bottom = pixels[2*y+1];
    for (int x = 0; x < size; ++x) {
        char a = top[x], b = bottom[x];
        if (!row.color) {
            // Keep the dark outlines and lenses in monochrome terminals.
            row.data += L" ▄▀█"[2*(a == '0' || a == '1') + (b == '0' || b == '1')];
        } else if (a == '.' && b == '.') {
            row.data += L' ';
        } else if (a == b || a == '.' || b == '.') {
            auto color = rgb[(a == '.' ? b : a)-'0'];
            row.data += std::format(L"\033[49;38;2;{}m{}", color, a == b ? L'█' : a == '.' ? L'▄' : L'▀');
        } else {
            row.data += std::format(L"\033[38;2;{};48;2;{}m▀", rgb[a-'0'], rgb[b-'0']);
        }
    }
    row.tint(L"\033[0m");
    row.left -= size;
}
void metadata(Row& meta, const PromptStatus& status, const Palette& p, MouseMap* controls = nullptr, int y = 0) {
    int w = meta.left;
    // The threshold is user-configured, not the model's context limit.
    std::wstring context;
    if (w >= 23) context = std::format(L"ctx {}",status.context);
    auto extra = [&](const std::wstring& part) {
        if (!context.empty() && width(context)+width(part)+2 <= w/2) context += part;
    };
    if (!status.usage.empty()) extra(L" · " + widen(status.usage));
    int reserve = context.empty() ? 0 : width(context)+2;
    // Keep separators neutral and drop fields before their labels become ambiguous.
    auto field = [&](const wchar_t* ink, std::wstring_view prefix, const std::string& value) {
        if (value.empty()) return;
        int room = meta.left-reserve-width(prefix);
        auto name = widen(value);
        if (room < 4 && width(name) > room) return;
        meta.add(p.muted,prefix);
        meta.clipped(ink,name,reserve);
    };
    if (controls) {
        auto picker = [&](Action action, const std::string& value, int limit) {
            int room = std::min(limit,meta.left-reserve-3);
            if (room < 3) return;
            int x = w-meta.left+1;
            meta.add(p.muted,L" ");
            if (controls->hot({action})) meta.tint(L"\033[7m");
            meta.add(p.accent,L"[");
            meta.clipped(p.accent,widen(value),meta.left-room);
            meta.add(p.accent,L"]");
            meta.tint(L"\033[27m");
            controls->add(y,x,w-meta.left,{action});
        };
        picker(Action::model,status.model.empty() ? "Model" : status.model,24);
        picker(Action::effort,status.effort.empty() ? "Effort" : status.effort,10);
        picker(Action::thinking,"Thinking: " + status.summaries,16);
    } else {
        field(p.accent,L" ",status.model);
        field(p.muted,L" · ",status.effort);
    }
    bool project = w > 55 && !status.project.empty();
    if (project) field(p.text,L"  │  ",status.project);
    field(p.success,project ? L"  /  " : L"  │  ",status.branch);
    field(p.mark,L"  │ ",status.mode);
    meta.right(p.muted,context);
}
// Ask supporting terminals to delimit pasted text, only while the editor
// owns input. Keep Win32 key events for navigation and modifier shortcuts.
struct BracketedPaste {
    DWORD original = 0;
    bool enabled = GetConsoleMode(output(),&original) &&
        SetConsoleMode(output(),original | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    BracketedPaste() { if (enabled) print(L"\033[?2004h"); }
    ~BracketedPaste() {
        if (enabled) {
            print(L"\033[?2004l");
            SetConsoleMode(output(),original);
        }
    }
};

// A CR is a line break in both Windows clipboard text and terminal pastes.
// Preserve indentation and blank lines, but never interpret control keys.
void normalize_paste(std::wstring& text) {
    size_t out = 0;
    wchar_t prev = 0;
    for (auto c : text) {
        if (c == L'\r' || (c == L'\n' && prev != L'\r')) text[out++] = L'\n';
        else if (c == L'\t' || (c >= 32 && (c < 127 || c >= 160))) text[out++] = c;
        prev = c;
    }
    text.resize(out);
}

// Ctrl+V can be intercepted by the terminal. Some hosts frame a paste with
// ESC[200~ ... ESC[201~; others inject a burst of ordinary key records. For
// the latter, a CR followed immediately by more text is not a submit key.
// Peek before draining so the next editor key (especially Enter) stays queued.
bool terminal_paste(HANDLE input, wchar_t first, std::stop_token stop, std::wstring& text) {
    constexpr std::wstring_view start = L"[200~", end = L"\033[201~";
    const bool marked = first == L'\033';
    bool started = false;
    INPUT_RECORD events[512];
    // A short quiet period separates unmarked bursts. Once a start marker
    // is seen, allow slower transfers and recover from a missing end marker.
    constexpr ULONGLONG burst = 16, incomplete = 2000;
    auto deadline = GetTickCount64()+burst;
    while (!stop.stop_requested()) {
        DWORD n = 0;
        if (!PeekConsoleInputW(input,events,512,&n)) break;
        DWORD take = 0;
        size_t matched = 0;
        bool done = false;
        for (; take < n; ++take) {
            auto& e = events[take];
            if (e.EventType != KEY_EVENT || !e.Event.KeyEvent.bKeyDown) continue;
            const auto& key = e.Event.KeyEvent;
            wchar_t c = key.uChar.UnicodeChar;
            if (!c && (key.wVirtualKeyCode == VK_SHIFT || key.wVirtualKeyCode == VK_CONTROL ||
                       key.wVirtualKeyCode == VK_MENU)) continue;
            if (marked && !started) {
                if (c != start[matched++]) return false;
                if (matched == start.size()) started = true;
                continue;
            }
            if (!marked) {
                if (c < 32 && c != L'\r' && c != L'\n' && c != L'\t') { done = true; break; }
                if (!started) { text += L'\r'; started = true; }
            }
            text.append(key.wRepeatCount,c);
            if (marked && text.ends_with(end)) {
                text.resize(text.size()-end.size());
                ++take;
                done = true;
                break;
            }
        }
        if (started && take) {
            DWORD read = 0;
            if (!ReadConsoleInputW(input,events,take,&read) || read != take) throw Cancelled{};
            deadline = GetTickCount64() + (marked ? incomplete : burst);
        }
        if (done || GetTickCount64() >= deadline) break;
        if (!started || !n) Sleep(1);
    }
    if (started) normalize_paste(text);
    return started;
}

std::wstring paste() {
    if (!OpenClipboard(nullptr)) return {};
    struct Close { ~Close() { CloseClipboard(); } } close;
    auto data = GetClipboardData(CF_UNICODETEXT);
    if (!data || GlobalSize(data) > 1024*1024) return {};
    auto chars = static_cast<const wchar_t*>(GlobalLock(data));
    if (!chars) return {};
    std::wstring text(chars,wcsnlen(chars,GlobalSize(data)/sizeof(wchar_t)));
    GlobalUnlock(data);
    normalize_paste(text);
    return text;
}
size_t previous(std::wstring_view text, size_t i) {
    if (!i) return 0;
    --i;
    if (i && IS_LOW_SURROGATE(text[i]) && IS_HIGH_SURROGATE(text[i-1])) --i;
    return i;
}
size_t next(std::wstring_view text, size_t i) {
    if (i == text.size()) return i;
    if (i+1 < text.size() && IS_HIGH_SURROGATE(text[i]) && IS_LOW_SURROGATE(text[i+1])) ++i;
    return i+1;
}
// Match the command dispatcher's handling of leading spaces and tabs.
bool command_draft(std::wstring_view text) {
    auto first = text.find_first_not_of(L" \t");
    return first != text.npos && text[first] == L'/';
}

// ConPTY may deliver a control character or a virtual key with modifiers.
// AltGr also sets Ctrl; it must still be usable for typing.
bool ctrl(const KEY_EVENT_RECORD& key) {
    return (key.dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) &&
           !(key.dwControlKeyState & (LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED));
}
bool shortcut(const KEY_EVENT_RECORD& key, WORD letter) {
    return key.uChar.UnicodeChar == letter-'A'+1 || (ctrl(key) && key.wVirtualKeyCode == letter);
}

// Move over one run and its adjacent whitespace, never half a surrogate pair.
size_t word_boundary(std::wstring_view text, size_t pos, bool left) {
    auto space = [](wchar_t c) { return c == L' ' || c == L'\t' || c == L'\n'; };
    if (left) {
        while (pos && space(text[pos-1])) --pos;
        while (pos && !space(text[pos-1])) pos = previous(text,pos);
    } else {
        while (pos < text.size() && !space(text[pos])) pos = next(text,pos);
        while (pos < text.size() && space(text[pos])) ++pos;
    }
    return pos;
}

// Both the idle composer and the live draft edit the same way.
bool edit_key(const KEY_EVENT_RECORD& key, std::wstring& text, size_t& cursor) {
    auto ch = key.uChar.UnicodeChar;
    if (ch == 22 || (key.wVirtualKeyCode == VK_INSERT && (key.dwControlKeyState & SHIFT_PRESSED))) {
        auto value = paste();
        text.insert(cursor,value); cursor += value.size();
    } else if (key.wVirtualKeyCode == VK_LEFT) cursor = ctrl(key) ? word_boundary(text,cursor,true) : previous(text,cursor);
    else if (key.wVirtualKeyCode == VK_RIGHT) cursor = ctrl(key) ? word_boundary(text,cursor,false) : next(text,cursor);
    else if (key.wVirtualKeyCode == VK_HOME) cursor = 0;
    else if (key.wVirtualKeyCode == VK_END) cursor = text.size();
    else if (key.wVirtualKeyCode == VK_ESCAPE) { text.clear(); cursor = 0; }
    else if (key.wVirtualKeyCode == VK_DELETE) {
        auto end = ctrl(key) ? word_boundary(text,cursor,false) : next(text,cursor);
        text.erase(cursor,end-cursor);
    } else if ((ctrl(key) && key.wVirtualKeyCode == VK_BACK) || ch == 127 || shortcut(key,'W')) {
        auto start = word_boundary(text,cursor,true);
        text.erase(start,cursor-start); cursor = start;
    } else if (key.wVirtualKeyCode == VK_BACK || ch == L'\b') {
        auto pos = previous(text, cursor); text.erase(pos, cursor-pos); cursor = pos;
    } else if (ch >= L' ' && ch != 127) {
        text.insert(cursor, key.wRepeatCount, ch); cursor += key.wRepeatCount;
    } else return false;
    return true;
}

bool insert_paste(HANDLE input, const KEY_EVENT_RECORD& key, std::stop_token stop,
                  std::wstring& text, size_t& cursor) {
    auto ch = key.uChar.UnicodeChar;
    if (ch != L'\033' && (ch != L'\r' || (key.dwControlKeyState & SHIFT_PRESSED))) return false;
    std::wstring value;
    if (!terminal_paste(input,ch,stop,value)) return false;
    text.insert(cursor,value); cursor += value.size();
    return true;
}

// Share the visual line breaks between painting and Up/Down. Only a hard
// newline has a caret stop at the end; a soft break belongs to the next row.
struct DraftLayout {
    std::vector<size_t> starts;
    int line = 0, column = 0;
    void wrap(std::wstring_view text, size_t cursor, int available) {
        starts.assign(1,0);
        int col = 0;
        for (size_t i = 0; i <= text.size(); ++i) {
            bool newline = i < text.size() && text[i] == L'\n';
            int size = i == text.size() || newline ? 0 : cells(text[i]);
            if (col+size > available) { starts.push_back(i); col = 0; }
            if (i == cursor) { line = static_cast<int>(starts.size())-1; column = col; }
            if (i == text.size()) break;
            if (newline) { starts.push_back(i+1); col = 0; }
            else col += size;
        }
    }
    int count() const { return static_cast<int>(starts.size()); }
    std::wstring_view row(std::wstring_view text, int i) const {
        auto end = i+1 < count() ? starts[i+1] : text.size();
        auto view = text.substr(starts[i],end-starts[i]);
        if (view.ends_with(L'\n')) view.remove_suffix(1);
        return view;
    }
    size_t at(std::wstring_view text, int target, int goal) const {
        auto view = row(text,target);
        size_t pos = 0;
        while (pos < view.size() && goal >= cells(view[pos])) {
            goal -= cells(view[pos]);
            pos = next(view,pos);
        }
        auto offset = starts[target]+pos;
        if (target+1 < count() && offset == starts[target+1]) return previous(text,offset);
        return offset;
    }
};
} // namespace

ConsoleStyle::ConsoleStyle(bool color) {
    vt_ = color && GetConsoleMode(output(), &original_) &&
        SetConsoleMode(output(), original_ | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
}
ConsoleStyle::~ConsoleStyle() {
    if (vt_) SetConsoleMode(output(), original_);
}
const Palette& ConsoleStyle::palette() const { return violet_ ? violet : titanium; }

const wchar_t* titanium_ink(Ink ink) {
    switch (ink) {
    case Ink::normal: return titanium.text;
    case Ink::heading: case Ink::strong: return titanium.accent;
    case Ink::accent: case Ink::code: return titanium.success;
    case Ink::muted: return titanium.muted;
    case Ink::warning: return titanium.mark;
    case Ink::error: return titanium.error;
    }
    return L"";
}

void ConsoleStyle::header(const std::string& project, const std::string& branch, std::string_view version, std::string_view connection) const {
    // Start the interactive UI at the top of a clean viewport. Do not send
    // erase-scrollback (3J) or change the project's saved conversation.
    if (vt_) print(L"\033[2J\033[H");
    else {
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if (GetConsoleScreenBufferInfo(output(),&info)) {
            clear_rows(info.srWindow.Top,info.srWindow.Bottom,info);
            SetConsoleCursorPosition(output(),{0,info.srWindow.Top});
        }
    }
    const auto& p = palette();
    CONSOLE_SCREEN_BUFFER_INFO screen{};
    int w = columns();
    int h = GetConsoleScreenBufferInfo(output(),&screen) ? screen.srWindow.Bottom-screen.srWindow.Top+1 : 0;
    auto release = L"v" + widen(version);
    auto label = widen(connection);
    std::wstring_view action = label.ends_with(L"/login") ? L"/login" : L"/status";
    auto account = [&](Row& row) {
        if (width(label) <= row.left && label.ends_with(action))
            row.add(p.muted,label.substr(0,label.size()-action.size()));
        row.add(p.accent,action);
    };
    auto title = [&](Row& row) {
        row.add(p.accent,L"Frank CLI");
        if (row.left >= width(release)+2) row.add(p.rule,L"  " + release);
    };
    if (w < 40 || h < 14) {
        Row name(styled(),w), login(styled(),w);
        title(name);
        if (name.left >= 7) { name.add(p.rule,L"  /  "); name.clipped(p.text,widen(project)); }
        account(login);
        name.end(); login.end();
        return;
    }

    // Keep the introduction in normal scrollback. Clamp the left column
    // before drawing the sprite: long branches never displace the artwork.
    int size = w >= 74 && h >= 24 ? 32 : w >= 60 && h >= 19 ? 24 : 16;
    int inset = w >= 60 ? 3 : 1;
    int left = std::min(w-size,std::max(28,w*7/10-size/2));
    int height = std::min(24,h-(roomy(w,h) ? 5 : 4));
    int top = (height-size/2)/2;
    int start = std::max(0,(height-11)/3);
    int folder = start+(height >= 16 ? 4 : 2);
    int links = folder+(height >= 14 ? 5 : 4);
    std::vector<Row> rows(height,Row(styled(),left-2));
    for (auto& row : rows) row.add(p.text,std::wstring(inset,L' '));
    title(rows[start]);
    rows[folder].clipped(p.text,widen(project));
    auto& git = rows[folder+1];
    if (!branch.empty()) {
        git.add(p.success,L"└─ ");
        git.clipped(p.muted,widen(branch));
    }
    auto& login = rows[folder+1+int(!branch.empty())];
    if (login.left >= width(label)+2) {
        if (action == L"/login") login.add(p.muted,L"○ ");
        else login.add(p.success,L"✓ ");
    }
    account(login);
    rows[links].add(p.text,L"Shortcuts");
    auto link = [&](int y, std::wstring_view key, std::wstring_view description) {
        rows[y].add(p.accent,key);
        rows[y].clipped(p.muted,description);
    };
    link(links+1,L"/help",  L"    Commands");
    link(links+2,L"/browse",L"  Conversation");
    link(links+3,L"/theme", L"   Colors");

    for (int y = 0; y < height; ++y) {
        auto& row = rows[y];
        row.left += w-(left-2);
        // A sparse scatter around the silhouette, never over text or art.
        auto star = [&](int x, const wchar_t* ink, std::wstring_view glyph) {
            if (x < w-row.left+2 || x >= w-1) return;
            row.pad(w-x); row.add(ink,glyph);
        };
        int dy = y-top;
        if (w >= 60) {
            if (dy == 1) star(left-5,p.accent,L"+");
            if (dy == 3) star(left-9,p.rule,L"·");
            if (dy == size/2-3) star(left-6,p.rule,L"·");
            if (dy == size/2) star(left-2,p.muted,L"+");
        }
        if (dy >= 0 && dy < size/2) {
            row.pad(w-left);
            portrait(row,dy,size);
        }
        if (w >= 60) {
            if (dy == -1) star(left+size-3,p.muted,L"·");
            if (dy == 2) star(left+size+3,p.muted,L"+");
            if (dy == size/2-5) star(left+size+5,p.rule,L"·");
            if (dy == size/2-1) star(left+size+1,p.accent,L"+");
            if (dy == size/2+1) star(left+size-5,p.rule,L"·");
        }
        row.end();
    }
}
void ConsoleStyle::operation(const std::string& name, const std::string& result) const {
    const auto& p = palette();
    auto pos = result.rfind("[exit ");
    auto status = pos != result.npos && result.size()-pos <= 80 && result.ends_with(']')
        ? result.substr(pos+1,result.size()-pos-2) : "no exit status";
    bool ok = status.starts_with("exit 0, ");
    auto suffix = widen(ok ? status.substr(8) : status);
    Row row(styled());
    row.add(ok ? p.success : p.error,ok ? L"  ✓  " : L"  ×  ");
    auto label = widen(name.empty() ? "Bash" : name);
    int reserve = width(suffix)+2;
    if (reserve+4 <= row.left) {
        row.clipped(ok ? p.muted : p.text,label,reserve);
        row.right(ok ? p.muted : p.error,suffix);
    } else if (ok) row.clipped(p.muted,label);
    else row.clipped(p.error,suffix);
    row.end();
}
void ConsoleStyle::turn(int64_t number, size_t actions, size_t failed, bool replied, std::chrono::milliseconds elapsed,
                        std::chrono::milliseconds task) const {
    const auto& p = palette();
    auto label = std::format(L"  Turn {}",number);
    if (replied) label += L" · Replied";
    if (actions) label += std::format(L" · {} action{}",actions,actions == 1 ? L"" : L"s");
    if (failed) label += std::format(L" · {} failed",failed);
    auto time = elapsed.count() < 1000 ? std::format(L"{}ms",elapsed.count())
                                       : std::format(L"{:.1f}s",std::chrono::duration<double>(elapsed).count());
    Row row(styled());
    auto total = std::format(L"{:.1f}s task total",std::chrono::duration<double>(task).count());
    if (row.left >= width(label)+width(time)+width(total)+5) time += L" · " + total;
    else if (row.left >= width(label)+width(total)+2) time = total;
    row.clipped(failed ? p.error : p.muted,label,width(time)+2);
    row.right(p.accent,time);
    row.end();
}
void ConsoleStyle::diff_line(std::string_view text) const {
    const auto& p = palette();
    if (text.ends_with('\n')) text.remove_suffix(1);
    auto body = widen(text);
    Row row(styled(),width(body));
    row.add(text.starts_with('+') ? p.success : p.error,body);
    row.end();
}
void ConsoleStyle::changes(const Workspace& workspace) const {
    const auto& p = palette();
    // Use the same immutable before/after pair as /diff. Do not scan disk
    // again, or report a partial line count as the total for a large change.
    auto list = workspace.diff();
    struct Stat { size_t added = 0, removed = 0; std::string note; };
    std::vector<Stat> stats;
    Stat total;
    for (auto& ch : list) {
        if (stats.size() == 6) { total.note = "partial"; break; }
        auto d = line_diff(workspace.contents(ch.before),workspace.contents(ch.after));
        stats.push_back({d.added,d.removed,d.note});
        total.added += d.added;
        total.removed += d.removed;
        if (!d.note.empty()) total.note = "partial";
    }
    auto summary = [&](const std::wstring& label, const Stat& stat, bool title) {
        Row row(styled());
        auto plus = stat.note.empty() ? std::format(L"  +{}",stat.added) : L"";
        auto minus = stat.note.empty() ? std::format(L"  -{} ",stat.removed) : L"";
        auto note = !title && !stat.note.empty() ? L"  " + widen(stat.note) : L"";
        int reserve = width(plus)+width(minus)+width(note);
        row.add(title ? p.text : p.muted, label, reserve);
        if (!title) row.pad(reserve);
        row.add(p.success,plus); row.add(p.error,minus); row.add(p.muted,note);
        if (title && row.left >= 7) { row.pad(7); row.add(p.accent,L" /diff "); }
        row.end();
    };
    summary(std::format(L" {} changed file{}",list.size(),list.size() == 1 ? L"" : L"s"),total,true);
    for (size_t i = 0; i < stats.size(); ++i)
        summary(widen(std::format(" {}  {}",list[i].kind(),list[i].name)),stats[i],false);
    if (stats.size() < list.size()) {
        Row row(styled()); row.add(p.muted,std::format(L"  … {} more",list.size()-stats.size())); row.end();
    }
}

Footer::Footer(bool enabled, bool color) : enabled_(enabled), color_(color) {
    if (enabled) worker_ = std::jthread([this](std::stop_token stop) {
        std::unique_lock lock(mutex_);
        // Sleep while the editor owns the dock. Tick the turn clock even
        // during long pauses between streamed text deltas.
        while (wake_.wait(lock,stop,[&] { return row_ >= 0; })) {
            wake_.wait_for(lock,stop,std::chrono::milliseconds(100),[&] { return row_ < 0; });
            if (stop.stop_requested()) break;
            if (row_ >= 0) paint();
        }
    });
}
Footer::~Footer() { hide(); }

void Footer::erase() {
    controls_.reset();
    if (row_ < 0) return;
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (GetConsoleScreenBufferInfo(output(),&info)) {
        // After ConPTY reflow the old footer can span several lines. Only
        // the transient area strictly below the writer is ours to erase.
        int first = info.dwCursorPosition.Y+1;
        if (width_ == info.dwSize.X) first = std::max(first,row_);
        clear_rows(first,bottom_,info);
    }
    row_ = bottom_ = -1;
}

// Views into the bounded shell preview. Render these as plain
// text through Row, never as terminal instructions or transcript entries.
static std::vector<std::wstring_view> tail_lines(std::wstring_view value, int limit) {
    std::vector<std::wstring_view> lines;
    while (limit-- > 0) {
        auto end = value.find_last_not_of(L"\r\n");
        if (end == value.npos) break;
        value = value.substr(0,end+1);
        auto start = value.find_last_of(L"\r\n")+1;
        lines.push_back(value.substr(start));
        value = value.substr(0,start);
    }
    std::reverse(lines.begin(),lines.end());
    return lines;
}

void Footer::paint(bool force) {
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(output(),&info)) return;
    int h = info.srWindow.Bottom-info.srWindow.Top+1;
    if (h < 2 || info.dwCursorPosition.Y > info.srWindow.Bottom || info.dwCursorPosition.Y < info.srWindow.Top) return;
    int w = info.srWindow.Right-info.srWindow.Left+1;
    bool divided = roomy(w-1,h);
    int rows = divided ? 4 : h >= 3 ? 2 : 1;
    std::vector<std::wstring_view> outputLines;
    if (peek_ && h >= 4) {
        outputLines = tail_lines(toolOutput_,std::min(3,h-3));
        if (outputLines.empty()) outputLines.push_back(L"Waiting for output…");
    }
    int offset = static_cast<int>(outputLines.size());
    rows += offset;
    int top = info.srWindow.Bottom-rows+1;
    bool moved = row_ != top || bottom_ != info.srWindow.Bottom || width_ != info.dwSize.X;
    bool timed = busy_ || status_.turnStart != std::chrono::steady_clock::time_point{};
    if (!force && !timed && !moved) return;
    if (moved) erase();
    // Reserve room only when output reaches the dock. Moving the cursor
    // back after scrolling lets the next token continue on the same line.
    if (info.dwCursorPosition.Y >= top) {
        int scroll = info.dwCursorPosition.Y-top+1;
        short x = info.dwCursorPosition.X;
        SetConsoleCursorPosition(output(),{0,info.srWindow.Bottom});
        print(std::wstring(scroll,L'\n'));
        if (!GetConsoleScreenBufferInfo(output(),&info)) return;
        top = info.srWindow.Bottom-rows+1;
        if (top <= 0) return;
        SetConsoleCursorPosition(output(),{x,static_cast<short>(top-1)});
    }
    row_ = top; bottom_ = info.srWindow.Bottom; width_ = info.dwSize.X;
    WORD attr = info.wAttributes;
    std::vector<CHAR_INFO> cells(w*rows,CHAR_INFO{{L' '},attr});
    auto line = [&](int row, const std::wstring& text) {
        for (size_t i = 0; i < text.size() && i < static_cast<size_t>(w); ++i) {
            auto& cell = cells[row*w+i];
            cell.Char.UnicodeChar = text[i];
            if (color_ && row == offset && !(attr & 0xF0)) cell.Attributes |= FOREGROUND_INTENSITY;
        }
    };
    for (int i = 0; i < offset; ++i) {
        Row outputLine(false,w-1);
        outputLine.add(L"",L"  │ ");
        outputLine.clipped(L"",outputLines[i]);
        line(i,outputLine.data);
    }
    Row activity(false,w-1);
    if (timed) {
        auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now()-started_);
        activity.add(L"",std::format(L" {} {:.1f}s  ",L"⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏"[frame_++ % 10],elapsed.count()));
    } else activity.add(L"",L" · ");
    if (queued_) activity.add(L"",std::format(L"{} queued  ",queued_));
    if (mouse_) {
        controls_.begin(info);
        Buttons buttons(activity.left-2);
        buttons.add(Action::stop,L"[Stop]");
        if (runningTool_ && h >= 4) buttons.add(Action::output,peek_ ? L"[Hide]" : L"[Output]");
        if (!preview_.empty() && !command_) {
            buttons.add(Action::queue,L"[Queue]");
            buttons.add(Action::steer,L"[Steer]");
        }
        activity.clipped(L"",label_,buttons.used+1);
        // WriteConsoleOutputW indexes CHAR_INFO, not the display width of
        // the tool label. Pin the ASCII buttons to their registered cells.
        if (buttons.used) {
            if (divided) activity.rule(titanium,buttons.used);
            activity.data.resize(w-1-buttons.used,L' ');
            activity.left = buttons.used;
            buttons.draw(activity,w-1,top+offset,titanium,controls_);
        }
    } else {
        std::wstring_view hint = L"Ctrl+C stop";
        if (runningTool_ && activity.left >= 42) hint = peek_ ? L"Ctrl+O hide · Ctrl+C stop" : L"Ctrl+O output · Ctrl+C stop";
        if (!divided && !preview_.empty() && activity.left >= 38)
            hint = command_ ? L"Enter when idle · Ctrl+C stop" : activity.left >= 54 ?
                L"Enter steer · Ctrl+Q queue · ↑ recall" : L"Enter steer · Ctrl+Q queue";
        activity.clipped(L"",label_,w >= 36 ? width(hint)+2 : 0);
        if (divided) activity.rule(titanium,width(hint));
        activity.right(L"",hint);
    }
    line(offset,activity.data);
    if (mouse_ && color_) {
        if (auto hot = controls_.highlight()) {
            for (int x = hot->left; x < hot->end; ++x) cells[offset*w+x].Attributes |= COMMON_LVB_REVERSE_VIDEO;
        }
    }
    if (divided) {
        Row draft(false,w-1), lower(false,w-1);
        draft.clipped(L"",preview_.empty() ? workPlaceholder : preview_);
        line(offset+1,draft.data);
        if (command_) lower.shortcuts(titanium,{L"Enter when idle · Esc clear"},false);
        else if (queued_) lower.shortcuts(titanium,{L"Enter steer · Ctrl+Q queue · ↑ recall",workHint},false);
        else lower.shortcuts(titanium,{workHint},false);
        line(offset+2,lower.data);
    }
    if (rows-offset >= 2) {
        Row meta(false,w-1);
        if (divided || preview_.empty()) metadata(meta,status_,titanium);
        else meta.clipped(L"",preview_);
        line(rows-1,meta.data);
    }
    SMALL_RECT rect{0,static_cast<short>(top),static_cast<short>(w-1),info.srWindow.Bottom};
    if (!WriteConsoleOutputW(output(),cells.data(),{static_cast<short>(w),static_cast<short>(rows)},{0,0},&rect))
        controls_.reset();
}

void Footer::hide() {
    std::lock_guard lock(mutex_);
    erase();
    runningTool_ = peek_ = false;
    toolOutput_.clear();
    busy_ = false;
    wake_.notify_one();
}
void Footer::preview(std::wstring_view text, size_t cursor, size_t queued) {
    // Bound the preview cost even for a large paste. The real console cursor
    // stays with the streaming writer; draw a separate caret in the dock.
    std::lock_guard lock(mutex_);
    queued_ = queued;
    command_ = command_draft(text);
    preview_.clear();
    if (!text.empty()) {
        preview_ = L"› ";
        int room = std::max(0,columns()-4);
        size_t first = cursor;
        while (first && room >= cells(text[previous(text,first)])) {
            first = previous(text,first);
            room -= cells(text[first]);
        }
        preview_ += text.substr(first,cursor-first);
        preview_ += L'│';
        preview_ += text.substr(cursor,room);
        std::replace(preview_.begin(),preview_.end(),L'\n',L'↵');
    }
    if (row_ >= 0) paint(true);
}

// Keep the preview and spinner off the writer's cursor until the entire
// delta is on screen, even when it scrolls over the old dock.
std::unique_lock<std::mutex> Footer::before_text(std::string_view text) {
    std::unique_lock lock(mutex_);
    if (row_ < 0) return lock;
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(output(),&info)) return lock;
    // UTF-8 byte length bounds normal display width. Leave the dock intact
    // on ordinary deltas; remove it only before a write could scroll it.
    size_t lines = std::count(text.begin(),text.end(),'\n');
    auto columns = text.size()+7*std::count(text.begin(),text.end(),'\t');
    lines += (info.dwCursorPosition.X+columns)/std::max(1,int(info.dwSize.X)-1);
    if (info.dwSize.X != width_ || info.srWindow.Bottom != bottom_ ||
        int(info.dwCursorPosition.Y)+static_cast<int>(lines) >= row_) erase();
    return lock;
}
void Footer::tool_output(std::string_view text) {
    std::lock_guard lock(mutex_);
    // The shell emits at most 40 KB per call. Leave repainting to the
    // existing 100 ms spinner tick, not the output producer.
    if (runningTool_) toolOutput_ += widen(text);
}
void Footer::toggle_preview() {
    std::lock_guard lock(mutex_);
    if (!runningTool_) return;
    peek_ = !peek_;
    paint(true);
}
void Footer::mouse(bool enabled) {
    std::lock_guard lock(mutex_);
    mouse_ = enabled;
    controls_.reset();
    if (enabled && row_ >= 0) paint(true);
}
Action Footer::point(const MOUSE_EVENT_RECORD& event) {
    std::lock_guard lock(mutex_);
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!mouse_ || row_ < 0 || !GetConsoleScreenBufferInfo(output(),&info) || !controls_.current(info)) {
        controls_.reset();
        return Action::none;
    }
    auto hit = controls_.handle(event);
    if (hit.repaint && color_) paint(true);
    return hit.click.action;
}
void Footer::show(const PromptStatus& status, const std::string& label, bool busy, bool tool) {
    if (!enabled_) return;
    std::lock_guard lock(mutex_);
    if (!busy && !busy_ && row_ >= 0) return;
    controls_.reset();
    runningTool_ = tool;
    peek_ = false;
    toolOutput_.clear();
    label_ = widen(label);
    status_ = status;
    busy_ = busy;
    started_ = status.turnStart;
    if (started_ == std::chrono::steady_clock::time_point{}) started_ = std::chrono::steady_clock::now();
    paint(true);
    wake_.notify_one();
}

std::vector<std::string> Editor::take_steering(Footer& footer) {
    std::lock_guard lock(inbox_);
    std::vector<std::string> result;
    for (auto& item : queue_) if (item.steer) result.push_back(narrow(item.text));
    if (!result.empty()) {
        std::erase_if(queue_, [](const Pending& p) { return p.steer; });
        footer.preview(pending_,caret_,queue_.size());
    }
    return result;
}

void Editor::while_working(Footer& footer, std::stop_source cancel, const std::function<void()>& work) {
    // Exactly one reader owns input. Join it before read() takes over, even
    // on errors. A paste already in progress must finish as a single edit.
    BracketedPaste bracketed;
    MouseCapture capture(mouse == MouseMode::on);
    if (capture.active) footer.mouse(true);
    struct Clear {
        Footer& footer;
        bool mouse;
        ~Clear() { footer.preview({},0,0); if (mouse) footer.mouse(false); }
    } clear{footer,capture.active};
    if (!pending_.empty() || !queue_.empty()) footer.preview(pending_,caret_,queue_.size());
    std::unique_ptr<void,decltype(&CloseHandle)> wake(CreateEventW(nullptr,TRUE,FALSE,nullptr),CloseHandle);
    if (!wake) throw std::runtime_error("Cannot create console input event.");
    std::jthread reader([&](std::stop_token done) {
        std::stop_callback finish(done,[&] { SetEvent(wake.get()); });
        HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        HANDLE handles[]{wake.get(),input};
        while (WaitForMultipleObjects(2,handles,FALSE,INFINITE) == WAIT_OBJECT_0+1) {
            INPUT_RECORD event{};
            DWORD n = 0;
            if (!ReadConsoleInputW(input,&event,1,&n) || !n) break;
            if (capture.active && event.EventType == MOUSE_EVENT) {
                auto action = footer.point(event.Event.MouseEvent);
                if (action == Action::output) { footer.toggle_preview(); continue; }
                if (action == Action::stop) { cancel.request_stop(); continue; }
                if (action != Action::steer && action != Action::queue) continue;
                // Route through the same command-draft and queue checks as Enter.
                event = {};
                event.EventType = KEY_EVENT;
                event.Event.KeyEvent.bKeyDown = TRUE;
                event.Event.KeyEvent.wVirtualKeyCode = VK_RETURN;
                if (action == Action::queue) event.Event.KeyEvent.dwControlKeyState = LEFT_CTRL_PRESSED;
            }
            if (event.EventType != KEY_EVENT || !event.Event.KeyEvent.bKeyDown) continue;
            const auto& key = event.Event.KeyEvent;
            auto ch = key.uChar.UnicodeChar;
            if (ch == 3 || (!ch && key.wVirtualKeyCode == 'C' &&
                (key.dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)))) {
                cancel.request_stop();
                continue;
            }
            if (shortcut(key,'O')) { footer.toggle_preview(); continue; }
            try {
                std::lock_guard lock(inbox_);
                if (key.wVirtualKeyCode == VK_UP && pending_.empty() && !queue_.empty()) {
                    pending_ = std::move(queue_.back().text);
                    queue_.pop_back();
                    caret_ = pending_.size();
                } else if (!insert_paste(input,key,{},pending_,caret_)) {
                    bool separate = shortcut(key,'Q') || (key.wVirtualKeyCode == VK_RETURN && ctrl(key));
                    if (separate || key.wVirtualKeyCode == VK_RETURN || ch == L'\r' || ch == L'\n') {
                        if ((key.dwControlKeyState & SHIFT_PRESSED) || (!separate && ch == L'\n')) {
                            pending_.insert(caret_++,1,L'\n');
                        } else {
                            if (pending_.find_first_not_of(L" \t\n") == pending_.npos || command_draft(pending_)) continue;
                            queue_.push_back({std::exchange(pending_,{}), !separate});
                            caret_ = 0;
                        }
                    } else if (!edit_key(key,pending_,caret_)) continue;
                }
                footer.preview(pending_,caret_,queue_.size());
            } catch (const Cancelled&) { break; }
        }
    });
    work();
}

std::string Editor::read(std::stop_token stop, const ConsoleStyle& style, const PromptStatus& status, bool advance, std::string_view lastTool) {
    const auto& p = style.palette();
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    std::wstring text, draft, prefix;
    const bool queued = advance && !queue_.empty();
    const bool review = !review_.empty() || (!advance && !queue_.empty());
    if (!advance) {
        for (auto& item : queue_) review_.push_back(std::move(item.text));
        queue_.clear();
    }
    if (queued) {
        text = std::move(queue_.front().text);
        queue_.pop_front();
    } else if (pending_.empty() && !review_.empty()) {
        // Cancelled submissions remain separate drafts, never auto-run.
        pending_ = std::move(review_.front());
        review_.pop_front();
        caret_ = pending_.size();
    }
    if (!queued) text.swap(pending_);
    size_t cursor = queued ? text.size() : std::exchange(caret_,0);
    size_t index = history_.size(), completion = 0, selected = 0;
    Matches matches, cycle;
    bool searching = false;
    std::wstring savedDraft, outputPreview;
    size_t savedCursor = 0;
    struct Hit { size_t index, offset; };
    std::vector<Hit> hits;
    auto filter_history = [&] {
        hits.clear();
        for (size_t i = history_.size(); i-- > 0;) {
            const auto& item = history_[i];
            if (text.size() > item.size()) continue;
            int pos = text.empty() ? 0 : FindStringOrdinal(FIND_FROMSTART,item.data(),static_cast<int>(item.size()),
                                                           text.data(),static_cast<int>(text.size()),TRUE);
            if (pos >= 0) hits.push_back({i,static_cast<size_t>(pos)});
        }
        selected = 0;
    };
    MouseCapture capture(!queued && mouse == MouseMode::on);
    MouseMap controls;
    bool menuVisible = false;
    DraftLayout layout;
    int goal = -1;
    size_t draftCursor = 0;
    bool dismissed = false;
    const bool color = style.styled();
    int anchor = -1, bottom = -1, firstRow = -1;
    int lastWidth = 0, lastHeight = 0, lastBufferWidth = 0, lastBufferHeight = 0;
    std::wstring marker, lastFrame;
    auto outcome = L" " + widen(status.outcome);
    if (review) outcome += L" · Review unsent prompts";
    auto move = [](int x, int y) { SetConsoleCursorPosition(output(), {static_cast<short>(x),static_cast<short>(y)}); };
    // Resizing ConPTY rewraps the *old* frame (including menu and hints),
    // and may scroll it up before the first resize notification arrives.
    // Locate the status row above the live caret instead of erasing at stale
    // coordinates. Only inspect the strip that could contain the old frame.
    int caretOffset = 0, caretX = 0, textX = 2;
    auto relocate = [&](const CONSOLE_SCREEN_BUFFER_INFO& info) {
        int width = info.dwSize.X;
        int start = info.dwCursorPosition.Y;
        int span = (bottom-firstRow+1) * ((lastWidth+width-1)/width+1);
        int limit = std::max(0,start-span);
        auto tag = std::wstring_view(marker).substr(0,width);
        std::wstring content(width,L' ');
        auto read = [&](int y) {
            DWORD n = 0;
            return ReadConsoleOutputCharacterW(output(),content.data(),width,{0,static_cast<short>(y)},&n)
                && n == content.size();
        };
        // A reflow can merge the start of the frame into preceding padding.
        // Bound the search to the visible frame, not the whole transcript.
        int fallback = std::max(0,start-caretOffset);
        bool found = false;
        for (; start >= limit && read(start); --start) {
            auto pos = content.find(tag);
            if (pos != content.npos && content.find_first_not_of(L' ') >= pos) {
                found = true;
                break;
            }
        }
        if (!found) {
            // In a very short viewport the status row itself may have
            // scrolled away. Retire only surviving fragments of this frame.
            // Compare visible text, not the SGR codes between styled spans.
            std::wstring plain;
            bool sgr = false;
            for (auto c : lastFrame) {
                if (c == L'\033') sgr = true;
                if (!sgr) plain += c;
                if (c == L'm') sgr = false;
            }
            start = fallback;
            while (start > limit && read(start-1)) {
                auto left = content.find_first_not_of(L' ');
                if (left != content.npos) {
                    auto fragment = std::wstring_view(content).substr(left,content.find_last_not_of(L' ')-left+1);
                    if (plain.find(fragment) == plain.npos) break;
                }
                --start;
            }
        }
        // Blank space between a docked prompt and transcript is reusable.
        anchor = start;
        while (anchor > info.srWindow.Top && read(anchor-1) && content.find_first_not_of(L' ') == content.npos) --anchor;
        clear_rows(start,std::max<int>(bottom, info.srWindow.Bottom),info);
        firstRow = bottom = -1;
    };
    // A window-only resize need not post WINDOW_BUFFER_SIZE_EVENT. Poll on
    // idle ticks as well, but never repaint or move the cursor on scrollback.
    auto draw = [&](bool submit, bool resizeOnly = false) {
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if (!GetConsoleScreenBufferInfo(output(), &info)) return;
        int w = std::max(1,info.srWindow.Right-info.srWindow.Left);
        int h = info.srWindow.Bottom-info.srWindow.Top+1;
        bool resized = w != lastWidth || h != lastHeight || lastBufferWidth != info.dwSize.X || lastBufferHeight != info.dwSize.Y;
        if (resizeOnly && !resized) {
            // ConPTY can restore a stale cursor *after* the paint when a
            // drag ends. Don't scroll a traditional console back to its tail.
            if (info.dwSize.Y == h && firstRow >= 0 &&
                (info.dwCursorPosition.Y != firstRow+caretOffset || info.dwCursorPosition.X != caretX))
                move(caretX,firstRow+caretOffset);
            return;
        }
        if (resized && firstRow >= 0) relocate(info);
        lastWidth = w; lastHeight = h;
        lastBufferWidth = info.dwSize.X; lastBufferHeight = info.dwSize.Y;
        if (anchor < 0) anchor = info.dwCursorPosition.Y;
        anchor = std::clamp(anchor,0,int(info.dwSize.Y)-1);
        if (submit) {
            clear_rows(firstRow,bottom,info);
            move(0,anchor);
            // Commit one message, not a series of prompts. Use exactly the
            // editor's line breaks, including intentional empty lines, but
            // keep visual indentation out of the submitted string.
            layout.wrap(text,cursor,std::max(2,w-3));
            bool command = text.starts_with(L'/');
            if (!command) print(L"\n");
            for (int i = 0; i < layout.count(); ++i) {
                Row row(color,w);
                row.add(p.mark,i == 0 ? L"› " : L"  ");
                row.add(p.text,layout.row(text,i));
                row.end();
            }
            if (!command) print(L"\n");
            return;
        }
        matches = !searching && outputPreview.empty() && !dismissed && cursor == text.size() ? search_commands(text) : Matches{};
        size_t choices = searching ? hits.size() : matches.size();
        if (selected >= choices) selected = 0;
        bool details = h >= 3 && w >= 8;
        bool divided = roomy(w,h);
        int extras = details ? 2+int(divided) : 0;
        int room = details ? std::min(h-extras-1,5) : 0;
        auto lines = tail_lines(outputPreview,room);
        int menu = outputPreview.empty() ? std::min(static_cast<int>(choices),room) : static_cast<int>(lines.size());
        menuVisible = !matches.empty() && menu > 0;
        int capacity = std::min(5,h-extras-menu);
        // Popovers retain the flat menu layout. Reserve both sides of the
        // frame and a blank cell for the caret at the end of a full line.
        bool framed = divided && !menu && !searching && outputPreview.empty() && cycle.empty();
        textX = framed ? 4 : 2;
        layout.wrap(text,cursor,std::max(2,w-textX-(framed ? 2 : 1)));
        int visible = std::min(capacity,layout.count());
        int firstLine = std::clamp(layout.line-visible/2,0,layout.count()-visible);
        int rows = extras+visible+menu;
        if (anchor+rows-1 > info.srWindow.Bottom) {
            int scroll = anchor+rows-1-info.srWindow.Bottom;
            clear_rows(firstRow,bottom,info);
            firstRow = bottom = -1;
            move(0,info.srWindow.Bottom);
            print(std::wstring(scroll,L'\n'));
            if (!GetConsoleScreenBufferInfo(output(), &info)) return;
            anchor = static_cast<short>(info.srWindow.Bottom-rows+1);
        }
        // The transcript anchor is independent of the dock, including in
        // classic consoles whose buffer is taller than the viewport.
        int top = info.srWindow.Bottom-rows+1;
        clear_rows(firstRow,std::min(top-1,bottom),info);
        clear_rows(std::max(firstRow,top+rows),bottom,info);
        firstRow = top;
        bottom = top+rows-1;
        auto heading = searching ? (hits.empty() ? std::wstring(L" No matching prompts") : L" Prompt history")
                     : !outputPreview.empty() ? L" Last tool output"
                     : outcome;
        bool quiet = framed && !capture.active && !review && !status.followup &&
                     !status.failed && lastTool.empty() && visible == layout.count();
        marker = framed ? L"┌──" : details ? heading.substr(0,w) : L"› ";
        controls.begin(info);
        int y = top;
        // Submit the frame as one write. Explicit line endings retire old
        // soft-wrap flags, so a later expansion cannot merge adjacent rows.
        lastFrame.clear();
        auto paint = [&](Row& row) {
            if (y++ != top) lastFrame += L"\r\n";
            row.pad(); row.tint(L"\033[0m"); lastFrame += row.data;
        };
        // Keep the terminal background on every composer row, including padding.
        if (details) {
            int end = framed ? 3 : 0;
            Row state(color,w-end);
            if (framed) state.add(p.rule,L"┌──");
            if (!quiet) state.add(searching || !outputPreview.empty() ? p.accent : status.failed ? p.error : p.success,heading);
            if (menu && choices) {
                auto count = std::format(L"  {}/{}",selected+1,choices);
                // Keep the task outcome visible even if a pending /command
                // reopens suggestions as a queued task finishes.
                if (menuVisible && state.left >= width(count)+40) state.add(p.text,L"  Commands");
                if (state.left >= width(count)) state.add(p.muted,count);
            } else if (visible < layout.count()) {
                auto position = std::format(L"  {}/{}",layout.line+1,layout.count());
                if (width(position) <= state.left) state.add(p.muted,position);
            }
            if (quiet) state.add(p.rule,std::wstring(state.left,L'─'));
            else if (capture.active) {
                Buttons buttons(state.left-1);
                if (searching || menu || !outputPreview.empty() || !cycle.empty()) {
                    buttons.add(Action::close,L"[Close]");
                    if (!outputPreview.empty() && !lastTool.empty()) buttons.add(Action::more,L"[More]");
                } else {
                    if (text.empty()) buttons.add(Action::commands,L"[Commands]");
                    else if (!command_draft(text) && text.find_first_not_of(L" \t\n") != text.npos)
                        buttons.add(Action::send,L"[Send]");
                    if (!lastTool.empty()) buttons.add(Action::output,L"[Output]");
                    if (status.followup) buttons.add(Action::changes,L"[Changes]");
                    buttons.add(Action::history,L"[History]");
                }
                state.rule(p,buttons.used);
                buttons.draw(state,w-end,y,p,controls);
            } else if (searching) state.shortcuts(p,{L"↑↓ select · Enter edit · Esc cancel",L"Enter edit · Esc cancel",L"Esc cancel"});
            else if (!outputPreview.empty()) state.shortcuts(p,{L"Ctrl+O hide · /tools last for more",L"Ctrl+O hide"});
            else if (menu) state.shortcuts(p,{L"↑↓ select · Tab complete · Esc close",L"Tab complete · Esc close",L"Tab · Esc close",L"Tab · Esc"});
            else if (cycle.size() > 1) state.shortcuts(p,{L"Tab next · Enter run · Esc undo",L"Enter run · Esc undo",L"Esc undo"});
            else if (!cycle.empty()) state.shortcuts(p,{L"Enter run · Esc undo",L"Esc undo"});
            else if (divided || text.empty()) {
                if (!lastTool.empty()) state.shortcuts(p,{L"/ commands · Ctrl+R history · Ctrl+O output",L"/ commands · Ctrl+O output",L"/ commands"});
                else state.shortcuts(p,{L"/ commands · Ctrl+R history",L"/ commands"});
            } else if (!text.starts_with(L'/')) state.shortcuts(p,{editHint,L"Shift+Enter newline"});
            else state.rule(p);
            if (framed) state.edge(p.rule,quiet ? L"──┐" : L" ─┐");
            paint(state);
            size_t start = menu && selected >= static_cast<size_t>(menu) ? selected+1-menu : 0;
            for (int i = 0; i < menu; ++i) {
                Row row(color,w);
                if (!lines.empty()) {
                    row.add(p.muted,L"  │ ");
                    row.clipped(p.text,lines[i]);
                    paint(row);
                    continue;
                }
                Target target{Action::option,start+i};
                if (capture.active) {
                    controls.add(y,0,w,target);
                    if (controls.hot(target)) row.tint(L"\033[7m");
                }
                bool active = start+i == selected;
                row.add(p.mark,active ? L"→ " : L"  ");
                if (searching) {
                    const auto& hit = hits[start+i];
                    const auto& item = history_[hit.index];
                    // Keep the matching passage visible even in a long multiline paste.
                    size_t from = hit.offset;
                    for (int contextRoom = w/3; from && contextRoom > 0;) {
                        from = previous(item,from);
                        contextRoom -= cells(item[from]);
                    }
                    if (from) row.add(p.muted,L"…");
                    auto sample = item.substr(from,static_cast<size_t>(w)*2);
                    std::replace(sample.begin(),sample.end(),L'\n',L'↵');
                    row.clipped(active ? p.mark : p.text,sample);
                    paint(row);
                    continue;
                }
                auto& item = *matches[start+i];
                row.clipped(active ? p.mark : p.text,item.name);
                if (w >= 25) {
                    row.pad(w-17);
                    row.clipped(active ? p.text : p.muted,item.hint);
                }
                paint(row);
            }
        }
        int inputY = y+layout.line-firstLine;
        for (int i = firstLine; i < firstLine+visible; ++i) {
            if (capture.active) controls.add(y,0,w,{Action::caret,static_cast<size_t>(i)});
            Row entry(color,w-int(framed));
            if (framed) entry.add(p.rule,L"│ ");
            entry.add(p.mark,i == firstLine ? L"› " : L"  ");
            auto view = layout.row(text,i);
            if (!view.empty() && IS_HIGH_SURROGATE(view.back())) view.remove_suffix(1);
            if (text.empty()) {
                std::wstring_view label = searching ? L"Search prompts…" : status.followup ? L"Ask a follow-up…" : L"What would you like to work on?";
                if (width(label) > entry.left) label = entry.left >= 13 ? L"Ask Frank…" : L"Ask…";
                entry.clipped(p.muted,label);
            } else entry.add(p.text,view);
            if (framed) entry.edge(p.rule,L"│");
            paint(entry);
        }
        std::wstring_view hint;
        if (!searching && !menu && outputPreview.empty() && cycle.empty())
            hint = command_draft(text) ? L"Enter run · Esc clear" : editHint;
        if (divided) {
            Row lower(color,w-(framed ? 3 : 0));
            if (framed) lower.add(p.rule,L"└");
            if (quiet && text.empty()) hint = {};
            lower.shortcuts(p,{hint},false);
            if (framed) lower.edge(p.rule,hint.empty() ? L"──┘" : L" ─┘");
            paint(lower);
        }
        if (details) {
            Row meta(color,w);
            if (quiet) meta.add(p.success,heading+L" ");
            metadata(meta,status,p,capture.active && !searching ? &controls : nullptr,y);
            paint(meta);
        }
        caretOffset = inputY-top;
        move(0,top);
        print(lastFrame);
        caretX = std::min({textX+layout.column,w,int(info.dwSize.X)-1});
        move(caretX,inputY);
    };
    auto submit = [&] {
        draw(true);
        if (!text.starts_with(L'/') && (history_.empty() || history_.back() != text)) {
            if (history_.size() >= 100) history_.erase(history_.begin());
            history_.push_back(text);
        }
        return narrow(text);
    };
    if (queued && !stop.stop_requested()) return submit();
    BracketedPaste bracketed;
    auto inspect = [&](const char* command) -> std::string {
        pending_ = std::move(text); caret_ = cursor;
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if (GetConsoleScreenBufferInfo(output(),&info)) {
            clear_rows(firstRow,bottom,info); move(0,anchor);
        }
        return command;
    };
    draw(false);
    while (!stop.stop_requested()) {
        auto wait = WaitForSingleObject(input, 100);
        if (wait == WAIT_TIMEOUT) { draw(false,true); continue; }
        INPUT_RECORD event{};
        DWORD n;
        if (wait != WAIT_OBJECT_0 || !ReadConsoleInputW(input, &event, 1, &n)) break;
        if (event.EventType == WINDOW_BUFFER_SIZE_EVENT) {
            controls.cancel(); draw(false,true); continue;
        }
        if (capture.active && event.EventType == MOUSE_EVENT) {
            CONSOLE_SCREEN_BUFFER_INFO info{};
            if (!GetConsoleScreenBufferInfo(output(),&info)) continue;
            if (!controls.current(info)) {
                controls.cancel(); draw(false,true); continue; // ignore stale coordinates after reflow or scroll
            }
            const auto& m = event.Event.MouseEvent;
            auto hit = controls.handle(m);
            if (hit.twice) continue;
            if (hit.scroll) {
                auto count = searching ? hits.size() : matches.size();
                if (count) {
                    auto target = static_cast<int>(selected)+hit.scroll;
                    selected = static_cast<size_t>(std::clamp(target,0,static_cast<int>(count)-1));
                }
                draw(false); continue;
            }
            // Picker actions are local slash commands, not submissions. Return
            // to this draft (even mid-line) after selecting or cancelling.
            KEY_EVENT_RECORD key{};
            key.bKeyDown = TRUE;
            key.wRepeatCount = 1;
            switch (hit.click.action) {
            case Action::model: return inspect("/model");
            case Action::effort: return inspect("/effort");
            case Action::thinking: return inspect("/thinking");
            case Action::changes: return inspect("/browse diff");
            case Action::more: return inspect("/browse tools");
            case Action::caret:
                cursor = layout.at(text,static_cast<int>(hit.click.index),std::max(0,m.dwMousePosition.X-textX));
                goal = -1; cycle.clear(); draw(false); continue;
            case Action::option:
                selected = hit.click.index;
                key.wVirtualKeyCode = searching ? VK_RETURN : VK_TAB;
                break;
            case Action::commands: key.uChar.UnicodeChar = L'/'; break;
            case Action::history: key.uChar.UnicodeChar = 18; break; // Ctrl+R
            case Action::output: key.uChar.UnicodeChar = 15; break; // Ctrl+O
            case Action::close: key.wVirtualKeyCode = VK_ESCAPE; break;
            case Action::send: key.wVirtualKeyCode = VK_RETURN; break;
            default:
                if (hit.repaint) draw(false);
                continue;
            }
            event.EventType = KEY_EVENT;
            event.Event.KeyEvent = key;
        }
        if (event.EventType != KEY_EVENT || !event.Event.KeyEvent.bKeyDown) continue;
        controls.cancel();
        const auto& key = event.Event.KeyEvent;
        wchar_t ch = key.uChar.UnicodeChar;
        if (!searching && shortcut(key,'O')) {
            if (!outputPreview.empty()) outputPreview.clear();
            else outputPreview = lastTool.empty() ? L"No tool result yet." : widen(lastTool);
            cycle.clear();
            draw(false); continue;
        }
        if (key.wVirtualKeyCode == VK_ESCAPE && !outputPreview.empty()) {
            outputPreview.clear(); draw(false); continue;
        }
        if (!searching && shortcut(key,'R')) {
            savedDraft = std::exchange(text,{});
            savedCursor = std::exchange(cursor,0);
            outputPreview.clear(); cycle.clear(); goal = -1;
            searching = true; filter_history(); draw(false); continue;
        }
        if (insert_paste(input,key,stop,text,cursor)) {
            outputPreview.clear();
            if (searching) filter_history();
            cycle.clear(); goal = -1; selected = 0; dismissed = false;
            draw(false); continue;
        }
        bool vertical = key.wVirtualKeyCode == VK_UP || key.wVirtualKeyCode == VK_DOWN;
        if (searching) {
            // Selecting a hit only fills the editor. It cannot run a command,
            // send a request, or turn the search query into a history item.
            if (key.wVirtualKeyCode == VK_ESCAPE) {
                text = std::move(savedDraft); cursor = savedCursor; searching = false;
            } else if (key.wVirtualKeyCode == VK_RETURN || ch == L'\r' || ch == L'\n') {
                if (hits.empty()) continue;
                text = history_[hits[selected].index]; cursor = text.size();
                index = history_.size(); searching = false; dismissed = true;
            } else if (vertical || shortcut(key,'R')) {
                if (hits.empty()) continue;
                selected = (selected + (key.wVirtualKeyCode == VK_UP ? hits.size()-1 : 1)) % hits.size();
            } else {
                if (!edit_key(key,text,cursor)) continue;
                filter_history();
            }
            if (!searching) selected = 0;
            draw(false); continue;
        }
        if (!vertical) goal = -1;
        if (!outputPreview.empty() && (vertical || key.wVirtualKeyCode == VK_TAB || key.wVirtualKeyCode == VK_RETURN ||
                                      key.wVirtualKeyCode == VK_DELETE || key.wVirtualKeyCode == VK_BACK || ch)) {
            outputPreview.clear();
            draw(false);
        }
        if (key.wVirtualKeyCode == VK_ESCAPE && !cycle.empty()) {
            text = prefix; cursor = text.size(); cycle.clear();
            selected = 0; dismissed = false; draw(false); continue;
        }
        if (key.wVirtualKeyCode != VK_TAB) cycle.clear();
        if (menuVisible && vertical) {
            selected = (selected + (key.wVirtualKeyCode == VK_UP ? matches.size()-1 : 1)) % matches.size();
            draw(false); continue;
        }
        if (menuVisible && key.wVirtualKeyCode == VK_ESCAPE) {
            dismissed = true; draw(false); continue;
        }
        // Tab and Enter share the exact same ranking. Enter can only run a
        // command already present in the draft; accepting a different one
        // first fills it and waits for another key.
        auto complete = [&] {
            if (cycle.empty()) {
                if (cursor != text.size()) return;
                cycle = menuVisible ? matches : search_commands(text);
                if (cycle.empty()) return;
                prefix = text;
                completion = menuVisible ? selected : 0;
            }
            text = cycle[completion]->name;
            completion = (completion+1)%cycle.size();
            cursor = text.size(); selected = 0; dismissed = true;
            draw(false);
        };
        if (key.wVirtualKeyCode == VK_RETURN || ch == L'\r' || ch == L'\n') {
            if ((key.dwControlKeyState & SHIFT_PRESSED) || ch == L'\n') {
                text.insert(cursor++, 1, L'\n');
            } else {
                if (text.find_first_not_of(L" \t\n") == text.npos) continue;
                if (menuVisible && matches[selected]->name != text) {
                    complete(); continue;
                }
                return submit();
            }
        } else if (key.wVirtualKeyCode == VK_TAB) {
            complete(); continue;
        } else if (vertical) {
            bool up = key.wVirtualKeyCode == VK_UP;
            int target = layout.line + (up ? -1 : 1);
            if (target >= 0 && target < layout.count()) {
                if (goal < 0) goal = layout.column;
                cursor = layout.at(text,target,goal);
            } else {
                if (up ? index == 0 : index == history_.size()) continue;
                if (index == history_.size()) { draft = text; draftCursor = cursor; }
                if (up) --index; else ++index;
                text = index == history_.size() ? draft : history_[index];
                cursor = index == history_.size() ? draftCursor : text.size();
                goal = -1;
            }
        } else if (!edit_key(key,text,cursor)) continue;
        selected = 0;
        dismissed = false;
        draw(false);
    }
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (firstRow >= 0 && GetConsoleScreenBufferInfo(output(), &info)) {
        if (lastBufferWidth != info.dwSize.X || lastBufferHeight != info.dwSize.Y) relocate(info);
        clear_rows(firstRow,bottom,info);
        move(0,anchor);
    }
    throw Cancelled{};
}
} // namespace fh::cli
