#include "core/agent.hpp"
#include <algorithm>
#include <cmath>
#include <charconv>
#include <iomanip>
#include <format>
#include <sstream>

namespace fh {
namespace {
int64_t count(const Json& value, const char* key) {
    auto it = value.find(key);
    if (it == value.end() || !it->is_number_integer()) return 0;
    return std::max<int64_t>(0, it->get<int64_t>());
}
std::string grouped(int64_t n) {
    auto value = std::to_string(n);
    for (size_t i = value.size(); i > 3; i -= 3) value.insert(i - 3, 1, ',');
    return value;
}
std::string clock_stamp(int64_t epoch_ms) {
    using namespace std::chrono;
    return std::format("{:%F %T} UTC", sys_seconds{seconds{epoch_ms / 1000}});
}
} // namespace

Meter::Meter(Json& meta, const Options& opts, Clock::time_point now)
    : meta_(meta), opts_(opts), start_(now), previous_ms_(count(meta, "elapsed_ms")) {}

void Meter::update(Clock::time_point now) {
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - start_);
    meta_["elapsed_ms"] = previous_ms_ + elapsed.count();
    if (opts_.paper) {
        const double seconds = static_cast<double>(previous_ms_) / 1000 + std::chrono::duration<double>(now - start_).count();
        meta_["elapsed_s"] = std::nearbyint(seconds * 10) / 10;
    }
}

void Meter::account(const Json& usage, bool summary) {
    auto input = count(usage, "input_tokens");
    auto output = count(usage, "output_tokens");
    auto details = usage.is_object() ? usage.value("input_tokens_details", Json{}) : Json{};
    auto cached = std::min(input, count(details, "cached_tokens"));
    auto write = std::min(input - cached, count(details, "cache_write_tokens"));
    // Paper calls are counted by the transport clock. Summaries are billable
    // model calls, but not agent turns or measurements of the live context.
    if (!opts_.paper) meta_["model_calls"] = count(meta_, "model_calls") + 1;
    if (!summary) {
        meta_["turn"] = count(meta_, "turn") + 1;
        meta_["last_context_tokens"] = input;
    }
    meta_["input_tokens"] = count(meta_, "input_tokens") + input;
    meta_["cached_tokens"] = count(meta_, "cached_tokens") + cached;
    meta_["cache_write_tokens"] = count(meta_, "cache_write_tokens") + write;
    meta_["output_tokens"] = count(meta_, "output_tokens") + output;
    const auto info = usage.find("output_tokens_details");
    meta_["reasoning_tokens"] = count(meta_, "reasoning_tokens") +
        (info == usage.end() ? 0 : count(*info, "reasoning_tokens"));

    // Agent.account: omitted counts are zero, including input-only Harbor reports.
    // Missing usage or malformed counters must not silently unlock a spending cap.
    auto input_it = usage.find("input_tokens"), output_it = usage.find("output_tokens");
    auto valid = [&](auto it) { return it == usage.end() || (it->is_number_integer() && *it >= 0); };
    double cost = 0;
    if (opts_.prices && (input_it != usage.end() || output_it != usage.end()) && valid(input_it) && valid(output_it)) {
        const auto& p = input > opts_.long_above && opts_.long_prices ? *opts_.long_prices : *opts_.prices;
        cost = static_cast<double>(input - cached - write) * (p.input / 1e6) + static_cast<double>(cached) * (p.cached / 1e6)
             + static_cast<double>(write) * (p.write / 1e6) + static_cast<double>(output) * (p.output / 1e6);
    } else if (usage.contains("cost_usd") && usage["cost_usd"].is_number() && usage["cost_usd"] >= 0) {
        cost = usage["cost_usd"].get<double>();
    } else {
        meta_["cost_known"] = false;
    }
    // Python round(total, 6) rounds the binary input to a decimal place,
    // not the intermediate result of multiplying that input by one million.
    const auto fixed = std::format("{:.6f}", meta_.value("cost_usd", 0.0) + cost);
    double rounded = 0;
    if (std::from_chars(fixed.data(), fixed.data()+fixed.size(), rounded).ec != std::errc{})
        throw std::runtime_error("Invalid usage cost.");
    meta_["cost_usd"] = rounded;
    if (!meta_.contains("cost_known")) meta_["cost_known"] = true;
}

std::string Meter::usage_line() const {
    std::ostringstream s;
    s << "[harness] turn " << count(meta_, "turn") << " | context " << grouped(count(meta_, "last_context_tokens"))
      << " tokens | total in " << grouped(count(meta_, "input_tokens")) << " (cached " << grouped(count(meta_, "cached_tokens"))
      << ") out " << grouped(count(meta_, "output_tokens")) << std::fixed;
    if (meta_.value("cost_known", false)) s << " | $" << std::setprecision(2) << meta_.value("cost_usd", 0.0);
    return s.str();
}

std::string Meter::line() const {
    // Preserve the upstream status format for paper and control runs.
    return std::format("{} | {:.1f} min elapsed", usage_line(), count(meta_, "elapsed_ms") / 60000.0);
}

std::string Meter::close_round() {
    if (opts_.paper || opts_.control_window) return line();
    const auto task = count(meta_, "elapsed_ms");
    const auto delta = task - last_round_ms_;
    last_round_ms_ = task;
    meta_["round_ms"] = delta;
    return std::format("{} | +{:.1f}s | {:.1f}s task | {}", usage_line(),
        delta / 1000.0, task / 1000.0, clock_stamp(count(meta_, "updated_ms")));
}

std::string Meter::budget_stop() const {
    if (!opts_.max_cost) return {};
    if (!meta_.value("cost_known", true) || !opts_.prices)
        return "Cannot enforce the budget without known session cost and configured prices.";
    if (meta_.value("cost_usd", 0.0) >= *opts_.max_cost) return "Session cost limit reached.";
    return {};
}
} // namespace fh
