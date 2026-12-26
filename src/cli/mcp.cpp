#include "cli/integrations.hpp"
#include "win32/files.hpp"
#include "win32/http.hpp"
#include "win32/process.hpp"
#include <algorithm>
#include <iostream>
#include <map>
#include <mutex>
#include <thread>

namespace fh::cli {
namespace {
using namespace std::chrono_literals;
constexpr size_t max_bytes = 16 * 1024 * 1024;
using Words = std::vector<std::string>;
void require(bool ok) {
    if (!ok) throw std::invalid_argument("Invalid MCP request, server configuration or response.");
}
void validate_name(const std::string& s) {
    constexpr std::string_view chars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-";
    require(!s.empty() && s.size() <= 128 && s.find_first_of("_.-") != 0 && s.find_first_not_of(chars) == s.npos);
}
std::string plain(const Json& v) {
    auto s = v.get<std::string>();
    require(s.find('\0') == s.npos);
    return s;
}
void validate(const Json& spec) {
    bool http = spec.contains("url");
    require(spec.is_object() && http != spec.contains("command"));
    require(!plain(spec.at(http ? "url" : "command")).empty());
    if (http) {
        require(!spec.contains("args") && !spec.contains("env"));
        http::Client check(plain(spec.at("url")), "", http::Operation::mcp);
    } else {
        require(!spec.contains("headers"));
        auto args = spec.value("args", Json::array());
        require(args.is_array());
        for (auto& arg : args) plain(arg);
    }
    auto vars = spec.value(http ? "headers" : "env", Json::object());
    require(vars.is_object());
    for (auto& [k,v] : vars.items()) {
        require(!k.empty() && k.find('=') == k.npos && k.find('\0') == k.npos);
        plain(v);
    }
}
Json globals(const fs::path& home) {
    auto path = home / "settings.json";
    if (!fs::exists(path)) return Json::object();
    auto servers = Json::parse(read_file(path)).value("mcp_servers",Json::object());
    require(servers.is_object());
    for (auto& [name, spec] : servers.items()) { validate_name(name); validate(spec); }
    return servers;
}
std::string expand(std::string s) {
    for (size_t i = 0; (i = s.find("${", i)) != s.npos;) {
        auto end = s.find('}', i+2);
        require(end != s.npos && end > i+2);
        auto value = env(s.substr(i+2, end-i-2));
        require(!value.empty());
        s.replace(i, end+1-i, value);
        i += value.size();
    }
    return s;
}

// MCP stdio uses exactly one JSON object per line. Limit reads even if a
// broken server never sends a delimiter. Keep subsequent messages buffered.
std::string read_line(HANDLE pipe, std::string& buffer, std::stop_token stop) {
    size_t from = 0;
    while (!stop.stop_requested()) {
        auto end = buffer.find('\n', from);
        if (end != buffer.npos) {
            require(end <= max_bytes);
            auto line = buffer.substr(0,end);
            buffer.erase(0,end+1);
            return line;
        }
        from = buffer.size();
        require(from <= max_bytes);
        DWORD avail{}, got{};
        require(PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr));
        if (!avail) { Sleep(5); continue; }
        char bytes[16384];
        require(ReadFile(pipe, bytes, std::min<DWORD>(sizeof(bytes),avail), &got, nullptr) && got);
        buffer.append(bytes,got);
    }
    throw Cancelled{};
}
void write_line(HANDLE pipe, const Json& value, std::stop_token stop) {
    std::string line = value.dump() + "\n";
    require(line.size() <= max_bytes);
    for (size_t i = 0; i < line.size();) {
        if (stop.stop_requested()) throw Cancelled{};
        DWORD sent{};
        require(WriteFile(pipe, line.data()+i, static_cast<DWORD>(line.size()-i), &sent, nullptr));
        if (!sent) Sleep(5);
        i += sent;
    }
}

struct Process {
    Handle input, output;
    Child child;
    std::string buffer;
    Process(const Json& spec, const fs::path& cwd) {
        auto pipe = [](Handle& read, Handle& write, bool child_reads) {
            HANDLE in{}, out{};
            SECURITY_ATTRIBUTES inherit{sizeof(inherit),nullptr,TRUE};
            require(CreatePipe(&in, &out, &inherit, 65536));
            read.reset(in); write.reset(out);
            require(SetHandleInformation(child_reads ? out : in, HANDLE_FLAG_INHERIT, 0));
        };
        Handle in, out;
        pipe(in,input,true);
        pipe(output,out,false);
        SECURITY_ATTRIBUTES inherit{sizeof(inherit),nullptr,TRUE};
        Handle err(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,OPEN_EXISTING,0,nullptr));
        auto command = widen(plain(spec.at("command")));
        fs::path exe(command);
        if (!exe.is_absolute()) {
            require(!exe.has_parent_path());
            auto path = widen(env("PATH"));
            wchar_t full[32768]{};
            auto len = SearchPathW(path.c_str(),command.c_str(),L".exe",32768,full,nullptr);
            require(len && len < 32768);
            exe = full;
        }
        auto line = quote_argument(exe.native());
        for (auto& arg : spec.value("args",Json::array())) line += L" " + quote_argument(widen(plain(arg)));
        // Never forward the provider environment wholesale to a tool server.
        auto less = [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(),b.c_str()) < 0; };
        std::map<std::wstring,std::wstring,decltype(less)> vars;
        for (auto key : {"PATH","PATHEXT","SystemRoot","TEMP","TMP","USERPROFILE","APPDATA","LOCALAPPDATA","COMSPEC"})
            vars[widen(key)] = widen(env(key));
        auto custom = spec.value("env",Json::object());
        for (auto& [k,v] : custom.items()) vars[widen(k)] = widen(plain(v));
        std::wstring block;
        for (auto& [k,v] : vars) block += k + L"=" + v + L'\0';
        child = launch_child(exe, std::move(line), cwd, std::move(block), in.get(), out.get(), err.get());
    }
    Json send(const Json& msg, std::stop_token stop) {
        // A blocked write is released by terminating the job, including descendants.
        std::stop_callback cancel(stop,[&] { TerminateJobObject(child.job.get(),1); });
        write_line(input.get(),msg,stop);
        if (!msg.contains("id")) return nullptr;
        for (;;) {
            auto packet = Json::parse(read_line(output.get(),buffer,stop));
            require(packet.value("jsonrpc","") == "2.0");
            if (!packet.contains("id")) continue;
            if (!packet.contains("method")) return packet;
            write_line(input.get(),{{"jsonrpc","2.0"},{"id",packet.at("id")},
                       {"error",{{"code",-32601},{"message","Method not supported"}}}},stop);
        }
    }
};

