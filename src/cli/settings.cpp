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

// Microsoft's session.CONTEXT_WINDOWS and common Responses entries in
// model-metadata.json (d9feaa6). Do not guess windows for unknown models.
int64_t known_window(const std::string& model) {
    static constexpr std::pair<std::string_view,int64_t> windows[] = {
        {"deepseek-chat",128000}, {"deepseek-reasoner",128000}, {"gpt-4o",128000},
        {"gpt-4o-mini",128000}, {"gpt-5-pro",128000}, {"o1-mini",128000},
        {"gpt-oss-120b",131072},
        {"claude-haiku-4-5",200000}, {"claude-opus-4-5",200000}, {"claude-sonnet-4-5",200000},
        {"glm-4.7",200000}, {"glm-5",200000}, {"gpt-5-mini",200000},
        {"o1",200000}, {"o3",200000}, {"o3-mini",200000},
        {"o4-mini",200000},
        {"grok-4",256000},
        {"devstral-2512",262144}, {"kimi-k2.6",262144}, {"kimi-k2.7-code",262144},
        {"gpt-5.1-codex",272000}, {"gpt-5.1-codex-max",272000}, {"gpt-5.1-codex-mini",272000},
        {"gpt-5.2-codex",272000}, {"gpt-5.4-mini",272000}, {"gpt-5.6-luna",272000},
        {"gpt-5.6-sol",272000}, {"gpt-5.6-terra",272000}, {"gpt-6-astra",272000},
        {"gpt-6-luna",272000}, {"gpt-6-sol",272000},
        {"gpt-5.6",372000},
        {"gpt-5",400000}, {"gpt-5-codex",400000}, {"gpt-5-nano",400000},
        {"gpt-5.1",400000}, {"gpt-5.2",400000}, {"gpt-5.2-pro",400000},
        {"gpt-5.3-codex",400000}, {"gpt-5.4",400000}, {"gpt-5.4-nano",400000},
        {"gpt-5.5",400000},
        {"gpt-6.1-sol",500000}, {"grok-4.5",500000}, {"grok-4.6",500000},
        {"grok-4.7",500000},
        {"MiniMax-M3",1000000}, {"claude-fable-5",1000000}, {"claude-fable-5-1",1000000},
        {"claude-fable-5-2",1000000}, {"claude-haiku-5-5",1000000}, {"claude-opus-4-6",1000000},
        {"claude-opus-4-7",1000000}, {"claude-opus-4-8",1000000}, {"claude-opus-5",1000000},
        {"claude-opus-5-5",1000000}, {"claude-sonnet-4-6",1000000}, {"claude-sonnet-5",1000000},
        {"claude-sonnet-5-5",1000000}, {"gpt-4.1",1000000}, {"gpt-4.1-mini",1000000},
        {"gpt-4.1-nano",1000000}, {"minimax-m3",1000000}, {"qwen3.8-flash",1000000},
        {"qwen3.8-max",1000000}, {"qwen4-max",1000000},
        {"MiniMax-M3.1-Flash",1048576}, {"deepseek-v4-flash",1048576}, {"deepseek-v4-pro",1048576},
        {"deepseek-v4.1-flash",1048576}, {"gemini-2.5-flash",1048576}, {"gemini-2.5-pro",1048576},
        {"gemini-3.1-pro-preview",1048576}, {"gemini-3.8-flash",1048576}, {"gemini-4-argon",1048576},
        {"gemini-4-carbon",1048576}, {"gemini-4-hydrogen",1048576}, {"gemini-4-neon",1048576},
        {"glm-5.3",1048576}, {"glm-5.3-flash",1048576}, {"kimi-k3",1048576},
        {"kimi-k3.1-pro",1048576}, {"minimax-m3.1-flash",1048576}, {"mistral-large-4",1048576},
        {"mistral-large-4-0",1048576},
        {"gpt-5.4-pro",1050000}, {"gpt-5.5-pro",1050000}, {"gpt-6.1-terra",1050000},
        {"gpt-6.2-astra",1050000}, {"gpt-6.2-sol",1050000},
    };
    auto base = base_model(model);
    for (auto [name,tokens] : windows) if (name == model) return tokens;
    for (auto [name,tokens] : windows) if (name == base) return tokens;
    return 0;
}

