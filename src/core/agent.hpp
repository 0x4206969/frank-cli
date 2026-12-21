#pragma once
#include "fh.hpp"
#include <chrono>
#include <optional>

namespace fh {
struct Prices {
    double input, cached, output, write; // USD per million tokens
};
struct Options {
    std::string model;
    std::string instructions;
    fs::path session;
    unsigned max_turns = 1000;
    int timeout_s = 120;
    std::optional<Prices> prices;
    std::optional<Prices> long_prices;
    std::optional<double> max_cost;
    std::string api = "responses";
    bool paper = false;
    int64_t control_window = 0; // Appendix E: headless Responses-only ablation.
    bool interactive = false;
    bool chatgpt = false;
    std::string thinking = "default";
    std::string verbosity = "normal";
    int64_t auto_trim_tokens = 0;
};
struct Result {
    std::string status, summary;
    int exit_code() const {
        return status == "done" ? 0 : status == "interrupted" ? 130 : 1;
    }
};

using Clock = std::chrono::steady_clock;
class Meter {
    Json& meta_;
    const Options& opts_;
    Clock::time_point start_;
    int64_t previous_ms_;
public:
    Meter(Json& meta, const Options& opts, Clock::time_point now);
    void account(const Json& usage);
    void update(Clock::time_point now);
    std::string line() const;
    std::string budget_stop() const;
};

Json message(std::string_view role, std::string_view text);
class Workspace;
Result submit(const Options& opts, std::string text, ISessionStore& store, IProvider& provider,
              IShell& shell, std::stop_token stop, const Sink& emit,
              const std::function<void(std::string_view)>& on_reply = {}, Workspace* workspace = nullptr,
              const std::function<std::string()>& retrieve = {});
} // namespace fh
