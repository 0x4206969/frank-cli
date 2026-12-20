#include "core/context.hpp"
#include "core/timeline.hpp"
#include "core/agent.hpp"
#include "win32/files.hpp"
#include <format>
#include <windows.h>
#include <wincrypt.h>
#include <unordered_set>

namespace fh {
std::string prompt_for(const fs::path& session) {
    return "You are a coding agent on Windows. You decide how to solve the task. This host sends the "
           "conversation, runs your Bash calls in order, and appends their results. Each call starts a "
           "fresh Git for Windows Bash in the project directory. Native programs can receive MSYS path "
           "conversion. Background processes last at most until this session host exits.\n\n"
           "Your editable context is " + utf8(session / "transcript.json") +
           " ($FREEHAND_SESSION/transcript.json). You can shorten or reorganize its items array. "
           "Changes are read after each turn, keeping the new command results. Preserve tool call/result pairs. "
           "Earlier versions are in $FREEHAND_SESSION/.state/context/<snapshot-id>.json. The host appends a "
           "usage and time meter. Reply without a tool call when finished.";
}

// Appendix B. Keep shell details in the tool description, not in the task.
std::string paper_prompt(const Options& opts) {
    if (opts.control_window)
        return "You are a coding agent. You run inside a minimal framework: one loop that sends this conversation to you, "
               "executes the tools you call, and appends their results. How you approach the task is yours to manage. "
               "Your goal is to complete the task as efficiently and accurately as possible, giving it your best effort. "
               "Tools: bash and view_image. When the task is done, reply without calling a tool: that reply ends the "
               "task, so say what was produced and where.";
    const auto path = utf8(opts.session / "transcript.json");
    const auto part = opts.api == "anthropic" ? "an image block" :
        opts.api == "chat" ? "an image_url part" : "an input_image part";
    return "You are a coding agent. You run inside a minimal framework: one loop that sends this conversation to you, "
           "executes the tools you call, and appends their results. Nothing else is decided for you. How you approach "
           "the task, how you use your context, and so on are all yours to manage. We do not restrict how you complete "
           "the task; your goal is to complete it as efficiently and accurately as possible, giving it your best effort.\n\n"
           "Tool: bash.\n\nYour editable context is stored in " + path + ". The framework writes it after every turn. "
           "You can edit it to remove, shorten or reorganize anything; if the file changes, your version is what gets "
           "sent next. Good context management should reduce overhead and remove irrelevant information from the "
           "context so you can stay more focused and do better work.\n\nTo view an image, add it as " + part + " to " +
           path + "; you will see it on the next turn.\n\nAfter each turn the framework appends one line with the turn "
           "number, the current context size, tokens and cost so far, and elapsed time.\n\nWhen the task is done, reply "
           "without calling a tool: that reply ends the task, so say what was produced and where.";
}

Json message(std::string_view role, std::string_view text) {
    return {{"type", "message"}, {"role", role},
            {"content", Json::array({{{"type", "input_text"}, {"text", text}}})}};
}

namespace {
bool replayable(const Json& item) {
    if (!item.contains("type") || item["type"] != "reasoning") return true;
    auto content = item.find("encrypted_content");
    return content != item.end() && content->is_string() && !content->get_ref<const std::string&>().empty();
}

Json request_for(const Options& opts, const Json& history) {
    Json props = {{"command", {{"type", "string"}}},
                  {"timeout_s", {{"type", "integer"}, {"minimum", 1}, {"maximum", 86400}}}};
    Json required = Json::array({"command"});
    if (opts.interactive && !opts.paper) {
        props["description"] = {{"type", "string"}, {"description", "A brief description for the user"}};
        required.push_back("description");
    }
    Json bash = {
        {"type", "function"}, {"name", "bash"}, {"strict", false},
        {"description", "Run Git Bash in the project directory. Returns combined output and exit status. "
                        "Default timeout is " + std::to_string(opts.timeout_s) +
                        " seconds. For a background job use nohup CMD > LOG 2>&1 & and read LOG later."},
        {"parameters", {{"type", "object"}, {"properties", props}, {"required", required},
                        {"additionalProperties", false}}}
    };
    Json input = Json::array();
    Json tools = Json::array({bash});
    if (opts.control_window) {
        Json params{{"type", "object"}, {"properties", {{"path", {{"type", "string"}}}}},
                    {"required", Json::array({"path"})}, {"additionalProperties", false}};
        tools.push_back({{"type", "function"}, {"name", "view_image"}, {"strict", false},
                         {"description", "View a PNG or JPEG file in the task directory."}, {"parameters", params}});
    }
    if (opts.chatgpt) {
        tools = Json::array({{{"type","namespace"}, {"name","fhwin"},
                              {"description","Local Windows project shell"}, {"tools", tools}}});
    }
    for (auto item : history) {
        // Stateless requests keep call_id pairing but don't rely on server-stored objects.
        if (!replayable(item)) continue;
        item.erase("id");
        input.push_back(std::move(item));
    }
    Json request = {{"model", opts.model}, {"instructions", opts.instructions}, {"input", std::move(input)},
            {"tools", std::move(tools)}, {"store", false}, {"stream", true},
            {"include", Json::array({"reasoning.encrypted_content"})}};
    if (opts.thinking != "default") request["reasoning"] = {{"effort", opts.thinking}};
    return request;
}

struct Parsed {
    std::string reply;
    std::vector<Json> calls;
    bool refused = false;
};

Parsed inspect(const Json& response) {
    Parsed result;
    std::unordered_set<std::string> ids;
    const auto status = response.value("status", "");
    if ((status != "completed" && status != "incomplete") ||
        !response.contains("output") || !response["output"].is_array())
        throw ProviderError("error", "Provider returned no completed response.");
    auto details = response.value("incomplete_details", Json{});
    if (details.is_object() && details.value("reason", "") == "content_filter") result.refused = true;
    for (const auto& item : response["output"]) {
        const auto type = item.value("type", "");
        if (type.empty()) throw ProviderError("error", "Provider output item has no type.");
        if (type == "refusal") result.refused = true;
        if (type == "function_call") {
            auto id = item.value("call_id", "");
            if (id.empty() || !ids.insert(id).second)
                throw ProviderError("error", "Missing or duplicate function call ID.");
            if (!item.contains("name") || !item.at("name").is_string() ||
                (item.contains("status") && !item.at("status").is_string()))
                throw ProviderError("error", "Malformed function call.");
            result.calls.push_back(item);
        }
        if (type == "message" && item.contains("content")) {
            for (const auto& part : item["content"]) {
                if (part.value("type", "") == "refusal") result.refused = true;
                if (part.value("type", "") == "output_text") result.reply += part.value("text", "");
            }
        }
    }
    return result;
}

Json view_image(const Json& call) {
    try {
        auto args = Json::parse(call.at("arguments").get_ref<const std::string&>());
        auto relative = fs::path(widen(args.at("path").get<std::string>()));
        if (!relative.has_root_path()) {
            auto file = fs::canonical(relative);
            auto local = file.lexically_relative(fs::canonical(fs::current_path()));
            if (!local.empty() && *local.begin() != ".." && fs::is_regular_file(file) && fs::file_size(file) <= 4000000) {
                auto bytes = read_file(file);
                std::string mime;
                if (bytes.starts_with("\x89PNG\r\n\x1a\n")) mime = "image/png";
                if (bytes.starts_with("\xff\xd8\xff")) mime = "image/jpeg";
                auto data = reinterpret_cast<const BYTE*>(bytes.data());
                auto n = static_cast<DWORD>(bytes.size());
                constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
                DWORD size = 0;
                if (!mime.empty() && CryptBinaryToStringA(data, n, flags, nullptr, &size)) {
                    std::string text(size, 0);
                    if (CryptBinaryToStringA(data, n, flags, text.data(), &size)) {
                        text.resize(size);
                        return Json::array({{{"type", "input_image"}, {"image_url", "data:" + mime + ";base64," + text}}});
                    }
                }
            }
        }
    } catch (const std::exception&) {}
    return "Expected a local PNG or JPEG of at most 4 MB inside the project.";
}

Json output_for(const Json& call, std::string_view text) {
    return {{"type", "function_call_output"}, {"call_id", call.at("call_id")}, {"output", text}};
}

std::string execute(const Json& call, const Options& opts, const fs::path& file, bool incomplete,
                    IShell& shell, ShellStats& stats, std::stop_token stop, const Sink& emit) {
    if (call.value("name", "") != "bash") return "Unknown tool. Nothing was run.";
    if (call.contains("namespace") && !call["namespace"].is_null() &&
        (!opts.chatgpt || call["namespace"] != "fhwin"))
        return "Unknown tool namespace. Nothing was run.";
    if (call.value("status", incomplete ? "incomplete" : "completed") != "completed")
        return "Incomplete tool call. Nothing was run.";
    if (!call.contains("arguments") || !call["arguments"].is_string()) return "Missing Bash arguments.";
    auto args = Json::parse(call["arguments"].get_ref<const std::string&>(), nullptr, false);
    if (!args.is_object() || !args.contains("command") || !args["command"].is_string())
        return "Expected a JSON object with a string command. Nothing was run.";
    const auto& command = args["command"].get_ref<const std::string&>();
    if (command.empty() || command.find('\0') != std::string::npos) return "Invalid Bash command. Nothing was run.";
    for (const auto& [key, val] : args.items()) {
        if (key == "command" || (key == "description" && opts.interactive && !opts.paper && val.is_string())) continue;
        if (key != "timeout_s") return "Unexpected Bash argument. Nothing was run.";
        if (!val.is_number_integer() || val.get<int64_t>() < 1 || val.get<int64_t>() > 86400)
            return "timeout_s must be an integer from 1 through 86400. Nothing was run.";
    }
    const auto timeout = args.value("timeout_s", opts.timeout_s);
    if (emit) emit({{"type", "tool_start"}, {"call_id", call["call_id"]}, {"command", command},
          {"description", args.value("description", "")}, {"timeout_s", timeout}, {"output", utf8(file)}});
    try {
        return shell.run(command, timeout, file, stop, emit, &stats);
    } catch (const Cancelled&) {
        throw;
    } catch (const std::exception& e) {
        stats.failed = true;
        return std::string("Bash runner error: ") + e.what();
    }
}
} // namespace

Result submit(const Options& opts, std::string text, ISessionStore& store, IProvider& provider,
              IShell& shell, std::stop_token stop, const Sink& emit,
              const std::function<void(std::string_view)>& on_reply) {
    Timeline timeline(emit);
    auto& meta = store.meta();
    Meter meter(meta, opts, Clock::now());
    auto update = [&] {
        meter.update(Clock::now());
        meta["updated_ms"] = unix_ms();
    };
    auto finish = [&](std::string status, std::string summary) {
        timeline.end(status);
        timeline.begin("finalize");
        update();
        meta["status"] = status;
        store.checkpoint();
        atomic_write(opts.session / "log/result.md", "# " + status + "\n\n" + summary + "\n");
        timeline.end();
        timeline.finish(status);
        return Result{std::move(status), std::move(summary)};
    };
    timeline.turn = meta.value("turn", int64_t{}) + 1;
    timeline.begin("input");
    store.reconcile();
    store.append(message("user", text));
    meta["status"] = "running";
    unsigned empty = 0;
    bool retried_edit = false;
    for (unsigned attempt = 0; attempt < opts.max_turns;) {
        ++timeline.request;
        timeline.turn = meta.value("turn", int64_t{}) + 1;
        timeline.begin("checkpoint");
        update();
        store.checkpoint();
        timeline.end();
        if (stop.stop_requested()) return finish("interrupted", "Interrupted.");
        if (auto reason = meter.budget_stop(); !reason.empty()) return finish("stopped_max_cost", reason);
        if (opts.control_window && !retried_edit && !meta.value("edit_pending", false) &&
            meta.value("last_context_tokens", 0LL) * 10 >= opts.control_window * 9) {
            try {
                timeline.begin("control_summary");
                compact_context(store, opts, provider, stop, emit);
                timeline.end();
                timeline.turn = meta.value("turn", 0LL) + 1;
                if (auto reason = meter.budget_stop(); !reason.empty()) return finish("stopped_max_cost", reason);
            } catch (const Cancelled&) { return finish("interrupted", "Interrupted."); }
              catch (const std::runtime_error& e) { return finish("summary_failed", e.what()); }
        }
        // Opt-in local pressure relief only. No extra inference, and never
        // replace pending edits or immediately repeat a rejected trim.
        if (!opts.paper && opts.auto_trim_tokens > 0 && !retried_edit && !meta.value("edit_pending", false) &&
            meta.value("last_context_tokens", 0LL) >= opts.auto_trim_tokens) {
            timeline.begin("auto_trim");
            auto plan = trim_outputs(store.items());
            if (plan.trimmed && paired_calls(plan.items)) {
                store.replace_context(std::move(plan.items), "auto-trim");
            }
            timeline.end();
        }
        Json response;
        Parsed parsed;
        try {
            timeline.begin("prepare");
            auto request = request_for(opts, store.items());
            response = timeline.respond(provider, request, stop, emit);
            timeline.begin("decode");
            store.accepted();
            meter.account(response.value("usage", Json{}));
            parsed = inspect(response);
            timeline.end();
        } catch (const Cancelled&) {
            return finish("interrupted", "Interrupted.");
        } catch (const ProviderError& e) {
            timeline.end(e.code);
            if ((e.code == "history_rejected" || e.code == "context_full") && !retried_edit) {
                timeline.begin("rollback");
                retried_edit = store.revert();
                timeline.end(retried_edit ? "ok" : "unavailable");
                if (retried_edit) {
                    // A rejected edit has not consumed a successful model turn.
                    continue;
                }
            }
            return finish(e.code, e.what());
        } catch (const Json::exception&) {
            return finish("error", "Malformed provider response.");
        }
        ++attempt;
        retried_edit = false;
        if (parsed.refused) return finish("refusal", "The model declined this request.");
        const bool incomplete = response.at("status") == "incomplete";
        if (!incomplete && parsed.calls.empty() && parsed.reply.find_first_not_of(" \n\r\t") == std::string::npos) {
            if (++empty >= 3) return finish("error", "Three consecutive empty responses.");
            continue;
        }
        empty = 0;
        if (on_reply) {
            timeline.begin("render_tail");
            on_reply(parsed.reply);
        }
        timeline.begin("stage_response");
        for (auto item : response.at("output")) {
            if (!replayable(item)) continue;
            if (item.at("type") == "function_call") item.erase("status");
            store.append(item);
        }
        const auto turn = meta.at("turn").get<int64_t>();
        update();
        if (!parsed.calls.empty()) store.stage();
        timeline.end();
        size_t next = 0;
        try {
            for (; next < parsed.calls.size(); ++next) {
                if (stop.stop_requested()) throw Cancelled{};
                const auto& call = parsed.calls[next];
                auto file = opts.session / "log/outputs" / std::format("t{:03}_c{}.txt", turn, next + 1);
                auto detail = Json{{"call_id", call.at("call_id")}, {"output_file", utf8(file.filename())}};
                bool launched = false;
                timeline.begin("validate_tool", detail);
                if (opts.control_window && !incomplete && call.at("name") == "view_image" &&
                    call.value("status", "completed") == "completed" && !call.contains("namespace")) {
                    timeline.begin("view_image", {{"call_id", call.at("call_id")}});
                    store.append({{"type", "function_call_output"}, {"call_id", call.at("call_id")}, {"output", view_image(call)}});
                    store.stage();
                    timeline.end();
                    continue;
                }
                ShellStats stats;
                auto result = execute(call, opts, file, incomplete, shell, stats, stop, [&](const Json& event) {
                    if (event.at("type") == "tool_start") {
                        timeline.end();
                        if (emit) emit(event);
                        launched = true;
                        auto bash = detail;
                        const auto& desc = event.at("description").get_ref<const std::string&>();
                        if (!desc.empty() && desc.size() <= 200 && desc.find_first_of("\r\n") == desc.npos)
                            bash["description"] = desc;
                        timeline.begin("bash", std::move(bash));
                        return;
                    }
                    if (event.at("type") == "tool_output") timeline.mark("first_output_us");
                    if (emit) emit(event);
                });
                if (launched) timeline.shell_result(stats);
                else timeline.end("skipped");
                timeline.begin("save_tool", detail);
                store.append(output_for(call, result));
                update();
                store.stage();
                timeline.end();
                if (emit) emit({{"type", "tool_end"}, {"call_id", call.at("call_id")}, {"result", result}});
            }
        } catch (const Cancelled&) {
            timeline.end("interrupted");
            timeline.begin("close_pending");
            for (; next < parsed.calls.size(); ++next)
                store.append(output_for(parsed.calls[next], "[interrupted by user, effects unknown]"));
            return finish("interrupted", "Interrupted.");
        }
        timeline.begin("reconcile");
        store.reconcile();
        timeline.begin("meter");
        update();
        auto line = meter.line();
        if (!opts.control_window) store.append(message("developer", line));
        if (emit) emit({{"type", "meter"}, {"message", line}, {"turn", turn}, {"usage", response.value("usage", Json{})}});
        timeline.end();
        if (stop.stop_requested()) return finish("interrupted", "Interrupted.");
        if (!incomplete && parsed.calls.empty()) return finish("done", parsed.reply);
    }
    return finish("stopped_max_turns", "Turn limit reached.");
}
} // namespace fh
