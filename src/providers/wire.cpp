#include "providers/wire.hpp"
#include "core/agent.hpp"

namespace fh::wire {
std::string_view image_part(std::string_view api) {
    if (api == "responses") return "an input_image part";
    if (api == "chat") return "an image_url part";
    if (api == "anthropic") return "an image block";
    throw std::invalid_argument("Unknown transcript format.");
}

namespace {
Json image(const std::string& url) {
    auto mark = url.find(";base64,");
    if (!url.starts_with("data:image/") || mark == url.npos)
        throw ProviderError("history_rejected", "Expected a base64 image data URL.");
    return {{"type", "image"}, {"source", {{"type", "base64"}, {"media_type", url.substr(5, mark-5)},
                                             {"data", url.substr(mark+8)}}}};
}

void add(Json& out, const std::string& role, Json block) {
    if (out.empty() || out.back().at("role") != role)
        out.push_back({{"role", role}, {"content", Json::array()}});
    out.back().at("content").push_back(std::move(block));
}

// A message from the editable file is data, never a request to execute a tool.
Json call(const Json& id, const Json& name, const Json& args) {
    return {{"type", "function_call"}, {"call_id", id}, {"name", name}, {"arguments", args}};
}
} // namespace

Json messages(std::string_view api, const Json& input) {
    if (api == "responses") return input;
    bool anthropic = api == "anthropic";
    Json out = Json::array();
    for (const auto& item : input) {
        const auto kind = item.value("type", "message");
        if (kind == "function_call_output") {
            if (anthropic) add(out, "user", {{"type", "tool_result"}, {"tool_use_id", item.at("call_id")},
                                             {"content", item.at("output")}});
            else out.push_back({{"role", "tool"}, {"tool_call_id", item.at("call_id")}, {"content", item.at("output")}});
        } else if (kind == "function_call") {
            if (anthropic) {
                auto args = Json::parse(item.at("arguments").get_ref<const std::string&>());
                add(out, "assistant", {{"type", "tool_use"}, {"id", item.at("call_id")},
                                       {"name", item.at("name")}, {"input", std::move(args)}});
            } else {
                if (out.empty() || out.back().at("role") != "assistant")
                    out.push_back({{"role", "assistant"}, {"content", nullptr}});
                Json fn{{"type", "function"}, {"id", item.at("call_id")},
                        {"function", {{"name", item.at("name")}, {"arguments", item.at("arguments")}}}};
                if (item.contains("extra_content")) fn["extra_content"] = item.at("extra_content");
                out.back()["tool_calls"].push_back(std::move(fn));
            }
        } else if (kind == "provider_block" && anthropic) {
            add(out, "assistant", item.at("block"));
        } else if (kind == "message") {
            const std::string role = item.at("role") == "assistant" ? "assistant" : "user";
            const auto& content = item.at("content");
            if (content.is_string()) add(out, role, {{"type", "text"}, {"text", content}});
            else for (const auto& part : content) {
                if (part.at("type") == "input_image") {
                    if (anthropic) add(out, role, image(part.at("image_url").get<std::string>()));
                    else add(out, role, {{"type", "image_url"}, {"image_url", {{"url", part.at("image_url")}}}});
                } else add(out, role, {{"type", "text"}, {"text", part.at("text")}});
            }
        } else throw ProviderError("history_rejected", "Unsupported provider message.");
    }
    return out;
}

Json items(std::string_view api, const Json& input) {
    if (api == "responses" || !input.is_array()) return input;
    Json out = Json::array();
    for (const auto& m : input) {
        auto role = m.at("role").get<std::string>();
        if (role == "tool" && api == "chat") {
            out.push_back({{"type", "function_call_output"}, {"call_id", m.at("tool_call_id")}, {"output", m.at("content")}});
            continue;
        }
        if (role != "assistant" && role != "user") return nullptr;
        auto content = m.value("content", Json{});
        if (content.is_string()) content = Json::array({{{"type", "text"}, {"text", content}}});
        if (!content.is_array() && !(api == "chat" && m.contains("tool_calls") && content.is_null())) return nullptr;
        for (const auto& block : content) {
            if (block.at("type") == "text") {
                auto msg = message(role, block.at("text").get<std::string>());
                if (role == "assistant") msg["content"][0]["type"] = "output_text";
                out.push_back(std::move(msg));
            } else if (role == "user" && (block.at("type") == "image" || block.at("type") == "image_url")) {
                std::string url;
                if (api == "chat") url = block.at("image_url").at("url").get<std::string>();
                else {
                    const auto& source = block.at("source");
                    if (source.at("type") != "base64") return nullptr;
                    url = "data:" + source.at("media_type").get<std::string>() + ";base64," + source.at("data").get<std::string>();
                }
                out.push_back({{"type", "message"}, {"role", "user"},
                    {"content", Json::array({{{"type", "input_image"}, {"image_url", url}}})}});
            } else if (api != "anthropic") return nullptr;
            else if (block.at("type") == "tool_result" && role == "user")
                out.push_back({{"type", "function_call_output"}, {"call_id", block.at("tool_use_id")}, {"output", block.at("content")}});
            else if (block.at("type") == "tool_use" && role == "assistant")
                out.push_back(call(block.at("id"), block.at("name"), block.at("input").dump()));
            else if ((block.at("type") == "thinking" || block.at("type") == "redacted_thinking") && role == "assistant")
                out.push_back({{"type", "provider_block"}, {"block", block}});
            else return nullptr;
        }
        if (m.contains("tool_calls")) {
            if (api != "chat" || role != "assistant" || !m.at("tool_calls").is_array()) return nullptr;
            for (const auto& fn : m.at("tool_calls")) {
                const auto& f = fn.at("function");
                auto entry = call(fn.at("id"), f.at("name"), f.at("arguments"));
                if (fn.contains("extra_content")) entry["extra_content"] = fn.at("extra_content");
                out.push_back(std::move(entry));
            }
        }
    }
    return out;
}

Json request(std::string_view api, const Json& body) {
    if (api == "responses") return body;
    Json result{{"model", body.at("model")}, {"messages", messages(api, body.at("input"))}};
    auto& tools = body.at("tools");
    for (auto tool : tools) {
        tool.erase("type"); tool.erase("strict");
        if (api == "anthropic") {
            tool["input_schema"] = tool.at("parameters"); tool.erase("parameters");
            result["tools"].push_back(std::move(tool));
        } else result["tools"].push_back({{"type", "function"}, {"function", tool}});
    }
    if (api == "anthropic") {
        result["system"] = body.at("instructions");
        result["max_tokens"] = 32000;
        result["cache_control"] = {{"type", "ephemeral"}};
        if (body.contains("reasoning") && body.at("reasoning").at("effort") != "none") {
            result["thinking"] = {{"type","adaptive"}};
            result["output_config"] = body.at("reasoning");
        }
    } else {
        result["messages"].insert(result["messages"].begin(), Json{{"role","system"}, {"content", body.at("instructions")}});
        if (body.contains("reasoning")) result["reasoning_effort"] = body.at("reasoning").at("effort");
    }
    return result;
}

Json response(std::string_view api, const Json& result) {
    bool anthropic = api == "anthropic";
    const auto& choice = anthropic ? result : result.at("choices").at(0);
    const auto& msg = anthropic ? choice : choice.at("message");
    auto reason = choice.at(anthropic ? "stop_reason" : "finish_reason").get<std::string>();
    if (reason == "refusal" || reason == "content_filter" || !msg.value("refusal", Json{}).is_null())
        throw ProviderError("refusal", "The provider declined this request.");
    bool incomplete = reason == "length" || reason == "max_tokens";
    if (msg.at("role") != "assistant" || (!incomplete && reason != "stop" && reason != "end_turn" &&
        reason != "tool_calls" && reason != "tool_use" && reason != "stop_sequence"))
        throw ProviderError("error", "Unexpected provider completion state.");
    auto output = items(api, Json::array({msg}));
    if (!output.is_array()) throw ProviderError("error", "Unsupported assistant content.");
    Json usage = Json::object();
    if (result.contains("usage") && result.at("usage").is_object()) {
        const auto& u = result.at("usage");
        if (anthropic) {
            auto read = u.value("cache_read_input_tokens", 0LL), write = u.value("cache_creation_input_tokens", 0LL);
            usage = {{"input_tokens", u.at("input_tokens").get<int64_t>() + read + write}, {"output_tokens", u.at("output_tokens")},
                     {"input_tokens_details", {{"cached_tokens", read}, {"cache_write_tokens", write}}}};
        } else usage = {{"input_tokens", u.at("prompt_tokens")}, {"output_tokens", u.at("completion_tokens")},
                        {"input_tokens_details", u.value("prompt_tokens_details", Json::object())}};
    }
    return {{"status", incomplete ? "incomplete" : "completed"}, {"output", std::move(output)}, {"usage", usage}};
}
} // namespace fh::wire
