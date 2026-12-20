#include "cli/console.hpp"
#include "fh.hpp"
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <format>

namespace fh::cli {
namespace {
HANDLE output() { return GetStdHandle(STD_ERROR_HANDLE); }
void print(std::wstring_view text) {
    DWORD n;
    WriteConsoleW(output(), text.data(), static_cast<DWORD>(text.size()), &n, nullptr);
}
constexpr std::wstring_view commands[] = {L"/help", L"/context", L"/history", L"/handoff", L"/restart", L"/update", L"/improve", L"/memory", L"/browse", L"/theme", L"/resume", L"/sessions", L"/login", L"/logout", L"/model", L"/new",
    L"/branch", L"/snapshot", L"/snapshots", L"/filehistory", L"/changes", L"/review", L"/diff", L"/undo", L"/redo", L"/restore",
    L"/prompt", L"/runtime", L"/performance", L"/persist", L"/quit", L"/status", L"/thinking", L"/timeline", L"/tools", L"/trust"};
std::wstring paste() {
    if (!OpenClipboard(nullptr)) return {};
    struct Close { ~Close() { CloseClipboard(); } } close;
    auto data = GetClipboardData(CF_UNICODETEXT);
    if (!data || GlobalSize(data) > 1024*1024) return {};
    auto chars = static_cast<const wchar_t*>(GlobalLock(data));
    if (!chars) return {};
    std::wstring text(chars,wcsnlen(chars,GlobalSize(data)/sizeof(wchar_t)));
    GlobalUnlock(data);
    std::erase(text,L'\r');
    std::erase_if(text,[](wchar_t c){ return c < 32 && c != L'\n'; });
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
} // namespace

Footer::Footer(bool enabled, bool color) : enabled_(enabled), color_(color) {
    if (enabled) worker_ = std::jthread([this](std::stop_token stop) {
        while (!stop.stop_requested()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            std::lock_guard lock(mutex_);
            if (busy_ && row_ >= 0) paint(false);
        }
    });
}
Footer::~Footer() { hide(); }

void Footer::paint(bool clear) {
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(output(), &info) || row_ >= info.dwSize.Y) return;
    short length = (std::min)(width_, info.dwSize.X);
    if (length <= 0) return;
    WORD attr = info.wAttributes;
    if (color_ && !clear) attr = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY | BACKGROUND_BLUE;
    std::vector<CHAR_INFO> cells(length, CHAR_INFO{{L' '}, attr});
    if (!clear) {
        if (busy_) cells[0].Char.UnicodeChar = L"⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏"[frame_++ % 10];
        auto label = label_;
        if (busy_) {
            auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started_);
            label = std::format(L"{:.1f}s  {}", elapsed.count(), label_);
        }
        for (size_t i = 0; i < label.size() && i+2 < cells.size(); ++i)
            if (label[i] >= L' ') cells[i+2].Char.UnicodeChar = label[i];
    }
    SMALL_RECT rect{0, row_, static_cast<short>(length-1), row_};
    WriteConsoleOutputW(output(), cells.data(), {length, 1}, {0,0}, &rect);
}

void Footer::hide() {
    std::lock_guard lock(mutex_);
    if (row_ >= 0) paint(true);
    row_ = -1;
    busy_ = false;
}
void Footer::show(const std::string& label, bool busy) {
    if (!enabled_) return;
    std::lock_guard lock(mutex_);
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(output(), &info) || info.dwSize.Y < 2) return;
    if (info.dwCursorPosition.Y >= info.srWindow.Bottom) {
        auto x = info.dwCursorPosition.X;
        print(L"\n");
        if (!GetConsoleScreenBufferInfo(output(), &info) || !info.dwCursorPosition.Y) return;
        info.dwCursorPosition.X = x;
        --info.dwCursorPosition.Y;
        SetConsoleCursorPosition(output(), info.dwCursorPosition);
    }
    width_ = info.dwSize.X;
    row_ = static_cast<short>(info.dwCursorPosition.Y + 1);
    label_ = widen(label);
    busy_ = busy;
    if (busy) started_ = std::chrono::steady_clock::now();
    paint(false);
}

