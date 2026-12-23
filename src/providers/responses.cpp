#include "providers/responses.hpp"
#include "core/compaction.hpp"
#include "providers/wire.hpp"
#include "win32/http.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <random>

namespace fh::responses {
namespace {

std::string field(const Json& item, const char* key) {
    auto it = item.find(key);
    return it != item.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

std::string lower(std::string text) {
    for (char& ch : text)
        if ('A' <= ch && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    return text;
}

// runtime/agent.py:NON_RETRYABLE_CODES at 200c7d9586. Retry-After cannot fix these.
bool terminal_error(const Json& error) {
    static constexpr std::string_view codes[] = {
        "authentication_error",
        "billing_hard_limit_reached",
        "chatpass_v2_invalid_authorization_context",
        "chatpass_v2_scope_not_authorized",
        "content_policy_violation",
        "context_length_exceeded",
        "insufficient_quota",
        "invalid_api_key",
        "invalid_prompt",
        "invalid_request_error",
        "model_not_found",
        "permission_error",
        "quota_exceeded",
        "subscription_sharing_invalid_user",
        "subscription_sharing_route_not_supported",
        "subscription_sharing_unsupported_capability",
        "subscription_sharing_usage_limit_exceeded",
        "subscription_sharing_user_not_eligible",
        "usage_limit_reached",
    };
    auto code = field(error, "code");
    if (code.empty()) code = field(error, "type");
    return std::ranges::find(codes, lower(code)) != std::end(codes);
}

// Do not pass an arbitrary server message, code or echoed request to the
// console or journal. Only this exception is eligible for stream recovery.
struct StreamFailure : ProviderError {
    std::optional<unsigned> advised_ms;
    explicit StreamFailure(std::string reason, std::optional<unsigned> wait = {})
        : ProviderError("error", std::move(reason)), advised_ms(wait) {}
};

[[noreturn]] void stream_failed(const Json& error) {
    auto failure = classify_error(200, error);
    if (failure.code != "error" || terminal_error(error) || field(error,"param").starts_with("reasoning.") ||
        field(error,"param") == "reasoning_effort" || lower(field(error,"message")).find("effort") != std::string::npos)
        throw failure;
    auto code = lower(field(error,"code"));
    if (code.empty()) code = lower(field(error,"type"));
    std::optional<unsigned> wait;
    if (auto it = error.find("retry_after_ms"); it != error.end() && it->is_number()) {
        double ms = it->get<double>();
        if (ms > 30000) throw ProviderError("error", "Provider requested a wait longer than 30 seconds. Try again later.");
        if (ms >= 0) wait = static_cast<unsigned>(std::ceil(ms));
    }
    if (code == "server_overloaded" || code == "policy_capacity_unavailable") {
        if (!wait) throw ProviderError("error", "Provider capacity unavailable. Try again later.");
        throw StreamFailure("Provider capacity unavailable.",wait);
    }
    if (code == "server_error" || code == "internal_server_error")
        throw StreamFailure("Provider reported an internal server error.",wait);
    if (code == "rate_limit_exceeded" || code == "rate_limit_error")
        throw StreamFailure("Provider rate limit reached.",wait);
    throw StreamFailure("Provider reported a failed response during streaming.",wait);
}

[[noreturn]] void malformed() {
    throw ProviderError("error", "Provider sent an invalid Responses payload");
}

void validate(const Json& response) {
    if (response.contains("error") && !response.at("error").is_null())
        throw classify_error(200, response.at("error"));
    auto status = field(response, "status");
    if (status != "completed" && status != "incomplete") malformed();
    if (!response.contains("output") || !response.at("output").is_array()) malformed();
    for (const auto& item : response.at("output"))
        if (field(item, "type").empty()) malformed();
}

bool refusal_item(const Json& item) {
    if (field(item, "type") == "refusal") return true;
    if (item.contains("content"))
        for (const auto& part : item.at("content"))
            if (field(part, "type") == "refusal") return true;
    return false;
}

} // namespace

ProviderError classify_error(unsigned status, const Json& error) {
    // A provider diagnostic can echo the request, API key, or document contents.
    // Use it for classification only, never as the user-facing message.
    const auto code = lower(field(error, "code"));
    const auto reason = lower(field(error, "message"));
    const auto param = field(error, "param");
    if (code == "subscription_sharing_usage_limit_exceeded")
        return {"plan_limit", "ChatGPT usage limit reached. Manage usage at https://chatgpt.com/settings/usage"};
    if (code == "subscription_sharing_user_not_eligible")
        return {"plan_unavailable", "This account or workspace is not eligible for ChatGPT plan usage."};
    if (code == "chatpass_v2_scope_not_authorized" || code == "chatpass_v2_invalid_authorization_context")
        return {"plan_unavailable", "ChatGPT plan usage is not authorized. Check /status and /login."};
    if (code == "subscription_sharing_unsupported_capability" || code == "subscription_sharing_route_not_supported")
        return {"plan_unavailable", "This request is unsupported with ChatGPT plan usage."};
    if (code == "content_policy_violation" || code == "content_filter" ||
        code == "safety_violation" || code == "refusal")
        return {"refusal", "The provider declined this request."};
    if (status == 400 || status == 422 || status == 200 || status == 413) {
        auto mentions = [&](std::string_view text) { return reason.find(text) != reason.npos; };
        // Bad settings are not corrupt history. Never spend a summary or drop
        // attachments because the endpoint does not accept an effort level.
        if (param.starts_with("reasoning.") || param == "reasoning_effort" || mentions("effort"))
            return {"error", "Provider rejected the reasoning configuration."};
        if (compaction::overflow(status, code, reason))
            return {"context_full", "The model context is full. Shorten transcript.json and resume."};
        if (code == "invalid_image" || code == "invalid_image_format" || code == "image_too_large" ||
            mentions("invalid image") || mentions("image input is not supported") ||
            mentions("does not support image") || mentions("image is too large"))
            return {"image_rejected", "Provider rejected an attached image."};
        if (code == "invalid_encrypted_content" || mentions("encrypted_content") ||
            mentions("invalid signature in thinking") || mentions("invalid thinking signature") ||
            mentions("invalid thought signature"))
            return {"reasoning_rejected", "Provider rejected an earlier reasoning item."};
    }
    if ((status == 400 || status == 422 || status == 200) &&
        (param == "input" || param == "messages" || param.starts_with("messages[") ||
         param.starts_with("messages.") || reason.starts_with("messages.") || param.starts_with("input[") || param.starts_with("input.") ||
         reason.find("input[") != std::string::npos || reason.find("no tool call found") != std::string::npos ||
         reason.find("no tool output found") != std::string::npos ||
         reason.find("function_call_output") != std::string::npos))
        return {"history_rejected", "The provider rejected the submitted conversation history."};
    if (status == 401 || status == 403)
        return {"error", "Provider access denied. Check the API key and permissions."};
    if (code == "insufficient_quota" || code == "quota_exceeded" || code == "billing_hard_limit_reached" ||
        code == "usage_limit_reached") return {"error", "Provider quota exhausted. Check billing and usage limits."};
    if (code == "invalid_api_key" || code == "authentication_error" || code == "permission_error")
        return {"error", "Provider access denied. Check /status and account permissions."};
    if (code == "invalid_request_error" || code == "invalid_prompt")
        return {"error", "Provider rejected the request. Check the model and request settings."};
    if (code == "model_not_found") return {"error", "The selected model is unavailable."};
    if (status == 429) return {"error", "The provider rate limit was reached. Try again later."};
    if (status >= 300 && status < 400) return {"error", "Provider redirect blocked. Check the API base URL."};
    if (status == 200) return {"error", "The provider reported a failed response."};
    return {"error", "Provider request failed (HTTP " + std::to_string(status) + ")."};
}

Json decode_json(std::string_view body) {
    auto response = Json::parse(body, nullptr, false);
    validate(response);
    return response;
}

bool Stream::feed(std::string_view bytes) {
    for (char ch : bytes) {
        if (!result_.is_null()) break;
        if (ch == '\n' && cr_) {
            cr_ = false;
            continue;
        }
        cr_ = ch == '\r';
        if (cr_ || ch == '\n') {
            line();
            line_.clear();
        } else {
            line_ += ch;
        }
    }
    return !result_.is_null();
}

void Stream::line() {
    std::string_view view(line_);
    if (std::exchange(first_, false) && view.starts_with("\xef\xbb\xbf")) view.remove_prefix(3);
    if (view.empty()) {
        if (!data_.empty()) dispatch();
        event_.clear();
        data_.clear();
        return;
    }
    auto pos = view.find(':');
    auto name = view.substr(0, pos);
    auto value = pos == view.npos ? std::string_view{} : view.substr(pos + 1);
    if (value.starts_with(' ')) value.remove_prefix(1);
    if (name == "event") event_ = value;
    if (name == "data") {
        if (!data_.empty()) data_ += '\n';
        data_ += value;
    }
}

// A provider can stream just a heading, then send the complete public text
// on text.done, part.done, or a reasoning item's summary array. These are
// snapshots of the same part, not additional deltas. Never read content or
// encrypted_content as a summary.
void Stream::Summary::confirm(std::string snapshot) {
    // A longer snapshot can extend the preview, but unrelated text is not
    // a continuation. A corrected completed value supersedes a partial delta.
    if (!snapshot.empty() && (snapshot.starts_with(text) || (!complete && !text.starts_with(snapshot))))
        text = std::move(snapshot);
    complete = true;
}

void Stream::Summaries::collect(const Json& item) {
    auto list = item.find("summary");
    if (list == item.end() || !list->is_array()) return;
    for (size_t i = 0; i < list->size(); ++i) {
        const auto& part = list->at(i);
        if (field(part, "type") == "summary_text") parts[i].confirm(field(part, "text"));
    }
}

Stream::Summaries Stream::take_summaries(const Json& item, size_t position) {
    if (!emit_ || field(item, "type") != "reasoning") return {};
    auto id = field(item, "id");
    Summaries result;
    auto pending = pending_.extract(position);
    if (pending && (pending.mapped().id.empty() || id.empty() || pending.mapped().id == id))
        result = std::move(pending.mapped());
    if (!id.empty()) result.id = std::move(id);
    result.collect(item);
    return result;
}

void Stream::summary_event(const Json& packet, std::string_view kind) {
    if (!emit_) return;
    auto index = [&](const char* key, size_t fallback) {
        auto n = packet.find(key);
        return n != packet.end() && n->is_number_unsigned() ? n->get<size_t>() : fallback;
    };
    const auto output = index("output_index", items_.size());
    auto& group = pending_[output];
    const auto id = field(packet, "item_id");
    if (!id.empty()) {
        if (!group.id.empty() && group.id != id) group = {};
        group.id = id;
    }
    const auto part = index("summary_index", group.next);
    auto& summary = group.parts[part];
    if (kind == "response.reasoning_summary_text.delta") {
        if (summary.complete) return;
        auto delta = field(packet, "delta");
        if (delta.empty()) return;
        summary.text += delta;
        summary_open_ = true;
        emit_({{"type", "reasoning_summary"}, {"text", delta}});
    } else if (kind == "response.reasoning_summary_text.done") {
        summary.confirm(field(packet, "text"));
    } else if (kind == "response.reasoning_summary_part.done") {
        auto p = packet.find("part");
        if (p == packet.end()) summary.confirm({}); // Older streams only mark completion.
        else if (field(*p, "type") == "summary_text") summary.confirm(field(*p, "text"));
        group.next = part + 1;
    }
}

void Stream::dispatch() {
    if (data_ == "[DONE]") throw StreamFailure("Stream ended without a final response.");
    auto packet = Json::parse(data_, nullptr, false);
    if (!packet.is_object()) malformed();
    auto kind = field(packet, "type");
    if (kind.empty()) kind = event_;
    if (summary_open_ && (kind == "response.reasoning_summary_part.done" ||
        kind == "response.reasoning_summary_part.added" || kind == "response.output_text.delta" ||
        kind == "response.output_item.done" || kind == "response.completed" || kind == "response.incomplete")) {
        summary_open_ = false;
        if (emit_) emit_({{"type", "reasoning_summary_end"}});
    }
    if (kind == "error") {
        auto error = packet.contains("error") && packet.at("error").is_object() ? packet.at("error") : packet;
        if (packet.contains("code") && packet.at("code").is_string()) error["code"] = packet.at("code");
        stream_failed(error);
    } else if (kind == "response.reasoning_summary_text.delta" ||
               kind == "response.reasoning_summary_text.done" || kind == "response.reasoning_summary_part.done") {
        summary_event(packet, kind);
    } else if (kind == "response.output_text.delta") {
        if (!packet.contains("delta") || !packet.at("delta").is_string()) malformed();
        if (emit_) emit_({{"type", "text"}, {"text", packet.at("delta")}});
    } else if (kind == "response.refusal.delta" || kind == "response.refusal.done") {
        refusal_ = true;
    } else if (kind == "response.output_item.done") {
        if (!packet.contains("item") || !packet.at("item").is_object()) malformed();
        const auto index = packet.find("output_index");
        const bool indexed = index != packet.end() && !index->is_null();
        if (indexed && (!index->is_number_integer() || *index < 0 || *index > 1000000)) malformed();
        const auto position = indexed ? index->get<size_t>() : items_.size();
        auto item = std::move(packet.at("item"));
        refusal_ |= refusal_item(item);
        auto summaries = take_summaries(item, position);
        // Microsoft FreeHand #570: a replay replaces its indexed item in
        // this stream, never another call or an unindexed neighbor.
        if (indexed) {
            auto [first,last] = items_.equal_range(position);
            for (; first != last; ++first) {
                if (!first->second.indexed) continue;
                // An exact duplicate must not discard a richer text.done snapshot.
                if (first->second.value == item) {
                    for (auto& [part, snapshot] : summaries.parts)
                        if (snapshot.complete) first->second.summaries.parts[part].confirm(std::move(snapshot.text));
                } else {
                    first->second = Item{true, std::move(item), std::move(summaries)};
                }
                return;
            }
        }
        items_.emplace(position,Item{indexed, std::move(item), std::move(summaries)});
    } else if (kind == "response.completed" || kind == "response.incomplete" || kind == "response.failed") {
        if (!packet.contains("response") || !packet.at("response").is_object()) malformed();
        auto response = std::move(packet.at("response"));
        if (kind == "response.failed") stream_failed(response.value("error", Json{}));
        if (field(response, "status") != kind.substr(9)) malformed();
        // The stream's completed items take precedence over a stale final
        // list, but a refusal in either source must still stop execution.
        if (!items_.empty()) {
            if (response.contains("output") && !response.at("output").is_null()) {
                validate(response);
                const auto& final = response.at("output");
                for (size_t i = 0; i < final.size(); ++i) {
                    refusal_ |= refusal_item(final.at(i));
                    // A stale final list must never resurrect a superseded item.
                    if (!emit_ || field(final.at(i), "type") != "reasoning") continue;
                    const auto id = field(final.at(i), "id");
                    auto [first,last] = items_.equal_range(i);
                    for (; first != last; ++first) {
                        auto& accepted = first->second;
                        if (field(accepted.value, "type") == "reasoning" && accepted.summaries.id == id) {
                            accepted.summaries.collect(final.at(i));
                            break;
                        }
                    }
                }
            }
            auto& output = response["output"] = Json::array();
            for (auto& pair : items_) output.push_back(std::move(pair.second.value));
        }
        validate(response);
        const auto& output = response.at("output");
        if (refusal_ && std::none_of(output.begin(), output.end(), refusal_item))
            response["output"] = Json::array({{{"type", "refusal"}}});
        result_ = std::move(response);
    }
}

Json Stream::finish_json(std::string_view body) {
    result_ = decode_json(body);
    return finish();
}

// Previews are transient. Publish one confirmed part per successful attempt,
// keeping the journal's 20,000-code-point limit separate from display.
void Stream::publish(const Summaries& summaries) const {
    for (const auto& [index, part] : summaries.parts) {
        if (!part.complete || part.text.empty()) continue;
        emit_({{"type", "reasoning_summary_complete"}, {"text", part.text}});
        size_t bytes = 0, chars = 0;
        for (unsigned char byte : part.text) {
            if ((byte & 0xc0) != 0x80 && ++chars > 20000) break;
            ++bytes;
        }
        emit_({{"type", "reasoning"}, {"text", part.text.substr(0, bytes)}});
    }
}

Json Stream::finish() {
    if (result_.is_null()) throw StreamFailure("Stream interrupted before its final response.");
    if (emit_) {
        if (items_.empty()) {
            const auto& output = result_.at("output");
            for (size_t i = 0; i < output.size(); ++i) publish(take_summaries(output.at(i), i));
        } else {
            for (const auto& [position, item] : items_) publish(item.summaries);
        }
        // Some providers emit standalone completed parts without a reasoning
        // output item. A late event for a replaced ID is not a standalone part.
        for (const auto& [position, group] : pending_)
            if (group.id.empty() || !items_.contains(position)) publish(group);
    }
    return std::move(result_);
}

namespace {

class Provider final : public IProvider {
    http::Client client_;
    std::string api_;
    bool paper_;
    static auto& rng() {
        static thread_local std::mt19937 engine(std::random_device{}());
        return engine;
    }

public:
    Provider(std::string base, std::string key, std::string api, bool paper)
        : client_(std::move(base), std::move(key), api == "anthropic" ? http::Operation::messages :
          api == "chat" ? http::Operation::chat : http::Operation::responses), api_(std::move(api)), paper_(paper) {}

    Json respond(const Json& request, std::stop_token stop, const Sink& emit) override {
        const auto body = api_ == "responses" ? request.dump() : wire::request(api_, request).dump();
        Json headers = Json::object();
        if (api_ == "responses" && !paper_ && request.contains("prompt_cache_key"))
            headers["session_id"] = request.at("prompt_cache_key");
        constexpr std::size_t max_reply = 64 * 1024 * 1024, max_error = 128 * 1024;
        unsigned requests = 0, streams = 0, connections = 0;
        for (;;) {
            if (stop.stop_requested()) throw Cancelled{};
            unsigned retry_status = 0;
            std::optional<unsigned> advised_ms;
            bool partial_text = false;
            // Every wire attempt owns its own deltas, proposed tools and pending
            // summaries. Only a terminal response can reach the agent loop.
            Stream stream([&](const Json& event) {
                if (event.at("type") == "text" && event.at("text") != "") partial_text = true;
                if (emit) emit(event);
            });
            enum class Layer { request, stream, connection };
            Layer layer = Layer::request;
            std::string reason;
            std::string buffered;
            std::size_t received = 0;
            bool first = true;
            try {
                auto reply = client_.send(body, stop, [&](const http::Reply& head, std::string_view bytes) {
                    if (first && !bytes.empty()) {
                        first = false;
                        if (emit) emit({{"type", "provider_first_byte"}});
                    }
                    if (head.status != 200) {
                        buffered += bytes.substr(0, max_error - buffered.size());
                        return buffered.size() == max_error;
                    }
                    received += bytes.size();
                    if (received > max_reply) throw ProviderError("error", "Provider response exceeds 64 MiB");
                    if (!head.json && api_ == "responses") return stream.feed(bytes);
                    buffered += bytes;
                    return false;
                }, headers);
                if (reply.status == 200 && api_ != "responses")
                    return wire::response(api_, Json::parse(buffered));
                if (reply.status == 200)
                    return reply.json ? stream.finish_json(buffered) : stream.finish();

                auto payload = Json::parse(buffered, nullptr, false);
                const auto& error = payload.contains("error") ? payload.at("error") : payload;
                auto failure = classify_error(reply.status, error);
                if (failure.code != "error" || terminal_error(error) || reply.retry_after_ms.value_or(0) > 30000)
                    throw failure;
                const auto code = lower(field(error,"code"));
                const bool limited = code == "rate_limit_exceeded" || code == "rate_limit_error";
                if (reply.status >= 500 && requests < 4) layer = Layer::request;
                else if (reply.status == 408 || reply.status == 409 ||
                         (reply.status == 429 && (limited || reply.retry_after_ms)) ||
                         (reply.status >= 500 && reply.retry_after_ms)) layer = Layer::stream;
                else throw failure;
                reason = "HTTP " + std::to_string(reply.status) + ".";
                retry_status = reply.status;
                advised_ms = reply.retry_after_ms;
            } catch (const StreamFailure& failure) {
                layer = Layer::stream;
                retry_status = 200;
                reason = failure.what();
                advised_ms = failure.advised_ms;
            } catch (const http::TransientError& failure) {
                layer = received ? Layer::stream : Layer::connection;
                reason = failure.what();
            }
            if (stop.stop_requested()) throw Cancelled{};
            if (stream.refused()) throw ProviderError("refusal", "The provider declined this request.");
            if (partial_text)
                throw ProviderError("error",reason + " Not retried after partial assistant text. Resume to continue.");
            const bool reconnect = layer == Layer::stream;
            const bool connect = layer == Layer::connection;
            auto& count = reconnect ? streams : connect ? connections : requests;
            const unsigned limit = reconnect ? 5 : connect ? 2 : 4;
            const std::string name = reconnect ? "stream" : connect ? "connection" : "request";
            if (count >= limit)
                throw ProviderError("error",reason + " Stopped after " + std::to_string(count) + " " + name + " retries.");
            if (reconnect) requests = 0; // A new stream gets its own request retry budget.
            const unsigned base = 200u << count;
            const unsigned delay_ms = advised_ms ? *advised_ms :
                std::uniform_int_distribution<unsigned>(base - base/10, base + base/10)(rng());
            ++count;
            if (emit) emit({{"type", "retry"}, {"layer",name}, {"reason",reason}, {"max_retries",limit},
                            {"attempt", count}, {"delay_ms", delay_ms}, {"http_status", retry_status}});
            std::mutex mutex;
            std::unique_lock lock(mutex);
            std::condition_variable_any{}.wait_for(lock, stop, std::chrono::milliseconds(delay_ms), []{ return false; });
            if (emit) emit({{"type", "backoff_end"}});
            if (stop.stop_requested()) throw Cancelled{};
        }
    }
};

} // namespace
} // namespace fh::responses

namespace fh {
std::unique_ptr<IProvider> make_provider(std::string api_base, std::string api_key, std::string api, bool paper) {
    return std::make_unique<responses::Provider>(std::move(api_base), std::move(api_key), std::move(api), paper);
}
} // namespace fh