struct Connection {
    std::unique_ptr<Process> process;
    std::unique_ptr<http::Client> client;
    Json headers = Json::object();
    int id = 0;
    Json send(const Json& msg, std::stop_token stop) {
        if (process) return process->send(msg,stop);
        std::string raw, event;
        size_t bytes = 0;
        Json response;
        auto head = client->send(msg.dump(), stop, [&](const http::Reply& reply, std::string_view chunk) {
            bytes += chunk.size();
            require(bytes <= max_bytes);
            raw.append(chunk);
            if (reply.json) return false;
            // Streamable HTTP may keep the response open after the matching event.
            for (size_t end; (end = raw.find('\n')) != raw.npos;) {
                auto line = raw.substr(0,end);
                raw.erase(0,end+1);
                if (line.ends_with('\r')) line.pop_back();
                if (line.starts_with("data:")) event += line.substr(5) + "\n";
                if (!line.empty() || event.empty()) continue;
                auto packet = Json::parse(event);
                event.clear();
                if (packet.contains("id") && !packet.contains("method") && msg.contains("id") && packet.at("id") == msg.at("id")) {
                    response = std::move(packet);
                    return true;
                }
            }
            return false;
        },headers);
        require(head.status >= 200 && head.status < 300);
        if (!head.mcp_session.empty()) headers["Mcp-Session-Id"] = head.mcp_session;
        if (msg.contains("id") && head.json) return Json::parse(raw);
        return response;
    }
    Json request(std::string method, Json params, std::stop_token stop) {
        auto result = send({{"jsonrpc","2.0"},{"id",++id},{"method",method},{"params",params}},stop);
        require(result.value("jsonrpc","") == "2.0" && result.at("id") == id && result.at("result").is_object());
        return result.at("result");
    }
    Connection(Json spec, const fs::path& cwd, bool literal, std::stop_token stop) {
        if (!literal) for (auto key : {"env","headers"}) if (spec.contains(key))
            for (auto& v : spec[key]) v = expand(plain(v));
        if (spec.contains("url")) {
            client = std::make_unique<http::Client>(plain(spec.at("url")),"",http::Operation::mcp);
            headers = spec.value("headers",Json::object());
        } else process = std::make_unique<Process>(spec,cwd);
        auto init = request("initialize",{{"protocolVersion","2025-06-18"},{"capabilities",Json::object()},
                            {"clientInfo",{{"name","frank"},{"version",FRANK_VERSION}}}},stop);
        auto version = init.at("protocolVersion");
        require(version == "2025-06-18" || version == "2025-03-26" || version == "2024-11-05" || version == "2025-11-25");
        headers["MCP-Protocol-Version"] = version;
        send({{"jsonrpc","2.0"},{"method","notifications/initialized"}},stop);
    }
    std::string run(const Words& args, std::stop_token stop) {
        if (args.at(0) == "tools") {
            require(args.size() == 2 || args.size() == 3);
            std::string lines;
            Json params = Json::object();
            for (int page = 0; page < 100; ++page) {
                auto data = request("tools/list",params,stop);
                require(data.at("tools").is_array());
                for (auto& tool : data.at("tools")) {
                    auto name = plain(tool.at("name"));
                    if (args.size() == 3 && args[2] == name) return tool.dump(2);
                    lines += name + "  " + tool.value("description","") + "\n";
                    require(lines.size() <= max_bytes);
                }
                if (!data.contains("nextCursor") || data.at("nextCursor").is_null()) {
                    require(args.size() == 2);
                    return lines;
                }
                params["cursor"] = plain(data.at("nextCursor"));
            }
        }
        require(args[0] == "call" && (args.size() == 3 || args.size() == 4));
        auto input = args.size() == 4 ? Json::parse(args[3]) : Json::object();
        require(input.is_object());
        auto result = request("tools/call",{{"name",args[2]},{"arguments",input}},stop);
        return result.dump();
    }
};