ContextPolicy context_policy(const Json& values, const Options& o) {
    if (o.control_window) return {};
    auto model = (o.api == "responses" ? "openai-responses" : o.api) + "/" + o.model;
    auto budget = [](const Json& n, bool positive) {
        if (!n.is_number_integer() || n < (positive ? 1 : 0) || n > 9007199254740991LL)
            throw std::invalid_argument("Invalid context token budget.");
        return n.get<int64_t>();
    };
    ContextPolicy result;
    if (!values.contains("context_window")) result.window = known_window(o.model);
    else if (!values.at("context_window").is_null())
        result.window = budget(values.at("context_window"), true);
    auto config = values.value("compaction", Json::object());
    if (config.is_null()) return result;
    if (!config.is_object()) throw std::invalid_argument("Expected a compaction object.");
    if (config.contains("enabled") && !config.at("enabled").is_boolean())
        throw std::invalid_argument("compaction.enabled must be true or false.");
    result.enabled = config.value("enabled", false);
    auto overrides = config.value("model_overrides", Json::object());
    if (!overrides.is_object()) throw std::invalid_argument("Expected a model_overrides object.");
    config.erase("enabled");
    config.erase("model_overrides");
    auto apply = [&](ContextPolicy policy, const Json& obj) {
        if (!obj.is_object()) throw std::invalid_argument("Expected token budgets.");
        for (auto& [k, v] : obj.items()) {
            if (k == "threshold_tokens") policy.threshold = v.is_null() ? 0 : budget(v, true);
            else if (k == "keep_recent_tokens") policy.keep = budget(v, false);
            else if (k == "reserve_tokens") policy.reserve = budget(v, false);
            else throw std::invalid_argument("Unknown compaction setting.");
        }
        return policy;
    };
    result = apply(result, config);
    for (auto& [key, obj] : overrides.items()) {
        if (key.find('/') == key.npos) throw std::invalid_argument("Use provider/model in model_overrides.");
        auto policy = apply(result, obj);
        if (key == model) result = policy;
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
        if (arg == "mcp" && a.action == "run") {
            a.action = "mcp";
            while (++i < argc) a.workspace_args.push_back(narrow(argv[i]));
            break;
        }
        if (arg == "acp" && a.action == "run") { a.action = "acp"; continue; }
        if (arg == "-h" || arg == "--help") { a.action = "help"; return a; }
        if (arg == "--version") { a.action = "version"; return a; }
        if (arg == "--home") a.home = widen(val());
        else if (arg == "--json") a.json = true;
        else if (a.action == "workspace") a.workspace_args.push_back(arg);
        else if (arg == "--bash") a.bash = widen(val());
        else if (arg == "--direct-bash") a.direct_bash = true;
        else if (arg == "--api-base") a.flags["api_base"] = val();
        else if (arg == "--api-key-env") a.flags["api_key_env"] = val();
        else if (arg == "--paper") a.flags["paper"] = true;
        else if (arg == "--control-window") a.flags["control_window"] = Json::parse(val(), nullptr, false);
        else if (arg == "--wire") a.flags["wire"] = val();
        else if (arg == "--persistent") a.persistent = true;
        else if (arg == "--project-context") a.project_context = true;
        else if (arg == "--no-project-context") a.project_context = false;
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
        else throw std::invalid_argument("Unknown argument. Run frank --help for usage.");
    }
    if (!a.resume.empty() && (a.cont || !valid_id(a.resume))) throw std::invalid_argument("Invalid session selector.");
    if (a.action != "run" && (print || a.cont || (!a.resume.empty() && a.action != "performance" && a.action != "branch" && a.action != "timeline" && a.action != "history" && a.action != "context") || (a.action != "acp" && (a.allow_exec || !a.flags.empty()))))
        throw std::invalid_argument("Cannot combine this command with task options.");
    if (a.direct_bash && a.action != "run" && a.action != "benchmark")
        throw std::invalid_argument("--direct-bash requires a task, interactive session or benchmark.");
    if (((a.no_snapshots || a.project_context) && a.action != "run") || (a.baseline && a.benchmark_check) ||
        ((a.baseline || a.benchmark_check) && a.action != "benchmark"))
        throw std::invalid_argument("Invalid snapshot or benchmark option.");
    a.interactive = a.action == "run" && !print;
    if (!a.handoff.empty() && (!a.interactive || a.handoff.size() != 32 ||
        a.handoff.find_first_not_of("0123456789abcdef") != a.handoff.npos)) throw std::invalid_argument("Invalid restart.");
    if ((a.persistent || a.fresh) && !a.interactive)
        throw std::invalid_argument("--persistent and --new are interactive only.");
    if (a.fresh && (a.cont || !a.resume.empty())) throw std::invalid_argument("Cannot resume with --new.");
    if (a.interactive && a.json) throw std::invalid_argument("Use --json with -p.");
    if (a.home.empty()) a.home = widen(env("FRANK_HOME"));
    if (a.home.empty()) a.home = widen(env("FHWIN_HOME")); // Previous client.
    if (a.home.empty()) {
        auto data = env("LOCALAPPDATA");
        if (data.empty()) throw std::invalid_argument("Set FRANK_HOME to a private absolute directory.");
        auto base = fs::path(widen(data));
        a.home = base / "FrankCLI";
        if (!fs::exists(a.home) && fs::is_directory(base / "FreeHandCpp")) a.home = base / "FreeHandCpp";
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
    o.interactive = a.interactive;
    if (resume) {
        auto global = effective_settings(a);
        for (auto key : {"context_window", "compaction"})
            if (global.contains(key)) values[key] = global.at(key);
    }
    o.model = values.value("model", "gpt-5.4");
    o.context = context_policy(values, o);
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
    return {values.value("model", plan ? info.model : std::string("gpt-5.4")), values.value("thinking", "high"), plan};
}

Config settings(const Args& a, const fs::path& dir, bool resume) {
    const auto started = Clock::now();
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
        for (auto key : {"context_window", "compaction"})
            if (values.contains(key)) previous[key] = values.at(key);
        previous.update(a.flags);
        values = std::move(previous);
    }
    auto& o = cfg.opts;
    o.interactive = a.interactive;
    o.paper = values.value("paper", false);
    if (o.paper && !o.interactive && !resume) o.paper_start = started;
    o.api = api;
    if (values.contains("control_window")) {
        if (!o.paper || o.interactive || o.chatgpt || api != "responses" || resume)
            throw std::invalid_argument("--control-window is for fresh --paper -p Responses API experiments only.");
        o.control_window = integer(values.at("control_window"), 100000000, "control_window");
    }
    if (api != "responses" && (!o.paper || !values.contains("model")))
        throw std::invalid_argument("Use --paper and --model with non-Responses endpoints.");
    o.model = values.value("model", "gpt-5.4");
    o.context = context_policy(values, o);
    if (o.model.empty()) throw std::invalid_argument("A model name is required.");
    o.thinking = values.value("thinking", "high");
    if (!valid_thinking(o.thinking)) throw std::invalid_argument("Invalid thinking effort.");
    o.session = dir;
    if (!resume) o.instructions = o.control_window ? std::string(fixed_control_prompt()) : freehand_prompt(dir, api);
    // Keep explicit budgets, including those from saved sessions. New
    // interactive sessions follow Microsoft's null default; -p stays capped.
    if (values.contains("max_turns") && !values.at("max_turns").is_null())
        o.max_turns = integer(values.at("max_turns"), 1'000'000, "max_turns");
    else if (o.interactive && !o.paper) o.max_turns = Options::unlimited_turns;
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
    // A custom gateway outside the paper profile may have negotiated rates.
    if (o.paper || openai) apply_model_prices(o);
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
        if (cfg.api_key.empty()) throw std::runtime_error("Missing " + cfg.key_env + ". Run frank /login or set the variable.");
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
    if (o.max_turns == Options::unlimited_turns) config["max_turns"] = nullptr;
    if (o.paper) {
        config["wire"] = o.api;
        config["paper"] = true;
        config["stream"] = o.chatgpt;
        config["prompt_cache_key"] = false;
    }
    if (o.control_window) config["control_window"] = o.control_window;
    if (o.long_prices) config["price_schedule"] = o.model == "gpt-5.4" ?
        "openai-gpt-5.4-standard-2026-12-20" : "freehand-" + base_model(o.model) + "-200c7d9586";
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
