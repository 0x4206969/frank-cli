#include "core/agent.hpp"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace fh {
namespace {
int64_t count(const Json& value, const char* key) {
    auto it = value.find(key);
    if (it == value.end() || !it->is_number_integer()) return 0;
    return std::max<int64_t>(0, it->get<int64_t>());
}
} // namespace

Meter::Meter(Json& meta, const Options& opts, Clock::time_point now)
    : meta_(meta), opts_(opts), start_(now), previous_ms_(count(meta, "elapsed_ms")) {}

void Meter::update(Clock::time_point now) {
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - start_);
    meta_["elapsed_ms"] = previous_ms_ + elapsed.count();
}

void Meter::account(const Json& usage) {
    auto input = count(usage, "input_tokens");
    auto output = count(usage, "output_tokens");
    auto details = usage.is_object() ? usage.value("input_tokens_details", Json{}) : Json{};
    auto cached = std::min(input, count(details, "cached_tokens"));
    auto write = std::min(input - cached, count(details, "cache_write_tokens"));
    meta_["turn"] = count(meta_, "turn") + 1;
    meta_["last_context_tokens"] = input;
    meta_["input_tokens"] = count(meta_, "input_tokens") + input;
    meta_["cached_tokens"] = count(meta_, "cached_tokens") + cached;
    meta_["cache_write_tokens"] = count(meta_, "cache_write_tokens") + write;
    meta_["output_tokens"] = count(meta_, "output_tokens") + output;

    double cost = 0;
    if (opts_.prices && usage.contains("input_tokens") && usage["input_tokens"].is_number_integer() &&
        usage.contains("output_tokens") && usage["output_tokens"].is_number_integer()) {
        const auto& p = input > 272'000 && opts_.long_prices ? *opts_.long_prices : *opts_.prices;
        cost = (static_cast<double>(input - cached - write) * p.input + static_cast<double>(cached) * p.cached
              + static_cast<double>(write) * p.write + static_cast<double>(output) * p.output) / 1e6;
    } else if (usage.contains("cost_usd") && usage["cost_usd"].is_number() && usage["cost_usd"] >= 0) {
        cost = usage["cost_usd"].get<double>();
    } else {
        meta_["cost_known"] = false;
    }
    meta_["cost_usd"] = meta_.value("cost_usd", 0.0) + cost;
    if (!meta_.contains("cost_known")) meta_["cost_known"] = true;
}

std::string Meter::line() const {
    std::ostringstream s;
    s << "[harness] turn " << count(meta_, "turn") << " | context " << count(meta_, "last_context_tokens")
      << " tokens | total in " << count(meta_, "input_tokens") << " (cached " << count(meta_, "cached_tokens")
      << ") out " << count(meta_, "output_tokens") << std::fixed;
    if (opts_.chatgpt) s << " | ChatGPT plan";
    else if (meta_.value("cost_known", false))
        s << " | estimated $" << std::setprecision(6) << meta_.value("cost_usd", 0.0);
    else s << " | cost unknown";
    if (opts_.paper) {
        s << " | " << std::setprecision(2) << static_cast<double>(count(meta_, "elapsed_ms")) / 60000 << " min elapsed";
        return s.str();
    }
    s << " | " << std::setprecision(1) << static_cast<double>(count(meta_, "elapsed_ms")) / 1000 << "s elapsed";
    return s.str();
}

std::string Meter::budget_stop() const {
    if (!opts_.max_cost) return {};
    if (!meta_.value("cost_known", true) || !opts_.prices)
        return "Cannot enforce the budget without known session cost and configured prices.";
    if (meta_.value("cost_usd", 0.0) >= *opts_.max_cost) return "Session cost limit reached.";
    return {};
}
} // namespace fh
