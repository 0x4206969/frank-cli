#pragma once
#include "core/agent.hpp"

namespace fh::cli {
constexpr std::string_view default_api = "https://api.openai.com/v1";

struct Args {
    std::string action = "run", task, resume, login_method;
    std::string query, handoff;
    bool no_project_context = false, direct_bash = false;
    std::vector<std::string> workspace_args;
    bool git_snapshots = false, no_snapshots = false, baseline = false, benchmark_check = false;
    bool cont = false, json = false, allow_exec = false, interactive = false;
    bool persistent = false, fresh = false;
    fs::path home, bash;
    Json flags = Json::object();
};
struct SessionInfo {
    fs::path dir;
    std::string id;
    int64_t updated = 0;
};
struct Config {
    Options opts;
    std::string base, key_env, api_key, profile;
    fs::path bash;
};

bool valid_thinking(std::string_view value);
Json project_preferences(const Args& args, const fs::path& cwd);
void save_preferences(const Args& args, const fs::path& cwd, const Json& prefs);
std::string env(const std::string& name);
Args parse(int argc, wchar_t** argv);
fs::path configured_bash(const Args& args);
bool trusted(const fs::path& home, const fs::path& cwd);
void set_trust(const fs::path& home, const fs::path& cwd, bool value);
std::vector<SessionInfo> sessions(const fs::path& home, const fs::path& cwd);
SessionInfo select_session(const Args& args, const fs::path& cwd);
struct DisplaySettings {
    std::string model, thinking;
    bool plan;
};
DisplaySettings display_settings(const Args& a);
Config settings(const Args& args, const fs::path& dir, bool resume);
void create_session(const Config& cfg, const fs::path& cwd, std::string_view task);
} // namespace fh::cli