std::wstring channel(const std::string& id) {
    require(id.size() == 32 && id.find_first_not_of("0123456789abcdef") == id.npos);
    return L"\\\\.\\pipe\\frank-mcp-" + widen(id);
}
std::string names(const Json& servers) {
    std::string result;
    for (auto& [k,v] : servers.items()) result += (result.empty() ? "" : ", ") + k;
    return result;
}
void configure(const fs::path& home, const Words& args) {
    require(args.size() >= 2);
    auto& name = args[1];
    validate_name(name);
    auto file = home / "settings.json";
    auto config = fs::exists(file) ? Json::parse(read_file(file)) : Json::object();
    auto servers = config.value("mcp_servers",Json::object());
    require(servers.is_object());
    if (args[0] == "remove") {
        require(args.size() == 2 && servers.erase(name) == 1);
    } else {
        Json spec = Json::object();
        for (size_t i = 2; i < args.size(); ++i) {
            auto& flag = args[i];
            require(++i < args.size());
            if (flag == "--") {
                spec["command"] = args[i];
                spec["args"] = Words(args.begin()+i+1,args.end());
                break;
            }
            if (flag == "--url") spec["url"] = args[i];
            else {
                require(flag == "--header" || flag == "--env");
                auto split = args[i].find('=');
                require(split != args[i].npos);
                spec[flag == "--header" ? "headers" : "env"][args[i].substr(0,split)] = args[i].substr(split+1);
            }
        }
        validate(spec);
        servers[name] = spec;
    }
    config["mcp_servers"] = servers;
    atomic_write(file,config.dump(2));
}
} // namespace

// A random, local-only pipe is the Bash child's sole connection to this
// session. Never write the editor's server definitions into shell scripts.
struct Mcp::Impl {
    fs::path cwd;
    Json servers, clients = Json::object();
    std::map<std::string,std::unique_ptr<Connection>> live;
    std::string id;
    Handle pipe;
    std::mutex mutex;
    std::stop_source current;
    std::jthread worker;

