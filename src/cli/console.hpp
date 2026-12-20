#pragma once
#include <mutex>
#include <chrono>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace fh::cli {
// Own a single transient row below the cursor. Never put control sequences
// from the provider, tool output, or user input into the console stream.
class Footer {
    bool enabled_, color_;
    std::mutex mutex_;
    std::wstring label_;
    short row_ = -1, width_ = 0;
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

class Editor {
    std::vector<std::wstring> history_;
public:
    void recall(std::vector<std::wstring> history) { history_ = std::move(history); }
    std::string read(std::stop_token stop, Footer& footer, const std::string& status);
};
} // namespace fh::cli
