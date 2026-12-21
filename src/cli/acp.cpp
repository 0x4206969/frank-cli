#include "cli/integrations.hpp"
#include "cli/auth.hpp"
#include "cli/history.hpp"
#include "core/workspace.hpp"
#include "win32/files.hpp"
#include <windows.h>
#include <wincrypt.h>
#include <atomic>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <thread>

namespace fh::cli {
namespace {
struct Error { int code; const char* message; };
void check(bool valid) {
    if (!valid) throw Error{-32602,"Invalid or unsupported parameters."};
}
void send(Json msg) {
    static std::mutex writer;
    msg["jsonrpc"] = "2.0";
    auto line = msg.dump(-1,' ',false,Json::error_handler_t::replace);
    std::lock_guard lock(writer);
    std::cout << line << '\n' << std::flush;
}
void fail(const Json& id, Error error) {
    send({{"id",id},{"error",{{"code",error.code},{"message",error.message}}}});
}
std::string field(const Json& obj, const char* key) {
    auto s = obj.at(key).get<std::string>();
    check(!s.empty() && s.find('\0') == s.npos);
    return s;
}
struct Prompt {
    std::string text;
    Json images = Json::array();
    void image(const Json& obj, const char* key) {
        auto mime = field(obj,"mimeType"), data = field(obj,key);
        check(images.size() < 8 && data.size() <= 16*1024*1024 && data.size()%4 == 0);
        DWORD n{};
        auto decode = [&](BYTE* bytes) {
            return CryptStringToBinaryA(data.c_str(), static_cast<DWORD>(data.size()),
                                        CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT, bytes,&n,nullptr,nullptr);
        };
        check(decode(nullptr) && n >= 3);
        std::string raw(n,0);
        check(decode(reinterpret_cast<BYTE*>(raw.data())));
        check((mime == "image/png" && raw.starts_with("\x89PNG\r\n\x1a\n")) ||
              (mime == "image/jpeg" && raw.starts_with("\xff\xd8\xff")) ||
              (mime == "image/gif" && (raw.starts_with("GIF89a") || raw.starts_with("GIF87a"))) ||
              (mime == "image/webp" && raw.starts_with("RIFF") && raw.size() >= 12 && raw.substr(8,4) == "WEBP"));
        images.push_back({{"type","input_image"},{"image_url","data:" + mime + ";base64," + data}});
    }
    explicit Prompt(const Json& parts) {
        check(parts.is_array() && !parts.empty());
        for (auto& part : parts) {
            if (!text.empty()) text += "\n";
            auto type = field(part,"type");
            if (type == "text") text += field(part,"text");
            else if (type == "resource_link") text += field(part,"name") + ": " + field(part,"uri");
            else if (type == "resource") {
                auto& res = part.at("resource");
                text += field(res,"uri") + "\n";
                if (res.contains("text")) text += field(res,"text");
                else image(res,"blob");
            } else if (type == "image") image(part,"data");
            else check(false);
        }
        check(!images.empty() || text.find_first_not_of(" \t\r\n") != text.npos);
    }
};

// Only the reader starts and cancels turns. Each session has a single worker
// and owns its writer lock, provider and MCP bindings until disconnect.
struct Conversation {
    Args args;
    fs::path cwd;
    SessionInfo info;
    Config cfg;
    std::unique_ptr<ISessionStore> store;
    std::unique_ptr<Mcp> mcp;
    std::unique_ptr<IProvider> provider;
    std::unique_ptr<IShell> shell;
    std::string tool, streamed;
    std::atomic_bool busy = false;
    std::jthread worker;

