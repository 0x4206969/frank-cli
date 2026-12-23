#include "core/context.hpp"
#include "core/compaction.hpp"
#include "core/workspace.hpp"
#include "core/timeline.hpp"
#include "core/agent.hpp"
#include "win32/files.hpp"
#include <format>
#include <condition_variable>
#include <mutex>
#include <windows.h>
#include <wincrypt.h>
#include <unordered_set>

namespace fh {
Json message(std::string_view role, std::string_view text) {
    return {{"type", "message"}, {"role", role},
            {"content", Json::array({{{"type", "input_text"}, {"text", text}}})}};
}

// Shared by the normal turn and tool-free summaries. The cache key is the
// opaque session ID, never the project or session path. Harbor leaves it out.
void configure_request(Json& request, const Options& opts) {
    if (opts.thinking != "default") request["reasoning"] = {{"effort", opts.thinking}};
    if (opts.api != "responses") return;
    request["parallel_tool_calls"] = true;
    if (!opts.paper) {
        request["include"] = Json::array({"reasoning.encrypted_content"});
        if (opts.thinking == "default") request["reasoning"]["effort"] = "medium";
    }
    if (!opts.paper && !opts.session.empty()) {
        request["prompt_cache_key"] = utf8(opts.session.filename());
        if (opts.interactive) {
            request["reasoning"]["summary"] = opts.detailed_summary ? "detailed" : "auto";
        }
    }
}

// Direct translation of runtime/agent.py:tool_specs at 200c7d9586.
// Copyright (c) Microsoft Corporation. See src/prompts/Microsoft-FreeHand-LICENSE.txt.
Json tool_specs(std::string_view user, bool interactive) {
    Json properties{{"command", {{"type", "string"}}},
                    {"timeout_s", {{"type", "integer"}, {"description", "seconds before the command is killed"}}}};
    Json required = Json::array({"command"});
    if (interactive) {
        properties["description"] = {{"type", "string"}, {"description", R"fh(Required: a clear, concise description of what this command does, in active voice and in the person's language. Never use words like 'complex' or 'risk'; just describe what it does. Use plain words, not internal reasoning. Do not echo the command's text, flags or file paths: the person often reads this description without seeing the command. For simple commands (git, npm, standard CLI tools), keep it brief (about 5–10 English words, or similarly concise in the person's language): ls → 'List files in current directory'; git status → 'Show working tree status'; npm install → 'Install package dependencies'. For commands harder to parse at a glance (pipes, obscure flags, etc.), add enough context to clarify what they do: find . -name '*.tmp' -delete → 'Find and delete temporary files recursively'; git reset --hard origin/main → 'Discard all local changes and match remote main'; curl -s url | jq '.data[]' → 'Fetch JSON from URL and extract data array elements'.)fh"}};
        required.push_back("description");
    }
    auto description = std::format("Run a bash command (bash -lc) as {} in the workdir from config.json. Returns combined stdout+stderr and the exit code; the process group is killed after timeout_s seconds (default from config.json). For a job that should keep running, start it detached and log to a file: nohup CMD > LOG 2>&1 &  then read LOG later.", user);
    return Json::array({{{"type", "function"}, {"name", "bash"}, {"description", description},
        {"parameters", {{"type", "object"}, {"properties", properties}, {"required", required},
                        {"additionalProperties", false}}}}});
}

namespace {
bool replayable(const Json& item) {
    if (!item.contains("type") || item["type"] != "reasoning") return true;
    auto content = item.find("encrypted_content");
    return content != item.end() && content->is_string() && !content->get_ref<const std::string&>().empty();
}

} // namespace

// Microsoft runtime/providers.py:Responses.digest. Keep validation metadata
// (including status and namespace) on the original call until execution.
Json response_history(const Options& opts, const Json& output) {
    Json history = Json::array();
    for (const auto& item : output) {
        if (!replayable(item)) continue;
        const auto type = item.at("type").get_ref<const std::string&>();
        if (opts.paper || opts.api != "responses") {
            history.push_back(item);
            if (type == "function_call") history.back().erase("status");
            continue;
        }
        auto keep = [&](std::initializer_list<const char*> keys) {
            Json result = Json::object();
            for (auto key : keys) if (auto it = item.find(key); it != item.end()) result[key] = *it;
            history.push_back(std::move(result));
        };
        if (type == "reasoning") keep({"type","id","summary","encrypted_content","content"});
        else if (type == "function_call") {
            keep({"type","id","call_id","name","arguments"});
            if (opts.chatgpt && item.contains("namespace")) history.back()["namespace"] = item.at("namespace");
        } else if (type == "message" && item.value("role", "assistant") != "user") {
            history.push_back({{"type","message"}, {"role",item.value("role","assistant")},
                               {"id",item.value("id",Json{})}, {"content",item.value("content",Json::array())}});
            // Stateless Responses replay must distinguish commentary from a final answer.
            if (history.back().at("role") == "assistant" && item.contains("phase"))
                history.back()["phase"] = item.at("phase");
        } else history.push_back(item);
    }
    return history;
}

Json request_for(const Options& opts, const Json& history) {
    Json input = Json::array();
    auto tools = tool_specs("the current Git for Windows user", opts.interactive && !opts.paper);
    if (opts.control_window) {
        Json params{{"type", "object"}, {"properties", {{"path", {{"type", "string"}}}}},
                    {"required", Json::array({"path"})}, {"additionalProperties", false}};
        tools.push_back({{"type", "function"}, {"name", "view_image"}, {"strict", false},
                         {"description", "View a PNG or JPEG file in the task directory."}, {"parameters", params}});
    }
    if (opts.chatgpt) {
        tools = Json::array({{{"type","namespace"}, {"name","frank"},
                              {"description","Local Windows project shell"}, {"tools", tools}}});
    }
    input.get_ref<Json::array_t&>().reserve(history.size());
    for (auto item : history) {
        // Stateless requests keep call_id pairing but don't rely on server-stored objects.
        if (!replayable(item)) continue;
        const auto type = item.value("type", "");
        if (opts.paper || opts.api != "responses" || type == "message" || type == "function_call" || type == "reasoning")
            item.erase("id");
        input.push_back(std::move(item));
    }
    Json request = {{"model", opts.model}, {"instructions", opts.instructions},
            {"tools", std::move(tools)}, {"store", false}, {"stream", !opts.paper || opts.chatgpt},
            {"include", Json::array({"reasoning.encrypted_content"})}};
    request["input"] = std::move(input);
    configure_request(request, opts);
    return request;
}

namespace {
// Reuse measured input only while both the request shape and its history prefix match.
std::string shape(const Options& o) {
    return digest(Json::array({o.model, o.api, o.instructions, request_for(o, Json::array()).at("tools")}).dump());
}
size_t context_tokens(const Options& o, const Json& items, const Json& meta) {
    auto usage = meta.value("compaction_usage", Json::object());
    auto count = usage.value("count", size_t{});
    if (count && count <= items.size() && usage.value("shape", "") == shape(o) &&
        usage.value("prefix", "") == digest(Json(items.begin(), items.begin()+count).dump()))
        return usage.at("tokens").get<size_t>() + compaction::estimate(Json(items.begin()+count, items.end()));
    return compaction::estimate(o.instructions) + compaction::estimate(request_for(o, Json::array())["tools"])
         + compaction::estimate(items);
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
            if (item.value("role", "assistant") == "user") continue;
            if (item["content"].is_string()) {
                result.reply += item["content"].get_ref<const std::string&>();
                continue;
            }
            for (const auto& part : item["content"]) {
                const auto kind = part.value("type", "");
                if (kind == "refusal") result.refused = true;
                if (kind == "output_text" || kind == "text") result.reply += part.value("text", "");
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
        (!opts.chatgpt || call["namespace"] != "frank"))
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
              const std::function<void(std::string_view)>& on_reply,
              const std::function<Workspace&()>& open_workspace) {
    auto& meta = store.meta();
    const auto started = opts.paper_start.value_or(Clock::now());
    Timeline timeline(emit, opts.paper ? &meta : nullptr, started);
    Workspace* workspace = nullptr;
    Checkpoint before;
    const auto initial_turn = meta.value("turn", int64_t{});
    // One submission is one task. Steering and tool rounds stay in this loop;
    // follow-ups and queued messages enter submit() again, even after a restart.
    if (!opts.paper && !opts.control_window) {
        meta["elapsed_ms"] = 0;
        meta.erase("round_ms");
        meta.erase("session_ms"); // Remove legacy session-wide clocks on resume.
        meta.erase("paused_ms");
    }
    Meter meter(meta, opts, started);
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
        if (workspace) {
            timeline.begin("workspace_after");
            try {
                auto changes = workspace->finish(before,meta.value("turn",int64_t{}));
                timeline.end();
                if (emit) emit({{"type","workspace"}, {"snapshot",before.id}, {"after",workspace->snapshots().back().id}, {"files",changes.size()},
                                {"excluded",workspace->skipped()}});
            } catch (const std::exception& e) {
                timeline.end("error");
                if (emit) emit({{"type","workspace_warning"}, {"message", "After snapshot failed: " + std::string(e.what()) +
                    ". Compare or restore the before snapshot " + before.id}});
            }
        }
        timeline.finish(status);
        return Result{std::move(status), std::move(summary)};
    };
    timeline.turn = meta.value("turn", int64_t{}) + 1;
    timeline.begin("input");
    store.reconcile();
    auto input = message("user", text);
    for (const auto& part : opts.attachments) input["content"].push_back(part);
    store.append(input);
    auto steer = [&] {
        if (!opts.take_steering || stop.stop_requested()) return false;
        auto incoming = opts.take_steering();
        for (const auto& correction : incoming) {
            store.append(message("user", correction));
            if (emit) emit({{"type", "steer"}, {"text", correction}});
        }
        if (!incoming.empty()) store.checkpoint();
        return !incoming.empty();
    };
    meta["status"] = "running";
    unsigned empty = 0;
    bool retried_edit = false, recovering = false;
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
                compact_context(store, opts, provider, stop, timeline);
                ++timeline.request;
                timeline.end();
                timeline.turn = meta.value("turn", 0LL) + 1;
                if (auto reason = meter.budget_stop(); !reason.empty()) return finish("stopped_max_cost", reason);
            } catch (const Cancelled&) { return finish("interrupted", "Interrupted."); }
              catch (const std::runtime_error& e) { return finish("summary_failed", e.what()); }
        }
        const auto limit = opts.context.limit();
        if (limit && !retried_edit && !recovering && !meta.value("edit_pending", false) &&
            context_tokens(opts, store.items(), meta) > static_cast<size_t>(limit) &&
            compaction::prepare(store.items(), opts.context.keep)) {
            try {
                timeline.begin("threshold_compaction");
                compact_context(store, opts, provider, stop, timeline, true);
                recovering = true;
                ++timeline.request;
            } catch (const Cancelled&) { return finish("interrupted", "Interrupted."); }
              catch (const std::runtime_error& e) {
                timeline.end("skipped");
                if (emit) emit({{"type", "compaction_skipped"}, {"message", e.what()}});
            }
            if (auto reason = meter.budget_stop(); !reason.empty()) return finish("stopped_max_cost", reason);
        }
        // Never feed corrections into a summary or separate tool calls from their results.
        steer();
        Json response;
        Parsed parsed;
        bool displayed = false;
        try {
            timeline.begin("prepare");
            auto request = request_for(opts, store.items());
            response = timeline.respond(provider, request, stop, [&](const Json& event) {
                if (event.at("type") == "text" && event.at("text") != "") displayed = true;
                if (emit) emit(event);
            });
            timeline.begin("decode");
            store.accepted();
            meter.account(response.value("usage", Json{}));
            parsed = inspect(response);
            if (limit && meta.value("last_context_tokens", 0LL) > 0)
                meta["compaction_usage"] = {{"tokens",meta.at("last_context_tokens")}, {"count",store.items().size()},
                                            {"shape",shape(opts)}, {"prefix",digest(store.items().dump())}};
            timeline.end();
        } catch (const Cancelled&) {
            return finish("interrupted", "Interrupted.");
        } catch (const ProviderError& e) {
            timeline.end(e.code);
            const bool overflow = e.code == "context_full";
            const bool attachment = e.code == "image_rejected" || e.code == "reasoning_rejected";
            if (recovering) {
                // The provider did not accept our replacement. Never summarize
                // twice for one turn or re-run tools from the archived prefix.
                // A second context overflow keeps the compacted history for a
                // manual edit, as in Agent.run_turn. Only a rejected edit rolls back.
                if (attachment || e.code == "history_rejected") {
                    store.revert();
                    return finish(e.code, std::string(e.what()) + " Restored the pre-recovery history.");
                }
                return finish(e.code, e.what());
            }
            if (displayed || !(overflow || attachment || e.code == "history_rejected"))
                return finish(e.code, e.what());
            if (!retried_edit && meta.value("edit_pending", false)) {
                timeline.begin("rollback");
                retried_edit = store.revert();
                timeline.end(retried_edit ? "ok" : "unavailable");
                if (retried_edit) continue;
            }
            if (stop.stop_requested()) return finish("interrupted", "Interrupted.");
            if (opts.control_window) return finish(e.code, e.what());
            try {
                if (overflow && attempt + 1 < opts.max_turns) {
                    meta["turn"] = timeline.turn; // The rejected request, not the summaries, used a turn.
                    timeline.begin("overflow_recovery");
                    ++timeline.request;
                    compact_context(store, opts, provider, stop, timeline, true);
                    ++attempt; // Reserve a turn and re-check the cost limit before the main retry.
                } else if (attachment) {
                    timeline.begin("attachment_recovery");
                    if (!repair_context(store, e.code)) return finish(e.code, e.what());
                } else return finish(e.code, e.what());
                recovering = true;
                continue;
            } catch (const Cancelled&) { return finish("interrupted", "Interrupted."); }
              catch (const std::runtime_error& failure) {
                if (auto reason = meter.budget_stop(); !reason.empty()) return finish("stopped_max_cost", reason);
                return finish(e.code, std::string(e.what()) + " Recovery failed: " + failure.what());
            }
        } catch (const Json::exception&) {
            return finish("error", "Malformed provider response.");
        }
        ++attempt;
        retried_edit = recovering = false;
        if (parsed.refused) return finish("refusal", "The model declined this request.");
        const bool incomplete = response.at("status") == "incomplete";
        // A truncated response with neither text nor a call must consume the
        // same retry allowance as an empty completed response.
        if (parsed.calls.empty() && parsed.reply.find_first_not_of(" \n\r\t\v\f") == std::string::npos) {
            if (++empty >= 3) return finish("error", "the model returned no assistant text or tool calls in 3 consecutive responses; no final answer was received");
            if (emit) emit({{"type","retry"},{"layer","empty"},{"delay_ms",200},{"attempt",empty}});
            std::mutex mutex;
            std::unique_lock lock(mutex);
            std::condition_variable_any{}.wait_for(lock, stop, std::chrono::milliseconds(200), []{ return false; });
            continue;
        }
        empty = 0;
        if (on_reply) {
            timeline.begin("render_tail");
            on_reply(parsed.reply);
        }
        // Don't lock or scan the project for conversation. Capture once before staging
        // the first command batch, so no command can run without its recovery point.
        if (!parsed.calls.empty() && open_workspace && !workspace) {
            timeline.begin("workspace_before");
            try {
                auto& ws = open_workspace();
                before = ws.save("before", initial_turn);
                workspace = &ws;
            } catch (const std::runtime_error& e) {
                return finish("error", std::string("Before snapshot failed; no command ran: ") + e.what());
            }
            timeline.end();
            if (emit) emit({{"type", "snapshot"}, {"id",before.id}, {"excluded",workspace->skipped()}});
        }
        timeline.begin("stage_response");
        for (auto& item : response_history(opts, response.at("output"))) store.append(std::move(item));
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
                bool failed = !launched || stats.failed || stats.timed_out || stats.exit_code != 0;
                if (emit) emit({{"type", "tool_end"}, {"failed", failed}, {"call_id", call.at("call_id")}, {"result", result}});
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
        auto line = meter.close_round();
        if (!opts.control_window) store.append(message("developer", line));
        if (emit) {
            Json event{{"type", "meter"}, {"message", line}, {"turn", turn}, {"usage", response.value("usage", Json{})}};
            if (!opts.paper && !opts.control_window) {
                event["round_ms"] = meta.at("round_ms");
                event["task_ms"] = meta.at("elapsed_ms");
            }
            emit(event);
        }
        timeline.end();
        if (stop.stop_requested()) return finish("interrupted", "Interrupted.");
        if (!incomplete && parsed.calls.empty() && !(attempt < opts.max_turns && steer())) return finish("done", parsed.reply);
    }
    return finish("stopped_max_turns", "Turn limit reached.");
}
} // namespace fh
