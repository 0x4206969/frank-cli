#include "cli/console.hpp"
#include <windows.h>
#include "fh.hpp"
#include <algorithm>
#include <climits>
#include <cwctype>
#include <vector>

namespace fh::cli {
namespace {
struct Console {
    HANDLE input = INVALID_HANDLE_VALUE, original = INVALID_HANDLE_VALUE;
    HANDLE screen = INVALID_HANDLE_VALUE;
    DWORD mode = 0;
    bool changed = false, active = false;
    ~Console() {
        if (active) SetConsoleActiveScreenBuffer(original);
        if (changed) SetConsoleMode(input, mode);
        for (HANDLE h : {screen, original, input})
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    bool open(MouseMode mouse) {
        constexpr DWORD access = GENERIC_READ | GENERIC_WRITE;
        constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE;
        input = CreateFileW(L"CONIN$", access, share, nullptr, OPEN_EXISTING, 0, nullptr);
        original = CreateFileW(L"CONOUT$", access, share, nullptr, OPEN_EXISTING, 0, nullptr);
        if (original == INVALID_HANDLE_VALUE || !GetConsoleMode(input, &mode)) return false;
        screen = CreateConsoleScreenBuffer(access, share, nullptr, CONSOLE_TEXTMODE_BUFFER, nullptr);
        if (screen == INVALID_HANDLE_VALUE) return false;
        DWORD flags = (mode | ENABLE_EXTENDED_FLAGS | ENABLE_MOUSE_INPUT | ENABLE_WINDOW_INPUT)
            & ~(ENABLE_QUICK_EDIT_MODE | ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT |
                ENABLE_PROCESSED_INPUT | ENABLE_VIRTUAL_TERMINAL_INPUT);
        if (mouse == MouseMode::off) flags = (flags & ~ENABLE_MOUSE_INPUT) | (mode & ENABLE_QUICK_EDIT_MODE);
        changed = true;
        if (!SetConsoleMode(input, flags)) return false;
        CONSOLE_CURSOR_INFO cursor{25, FALSE};
        SetConsoleCursorInfo(screen, &cursor);
        active = SetConsoleActiveScreenBuffer(screen) != FALSE;
        return active;
    }
};
}

int browse(const std::string& title, const std::vector<std::string>& rows,
           int selected, std::stop_token stop, MouseMode mouse) {
    auto check = [&] { if (stop.stop_requested()) throw Cancelled(); };
    check();
    if (rows.size() > INT_MAX) return -1;
    std::wstring heading = fh::widen(title), filter;
    std::vector<std::wstring> lines;
    std::vector<int> matches;
    lines.reserve(rows.size());
    for (const auto& row : rows) {
        check();
        lines.push_back(fh::widen(row));
    }
    int pos = 0, top = 0, page = 1, wheel = 0;
    int lastClick = -1;
    ULONGLONG clickedAt = 0;
    auto rebuild = [&](int keep) {
        matches.clear();
        for (int i = 0; i < static_cast<int>(lines.size()); ++i) {
            check();
            const auto& s = lines[i];
            if (filter.empty() || std::search(s.begin(), s.end(), filter.begin(), filter.end(),
                [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); }) != s.end())
                matches.push_back(i);
        }
        auto it = std::find(matches.begin(), matches.end(), keep);
        pos = it == matches.end() ? 0 : static_cast<int>(it - matches.begin());
        top = 0;
    };
    rebuild(selected);
    Console con;
    MouseMap controls;
    if (!con.open(mouse)) throw std::runtime_error("Full-screen browser unavailable; use explicit command arguments.");
    const bool color = !GetEnvironmentVariableW(L"NO_COLOR",nullptr,0);
    bool dirty = true;
    SMALL_RECT last{};
    size_t offset = 0;
    for (;;) {
        check();
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if (!GetConsoleScreenBufferInfo(con.screen, &info)) return -1;
        auto rect = info.srWindow;
        int w = rect.Right - rect.Left + 1, h = rect.Bottom - rect.Top + 1;
        if (w <= 0 || h <= 0 || w * h > 2000000 || w > SHRT_MAX || h > SHRT_MAX) return -1;
        int count = static_cast<int>(matches.size());
        page = std::max(1, h - 2);
        if (dirty || rect.Left != last.Left || rect.Top != last.Top ||
            rect.Right != last.Right || rect.Bottom != last.Bottom) {
            if (!controls.current(info)) lastClick = -1;
            controls.begin(info);
            top = std::clamp(top, std::max(0, pos - page + 1), pos);
            top = std::min(top, std::max(0, count - page));
            std::vector<CHAR_INFO> cells(static_cast<size_t>(w) * h);
            const WORD normal = info.wAttributes;
            const WORD emphasis = color && !(normal & 0xF0) ? WORD(normal | FOREGROUND_INTENSITY) : normal;
            // No reverse-video or blue status strip. Selection must also be
            // visible on a monochrome console, independent of diff colors.
            auto draw = [&](int y, std::wstring_view s, WORD attr, int indent = 0, bool current = false) {
                for (int x = 0; x < w; ++x) {
                    auto& cell = cells[static_cast<size_t>(y) * w + x];
                    int column = x-indent;
                    wchar_t c = column >= 0 && static_cast<size_t>(column) < s.size() ? s[column] : L' ';
                    if (current && !x) c = L'→';
                    cell.Char.UnicodeChar = c < 32 || (c >= 127 && c <= 159) ? L' ' : c;
                    cell.Attributes = attr;
                }
            };
            for (int y = 0; y < h - 2; ++y) {
                int i = top + y;
                bool current = i == pos && i < count;
                auto line = i < count ? std::wstring_view(lines[matches[i]]) : std::wstring_view{};
                WORD attr = current ? emphasis : normal;
                if (color && !(normal & 0xF0)) {
                    if (line.starts_with(L'+')) attr = 0x0A;
                    if (line.starts_with(L'-')) attr = 0x0C;
                }
                if (mouse == MouseMode::on && i < count) {
                    Target target{Action::option,static_cast<size_t>(i)};
                    controls.add(rect.Top+y,rect.Left,rect.Right+1,target);
                }
                draw(y,line.substr(std::min(offset,line.size())),attr,2,current);
            }
            if (!count && h >= 3) draw(0,L"  No matches",normal);
            if (h >= 2) {
                auto label = L"  " + std::to_wstring(count ? pos+1 : 0) + L"/" + std::to_wstring(count) + L"  " + heading;
                std::wstring_view keys = L"Enter select · Esc back";
                if (mouse == MouseMode::on) {
                    label.resize(w,L' ');
                    int edge = w;
                    auto button = [&](Action action, std::wstring_view caption) {
                        int n = static_cast<int>(caption.size());
                        if (edge < n) return;
                        edge -= n;
                        label.replace(edge,n,caption);
                        if (edge) label[edge-1] = L' ';
                        controls.add(rect.Bottom-1,rect.Left+edge,rect.Left+edge+n,{action});
                    };
                    if (count && w >= 15) button(Action::open,L"[Select]");
                    if (edge < w) --edge;
                    button(Action::close,L"[Back]");
                } else if (label.size()+keys.size()+2 <= static_cast<size_t>(w)) {
                    label.resize(w-keys.size(),L' '); label += keys;
                }
                draw(h-2,label,normal);
            }
            std::wstring prompt = L"› Filter  " + filter;
            draw(h-1,std::wstring_view(prompt).substr(prompt.size() > static_cast<size_t>(w) ? prompt.size()-w : 0),emphasis);
            if (mouse == MouseMode::on && color) {
                if (auto hot = controls.highlight()) {
                    for (int x = hot->left; x < hot->end; ++x)
                        cells[(hot->row-rect.Top)*w+x-rect.Left].Attributes |= COMMON_LVB_REVERSE_VIDEO;
                }
            }
            last = rect;
            COORD size{static_cast<SHORT>(w), static_cast<SHORT>(h)};
            if (!WriteConsoleOutputW(con.screen, cells.data(), size, {0, 0}, &rect)) {
                if (GetLastError() != ERROR_INVALID_PARAMETER) return -1;
                dirty = true;
            } else dirty = false;
        }
        DWORD wait = WaitForSingleObject(con.input, 50);
        if (wait == WAIT_TIMEOUT) continue;
        INPUT_RECORD event{};
        DWORD n = 0;
        if (wait != WAIT_OBJECT_0 || !ReadConsoleInputW(con.input, &event, 1, &n)) return -1;
        if (!n) continue;
        check();
        long long next = pos;
        if (event.EventType == MOUSE_EVENT && mouse != MouseMode::off) {
            CONSOLE_SCREEN_BUFFER_INFO now{};
            if (dirty || !GetConsoleScreenBufferInfo(con.screen,&now) || !controls.current(now)) continue;
            const auto& m = event.Event.MouseEvent;
            if (m.dwEventFlags == MOUSE_WHEELED) {
                wheel += static_cast<SHORT>(HIWORD(m.dwButtonState));
                next -= 3 * (wheel / WHEEL_DELTA);
                wheel %= WHEEL_DELTA;
                lastClick = -1;
                controls.reset();
            } else if (mouse == MouseMode::on) {
                auto hit = controls.handle(m);
                if (hit.click.action == Action::close) return -1;
                if (hit.click.action == Action::open && count) return matches[pos];
                if (hit.click.action == Action::option) {
                    next = static_cast<int>(hit.click.index);
                    // ConPTY can send two ordinary clicks instead of DOUBLE_CLICK.
                    auto nowMs = GetTickCount64();
                    if (lastClick == next && (hit.twice || nowMs-clickedAt <= GetDoubleClickTime()))
                        return matches[static_cast<size_t>(next)];
                    lastClick = static_cast<int>(next);
                    clickedAt = nowMs;
                } else if (!hit.repaint) continue;
            } else continue;
        } else if (event.EventType == KEY_EVENT && event.Event.KeyEvent.bKeyDown) {
            lastClick = -1;
            controls.reset();
            const auto& k = event.Event.KeyEvent;
            int repeat = std::max(1, static_cast<int>(k.wRepeatCount));
            wchar_t c = k.uChar.UnicodeChar;
            if (c == 3) return -1;
            switch (k.wVirtualKeyCode) {
            case VK_ESCAPE: return -1;
            case VK_RETURN: if (count) return matches[pos]; continue;
            case VK_UP: next -= repeat; break;
            case VK_DOWN: next += repeat; break;
            case VK_PRIOR: next -= 1LL * page * repeat; break;
            case VK_NEXT: next += 1LL * page * repeat; break;
            case VK_LEFT: offset -= std::min<size_t>(offset,16); break;
            case VK_RIGHT: if (count && offset+16 < lines[matches[pos]].size()) offset += 16; break;
            case VK_HOME: offset = 0; next = 0; break;
            case VK_END: next = count - 1; break;
            default:
                if (k.wVirtualKeyCode == VK_BACK) filter.resize(filter.size() - std::min<size_t>(repeat, filter.size()));
                else if (c >= 32 && !(c >= 127 && c <= 159)) filter.append(std::min<size_t>(repeat,256-filter.size()), c);
                else continue;
                rebuild(count ? matches[pos] : -1);
                dirty = true;
                continue;
            }
        } else if (event.EventType != WINDOW_BUFFER_SIZE_EVENT) continue;
        pos = static_cast<int>(std::clamp<long long>(next, 0, std::max(0, count - 1)));
        dirty = true;
    }
}
} // namespace fh::cli
