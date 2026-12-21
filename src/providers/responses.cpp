#include "providers/responses.hpp"
#include "core/compaction.hpp"
#include "providers/wire.hpp"
#include "win32/http.hpp"

#include <algorithm>
#include <chrono>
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
    if (code == "insufficient_quota") return {"error", "Provider quota exhausted."};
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

void Stream::dispatch() {
    if (data_ == "[DONE]") throw ProviderError("error", "Stream ended without a final response.");
    auto packet = Json::parse(data_, nullptr, false);
    if (!packet.is_object()) malformed();
    auto kind = field(packet, "type");
    if (kind.empty()) kind = event_;
    if (kind == "error") {
        throw classify_error(200, packet.contains("error") ? packet.at("error") : packet);
    } else if (kind == "response.reasoning_summary_text.delta" && packet.contains("delta") && packet.at("delta").is_string()) {
        if (emit_) emit_({{"type", "reasoning_summary"}, {"text",packet.at("delta")}});
    } else if (kind == "response.output_text.delta") {
        if (!packet.contains("delta") || !packet.at("delta").is_string()) malformed();
        if (emit_) emit_({{"type", "text"}, {"text", packet.at("delta")}});
    } else if (kind == "response.refusal.delta" || kind == "response.refusal.done") {
        refusal_ = true;
    } else if (kind == "response.output_item.done") {
        if (!packet.contains("output_index") || !packet.at("output_index").is_number_integer() ||
            packet.at("output_index") < 0 || packet.at("output_index") > 1000000 ||
            !packet.contains("item") || !packet.at("item").is_object()) malformed();
        int index = packet.at("output_index").get<int>();
        if (!items_.emplace(index, std::move(packet.at("item"))).second) malformed();
        refusal_ |= refusal_item(items_.at(index));
    } else if (kind == "response.completed" || kind == "response.incomplete" || kind == "response.failed") {
        if (!packet.contains("response") || !packet.at("response").is_object()) malformed();
        auto response = std::move(packet.at("response"));
        if (kind == "response.failed") throw classify_error(200, response.value("error", Json{}));
        if (field(response, "status") != kind.substr(9)) malformed();
        // Some providers only supply status and usage in the final event.
        if (!items_.empty() && (!response.contains("output") || response.at("output").empty())) {
            auto& output = response["output"] = Json::array();
            for (auto& pair : items_) output.push_back(std::move(pair.second));
        }
        validate(response);
        const auto& output = response.at("output");
        if (refusal_ && std::none_of(output.begin(), output.end(), refusal_item))
            response["output"] = Json::array({{{"type", "refusal"}}});
        result_ = std::move(response);
    }
}

Json Stream::finish() {
    if (result_.is_null()) throw ProviderError("error", "Stream interrupted before its final response.");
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
        constexpr std::size_t max_reply = 64 * 1024 * 1024, max_error = 128 * 1024;
        for (unsigned attempt = 0;; ++attempt) {
            unsigned delay_ms = 500u << attempt, retry_status = 0;
            std::optional<unsigned> advised_ms;
            Stream stream(emit);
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
                });
                if (reply.status == 200 && api_ != "responses")
                    return wire::response(api_, Json::parse(buffered));
                if (reply.status == 200)
                    return reply.json ? decode_json(buffered) : stream.finish();

                auto payload = Json::parse(buffered, nullptr, false);
                const auto& error = payload.contains("error") ? payload.at("error") : payload;
                auto failure = classify_error(reply.status, error);
                const bool transient = reply.status == 408 || reply.status == 429 || reply.status == 500 ||
                                       reply.status == 502 || reply.status == 503 || reply.status == 504;
                if (!transient || attempt >= 4 || failure.code != "error" ||
                    terminal_error(error) || reply.retry_after_ms.value_or(0) > 30000)
                    throw failure;
                retry_status = reply.status;
                advised_ms = reply.retry_after_ms;
            } catch (const http::TransientError&) {
                if (received || attempt >= 2) throw;
            }
            if (paper_) {
                // agent.py:retry_delay uses 200 ms exponential delays with ±10% jitter;
                // explicit server advice replaces the delay instead of setting a floor.
                if (advised_ms) delay_ms = *advised_ms;
                else {
                    const unsigned base = 200u << attempt;
                    delay_ms = std::uniform_int_distribution<unsigned>(base - base/10, base + base/10)(rng());
                }
            } else delay_ms = std::max(delay_ms, advised_ms.value_or(0));
            if (emit) emit({{"type", "retry"}, {"attempt", attempt + 1}, {"delay_ms", delay_ms}, {"http_status", retry_status}});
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
