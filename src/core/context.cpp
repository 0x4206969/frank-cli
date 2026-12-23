#include "core/timeline.hpp"
#include "core/context.hpp"
#include "core/compaction.hpp"
#include "providers/wire.hpp"
#include "win32/files.hpp"
#include <algorithm>
#include <unordered_set>

namespace fh {
int64_t ContextPolicy::limit() const {
    auto fixed = enabled ? threshold : 0;
    if (!window) return fixed;
    auto edge = std::max<int64_t>(1, window - reserve);
    return fixed ? std::min(edge, fixed) : edge;
}

namespace {
constexpr size_t keep_outputs = 8, minimum_bytes = 2048;
constexpr auto summary_prefix = "[Compacted history — reference only, not a new task]\n";
constexpr auto archived = "[Archived tool output";

std::string_view value(const Json& item, const char* key) {
    auto it = item.find(key);
    if (it == item.end() || !it->is_string()) return {};
    return it->get_ref<const std::string&>();
}

std::string category(const Json& item) {
    auto type = value(item, "type");
    if (type == "function_call_output") return "tool outputs";
    if (type == "function_call") return "tool calls";
    if (type == "reasoning") return "reasoning";
    auto role = value(item, "role");
    if (role == "user" || role == "assistant" || role == "developer") return std::string(role);
    return "other";
}

bool eligible(const Json& item, size_t newer) {
    if (newer < keep_outputs) return false;
    auto output = item.find("output");
    if (output == item.end() || !output->is_string()) return false;
    const auto& text = output->get_ref<const std::string&>();
    return text.size() >= minimum_bytes && !text.starts_with(archived);
}

std::string abbreviated(const std::string& text, size_t index) {
    size_t left = 320, right = text.size()-320;
    while ((text[left] & 0xc0) == 0x80) --left;
    while ((text[right] & 0xc0) == 0x80) ++right;
    // Append slices directly; avoid allocating two substrings and growing the header repeatedly.
    std::string result;
    result.reserve(left + (text.size() - right) + 96);
    result.append(archived).append("; original item ").append(std::to_string(index));
    result.append(" in pre-trim snapshot]\n").append(text, 0, left).append("\n…\n").append(text, right);
    return result;
}

bool valid_id(std::string_view id) {
    return !id.empty() && id.size() < 96 && id.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz-") == id.npos;
}

// A fresh user request is a conservative boundary. Keep the two most recent
// requests in full; never split grouped reasoning, calls and results.
size_t boundary(const Json& items) {
    size_t users = 0;
    for (size_t i = items.size(); i-- > 0;) {
        if (value(items[i], "role") != "user") continue;
        if (++users == 2) {
            // A previous summary alone is not a new conversation to summarize.
            if (i == 1 && value(items[0], "role") == "user" && items[0].contains("content")) {
                const auto& content = items[0].at("content");
                if (content.is_array() && !content.empty() && (value(content.front(), "text").starts_with(summary_prefix) ||
                    value(content.front(), "text").starts_with(compaction::prefix))) return 0;
            }
            return i;
        }
    }
    return 0;
}

std::string summary_text(const Json& response) {
    if (value(response, "status") != "completed" || !response.contains("output") ||
        !response.at("output").is_array() || !response.value("refusal", Json{}).is_null()) return {};
    std::string text;
    for (const auto& item : response.at("output")) {
        if (value(item, "type") == "reasoning") continue;
        if (value(item, "type") != "message" || value(item, "role") != "assistant" ||
            !item.contains("content") || !item.at("content").is_array()) return {};
        for (const auto& part : item.at("content")) {
            if (value(part, "type") != "output_text") return {};
            text += value(part, "text");
        }
    }
    auto first = text.find_first_not_of(" \t\n\r\v\f");
    if (first == std::string::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\n\r\v\f") - first + 1);
}
} // namespace

bool paired_calls(const Json& items) {
    std::unordered_set<std::string_view> pending;
    for (const auto& item : items) {
        auto type = value(item, "type");
        if (type != "function_call" && type != "function_call_output") continue;
        auto id = value(item, "call_id");
        if (id.empty()) return false;
        if (type == "function_call") {
            if (!pending.insert(id).second) return false;
        } else if (!pending.erase(id)) return false;
    }
    return pending.empty();
}

Json context_stats(const Json& items, const Json& meta) {
    size_t total = 0, outputs = 0, trims = 0, savings = 0;
    size_t unchanged = items.size(), affected_bytes = 0;
    Json groups = Json::object(), candidates = Json::array();
    for (size_t i = items.size(); i-- > 0;) {
        auto key = category(items[i]);
        auto bytes = items[i].dump().size();
        if (key == "tool outputs" && eligible(items[i], outputs++)) {
            const auto& text = items[i].at("output").get_ref<const std::string&>();
            // A prefix cache can't generally reuse the unchanged tail after
            // a rewrite. Count only complete original items, not wire tokens.
            unchanged = i;
            affected_bytes = total + bytes;
            savings += text.size() - abbreviated(text, i).size();
            candidates.push_back({{"index", i}, {"text_bytes", text.size()}});
            ++trims;
        }
        auto& group = groups[key];
        if (group.is_null()) group = {{"items", 0}, {"bytes", 0}};
        group["items"] = group.at("items").get<size_t>() + 1;
        group["bytes"] = group.at("bytes").get<size_t>() + bytes;
        total += bytes;
    }
    return {{"items", items.size()}, {"item_bytes", total}, {"categories", groups},
        {"last_input_tokens", meta.value("last_context_tokens", 0LL)}, {"edits", meta.value("context_edits", 0LL)},
        {"pending", meta.value("edit_pending", false)}, {"paired", paired_calls(items)},
        {"trim_prefix_items", unchanged}, {"trim_prefix_bytes", total - affected_bytes},
        {"candidates", candidates}, {"trim_candidates", trims}, {"trim_text_bytes", savings}, {"compact_prefix_items", boundary(items)}};
}

TrimPlan trim_outputs(const Json& items) {
    // Copy only retained fields. Avoid duplicating megabytes of output just to free it again.
    TrimPlan plan{Json::array()};
    auto& result = plan.items.get_ref<Json::array_t&>();
    result.resize(items.size());
    size_t newer = 0;
    for (size_t i = items.size(); i-- > 0;) {
        const auto& item = items[i];
        if (value(item,"type") != "function_call_output" || !eligible(item,newer++)) {
            result[i] = item;
            continue;
        }
        const auto& text = item.at("output").get_ref<const std::string&>();
        auto shorter = abbreviated(text, i);
        plan.bytes_saved += text.size() - shorter.size();
        for (const auto& [key,field] : item.items()) if (key != "output") result[i][key] = field;
        result[i]["output"] = std::move(shorter);
        ++plan.trimmed;
    }
    return plan;
}

std::string save_context(const fs::path& session, const Json& items, std::string_view reason) {
    auto dir = session / ".state/context";
    ensure_dir(dir);
    auto id = std::to_string(unix_ms()) + "-" + std::string(reason) + "-" + unique_id().substr(0, 10);
    if (!valid_id(id)) throw std::invalid_argument("Invalid context snapshot name.");
    atomic_write(dir / (id + ".json"), Json{{"items", items}}.dump());
    return id;
}

std::vector<std::string> context_history(const fs::path& session) {
    auto dir = session / ".state/context";
    std::vector<std::string> ids;
    if (fs::exists(dir)) {
        ensure_dir(dir);
        for (auto& entry : fs::directory_iterator(dir)) {
            auto id = utf8(entry.path().stem());
            if (entry.path().extension() == ".json" && valid_id(id) && entry.is_regular_file()) ids.push_back(id);
        }
    }
    std::sort(ids.rbegin(), ids.rend());
    return ids;
}

Json load_context(const fs::path& session, std::string_view id) {
    if (!valid_id(id)) throw std::invalid_argument("Use a snapshot ID from /context history.");
    ensure_dir(session / ".state/context");
    auto doc = Json::parse(read_file(session / ".state/context" / (std::string(id) + ".json")));
    return std::move(doc.at("items"));
}

void recall_output(ISessionStore& store, const fs::path& session, std::string_view id, size_t index) {
    auto original = load_context(session, id);
    if (!original.is_array() || index >= original.size() || value(original[index], "type") != "function_call_output" ||
        !eligible(original[index], keep_outputs)) throw std::invalid_argument("No large tool result at that snapshot index.");
    const auto& full = original[index];
    auto expected = full;
    expected["output"] = abbreviated(full.at("output").get_ref<const std::string&>(), index);
    auto updated = store.items();
    auto target = std::find(updated.begin(), updated.end(), expected);
    if (target == updated.end()) throw std::invalid_argument("No corresponding trimmed result in this context.");
    *target = full;
    store.replace_context(std::move(updated), "recall");
}

void compact_context(ISessionStore& store, const Options& opts, IProvider& provider, std::stop_token stop,
                     const Sink& emit) {
    Timeline timeline(emit, opts.paper ? &store.meta() : nullptr);
    timeline.turn = store.meta().value("turn", 0LL) + 1;
    timeline.request = 1;
    compact_context(store, opts, provider, stop, timeline);
    timeline.finish("done");
}

bool repair_context(ISessionStore& store, std::string_view rejection) {
    Json next = store.items();
    bool changed = false;
    if (rejection == "image_rejected") {
        for (auto& item : next) {
            for (auto key : {"content", "output"}) {
                auto parts = item.find(key);
                if (parts == item.end() || !parts->is_array()) continue;
                for (auto& part : *parts) if (value(part, "type") == "input_image") {
                    part = {{"type", "input_text"}, {"text", "[harness] an attached image was removed because the API rejected it as invalid image data]"}};
                    changed = true;
                }
            }
        }
    } else if (rejection == "reasoning_rejected") {
        for (auto& item : next) {
            if (value(item, "type") != "function_call") continue;
            auto extra = item.find("extra_content");
            if (extra != item.end() && extra->contains("google") && extra->at("google").is_object())
                changed |= extra->at("google").erase("thought_signature") != 0;
        }
        changed |= std::erase_if(next.get_ref<Json::array_t&>(), [](const Json& item) {
            return value(item, "type") == "reasoning" || value(item, "type") == "provider_block";
        }) != 0;
    }
    if (changed) store.replace_context(std::move(next), "repair");
    return changed;
}

Json summary_request(const Options& opts, std::string_view content) {
    Json request{{"model",opts.model}, {"store",false}, {"stream",!opts.paper || opts.chatgpt},
                 {"instructions",compaction::system_prompt}, {"tools",Json::array()},
                 {"input",Json::array({message("user", content)})}};
    configure_request(request, opts);
    // Agent.compact_context reserves 1,024 tokens for framing, then requires
    // room for at least 256 output tokens. Recompute for each half of a split.
    int64_t cap = 16384;
    if (!opts.paper && opts.context.window > 0) {
        const auto used = compaction::estimate(request.at("input")) + compaction::estimate(request.at("instructions"));
        cap = std::min(cap, opts.context.window - static_cast<int64_t>(used) - 1024);
        if (cap < 256) throw std::runtime_error("not enough context space to generate a summary");
    }
    if (!opts.chatgpt) request["max_output_tokens"] = cap;
    return request;
}

// A control summary is a real provider call in the same trial, never a second clock.
void compact_context(ISessionStore& store, const Options& opts, IProvider& provider, std::stop_token stop,
                     Timeline& timeline, bool overflow) {
    store.checkpoint();
    const auto& items = store.items();
    if (overflow && store.meta().value("edit_pending", false))
        throw std::runtime_error("Context changed before overflow recovery.");
    if (!paired_calls(items)) throw std::runtime_error("Context contains an unmatched tool call.");
    const bool project = overflow && opts.api != "responses";
    std::vector<size_t> starts;
    Json native;
    if (project) native = wire::messages(opts.api, items, &starts);
    const auto& source = project ? native : items;
    compaction::Plan plan{};
    if (overflow) {
        auto prepared = compaction::prepare(source, opts.context.keep);
        if (!prepared) throw std::runtime_error("No safe cut before the recent context.");
        plan = std::move(*prepared);
    } else {
        // Explicit Windows /context compact keeps two requests. The paper
        // ablation has one user turn and can only cut after a tool batch.
        size_t cut = boundary(items);
        if (opts.control_window) for (size_t i = items.size(); i > 0; --i) {
            if (value(items[i-1], "type") == "function_call_output") { cut = i; break; }
        }
        if (!cut || !paired_calls(Json(items.begin(), items.begin()+cut)))
            throw std::runtime_error("No safe older history to summarize; keep at least two recent requests.");
        plan.history_end = plan.cut = cut;
    }
    auto& meta = store.meta();
    const auto original = meta.at("transcript_sha256");
    Meter meter(meta, opts, Clock::now());
    std::string summary;
    auto summarize = [&](size_t first, size_t last, std::string_view previous, bool split) {
        if (first == last && previous.empty()) return;
        if (auto reason = meter.budget_stop(); !reason.empty()) throw std::runtime_error(reason);
        if (stop.stop_requested()) throw Cancelled{};
        if (!summary.empty()) ++timeline.request;
        timeline.begin("compact_prepare");
        auto content = compaction::prompt(Json(source.begin()+first, source.begin()+last),
                                          project ? opts.api : "responses", previous, split);
        auto request = summary_request(opts, content);
        auto response = timeline.respond(provider, request, stop, {});
        timeline.begin("compact_validate");
        meter.account(response.value("usage", Json{}), true);
        meter.update(Clock::now());
        meta["summary_requests"] = meta.value("summary_requests", 0LL)+1;
        store.checkpoint();
        if (meta.at("transcript_sha256") != original) throw std::runtime_error("Context changed; kept the edit, not the summary.");
        if (stop.stop_requested()) throw Cancelled{};
        auto reply = summary_text(response);
        if (reply.empty()) throw std::runtime_error("No usable text-only summary. Context retained.");
        if (!summary.empty()) summary += "\n\n";
        if (split) summary += "## Current Task (Early Messages)\n";
        summary += reply;
    };
    summarize(plan.start, plan.history_end, plan.previous, false);
    summarize(plan.history_end, plan.cut, {}, true);
    if (summary.empty()) throw std::runtime_error("No history to summarize.");
    Json next = Json::array();
    if (opts.control_window && value(items.front(), "role") == "user") next.push_back(items.front());
    const auto wrapped = std::string(compaction::prefix) + summary + std::string(compaction::suffix);
    next.push_back(message("user", opts.control_window ? summary_prefix + summary : wrapped));
    // Never round-trip the retained tail through the provider converter.
    const size_t cut = project ? starts.at(plan.cut) : plan.cut;
    next.insert(next.end(), items.begin()+cut, items.end());
    if (opts.api == "anthropic")
        std::erase_if(next.get_ref<Json::array_t&>(), [](const Json& item) { return value(item,"type") == "provider_block"; });
    const auto after = project ? compaction::estimate(wire::messages(opts.api, next)) : compaction::estimate(next);
    if (after >= compaction::estimate(source)) throw std::runtime_error("Summary would not shrink context. Original retained.");
    timeline.begin("compact_publish");
    store.replace_context(std::move(next), "compact");
    timeline.end();
}
} // namespace fh
