// Test only: compare pure runtime functions, without a provider, shell or real session.
#include "core/agent.hpp"
#include "core/context.hpp"
#include "core/compaction.hpp"
#include "core/prompt.hpp"
#include <iostream>

using namespace fh;
namespace c = fh::compaction;

Json evaluate(const Json& test) {
    const auto& op = test.at("op");
    if (op == "tools") return tool_specs(test.at("user").get<std::string>(), test.at("interactive"));
    if (op == "truncate") return truncate_middle(test.at("text"), test.at("limit"), test.at("path").get<std::string>());
    if (op == "overflow") return c::overflow(test.at("status"), test.at("code").get<std::string>(), test.at("body").get<std::string>());
    if (op == "response_history") return response_history(Options{},test.at("output"));
    if (op == "body" || op == "summary_body") {
        Options opts;
        opts.session = test.at("session").get<std::string>();
        opts.model = "fixture";
        opts.interactive = test.at("interactive");
        opts.thinking = test.at("effort");
        if (op == "summary_body") {
            opts.context.window = test.at("window");
            opts.chatgpt = test.at("plan");
            return summary_request(opts,test.at("content").get<std::string>());
        }
        opts.instructions = freehand_prompt(opts.session,opts.api);
        return request_for(opts, test.at("input"));
    }
    if (op == "pricing") {
        Options opts;
        opts.model = test.at("model");
        apply_model_prices(opts);
        Json meta = Json::object();
        Meter meter(meta, opts, Clock::time_point{});
        for (const auto& usage : test.at("usage")) meter.account(usage);
        return {{"model",base_model(opts.model)}, {"cost",meta.at("cost_usd")},
                {"known",meta.at("cost_known")}, {"reasoning",meta.at("reasoning_tokens")}};
    }
    if (op == "account") {
        Options opts;
        Json meta = test.at("meta");
        Meter meter(meta, opts, Clock::time_point{});
        for (const auto& usage : test.at("usage")) meter.account(usage);
        meter.update(Clock::time_point{} + std::chrono::seconds(70));
        return {{"line",meter.line()}, {"cost",meta.at("cost_usd")}, {"calls",meta.at("model_calls")}};
    }
    if (op == "prepare") {
        const auto& items = test.at("items");
        const auto api = test.at("api").get<std::string>();
        Json result{{"estimate",c::estimate(items)}, {"system",c::system_prompt}, {"prefix",c::prefix}, {"suffix",c::suffix}};
        if (auto plan = c::prepare(items,test.at("keep"))) {
            result["cut"] = plan->cut;
            result["kept"] = Json(items.begin()+plan->cut,items.end());
            if (plan->start < plan->history_end || !plan->previous.empty())
                result["history"] = c::prompt(Json(items.begin()+plan->start, items.begin()+plan->history_end), api, plan->previous, false);
            if (plan->history_end < plan->cut)
                result["task"] = c::prompt(Json(items.begin()+plan->history_end, items.begin()+plan->cut), api, {}, true);
        }
        return result;
    }
    throw std::invalid_argument("Unexpected comparison");
}

int main() {
    Json cases;
    std::cin >> cases;
    for (const auto& test : cases) std::cout << evaluate(test).dump() << '\n';
}
