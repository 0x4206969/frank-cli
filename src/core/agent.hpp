#pragma once
#include "fh.hpp"
#include <chrono>
#include <optional>

namespace fh {
struct Prices {
    double input, cached, output, write; // USD per million tokens
};
struct ContextPolicy {
    int64_t window = 0, threshold = 0, reserve = 16384, keep = 20000;
    bool enabled = false;
    int64_t limit() const;
};
struct Options {
    std::string model;
    std::string instructions;
    fs::path session;
    static constexpr unsigned unlimited_turns = 1'000'000'000; // FreeHand's null max_turns sentinel
    unsigned max_turns = 1000;
    int timeout_s = 120;
    std::optional<Prices> prices;
    std::optional<Prices> long_prices;
    int64_t long_above = 272'000;
    std::optional<double> max_cost;
    std::string api = "responses";
    bool paper = false;
    // Fresh headless trials start before loading config, provider and session state.
    std::optional<std::chrono::steady_clock::time_point> paper_start;
    int64_t control_window = 0; // Appendix E: headless Responses-only ablation.
    bool interactive = false;
    bool detailed_summary = false;
    bool chatgpt = false;
    std::string thinking = "high";
    ContextPolicy context;
    std::function<std::vector<std::string>()> take_steering;
    Json attachments = Json::array();
};
std::string base_model(std::string_view model);
void apply_model_prices(Options& opts);
Json tool_specs(std::string_view user, bool interactive);
std::string truncate_middle(std::string text, size_t limit, std::string_view path);
void configure_request(Json& request, const Options& opts);
Json request_for(const Options& opts, const Json& history);
// Keep the full provider response for validation. Only its replayable fields
// belong in the persisted transcript and subsequent stateless calls.
Json response_history(const Options& opts, const Json& output);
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
    int64_t last_round_ms_ = 0;
    std::string usage_line() const;
public:
    Meter(Json& meta, const Options& opts, Clock::time_point now);
    void account(const Json& usage, bool summary = false);
    void update(Clock::time_point now);
    std::string line() const;
    std::string close_round();
    std::string budget_stop() const;
};

Json message(std::string_view role, std::string_view text);
class Workspace;
Result submit(const Options& opts, std::string text, ISessionStore& store, IProvider& provider,
              IShell& shell, std::stop_token stop, const Sink& emit,
              const std::function<void(std::string_view)>& on_reply = {},
              const std::function<Workspace&()>& open_workspace = {});
} // namespace fh
