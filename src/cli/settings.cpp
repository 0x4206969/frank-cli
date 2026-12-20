#include "core/prompt.hpp"
#include "cli/runtime.hpp"
#include "cli/auth.hpp"
#include "cli/secret.hpp"
#include "win32/files.hpp"
#include <windows.h>
#include <algorithm>
#include <charconv>
#include <cmath>

namespace fh::cli {
namespace {
Json parse_file(const fs::path& path) {
    auto data = Json::parse(read_file(path), nullptr, false);
    if (!data.is_object()) throw std::runtime_error("Invalid JSON object in " + utf8(path));
    return data;
}

double number(std::string_view text) {
    double v{};
    auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
    if (ec != std::errc{} || end != text.data() + text.size() || !std::isfinite(v) || v < 0)
        throw std::invalid_argument("Expected a nonnegative number.");
    return v;
}

int integer(const Json& value, int max, const char* name) {
    if (!value.is_number_integer() || value < 1 || value > max)
        throw std::invalid_argument(std::string(name) + " must be an integer from 1 to " + std::to_string(max));
    return value.get<int>();
}

Json rates(std::string_view text) {
    auto result = Json::array();
    while (true) {
        auto sep = text.find(',');
        result.push_back(number(text.substr(0, sep)));
        if (sep == text.npos) break;
        text.remove_prefix(sep + 1);
    }
    return result;
}

bool valid_id(const std::string& id) {
    return !id.empty() && id.find_first_not_of("0123456789abcdef") == std::string::npos;
}
} // namespace

std::string env(const std::string& name) {
    const auto key = widen(name);
    auto n = GetEnvironmentVariableW(key.c_str(), nullptr, 0);
    if (!n) return {};
    std::wstring data(n, L'\0');
    auto count = GetEnvironmentVariableW(key.c_str(), data.data(), n);
    if (count >= n) throw std::runtime_error("Environment changed while reading " + name);
    data.resize(count);
    return narrow(data);
}

bool valid_thinking(std::string_view value) {
    return value == "default" || value == "none" || value == "minimal" || value == "low" ||
           value == "medium" || value == "high" || value == "xhigh";
}

Json project_preferences(const Args& a, const fs::path& cwd) {
    auto file = a.home / "projects.json";
    if (!fs::exists(file)) return Json::object();
    auto prefs = parse_file(file).value(utf8(cwd), Json::object());
    if (!prefs.is_object()) throw std::runtime_error("Invalid project preferences.");
    return prefs;
}

void save_preferences(const Args& a, const fs::path& cwd, const Json& prefs) {
    auto file = a.home / "projects.json";
    auto projects = fs::exists(file) ? parse_file(file) : Json::object();
    projects[utf8(cwd)] = prefs;
    atomic_write(file, projects.dump(2));
}

Args parse(int argc, wchar_t** argv) {
    Args a;
    bool print = false;
    for (int i = 1; i < argc; ++i) {
        const auto arg = narrow(argv[i]);
        auto val = [&]() {
            if (++i == argc || !*argv[i]) throw std::invalid_argument("Expected a value for " + arg);
            return narrow(argv[i]);
        };
        if (arg == "-h" || arg == "--help") { a.action = "help"; return a; }
        if (arg == "--version") { a.action = "version"; return a; }
        if (arg == "--home") a.home = widen(val());
        else if (arg == "--json") a.json = true;
        else if (a.action == "workspace") a.workspace_args.push_back(arg);
        else if (arg == "--git-snapshots") a.git_snapshots = true;
        else if (arg == "--bash") a.bash = widen(val());
        else if (arg == "--direct-bash") a.direct_bash = true;
        else if (arg == "--api-base") a.flags["api_base"] = val();
        else if (arg == "--api-key-env") a.flags["api_key_env"] = val();
        else if (arg == "--paper") a.flags["paper"] = true;
        else if (arg == "--control-window") a.flags["control_window"] = Json::parse(val(), nullptr, false);
        else if (arg == "--wire") a.flags["wire"] = val();
        else if (arg == "--persistent") a.persistent = true;
        else if (arg == "--no-project-context") a.no_project_context = true;
        else if (arg == "--no-snapshots") a.no_snapshots = true;
        else if (arg == "--baseline") a.baseline = true;
        else if (arg == "--check") a.benchmark_check = true;
        else if (arg == "--new") a.fresh = true;
        else if (arg == "--thinking") {
            auto effort = val();
            if (!valid_thinking(effort)) throw std::invalid_argument("Invalid thinking effort.");
            a.flags["thinking"] = effort;
        }
        else if (arg == "--model") a.flags["model"] = val();
        else if (arg == "--max-cost") a.flags["max_cost_usd"] = number(val());
        else if (arg == "--prices") a.flags["prices"] = rates(val());
        else if (arg == "--max-turns" || arg == "--timeout") {
            auto n = Json::parse(val(), nullptr, false);
            if (!n.is_number_integer()) throw std::invalid_argument("Expected an integer for " + arg);
            a.flags[arg == "--timeout" ? "bash_timeout_s" : "max_turns"] = n;
        } else if (arg == "-c" || arg == "--continue") a.cont = true;
        else if (arg == "--handoff") a.handoff = val();
        else if (arg == "--resume") a.resume = val();
        else if (arg == "--allow-host-exec") a.allow_exec = true;
        else if (arg == "-p" || arg == "--print") {
            if (print) throw std::invalid_argument("Pass one task.");
            a.task = val();
            print = true;
        } else if ((arg == "login" || arg == "/login" || arg == "logout" || arg == "/logout" ||
                    arg == "status" || arg == "/status") && a.action == "run") {
            a.action = arg.starts_with('/') ? arg.substr(1) : arg;
            if (a.action == "login" && i + 1 < argc && !std::wstring_view(argv[i+1]).starts_with(L"-"))
                a.login_method = val();
        } else if (arg == "search" && (a.action == "history" || a.action == "run")) {
            a.action = "search"; a.query = val();
        } else if ((arg == "workspace" || arg == "performance" || arg == "benchmark" || arg == "branch" || arg == "context" || arg == "history" || arg == "timeline" || arg == "doctor" || arg == "sessions" || arg == "trust" || arg == "untrust") && a.action == "run")
            a.action = arg;
        else throw std::invalid_argument("Unknown argument. Run fhwin --help for usage.");
    }
    if (!a.resume.empty() && (a.cont || !valid_id(a.resume))) throw std::invalid_argument("Invalid session selector.");
    if (a.action != "run" && (print || a.cont || (!a.resume.empty() && a.action != "performance" && a.action != "branch" && a.action != "timeline" && a.action != "history" && a.action != "context") || a.allow_exec || !a.flags.empty()))
        throw std::invalid_argument("Cannot combine this command with task options.");
    if (a.direct_bash && a.action != "run" && a.action != "benchmark")
        throw std::invalid_argument("--direct-bash requires a task, interactive session or benchmark.");
    if (a.git_snapshots && (a.no_snapshots || a.flags.value("paper",false) || a.action != "run"))
        throw std::invalid_argument("--git-snapshots requires normal workspace snapshots.");
    if (((a.no_snapshots || a.no_project_context) && a.action != "run") || (a.baseline && a.benchmark_check) ||
        ((a.baseline || a.benchmark_check) && a.action != "benchmark"))
        throw std::invalid_argument("Invalid snapshot or benchmark option.");
    a.interactive = a.action == "run" && !print;
    if (!a.handoff.empty() && (!a.interactive || a.handoff.size() != 32 ||
        a.handoff.find_first_not_of("0123456789abcdef") != a.handoff.npos)) throw std::invalid_argument("Invalid restart.");
    if ((a.persistent || a.fresh) && !a.interactive)
        throw std::invalid_argument("--persistent and --new are interactive only.");
    if (a.fresh && (a.cont || !a.resume.empty())) throw std::invalid_argument("Cannot resume with --new.");
    if (a.interactive && a.json) throw std::invalid_argument("Use --json with -p.");
    if (a.home.empty()) a.home = widen(env("FHWIN_HOME"));
    if (a.home.empty()) {
        auto data = env("LOCALAPPDATA");
        if (data.empty()) throw std::invalid_argument("Set FHWIN_HOME to a private absolute directory.");
        a.home = fs::path(widen(data)) / "FreeHandCpp";
    }
    if (!a.home.is_absolute()) throw std::invalid_argument("Provide an absolute --home path.");
    a.home = local_path(a.home);
    return a;
}

fs::path configured_bash(const Args& args) {
    auto file = args.home / "settings.json";
    if (!args.bash.empty() || !fs::exists(file)) return find_bash(args.bash);
    return find_bash(widen(parse_file(file).value("bash", "")));
}

bool trusted(const fs::path& home, const fs::path& cwd) {
    auto file = home / "trust.json";
    if (!fs::exists(file)) return false;
    auto data = parse_file(file);
    return data.contains(utf8(cwd)) && data[utf8(cwd)] == true;
}

void set_trust(const fs::path& home, const fs::path& cwd, bool value) {
    auto file = home / "trust.json";
    auto data = fs::exists(file) ? parse_file(file) : Json::object();
    if (value) data[utf8(cwd)] = true;
    else data.erase(utf8(cwd));
    atomic_write(file, data.dump(2));
}

std::vector<SessionInfo> sessions(const fs::path& home, const fs::path& cwd) {
    std::vector<SessionInfo> all;
    for (const auto& entry : fs::directory_iterator(home / "sessions")) {
        const auto& dir = entry.path();
        auto id = utf8(dir.filename());
        if (id.size() != 32 || !valid_id(id) || !entry.is_directory()) continue;
        auto attr = GetFileAttributesW(dir.c_str());
        if (attr & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        Json data;
        try {
            data = parse_file(dir / "session.json");
        } catch (const std::runtime_error&) {
            // Unpublished or damaged sessions cannot prevent opening unrelated ones.
            continue;
        }
        if (!data.contains("cwd") || data["cwd"] != utf8(cwd) || !data.contains("id") || data["id"] != id)
            continue;
        auto time = data["created_ms"].is_number_integer() ? data["created_ms"].get<int64_t>() : int64_t{};
        auto state = dir / ".state";
        if (GetFileAttributesW(state.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (fs::exists(state / "meta.json")) {
            try {
                auto meta = parse_file(state / "meta.json");
                if (meta["updated_ms"].is_number_integer()) time = meta["updated_ms"].get<int64_t>();
            } catch (const std::runtime_error&) {
                // A pending checkpoint can recover metadata when the session is opened.
            }
        }
        all.push_back({dir, id, time});
    }
    std::sort(all.begin(), all.end(), [](const auto& l, const auto& r) { return l.updated > r.updated; });
    return all;
}

SessionInfo select_session(const Args& a, const fs::path& cwd) {
    if (!a.cont && a.resume.empty()) {
        auto id = unique_id();
        return {a.home / "sessions" / id, id, unix_ms()};
    }
    auto list = sessions(a.home, cwd);
    if (!a.cont) {
        std::erase_if(list, [&](auto& entry) { return !entry.id.starts_with(a.resume); });
        if (list.size() > 1) throw std::runtime_error("Ambiguous session prefix.");
    }
    if (list.empty()) throw std::runtime_error("No matching session in this directory.");
    return list.front();
}

static Json effective_settings(const Args& a) {
    auto settings_file = a.home / "settings.json";
    Json values = fs::exists(settings_file) ? parse_file(settings_file) : Json::object();
    if (a.flags.contains("api_base") && a.flags["api_base"] != values.value("api_base", default_api.data()))
        values.erase("api_key_env");
    if (a.flags.contains("model") && a.flags["model"] != values.value("model", "gpt-5.4"))
        values.erase("prices");
    values.update(a.flags);
    auto base = values.value("api_base", default_api.data());
    while (base.ends_with('/')) base.pop_back();
    values["api_base"] = base;
    return values;
}

Options preview_runtime(const Args& a, const fs::path& cwd) {
    Options o;
    const bool resume = a.cont || !a.resume.empty();
    if (resume) o.session = select_session(a, cwd).dir;
    auto values = resume ? parse_file(o.session / "config.json") : effective_settings(a);
    o.api = values.value("wire", "responses");
    o.paper = values.value("paper", false);
    o.control_window = values.value("control_window", 0LL);
    if (resume) o.instructions = read_file(o.session / "prompt.md");
    else o.instructions = prompt_template();
    return o;
}

DisplaySettings display_settings(const Args& a) {
    auto values = effective_settings(a);
    bool use_login = values.at("api_base") == default_api.data() && !a.flags.contains("api_key_env") &&
                     values.value("api_key_env", "OPENAI_API_KEY") == "OPENAI_API_KEY";
    auto info = use_login ? login_info(a.home) : Login{};
    bool plan = info.mode == "chatgpt";
    return {values.value("model", plan ? info.model : std::string("gpt-5.4")), values.value("thinking", values.value("paper", false) ? "high" : "default"), plan};
}

Config settings(const Args& a, const fs::path& dir, bool resume) {
    Config cfg;
    auto values = effective_settings(a);
    cfg.base = values.at("api_base").get<std::string>();
    auto openai = cfg.base == default_api;
    auto api = values.value("wire", "responses");
    if (api != "responses" && api != "chat" && api != "anthropic")
        throw std::invalid_argument("--wire requires responses, anthropic or chat.");
    if (api != "responses" && (!a.flags.contains("api_base") || openai || !a.flags.contains("wire")))
        throw std::invalid_argument("Native research adapters require explicit --wire and a non-default --api-base.");
    if (api != "responses" && !a.flags.contains("api_key_env")) values.erase("api_key_env");
    cfg.key_env = values.value("api_key_env", openai ? "OPENAI_API_KEY" : "");
    const auto login = openai && cfg.key_env == "OPENAI_API_KEY" && !a.flags.contains("api_key_env")
        ? login_info(a.home) : Login{};
    if (login.mode == "chatgpt") {
        if (!login.enabled) throw std::runtime_error("ChatGPT plan usage is disabled. Run /login.");
        cfg.profile = login.profile;
        cfg.opts.chatgpt = true;
        if (!values.contains("model") && !resume) {
            if (login.model.empty()) throw std::runtime_error("No ChatGPT model available. Retry /login or specify --model.");
            values["model"] = login.model;
        }
    }
    cfg.bash = find_bash(a.bash.empty() ? fs::path(widen(values.value("bash", ""))) : a.bash);
    if (resume) {
        auto previous = parse_file(dir / "config.json");
        if (previous.at("schema") != 1 || previous.at("provider") != (api == "responses" ? "openai-responses" : api) ||
            previous.at("api_base") != cfg.base || previous.at("api_key_env") != cfg.key_env)
            throw std::runtime_error("Provider mismatch. Supply the original --api-base and --api-key-env.");
        if (previous.value("profile", "") != cfg.profile)
            throw std::runtime_error("This session uses another sign-in. Restore that login or start a new session.");
        if (a.flags.contains("model") && a.flags.at("model") != previous.at("model"))
            throw std::runtime_error("Select the original model when resuming.");
        if (previous.value("wire", "responses") != api || (a.flags.contains("paper") && !previous.value("paper", false)))
            throw std::runtime_error("Use the original session profile and wire format.");
        previous.update(a.flags);
        values = std::move(previous);
    }
    auto& o = cfg.opts;
    o.interactive = a.interactive;
    o.paper = values.value("paper", false);
    o.api = api;
    if (values.contains("control_window")) {
        if (!o.paper || o.interactive || o.chatgpt || api != "responses" || resume)
            throw std::invalid_argument("--control-window is for fresh --paper -p Responses API experiments only.");
        o.control_window = integer(values.at("control_window"), 100000000, "control_window");
    }
    if (api != "responses" && (!o.paper || !values.contains("model")))
        throw std::invalid_argument("Use --paper and --model with non-Responses endpoints.");
    o.model = values.value("model", "gpt-5.4");
    if (o.model.empty()) throw std::invalid_argument("A model name is required.");
    o.thinking = values.value("thinking", o.paper ? "high" : "default");
    if (!valid_thinking(o.thinking)) throw std::invalid_argument("Invalid thinking effort.");
    o.session = dir;
    if (!resume) o.instructions = o.control_window ? std::string(fixed_control_prompt()) : freehand_prompt(dir, api);
    o.max_turns = integer(values.value("max_turns", Json(1000)), 1'000'000, "max_turns");
    o.timeout_s = integer(values.value("bash_timeout_s", Json(120)), 86400, "bash_timeout_s");
    if (o.chatgpt && values.contains("max_cost_usd"))
        throw std::runtime_error("Dollar limits require API pricing. Manage plan limits at https://chatgpt.com/settings/usage");
    if (!o.chatgpt && values.contains("prices")) {
        const auto& p = values.at("prices");
        if (!p.is_array() || (p.size() != 3 && p.size() != 4) ||
            !std::all_of(p.begin(), p.end(), [](const Json& j) {return j.is_number() && j >= 0;}))
            throw std::invalid_argument("Prices must be input,cached,output[,cache_write] per million tokens.");
        o.prices = Prices{p[0], p[1], p[2], p.size() == 4 ? p[3] : p[0]};
    } else if (!o.chatgpt && openai && o.model == "gpt-5.4") {
        // Standard text rates from developers.openai.com/api/docs/models/gpt-5.4,
        // reviewed 2026-12-20. Do not apply OpenAI pricing to gateways.
        o.prices = Prices{2.50, 0.25, 15.0, 2.50};
        o.long_prices = Prices{5.00, 0.50, 22.50, 5.00};
    }
    if (o.paper && !o.chatgpt && !o.prices) {
        // Paper estimates, not a provider billing guarantee (Appendix C).
        if (o.model == "gpt-6-astra") o.prices = Prices{10, 1, 50, 10};
        if (o.model == "claude-opus-5-5") o.prices = Prices{4, 0.2, 20, 5};
        if (o.model == "gemini-4-carbon") o.prices = Prices{4, 0.2, 20, 4};
    }
    if (values.contains("max_cost_usd")) {
        const auto& limit = values.at("max_cost_usd");
        if (!limit.is_number() || limit <= 0) throw std::invalid_argument("Expected a positive cost limit.");
        o.max_cost = limit.get<double>();
    }
    if (o.chatgpt) return cfg;
    if (login.mode == "key") {
        cfg.api_key = load_secret(a.home);
        if (cfg.api_key.empty()) throw std::runtime_error("Saved API key missing. Run /login openai.");
    } else if (!cfg.key_env.empty()) {
        if (cfg.key_env.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_")
            != std::string::npos) throw std::invalid_argument("Invalid API key environment name.");
        cfg.api_key = env(cfg.key_env);
        if (cfg.api_key.empty()) throw std::runtime_error("Missing " + cfg.key_env + ". Run fhwin /login or set the variable.");
    } else if (openai) throw std::runtime_error("An API key environment name is required.");
    return cfg;
}

void create_session(const Config& cfg, const fs::path& cwd, std::string_view task) {
    const auto& o = cfg.opts;
    const auto& dir = o.session;
    if (!fs::create_directory(dir)) throw std::runtime_error("Session ID collision.");
    ensure_dir(dir / ".state");
    ensure_dir(dir / "log");
    ensure_dir(dir / "log/outputs");
    Json config = {{"schema", 1}, {"provider", o.api == "responses" ? "openai-responses" : o.api}, {"model", o.model},
                   {"api_base", cfg.base}, {"api_key_env", cfg.key_env}, {"max_turns", o.max_turns},
                   {"bash_timeout_s", o.timeout_s}, {"thinking", o.thinking}};
    if (o.paper) { config["wire"] = o.api; config["paper"] = true; }
    if (o.control_window) config["control_window"] = o.control_window;
    if (o.long_prices) config["price_schedule"] = "openai-gpt-5.4-standard-2026-12-20";
    else if (o.prices) config["prices"] = {o.prices->input, o.prices->cached, o.prices->output, o.prices->write};
    if (o.max_cost) config["max_cost_usd"] = *o.max_cost;
    if (o.chatgpt) config["profile"] = cfg.profile;
    atomic_write(dir / "config.json", config.dump(2));
    atomic_write(dir / "task.md", task);
    atomic_write(dir / "prompt.md", o.instructions);
    atomic_write(dir / "session.json", Json{{"id", utf8(dir.filename())}, {"cwd", utf8(cwd)},
                                            {"created_ms", unix_ms()}}.dump(2));
}
} // namespace fh::cli
