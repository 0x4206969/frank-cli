#pragma once
#include "cli/mouse.hpp"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <functional>
#include <cstdint>
#include <string_view>
#include <chrono>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace fh { class Workspace; }

namespace fh::cli {
enum class Ink;
struct Palette;
const wchar_t* titanium_ink(Ink ink);

struct PromptStatus {
    std::string model, effort, project, branch, mode, usage, outcome;
    std::string summaries;
    int64_t context = 0;
    std::chrono::steady_clock::time_point turnStart{};
    bool failed = false, followup = false;
};

// Share the bottom status line with the editor. Activity occupies the row
// above it; neither belongs to the scrolling transcript.
class Footer {
    bool enabled_, color_;
    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::wstring label_, preview_, toolOutput_;
    bool runningTool_ = false, peek_ = false;
    PromptStatus status_;
    int row_ = -1, bottom_ = -1, width_ = 0;
    unsigned frame_ = 0;
    std::chrono::steady_clock::time_point started_;
    size_t queued_ = 0;
    bool busy_ = false, command_ = false;
    bool mouse_ = false;
    MouseMap controls_;
    std::jthread worker_;
    void paint(bool force = false);
    void erase();
public:
    Footer(bool enabled, bool color);
    ~Footer();
    void show(const PromptStatus& status, const std::string& label, bool busy = false, bool tool = false);
    void tool_output(std::string_view text);
    void toggle_preview();
    void mouse(bool enabled);
    Action point(const MOUSE_EVENT_RECORD& event);
    [[nodiscard]] std::unique_lock<std::mutex> before_text(std::string_view text);
    void preview(std::wstring_view text, size_t cursor, size_t queued);
    void hide();
};

int browse(const std::string& title, const std::vector<std::string>& rows,
           int selected, std::stop_token stop, MouseMode mouse);

// Own the output mode only while the interactive editor is active.
class ConsoleStyle {
    unsigned long original_ = 0;
    bool vt_ = false, contrast_ = false, violet_ = false;
public:
    explicit ConsoleStyle(bool color);
    ~ConsoleStyle();
    ConsoleStyle(const ConsoleStyle&) = delete;
    ConsoleStyle& operator=(const ConsoleStyle&) = delete;
    void theme(std::string_view name) {
        contrast_ = name == "contrast";
        violet_ = name == "violet";
    }
    const Palette& palette() const;
    bool styled() const { return vt_ && !contrast_; }
    void header(const std::string& project, const std::string& branch, std::string_view version, std::string_view connection) const;
    void operation(const std::string& name, const std::string& result) const;
    void turn(int64_t number, size_t actions, size_t failed, bool replied, std::chrono::milliseconds elapsed,
              std::chrono::milliseconds task) const;
    void changes(const Workspace& workspace) const;
    void diff_line(std::string_view text) const;
};

class Editor {
    std::vector<std::wstring> history_;
    struct Pending { std::wstring text; bool steer; };
    std::deque<Pending> queue_;
    std::mutex inbox_;
    std::deque<std::wstring> review_;
    std::wstring pending_;
    size_t caret_ = 0;
public:
    MouseMode mouse = MouseMode::standard;
    std::vector<std::string> take_steering(Footer& footer);
    void while_working(Footer& footer, std::stop_source cancel, const std::function<void()>& work);
    void recall(std::vector<std::wstring> history) { history_ = std::move(history); }
    std::string read(std::stop_token stop, const ConsoleStyle& style, const PromptStatus& status, bool advance, std::string_view lastTool);
};
} // namespace fh::cli