    void update(Json payload) const {
        send({{"method","session/update"},{"params",{{"sessionId",info.id},{"update",std::move(payload)}}}});
    }
    void text(const std::string& kind, const std::string& data) const {
        if (!data.empty()) update({{"sessionUpdate",kind},{"content",{{"type","text"},{"text",data}}}});
    }
    void start_tool(std::string id, const Json& input) {
        tool = std::move(id);
        auto title = input.value("description","");
        if (title.empty()) title = input.value("command","bash");
        update({{"sessionUpdate","tool_call"},{"toolCallId",tool},{"kind","execute"},
                {"title",title},{"status","in_progress"},{"rawInput",input}});
    }
    void output(std::string status, const std::string& data) {
        if (tool.empty()) return;
        Json block = {{"type","content"},{"content",{{"type","text"},{"text",data}}}};
        update({{"sessionUpdate","tool_call_update"},{"toolCallId",tool},{"status",status},
                {"content",Json::array({block})}});
        if (status != "in_progress") tool.clear();
    }
    void events(const Json& event) {
        auto type = event.at("type");
        if (type == "text") {
            auto chunk = event.at("text").get<std::string>();
            streamed += chunk;
            text("agent_message_chunk",chunk);
        } else if (type == "reasoning_summary") text("agent_thought_chunk",event.at("text"));
        else if (type == "retry") {
            streamed.clear();
            text("agent_message_chunk","\n[Retrying model request]\n");
        } else if (type == "tool_start") start_tool(event.at("call_id"),{{"command",event.at("command")},{"description",event.at("description")}});
        else if (type == "tool_output") output("in_progress",event.at("text"));
        else if (type == "tool_end") output(event.value("failed",false) ? "failed" : "completed",event.at("result"));
    }
    void replay() {
        for (auto& item : store->items()) {
            auto kind = item.value("type","");
            if (kind == "message") {
                auto role = item.value("role","");
                if (role != "assistant" && role != "user") continue;
                auto& body = item.at("content");
                auto tag = role == "assistant" ? "agent_message_chunk" : "user_message_chunk";
                if (body.is_string()) text(tag,body);
                else for (auto& part : body) {
                    if (!part.is_object()) continue;
                    text(tag,part.value("text",""));
                    if (part.value("type","") != "input_image") continue;
                    auto url = part.value("image_url", "");
                    auto sep = url.find(";base64,");
                    if (url.starts_with("data:image/") && sep != url.npos)
                        update({{"sessionUpdate",tag},{"content",{{"type","image"},
                            {"mimeType",url.substr(5,sep-5)},{"data",url.substr(sep+8)}}}});
                }
            } else if (kind == "function_call") {
                auto input = Json::parse(item.value("arguments",""),nullptr,false);
                if (input.is_object()) start_tool(item.at("call_id"),input);
            } else if (kind == "function_call_output" && item.at("output").is_string()) {
                tool = item.at("call_id").get<std::string>();
                output("completed",item.at("output"));
            }
        }
        tool.clear();
    }
    Conversation(Args a, fs::path path, const Json& servers) : args(std::move(a)), cwd(std::move(path)) {
        bool load = !args.resume.empty();
        args.interactive = true;
        if (load) {
            // Process defaults are for new sessions. Keep provider routing checks on load.
            for (auto key : {"model","thinking","prices","bash_timeout_s","max_turns"}) args.flags.erase(key);
        }
        info = select_session(args,cwd);
        cfg = settings(args,info.dir,load);
        check(!cfg.opts.paper);
        if (!load) {
            // Validate bindings before publishing a new session.
            mcp = std::make_unique<Mcp>(args.home,cwd,fs::path{},servers);
            create_session(cfg,cwd,"");
        }
        store = open_session(info.dir,{});
        if (load) cfg.opts.instructions = read_file(info.dir/"prompt.md");
        if (load) mcp = std::make_unique<Mcp>(args.home,cwd,info.dir,servers);
        mcp->save_bindings(info.dir);
        shell = make_shell(cfg.bash,cwd,info.dir,cfg.key_env,args.direct_bash,true,mcp->endpoint());
        provider = cfg.opts.chatgpt ? plan_provider(args.home,cfg.profile) : make_provider(cfg.base,std::move(cfg.api_key),cfg.opts.api);
        if (load) replay();
    }
    void cancel() {
        if (busy) {
            worker.request_stop();
            mcp->cancel();
        }
    }
    void prompt(Json request, Prompt input) {
        if (busy) throw Error{-32000,"Session is busy."};
        if (worker.joinable()) worker.join();
        busy = true;
        try {
            worker = std::jthread([this,request,input=std::move(input)](std::stop_token stop) mutable {
                std::string reason;
                streamed.clear();
                try {
                    const auto& task = input.text;
                    if (store->items().empty()) atomic_write(info.dir/"task.md",task);
                    cfg.opts.attachments = std::move(input.images);
                    std::optional<Workspace> workspace;
                    auto result = submit(cfg.opts,task,*store,*provider,*shell,stop,
                        [&](const Json& event) { events(event); },
                        [&](std::string_view reply) {
                            if (reply.starts_with(streamed)) text("agent_message_chunk",std::string(reply.substr(streamed.size())));
                            streamed.clear();
                        },[&]() -> Workspace& { return workspace.emplace(args.home,cwd,info.id); });
                    if (result.status == "done") reason = "end_turn";
                    if (result.status == "interrupted") reason = "cancelled";
                    if (result.status == "context_full") reason = "max_tokens";
                    if (result.status == "stopped_max_turns") reason = "max_turn_requests";
                    if (result.status == "refusal") reason = "refusal";
                    record_exchange(cfg,input.text,result,store->meta().value("turn",0LL));
                } catch (const std::exception&) { /* Never send provider diagnostics or credentials to a client. */ }
                cfg.opts.attachments.clear();
                output("failed","Interrupted");
                if (stop.stop_requested()) reason = "cancelled";
                busy = false;
                if (reason.empty()) fail(request,{-32603,"Agent turn failed. Check provider settings or usage limits."});
                else send({{"id",request},{"result",{{"stopReason",reason}}}});
            });
        } catch (...) {
            busy = false;
            throw;
        }
    }
};
} // namespace

int run_acp(const Args& a) {
    std::map<std::string,std::unique_ptr<Conversation>> open;
    bool initialized = false;
    std::cin.tie(nullptr);
    // Bound a single frame even when the editor omits the newline.
    constexpr size_t frame_limit = 16 * 1024 * 1024;
    auto frame = std::make_unique<char[]>(frame_limit + 1);
    for (;;) {
        if (!std::cin.getline(frame.get(),frame_limit + 1)) {
            if (std::cin.eof() || std::cin.bad()) break;
            std::cin.clear();
            std::cin.ignore(std::numeric_limits<std::streamsize>::max(),'\n');
            fail(nullptr,{-32600,"ACP frame exceeds 16 MiB."});
            continue;
        }
        auto bytes = static_cast<size_t>(std::cin.gcount());
        std::string_view line(frame.get(),bytes - (std::cin.eof() ? 0 : 1));
        Json id;
        bool reply = true;
        try {
            auto msg = Json::parse(line,nullptr,false);
            if (msg.is_discarded()) throw Error{-32700,"Parse error."};
            if (!msg.is_object() || msg.value("jsonrpc","") != "2.0" || !msg.contains("method"))
                throw Error{-32600,"Invalid request."};
            auto method = field(msg,"method");
            reply = msg.contains("id");
            if (reply) { id = msg.at("id"); check(id.is_string() || id.is_number_integer()); }
            else if (method != "session/cancel") continue;
            auto p = msg.value("params",Json::object());
            check(p.is_object());
            Json result = Json::object();
            if (method == "initialize") {
                check(!initialized && p.at("protocolVersion").is_number_integer() && p.at("protocolVersion") > 0);
                initialized = true;
                result = {{"protocolVersion",1},{"agentInfo",{{"name","fhwin"},{"version",FHWIN_VERSION}}},
                          {"authMethods",Json::array()},{"agentCapabilities",{{"loadSession",true},
                          {"promptCapabilities",{{"image",true},{"embeddedContext",true}}},
                          {"mcpCapabilities",{{"http",true},{"sse",false}}}}}};
            } else if (!initialized) throw Error{-32600,"Initialize first."};
            else if (method == "session/new" || method == "session/load") {
                Args args = a;
                args.cont = false;
                args.resume.clear();
                fs::path cwd(widen(field(p,"cwd")));
                check(cwd.is_absolute() && fs::is_directory(cwd));
                cwd = local_path(fs::canonical(cwd));
                if (!trusted(a.home,cwd) && !a.allow_exec) throw Error{-32000,"Run fhwin trust in this directory before using ACP."};
                if (method == "session/load") {
                    args.resume = field(p,"sessionId");
                    check(args.resume.size() == 32 && args.resume.find_first_not_of("0123456789abcdef") == std::string::npos);
                    if (open.contains(args.resume)) {
                        auto& existing = open.at(args.resume);
                        check(existing->cwd == cwd && !existing->busy);
                        open.erase(args.resume);
                    }
                }
                if (open.size() >= 64) throw Error{-32001,"Too many open sessions."};
                auto conv = std::make_unique<Conversation>(args,cwd,p.value("mcpServers",Json::array()));
                auto sid = conv->info.id;
                open.emplace(sid,std::move(conv));
                result["sessionId"] = sid;
            } else if (method == "session/cancel" || method == "session/prompt") {
                auto sid = field(p,"sessionId");
                check(open.contains(sid));
                if (method == "session/cancel") open.at(sid)->cancel();
                else { open.at(sid)->prompt(id,Prompt(p.at("prompt"))); continue; }
            } else throw Error{-32601,"Method not found."};
            if (reply) send({{"id",id},{"result",result}});
        } catch (Error error) { if (reply) fail(id,error); }
          catch (const Json::exception&) { if (reply) fail(id,{-32602,"Invalid parameters."}); }
          catch (const std::invalid_argument&) { if (reply) fail(id,{-32602,"Invalid session or MCP parameters."}); }
          catch (const std::exception&) { if (reply) fail(id,{-32000,"Cannot open session. Check folder, ID, login and configuration."}); }
    }
    for (auto& [sid,conv] : open) conv->cancel();
    return 0;
}
} // namespace fh::cli
