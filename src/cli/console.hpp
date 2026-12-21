#pragma once
#include <condition_variable>
#include <mutex>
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

// Own a single transient row below the cursor. Never put control sequences
// from the provider, tool output, or user input into the console stream.
class Footer {
    bool enabled_, color_;
    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::wstring label_;
    short row_ = -1;
    unsigned frame_ = 0;
    std::chrono::steady_clock::time_point started_;
    bool busy_ = false;
    std::jthread worker_;
    void paint(bool clear);
public:
    Footer(bool enabled, bool color);
    ~Footer();
    void show(const std::string& label, bool busy = false);
    void hide();
};

int browse(const std::string& title, const std::vector<std::string>& rows,
           int selected, std::stop_token stop);

struct PromptStatus {
    std::string model, effort, project, branch, mode, usage, outcome;
    int64_t context = 0, trim = 0;
    bool failed = false, followup = false;
};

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
    void header(const std::string& project, std::string_view version, std::string_view connection) const;
    void operation(const std::string& name, const std::string& result) const;
    void changes(const Workspace& workspace) const;
    void diff_line(std::string_view text) const;
};

class Editor {
    std::vector<std::wstring> history_;
public:
    void recall(std::vector<std::wstring> history) { history_ = std::move(history); }
    std::string read(std::stop_token stop, const ConsoleStyle& style, const PromptStatus& status);
};
} // namespace fh::cli