    void cancel() {
        std::lock_guard lock(mutex);
        current.request_stop();
    }
    std::string dispatch(const Words& args, std::stop_token stop) {
        if (args.empty()) return names(servers);
        auto& name = args.at(1);
        const auto& spec = servers.at(name);
        if (!clients.contains(name)) return Connection(spec,cwd,false,stop).run(args,stop);
        auto& conn = live[name];
        try {
            if (!conn) conn = std::make_unique<Connection>(spec,cwd,true,stop);
            return conn->run(args,stop);
        } catch (...) { conn.reset(); throw; }
    }
    void serve(std::stop_token stop) {
        while (!stop.stop_requested()) {
            if (!ConnectNamedPipe(pipe.get(),nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) {
                if (GetLastError() == ERROR_NO_DATA) DisconnectNamedPipe(pipe.get());
                Sleep(10);
                continue;
            }
            try {
                std::string input;
                auto args = Json::parse(read_line(pipe.get(),input,stop)).get<Words>();
                std::stop_source active;
                { std::lock_guard lock(mutex); current = active; }
                std::stop_callback shutdown(stop,[&]{ active.request_stop(); });
                std::jthread monitor([&](std::stop_token done) {
                    auto end = Clock::now() + 120s;
                    while (!done.stop_requested()) {
                        if (Clock::now() >= end || !PeekNamedPipe(pipe.get(),nullptr,0,nullptr,nullptr,nullptr)) {
                            active.request_stop(); return;
                        }
                        Sleep(10);
                    }
                });
                auto answer = dispatch(args,active.get_token());
                write_line(pipe.get(), answer,active.get_token());
                read_line(pipe.get(),input,active.get_token()); // client acknowledgement before disconnect
            } catch (const std::exception&) { /* EOF signals a sanitized failure. */ }
            DisconnectNamedPipe(pipe.get());
        }
    }
};
Mcp::Mcp(const fs::path& home, const fs::path& cwd, const fs::path& dir, const Json& servers)
    : impl_(std::make_unique<Impl>()) {
    auto& b = *impl_;
    b.cwd = cwd;
    b.servers = globals(home);
    require(servers.is_array() && servers.size() <= 64);
    for (auto& entry : servers) {
        auto name = plain(entry.at("name"));
        validate_name(name);
        require(!b.servers.contains(name));
        auto type = entry.value("type","stdio");
        require(type == "stdio" || type == "http");
        Json spec;
        if (type == "stdio") spec = {{"command",entry.at("command")},{"args",entry.at("args")}};
        else spec = {{"url",entry.at("url")}};
        auto key = type == "stdio" ? "env" : "headers";
        auto& vars = entry.at(key);
        require(vars.is_array());
        for (auto& var : vars) spec[key][plain(var.at("name"))] = plain(var.at("value"));
        validate(spec);
        b.clients[name] = true;
        b.servers[name] = std::move(spec);
    }
    // Never substitute a global server for a missing client binding on load.
    auto marker = dir / ".state/mcp-names.json";
    if (!dir.empty() && fs::exists(marker)) {
        auto old = Json::parse(read_file(marker));
        require(old.is_object());
        for (auto& [name,v] : old.items()) {
            if (!b.clients.contains(name)) { b.servers.erase(name); b.clients[name] = false; }
        }
    }
    if (b.servers.empty() && b.clients.empty()) return;
    b.id = unique_id();
    auto handle = CreateNamedPipeW(channel(b.id).c_str(),PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,1,65536,65536,0,nullptr);
    require(handle != INVALID_HANDLE_VALUE);
    b.pipe.reset(handle);
    b.worker = std::jthread([&b](std::stop_token stop){ b.serve(stop); });
}
void Mcp::save_bindings(const fs::path& dir) const {
    if (!impl_->clients.empty()) atomic_write(dir / ".state/mcp-names.json",impl_->clients.dump());
}
Mcp::~Mcp() = default;
void Mcp::cancel() { impl_->cancel(); }
std::string Mcp::endpoint() const { return impl_->id; }
int run_mcp(const Args& a) {
    try {
        auto& args = a.workspace_args;
        if (!args.empty() && (args[0] == "add" || args[0] == "remove")) {
            configure(a.home,args);
            return 0;
        }
        auto id = env("FHWIN_MCP");
        std::string output;
        if (!id.empty()) {
            // The previous helper may have exited before the broker has
            // disconnected its single pipe instance. Retry only opening it,
            // never a request that could already have executed a tool.
            const auto path = channel(id);
            const auto deadline = Clock::now() + 5s;
            HANDLE h;
            for (;;) {
                h = CreateFileW(path.c_str(),GENERIC_READ | GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
                                SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,nullptr);
                if (h != INVALID_HANDLE_VALUE) break;
                require(GetLastError() == ERROR_PIPE_BUSY && Clock::now() < deadline);
                Sleep(5);
            }
            Handle handle(h);
            write_line(h,args,{});
            std::string buffer;
            output = plain(Json::parse(read_line(h,buffer,{})));
            write_line(h,true,{});
        } else {
            auto servers = globals(a.home);
            if (args.empty()) output = names(servers);
            else {
                std::stop_source limit;
                std::jthread timer([&](std::stop_token done) {
                    for (int i = 0; i < 2400 && !done.stop_requested(); ++i) Sleep(50);
                    if (!done.stop_requested()) limit.request_stop();
                });
                output = Connection(servers.at(args.at(1)),fs::current_path(),false,limit.get_token()).run(args,limit.get_token());
            }
        }
        std::cout << output << '\n';
        return !args.empty() && args[0] == "call" && Json::parse(output).value("isError",false) ? 1 : 0;
    } catch (const std::exception&) {
        std::cerr << "MCP operation failed. Check server configuration, tool name and arguments.\n";
        return 2;
    }
}
} // namespace fh::cli
