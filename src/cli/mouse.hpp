#pragma once
#include <windows.h>
#include <cstddef>
#include <utility>
#include <vector>

namespace fh::cli {
// The default leaves the editor alone and retains the viewer's original wheel support.
enum class MouseMode { standard, on, off };

// ConPTY translates this combination to terminal mouse reporting. Keep Win32
// records (not raw VT input), and release capture before a regular line prompt.
class MouseCapture {
    HANDLE input_;
    DWORD original_ = 0;
public:
    bool active = false;
    explicit MouseCapture(bool requested) : input_(GetStdHandle(STD_INPUT_HANDLE)) {
        if (!requested || !GetConsoleMode(input_,&original_)) return;
        DWORD flags = (original_ | ENABLE_EXTENDED_FLAGS | ENABLE_MOUSE_INPUT) &
                      ~(ENABLE_QUICK_EDIT_MODE | ENABLE_VIRTUAL_TERMINAL_INPUT);
        active = SetConsoleMode(input_,flags) != FALSE;
        // Some console hosts can apply part of an invalid mode before failing.
        if (!active) SetConsoleMode(input_,original_);
    }
    ~MouseCapture() { if (active) SetConsoleMode(input_,original_); }
    MouseCapture(const MouseCapture&) = delete;
    MouseCapture& operator=(const MouseCapture&) = delete;
};

enum class Action { none, caret, option, commands, history, output, more, changes,
                    model, effort, thinking, send, close, steer, queue, stop, open };
struct Target {
    Action action = Action::none;
    size_t index = 0;
    bool operator==(const Target&) const = default;
};

// Only the renderer registers controls. Never infer a command from terminal
// contents, including arbitrary tool output or text in the draft.
class MouseMap {
public:
    struct Span { int row, left, end; Target target; };
private:
    std::vector<Span> spans_;
    SMALL_RECT window_{};
    COORD buffer_{};
    Target down_, hover_;
    int wheel_ = 0;
public:
    void cancel() { down_ = hover_ = {}; wheel_ = 0; }
    void reset() { spans_.clear(); cancel(); }
    bool current(const CONSOLE_SCREEN_BUFFER_INFO& info) const {
        auto r = info.srWindow;
        return window_.Left == r.Left && window_.Right == r.Right && window_.Top == r.Top &&
               window_.Bottom == r.Bottom && buffer_.X == info.dwSize.X && buffer_.Y == info.dwSize.Y;
    }
    void begin(const CONSOLE_SCREEN_BUFFER_INFO& info) {
        if (!current(info)) reset();
        spans_.clear(); window_ = info.srWindow; buffer_ = info.dwSize;
    }
    void add(int row, int left, int end, Target target) {
        if (end > left) spans_.push_back({row,left,end,target});
    }
    bool hot(Target target) const { return hover_ == target; }
    const Span* highlight() const {
        for (const auto& span : spans_) if (hot(span.target)) return &span;
        return nullptr;
    }
    struct Event { Target click; bool repaint = false; bool twice = false; int scroll = 0; };
    Event handle(const MOUSE_EVENT_RECORD& m) {
        Event event{};
        auto point = m.dwMousePosition;
        Target hit;
        if (!(m.dwControlKeyState & (SHIFT_PRESSED | LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED |
                                     LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED))) {
            for (const auto& s : spans_) {
                if (s.row == point.Y && s.left <= point.X && point.X < s.end) { hit = s.target; break; }
            }
        }
        if (m.dwEventFlags == MOUSE_MOVED) {
            if (down_ != hit) down_ = {};
            if (hit.action == Action::caret) hit = {};
            event.repaint = std::exchange(hover_,hit) != hit;
        } else if (m.dwEventFlags == MOUSE_WHEELED) {
            down_ = {};
            if (hit.action == Action::option) {
                wheel_ += static_cast<SHORT>(HIWORD(m.dwButtonState));
                event.scroll = -(wheel_ / WHEEL_DELTA);
                wheel_ %= WHEEL_DELTA;
            }
        } else if (m.dwButtonState == FROM_LEFT_1ST_BUTTON_PRESSED && m.dwEventFlags == DOUBLE_CLICK) {
            down_ = {};
            if (hit.action == Action::option) { event.click = hit; event.twice = true; }
        } else if (!m.dwEventFlags && m.dwButtonState == FROM_LEFT_1ST_BUTTON_PRESSED) {
            down_ = hit;
        } else {
            if (!m.dwEventFlags && !m.dwButtonState && hit == down_) event.click = hit;
            down_ = {};
        }
        return event;
    }
};
} // namespace fh::cli
