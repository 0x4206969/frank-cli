// Port of runtime/agent.py:PRICING and base_model at microsoft/FreeHand 200c7d9586.
// Copyright (c) Microsoft Corporation. See src/prompts/Microsoft-FreeHand-LICENSE.txt.
#include "core/agent.hpp"

namespace fh {
namespace {
struct RateCard {
    std::string_view name;
    Prices standard;
    Prices extended{};
    int64_t above = 0;
};
// Like Microsoft's _per_million: input, cache read, cache write, output.
constexpr Prices rates(double input, double read, double write, double output) {
    return {input, read, output, write};
}
constexpr RateCard cards[] = {
    {"gpt-6.2-astra", rates(8, 0.4, 10, 40), rates(16, 0.8, 20, 60), 272000},
    {"gpt-6.2-sol", rates(2, 0.1, 2.5, 10), rates(4, 0.2, 5, 15), 272000},
    {"gpt-6.1-sol", rates(2, 0.1, 2.5, 10), rates(4, 0.2, 5, 15), 272000},
    {"gpt-6.1-terra", rates(1, 0.05, 1.25, 5), rates(2, 0.1, 2.5, 7.5), 272000},
    {"gpt-6-astra", rates(10, 1, 12.5, 50), rates(20, 2, 25, 75), 272000},
    {"gpt-6-sol", rates(2, 0.2, 2.5, 10), rates(4, 0.4, 5, 15), 272000},
    {"gpt-6-luna", rates(0.1, 0.01, 0.125, 0.5), rates(0.2, 0.02, 0.25, 0.75), 272000},
    {"gpt-5.6-sol", rates(4, 0.4, 5, 20), rates(8, 0.8, 10, 30), 272000},
    {"gpt-5.6-terra", rates(2, 0.2, 2.5, 12), rates(4, 0.4, 5, 18), 272000},
    {"gpt-5.6-luna", rates(0.2, 0.02, 0.25, 1.2), rates(0.4, 0.04, 0.5, 1.8), 272000},
    {"claude-fable-5-2", rates(8, 0.2, 10, 40)},
    {"claude-fable-5-1", rates(10, 0.25, 12.5, 50)},
    {"claude-fable-5", rates(10, 1, 12.5, 50)},
    {"claude-opus-5-5", rates(4, 0.2, 5, 20)},
    {"claude-opus-5", rates(5, 0.5, 6.25, 25)},
    {"claude-opus-4-8", rates(5, 0.5, 6.25, 25)},
    {"claude-opus-4-7", rates(5, 0.5, 6.25, 25)},
    {"claude-opus-4-6", rates(5, 0.5, 6.25, 25)},
    {"claude-sonnet-4-6", rates(3, 0.3, 3.75, 15)},
    {"claude-sonnet-5-5", rates(2, 0.2, 2.5, 10)},
    {"claude-sonnet-5", rates(2, 0.2, 2.5, 10)},
    {"claude-haiku-5-5", rates(0.1, 0.01, 0.125, 0.5), rates(0.5, 0.05, 0.625, 2.5), 100000},
    {"claude-haiku-4-5", rates(1, 0.1, 1.25, 5)},
    {"claude-sonnet-4-5", rates(3, 0.3, 3.75, 15)},
    {"claude-opus-4-5", rates(5, 0.5, 6.25, 25)},
    {"gemini-4-neon", rates(3, 0.15, 3, 15)},
    {"gemini-4-hydrogen", rates(1.5, 0.075, 1.5, 7.5)},
    {"gemini-4-carbon", rates(2, 0.1, 2, 10)},
    {"gemini-4-argon", rates(2, 0.1, 2, 10)},
    {"gemini-2.5-pro", rates(1.25, 0.125, 1.25, 10), rates(2.5, 0.25, 2.5, 15), 200000},
    {"gemini-2.5-flash", rates(0.3, 0.03, 0.3, 2.5)},
    {"gemini-2.5-flash-lite", rates(0.1, 0.01, 0.1, 0.4)},
    {"deepseek-v4-pro", rates(0.66, 0.022, 0.66, 1.98)},
    {"deepseek-v4.1-flash", rates(0.15, 0.003, 0.15, 0.6)},
    {"deepseek-v4-flash", rates(0.15, 0.003, 0.15, 0.6)},
    {"deepseek-chat", rates(0.28, 0.028, 0.28, 0.42)},
    {"deepseek-reasoner", rates(0.28, 0.028, 0.28, 0.42)},
    {"kimi-k3.1-pro", rates(2, 0.2, 2, 10)},
    {"kimi-k3", rates(2, 0.2, 3, 10)},
    {"kimi-k2.7-code", rates(0.6, 0.1, 0.6, 3.5)},
    {"kimi-k2.6", rates(0.6, 0.1, 0.6, 3)},
    {"qwen3.8-max", rates(2, 0.25, 2.5, 6)},
    {"qwen3.8-flash", rates(0.15, 0.016, 0.2, 0.47)},
    {"glm-5.3", rates(1.4, 0.26, 1.4, 4.4)},
    {"glm-5", rates(1, 0.2, 1, 3.2)},
    {"glm-4.7", rates(0.6, 0.11, 0.6, 2.2)},
    {"minimax-m3", rates(0.3, 0.06, 0.3, 1.2), rates(0.6, 0.12, 0.6, 2.4), 512000},
    {"minimax-m3.1-flash", rates(0.15, 0.015, 0.15, 0.6)},
    {"mistral-large-4", rates(0.7, 0.07, 0.7, 2.1)},
    {"gpt-oss-120b", rates(0.15, 0.075, 0.15, 0.6)},
    {"grok-4.7", rates(2, 0.5, 2, 6), rates(4, 1, 4, 12), 200000},
    {"grok-4", rates(3, 0.75, 3, 15)},
};
} // namespace

// Resolve aliases only for local accounting. Never change the wire deployment ID.
std::string base_model(std::string_view model) {
    auto slug = model.substr(0, model.find('@'));
    if (auto slash = slug.rfind('/'); slash != slug.npos) slug.remove_prefix(slash + 1);
    slug = slug.substr(0, slug.find(':'));
    std::string low(slug);
    for (auto& ch : low) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    for (const auto& card : cards) if (low == card.name) return low;
    for (auto family : {"claude-", "gemini-", "deepseek-", "kimi-", "qwen", "glm-", "minimax-", "grok-"}) {
        if (auto i = low.find(family); i != low.npos) return low.substr(i);
    }
    std::string_view longest;
    for (const auto& card : cards) {
        const auto name = card.name;
        if (name.size() > longest.size() && low.size() > name.size() && low.ends_with(name) &&
            low[low.size() - name.size() - 1] == '-') longest = name;
    }
    return std::string(longest.empty() ? slug : longest);
}

void apply_model_prices(Options& opts) {
    if (opts.chatgpt || opts.prices) return;
    const auto model = base_model(opts.model);
    for (const auto& card : cards) {
        if (card.name != model) continue;
        opts.prices = card.standard;
        if (card.above) {
            opts.long_prices = card.extended;
            opts.long_above = card.above;
        }
        return;
    }
}
} // namespace fh