std::string Editor::read(std::stop_token stop, Footer& footer, const std::string& status) {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    std::wstring text, draft, prefix;
    size_t cursor = 0, index = history_.size(), completion = 0;
    // Draw a horizontally scrolling view of the draft; show embedded newlines
    // as return arrows. Echo the actual multiline prompt on submission.
    auto draw = [&](bool submit) {
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if (!GetConsoleScreenBufferInfo(output(), &info) || info.dwSize.X < 6) return;
        DWORD n;
        COORD origin{2, info.dwCursorPosition.Y};
        FillConsoleOutputCharacterW(output(), L' ', info.dwSize.X-2, origin, &n);
        SetConsoleCursorPosition(output(), origin);
        if (submit) { print(text); print(L"\n"); return; }
        const size_t width = info.dwSize.X-4;
        size_t first = cursor > width ? cursor-width : 0;
        if (first < text.size() && IS_LOW_SURROGATE(text[first])) ++first;
        auto view = text.substr(first, width);
        if (!view.empty() && IS_HIGH_SURROGATE(view.back())) view.pop_back();
        std::replace(view.begin(), view.end(), L'\n', L'↵');
        print(view);
        SetConsoleCursorPosition(output(), {static_cast<short>(2 + cursor - first), origin.Y});
    };
    footer.show(status);
    while (!stop.stop_requested()) {
        auto wait = WaitForSingleObject(input, 100);
        if (wait == WAIT_TIMEOUT) continue;
        INPUT_RECORD event{};
        DWORD n;
        if (wait != WAIT_OBJECT_0 || !ReadConsoleInputW(input, &event, 1, &n)) break;
        if (event.EventType == WINDOW_BUFFER_SIZE_EVENT) {
            footer.hide(); draw(false); footer.show(status); continue;
        }
        if (event.EventType != KEY_EVENT || !event.Event.KeyEvent.bKeyDown) continue;
        const auto& key = event.Event.KeyEvent;
        wchar_t ch = key.uChar.UnicodeChar;
        if (key.wVirtualKeyCode != VK_TAB) completion = 0;
        if (key.wVirtualKeyCode == VK_RETURN || ch == L'\r' || ch == L'\n') {
            if ((key.dwControlKeyState & SHIFT_PRESSED) || ch == L'\n') {
                text.insert(cursor++, 1, L'\n');
            } else {
                if (text.find_first_not_of(L" \t\n") == text.npos) continue;
                footer.hide(); draw(true);
                if (!text.starts_with(L'/') && (history_.empty() || history_.back() != text)) {
                    if (history_.size() >= 100) history_.erase(history_.begin());
                    history_.push_back(text);
                }
                return narrow(text);
            }
        } else if (ch == 22 || (key.wVirtualKeyCode == VK_INSERT && (key.dwControlKeyState & SHIFT_PRESSED))) {
            auto value = paste();
            text.insert(cursor,value); cursor += value.size();
        } else if (key.wVirtualKeyCode == VK_TAB && text.starts_with(L'/')) {
            if (!completion) prefix = text;
            for (size_t i = 0; i < std::size(commands); ++i) {
                auto name = commands[completion++ % std::size(commands)];
                if (name.starts_with(prefix)) { text = name; cursor = text.size(); break; }
            }
        } else if (key.wVirtualKeyCode == VK_UP || key.wVirtualKeyCode == VK_DOWN) {
            if (index == history_.size()) draft = text;
            if (key.wVirtualKeyCode == VK_UP && index) --index;
            if (key.wVirtualKeyCode == VK_DOWN && index < history_.size()) ++index;
            text = index == history_.size() ? draft : history_[index];
            cursor = text.size();
        } else if (key.wVirtualKeyCode == VK_LEFT) cursor = previous(text, cursor);
        else if (key.wVirtualKeyCode == VK_RIGHT) cursor = next(text, cursor);
        else if (key.wVirtualKeyCode == VK_HOME) cursor = 0;
        else if (key.wVirtualKeyCode == VK_END) cursor = text.size();
        else if (key.wVirtualKeyCode == VK_ESCAPE) { text.clear(); cursor = 0; }
        else if (key.wVirtualKeyCode == VK_DELETE) text.erase(cursor, next(text, cursor)-cursor);
        else if (key.wVirtualKeyCode == VK_BACK || ch == L'\b') {
            auto pos = previous(text, cursor); text.erase(pos, cursor-pos); cursor = pos;
        } else if (ch >= L' ' && ch != 127) {
            text.insert(cursor, key.wRepeatCount, ch); cursor += key.wRepeatCount;
        } else continue;
        draw(false);
    }
    footer.hide();
    throw Cancelled{};
}
} // namespace fh::cli
