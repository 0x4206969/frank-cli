#include "cli/runtime.hpp"
#include "core/interactive.hpp"
#include "cli/context_view.hpp"
#include "cli/workspace_view.hpp"
#include "cli/performance.hpp"
#include "cli/history.hpp"
#include "cli/update.hpp"
#include "cli/memory.hpp"
#include <algorithm>
#include <charconv>
#include "cli/timings.hpp"
#include "cli/console.hpp"
#include <format>
#include "cli/terminal.hpp"
#include "cli/settings.hpp"
#include "cli/auth.hpp"
#include "cli/secret.hpp"
#include "win32/files.hpp"
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <iostream>
#include <sstream>
#include <iterator>
#include <thread>

namespace fh::cli {
namespace {
constexpr auto help = R"(fhwin  Native Windows coding agent

  fhwin doctor                      Check the Git Bash installation offline
  fhwin /login                      Connect ChatGPT or save an OpenAI API key
  fhwin /login chatgpt | openai     Start the browser or hidden key prompt
  fhwin /status | /logout           Inspect or clear saved sign-in
  fhwin trust | untrust             Set execution permission for this directory
  fhwin sessions                    List resumable sessions for this directory
  fhwin context [--resume ID]       Inspect saved context (also --json)
  fhwin history [--resume ID]       Show saved exchanges (also --json)
  fhwin workspace snapshots|files|show|diff|filehistory|changes [--json]
                                    Inspect this project's saved evidence offline
  fhwin history search "phrase"      Search local exchanges across this project
  fhwin branch [--resume ID]         Fork a session without changing project files
  fhwin performance [--resume ID]    Aggregate action timings and usage
  fhwin benchmark [--baseline|--check]  Native offline suite; save or check baseline
  fhwin timeline [--resume ID]      Show session action timings (also --json)
  fhwin -p "task"                   Print only the final answer to stdout
  fhwin -p -                        Read the task from stdin
  fhwin -c -p "follow up"           Continue here, or use --resume ID
  fhwin                             Start an interactive session (/help for controls)

  --no-project-context              Omit working directory and project files from the first message
  --no-snapshots                    Skip automatic workspace recovery for this run
  --allow-host-exec                 Allow host commands for this invocation
  --paper                           Appendix B runtime (fresh -p recommended)
  --control-window TOKENS           Appendix E 90% fixed-summary control (--paper -p)
  --wire responses|anthropic|chat    Paper API, explicit --api-base for non-Responses
  --json                            Print JSON Lines events with -p
  --model NAME                      Responses model (default gpt-5.4)
  --thinking LEVEL                  default, none, minimal, low, medium, high, xhigh
  --persistent                      Remember this project conversation (interactive)
  --new                             Skip automatic resume (interactive)
  --api-base URL                    HTTPS base including /v1, or HTTP loopback
  --api-key-env NAME                Read key from this variable
  --bash PATH                       Absolute path to Git's bin\bash.exe
  --direct-bash                     Experimental fresh Bash without Git's x64 wrapper
  --home PATH                       Private data directory (or FHWIN_HOME)
  --timeout SEC                     Default Bash timeout (120, range 1..86400)
  --max-turns N                     Limit model requests per submission (1000)
  --prices IN,CACHED,OUT[,WRITE]    USD per million tokens
  --max-cost USD                    Stop when session reaches budget
  --version | --help

Use /login inside fhwin or configure OPENAI_API_KEY. Commands run with your permissions,
including access to files and the network. Use a disposable VM for untrusted work.
)";

bool is_console(DWORD stream) {
    DWORD mode;
    return GetConsoleMode(GetStdHandle(stream), &mode) != 0;
}

bool colors() {
    static const bool enabled = env("NO_COLOR").empty() && env("TERM") != "dumb";
    return enabled;
}

std::string theme;
WORD foreground(Ink ink) {
    if (theme == "violet" && ink == Ink::heading) return 13;
    if (theme == "violet" && ink == Ink::accent) return 11;
    if (theme == "contrast" && ink == Ink::muted) return 15;
    switch (ink) {
    case Ink::heading: return 11; // bright cyan
    case Ink::strong: return 15;
    case Ink::code: return 14;
    case Ink::muted: return 8;
    case Ink::accent: return 10;
    case Ink::warning: return 14;
    case Ink::error: return 12;
    default: return 7;
    }
}

void write(std::string text, bool diagnostic = false, Ink ink = Ink::normal) {
    const auto stream = diagnostic ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE;
    if (is_console(stream)) {
        // Treat terminal control sequences from projects and providers as plain text.
        for (auto& ch : text)
            if ((unsigned char)ch < 32 && ch != '\n' && ch != '\t') ch = ' ';
        auto wide = widen(text);
        auto handle = GetStdHandle(stream);
        CONSOLE_SCREEN_BUFFER_INFO screen{};
        bool restore = false;
        if (ink != Ink::normal && colors() && GetConsoleScreenBufferInfo(handle, &screen)) {
            DWORD mode = 0;
            if (theme == "titanium" && GetConsoleMode(handle,&mode) && (mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING)) {
                wide.insert(0,titanium_ink(ink));
                wide += L"\033[39m";
            } else {
                WORD fg = foreground(ink);
                if (fg != ((screen.wAttributes >> 4) & 15))
                    restore = SetConsoleTextAttribute(handle, static_cast<WORD>((screen.wAttributes & 0xfff0) | fg)) != 0;
            }
        }
        DWORD written{};
        WriteConsoleW(handle, wide.data(), static_cast<DWORD>(wide.size()), &written, nullptr);
        if (restore) SetConsoleTextAttribute(handle, screen.wAttributes);
    } else {
        auto& out = diagnostic ? std::cerr : std::cout;
        out << text << std::flush;
    }
}

std::string line() {
    if (!is_console(STD_INPUT_HANDLE)) {
        std::string answer;
        std::getline(std::cin, answer);
        if (answer.ends_with('\r')) answer.pop_back();
        return answer;
    }
    std::wstring answer;
    wchar_t buffer[4096];
    DWORD n;
    while (ReadConsoleW(GetStdHandle(STD_INPUT_HANDLE), buffer, 4096, &n, nullptr) && n) {
        answer.append(buffer, n);
        if (answer.ends_with(L'\n')) break;
    }
    while (!answer.empty() && (answer.back() == L'\n' || answer.back() == L'\r')) answer.pop_back();
    return narrow(answer);
}

std::string encoded(const Json& value) {
    return value.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n";
}

void report(const Result& result, bool json, const std::string& id) {
    if (json)
        write(encoded({{"type", "result"}, {"status", result.status}, {"summary", result.summary}, {"session", id}}));
    else write(result.summary + "\n", result.exit_code() != 0, result.exit_code() ? Ink::error : Ink::normal);
}

HANDLE interrupt_event = nullptr;
BOOL WINAPI interrupt(DWORD code) {
    if (code != CTRL_C_EVENT && code != CTRL_BREAK_EVENT) return FALSE;
    return SetEvent(interrupt_event);
}

class Interrupts {
    std::stop_source stop_;
    std::jthread listener_;
public:
    Interrupts() {
        interrupt_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!interrupt_event || !SetConsoleCtrlHandler(interrupt, TRUE))
            throw std::runtime_error("Cannot register Ctrl+C handler.");
        listener_ = std::jthread([this] {
            WaitForSingleObject(interrupt_event, INFINITE);
            stop_.request_stop();
        });
    }
    ~Interrupts() {
        SetConsoleCtrlHandler(interrupt, FALSE);
        SetEvent(interrupt_event);
        listener_.join();
        CloseHandle(interrupt_event);
    }
    std::stop_token token() const { return stop_.get_token(); }
};

void doctor(const Args& a, const fs::path& cwd) {
    auto bash = configured_bash(a);
    auto git = bash.parent_path().parent_path();
    Json data = {{"type", "doctor"}, {"home", utf8(a.home)}, {"cwd", utf8(cwd)}, {"bash", utf8(bash)},
                 {"trusted", trusted(a.home, cwd)}, {"tools", Json::object()}};
    for (auto name : {"git", "cygpath", "sed", "awk", "nohup"}) {
        auto exe = std::string(name) + ".exe";
        data["tools"][name] = fs::is_regular_file(git / "usr/bin" / exe) || fs::is_regular_file(git / "bin" / exe);
    }
    if (a.json) write(encoded(data));
    else {
        write("Git Bash  " + utf8(bash) + "\nProject   " + utf8(cwd) + "\nHome      " + utf8(a.home) + "\n");
        write(std::string("Execution ") + (data["trusted"] == true ? "trusted\n" : "requires opt-in\n"));
        for (const auto& [name, found] : data["tools"].items())
            write(name + (found == true ? "  found\n" : "  missing\n"));
    }
}

std::string with_project_context(const fs::path& cwd, std::string task, bool trust) {
    std::string context = "Working directory: " + utf8(cwd) + "\n";
    if (trust) {
        auto path = project_instruction_file(cwd);
        if (!path.empty()) {
            if (fs::file_size(path) > 160000) throw std::runtime_error("Project instructions exceed 160 KB.");
            context += "Project instructions from " + utf8(path.filename()) + ":\n" + read_file(path) + "\n";
        }
    }
    return context + "\n" + task;
}

std::string login_status(const fs::path& home, bool brief = false) {
    auto info = login_info(home);
    // Keep account identifiers out of the welcome screen. /status retains details.
    if (brief) {
        if (info.mode == "chatgpt") return info.enabled ? "ChatGPT plan  ·  /status" : "Plan disabled  ·  /login";
        if ((info.mode == "key" && has_secret(home)) || !env("OPENAI_API_KEY").empty()) return "API key  ·  /status";
        return "Not signed in  ·  /login";
    }
    if (info.mode == "chatgpt") {
        std::string account = info.email.empty() ? "ChatGPT" : "ChatGPT (" + info.email + ")";
        auto usage = info.enabled ? "Using ChatGPT plan" : "Plan usage disabled. Use /login to reconnect";
        return account + "  " + usage + "  " + info.model + "\nManage usage at https://chatgpt.com/settings/usage\n";
    }
    if (info.mode == "key" && has_secret(home)) return "OpenAI API key saved for this Windows user.\n";
    if (!env("OPENAI_API_KEY").empty()) return "OpenAI API key available from OPENAI_API_KEY.\n";
    return "Not signed in. Enter /login to connect ChatGPT or save an OpenAI API key.\n";
}

bool login(const fs::path& home, std::string method, std::stop_token stop) {
    if (method.empty()) {
        if (!is_console(STD_INPUT_HANDLE)) throw std::runtime_error("Run fhwin /login in a terminal.");
        write("Sign in to fhwin\n  1  Continue with ChatGPT (browser)\n  2  Enter an OpenAI API key\n"
              "  3  Connect a different ChatGPT account\nChoose 1, 2 or 3 (Enter for 1, q to cancel): ", true);
        method = line();
        if (method == "q") return false;
        if (method.empty() || method == "1") method = "chatgpt";
        else if (method == "2") method = "openai";
        else if (method == "3") method = "new";
    }
    if (method == "openai" || method == "api-key") {
        write("OpenAI API key (hidden, Enter to save or Escape to cancel): ", true);
        auto key = read_secret(stop);
        write("\n", true);
        if (key.empty()) return false;
        try {
            remember_key(home, key);
        } catch (...) {
            SecureZeroMemory(key.data(), key.size());
            throw;
        }
        SecureZeroMemory(key.data(), key.size());
        write("API key saved for this Windows user. It will be checked on the next request.\n");
    } else if (method == "chatgpt" || method == "new") {
        if (stop.stop_requested()) throw Cancelled{};
        write("Continue with ChatGPT in your browser. Eligible requests use your ChatGPT plan or credits.\n"
              "Waiting for approval for up to five minutes. Ctrl+C cancels.\n", true);
        login_chatgpt(home, method == "new", stop);
        write(login_status(home));
    } else throw std::invalid_argument("Use /login, /login chatgpt or /login openai. Never include a key in the command.");
    return true;
}

void sign_out(const fs::path& home, std::stop_token stop) {
    bool revoked = logout(home, stop);
    write("Signed out. Removed saved API keys and ChatGPT tokens from this fhwin home.\n");
    if (!revoked) write("Remote revocation was not confirmed. Disconnect fhwin in ChatGPT settings.\n", true);
    if (!env("OPENAI_API_KEY").empty()) write("OPENAI_API_KEY is still set in your environment.\n", true);
}

bool confirm_trust(const fs::path& home, const fs::path& cwd) {
    write("Trust " + utf8(cwd) + "?\nThis loads project instructions and allows model-selected commands "
          "to access your files and network as you. Type yes to proceed: ", true);
    if (line() != "yes") return false;
    set_trust(home, cwd, true);
    write("Trusted this directory.\n");
    return true;
}

constexpr auto commands = R"(  /model [ID]           Choose a model; /model default clears the override
  /thinking [LEVEL]     default, none, minimal, low, medium, high, xhigh
  /verbosity [LEVEL]    concise, normal (Microsoft default), detailed, engineering
  /persist on|off       Remember this project's session across launches
  /new                  Start fresh without deleting previous sessions
  /prompt [migrate]     Inspect instructions or explicitly adopt the base prompt
  /runtime              Inspect the profile and behavioral extensions
  /context [stats]      Context sizes, edit status and potential savings
  /context trim         Shorten older large tool outputs locally
  /context compact      Summarize older exchanges using the provider
  /context auto N|off   Optional local trim at N provider input tokens
  /context edit         Open the live transcript in Notepad
  /context snapshot     Save the current working context
  /context recall ID N  Restore one trimmed output by snapshot and item index
  /context history      List snapshots; /context restore ID loads one
  /snapshot  /snapshots  Save or browse project checkpoints
  /snapshot files ID     List saved paths and changes
  /snapshot show ID PATH [--lines N:M]
  /filehistory PATH      Browse changes to a saved path
  /diff A B [PATH]       Compare saved files
  /diff [all|ID]         Review last request, session or checkpoint vs disk
  /changes  /review      File statistics or interactive diff
  /undo [N]  /redo [N]   Reverse/reapply project changes with confirmation
  /restore ID [PATH...]  Preview full or selected working-file restoration
  /branch                Fork this conversation; files are shared
  /performance           Session action totals and slowest steps
  /browse [sessions|diff|tools]  Filter, scroll and select; default conversation
  /theme titanium|violet|contrast  Project terminal palette
  /memory                Project notes, search and opt-in recall
  /history search WORDS  Search project conversations locally
  /history [N]          List exchanges or read exchange N
  /handoff              Show latest saved task and result
  /sessions  /resume ID List or select project conversations
  /update [status|restart|rollback]  Build, test and switch local versions
  /update evaluate|accept  Measure a candidate or select an eligible proposal
  /improve GOAL          Request a change here, then offer a measured evaluation
  /restart [fhwin.exe]  Relaunch this session, optionally with a trusted new build
  /timeline [all]        Show last submission or the whole session
  /timeline live|brief|off  Show every step, key actions, or no live timings
  /tools [on|off|last]  Expand or collapse tool results; replay the latest
  /login  /logout  /trust  /status  /help  /quit
  /: search commands by name or purpose   Esc: undo a completion
  Shift+Enter or Ctrl+J: newline   Tab: complete   Esc: close menu or clear draft
  Up/Down: move between lines; browse history at the first or last line
)";

std::string pick(const std::vector<std::string>& choices, std::string_view title) {
    write(std::string(title) + "\n", true, Ink::heading);
    for (size_t i = 0; i < choices.size(); ++i)
        write(std::format("  {}  {}\n", i+1, choices[i]), true);
    write("Number or name (Enter cancels): ", true, Ink::accent);
    auto choice = line();
    for (size_t i = 0; i < choices.size(); ++i)
        if (choice == std::to_string(i+1)) return choices[i];
    return choice;
}

void show_history(const Json& rows, std::string selection, bool json = false) {
    if (rows.empty()) { if (!json) write("No saved exchanges.\n"); return; }
    size_t number = 0;
    if (selection == "last") number = rows.size();
    else if (!selection.empty()) {
        auto end = selection.data() + selection.size();
        auto parsed = std::from_chars(selection.data(), end, number);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !number || number > rows.size())
            throw std::invalid_argument("Choose a number from /history.");
    }
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& row = rows.at(i);
        if (json) { write(encoded(row)); continue; }
        if (number && i+1 != number) continue;
        auto task = row.at("task").get<std::string>();
        write(std::format("  {} [{}] {}\n", i+1, row.value("status", ""), number ? task : excerpt(task, 100)),
              false, Ink::heading);
        if (number && row.contains("workspace")) write("  Observed workspace: " + row.at("workspace").dump() + "\n");
        if (number) write(row.at("reply").get<std::string>() + "\n");
    }
}

void show_search(const Args& a, const fs::path& cwd, const std::string& phrase) {
    auto hits = search_history(a.home, cwd, phrase);
    if (hits.empty() && !a.json) write("No matching exchanges.\n");
    for (const auto& hit : hits) {
        if (a.json) write(encoded(hit));
        else write(std::format("{}  /history {}  {}\n", hit.at("session").get<std::string>().substr(0,12),
                              hit.at("exchange").get<size_t>(), hit.at("snippet").get<std::string>()));
    }
}

void show_timeline(const fs::path& session, bool latest, bool json) {
    std::string previous;
    read_timeline(session, latest, [&](const Json& event) {
        if (json) { write(encoded(event)); return; }
        auto submission = event.at("submission").get<std::string>();
        if (submission != previous) {
            previous = submission;
            auto when = std::chrono::sys_time<std::chrono::milliseconds>{
                std::chrono::milliseconds(event.at("origin_unix_ms").get<int64_t>())};
            write(std::format("\n  Submission {}  {:%F %T} UTC\n", submission.substr(0, 8), when), false, Ink::heading);
            write("  Step       Start    Duration  Turn / action\n", false, Ink::muted);
        }
        write(timing_line(event), false, event.at("type") == "timing_summary" ? Ink::accent : Ink::normal);
    });
}

int run(Args& a, std::string& id) {
    if (a.action == "help") { write(help); return 0; }
    if (a.action == "version") { write("fhwin " FHWIN_VERSION "\n"); return 0; }
    if (a.action == "login" || a.action == "status" || a.action == "logout") {
        private_home(a.home);
        Interrupts interrupts;
        if (a.action == "status") {
            if (a.json) {
                auto info = login_info(a.home);
                if (info.mode.empty() && !env("OPENAI_API_KEY").empty()) info.mode = "environment";
                write(encoded({{"type", "status"}, {"mode", info.mode.empty() ? "none" : info.mode},
                               {"plan_enabled", info.enabled}}));
            } else write(login_status(a.home));
        } else if (a.action == "login") {
            if (!login(a.home, a.login_method, interrupts.token())) return 130;
        } else sign_out(a.home, interrupts.token());
        return 0;
    }
    auto cwd = local_path(fs::canonical(fs::current_path()));
    if (a.action == "workspace") {
        auto scope = env("FHWIN_HISTORY_PROJECT");
        if (!scope.empty() && utf8(cwd) != scope) throw std::runtime_error("Use fh-history from the active project directory.");
        auto session = fs::path(widen(env("FREEHAND_SESSION")));
        auto current = scope.empty() ? std::string{} : utf8(session.filename());
        if (!scope.empty() && a.home != session.parent_path().parent_path()) throw std::runtime_error("History home mismatch.");
        Workspace reader(a.home,cwd,current,true);
        write(workspace_history(reader,a.workspace_args,a.json,current));
        return 0;
    }
    if (a.action == "doctor") { doctor(a, cwd); return 0; }
    private_home(a.home);
    if (a.action == "trust") return confirm_trust(a.home, cwd) ? 0 : 2;
    if (a.action == "untrust") {
        set_trust(a.home, cwd, false);
        write("Removed trust for this directory.\n");
        return 0;
    }
    if (a.action == "search") { show_search(a,cwd,a.query); return 0; }
    if (a.action == "benchmark") {
        auto data = benchmark(a);
        write(a.json ? encoded(data) : format_benchmark(data));
        return data.at("regressions").empty() ? 0 : 3;
    }
    if (a.action == "branch" || a.action == "performance") {
        a.cont = a.resume.empty();
        auto s = select_session(a,cwd);
        if (a.action == "branch") {
            auto fork = branch_session(s,cwd,nullptr);
            write(a.json ? encoded({{"session",fork.id},{"parent",s.id}}) : fork.id + "\n");
        } else {
            auto data = performance(s.dir);
            write(a.json ? encoded(data) : format_performance(data));
        }
        return 0;
    }
    if (a.action == "context") {
        a.cont = a.resume.empty();
        auto selected = select_session(a, cwd);
        auto stats = saved_context_stats(selected.dir);
        stats["session"] = selected.id;
        write(a.json ? encoded(stats) : format_context(stats));
        return 0;
    }
    if (a.action == "history") {
        a.cont = a.resume.empty();
        show_history(history(select_session(a, cwd).dir), "", a.json);
        return 0;
    }
    if (a.action == "timeline") {
        a.cont = a.resume.empty();
        show_timeline(select_session(a, cwd).dir, false, a.json);
        return 0;
    }
    if (a.action == "sessions") {
        for (const auto& s : sessions(a.home, cwd)) {
            if (a.json) write(encoded({{"id", s.id}, {"updated_ms", s.updated}}));
            else write(s.id + "\n");
        }
        return 0;
    }
    if (a.interactive && !is_console(STD_INPUT_HANDLE))
        throw std::invalid_argument("Use -p - to read a task from redirected stdin.");
    if (!a.interactive && a.task == "-") {
        a.task.assign(std::istreambuf_iterator<char>(std::cin), {});
        if (a.task.starts_with("\xef\xbb\xbf")) a.task.erase(0, 3);
    }
    if (!a.interactive) {
        const auto first = a.task.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) throw std::invalid_argument("The task is empty.");
        auto task = std::string_view(a.task).substr(first);
        if (task.starts_with("/login") || task.starts_with("/logout"))
            throw std::invalid_argument("Run fhwin /login or fhwin /logout directly, without -p.");
    }
    widen(a.task);
    SessionInfo info;
    Config cfg;
    std::unique_ptr<IProvider> provider;
    std::unique_ptr<IShell> shell;
    std::unique_ptr<ISessionStore> store;
    Interrupts interrupts;
    const bool live = !a.json && is_console(STD_OUTPUT_HANDLE);
    const bool ui = live && a.interactive && is_console(STD_ERROR_HANDLE) && env("TERM") != "dumb";
    Editor editor;
    ConsoleStyle style(ui && colors());
    Footer footer(ui, ui && colors());
    PromptStatus prompt;
    prompt.project = utf8(cwd.filename());
    if (prompt.project.empty()) prompt.project = utf8(cwd);
    prompt.outcome = "● Ready";
    std::string operation;
    Json prefs = a.interactive ? project_preferences(a, cwd) : Json::object();
    const std::vector<std::string> verbosity_levels{"concise", "normal", "detailed", "engineering"};
    auto verbosity = prefs.value("verbosity", "normal");
    theme = prefs.value("theme","default");
    if (ui && theme == "default") theme = "titanium";
    style.theme(theme);
    bool persistent = a.persistent || prefs.value("persistent", false);
    bool expanded = false;
    bool auto_resume = false;
    std::string last_tool, recall = "off";
    if (a.interactive) {
        if (!a.fresh && !a.cont && a.resume.empty() && persistent) {
            a.resume = prefs.value("session", "");
            auto_resume = !a.resume.empty();
            if (!a.resume.empty() && (a.resume.size() != 32 || a.resume.find_first_not_of("0123456789abcdef") != a.resume.npos))
                throw std::runtime_error("Invalid saved session ID.");
        }
        if (!a.cont && a.resume.empty() && !a.flags.contains("model") && prefs.contains("model"))
            a.flags["model"] = prefs.at("model");
        if (!a.flags.contains("thinking") && prefs.contains("thinking")) a.flags["thinking"] = prefs.at("thinking");
        if (a.persistent) { prefs["persistent"] = true; save_preferences(a, cwd, prefs); }
    }
    auto fresh = [&] {
        prefs.erase("session");
        save_preferences(a, cwd, prefs);
        store.reset(); provider.reset(); shell.reset();
        editor.recall({});
        id.clear(); last_tool.clear(); a.cont = false; a.resume.clear();
        if (!a.flags.contains("model") && prefs.contains("model")) a.flags["model"] = prefs.at("model");
        write("Next task starts a new session. Previous sessions remain saved.\n", true, Ink::muted);
    };
    auto branch_label = [&]() -> std::string {
        try {
            auto file = cwd / ".git/HEAD";
            if (!fs::is_regular_file(file) || fs::file_size(file) > 1024) return {};
            auto head = read_file(file);
            while (head.ends_with('\r') || head.ends_with('\n')) head.pop_back();
            constexpr std::string_view prefix = "ref: refs/heads/";
            if (!head.starts_with(prefix)) return {};
            auto label = excerpt(head.substr(prefix.size()),28);
            widen(label);
            return label;
        } catch (const std::exception&) { return {}; }
    };
    auto choose = [&](const std::vector<std::string>& choices, const std::string& title) {
        if (!ui) return pick(choices,title);
        int selected = browse(title,choices,0,interrupts.token());
        return selected < 0 ? std::string{} : choices[selected];
    };
    std::string branch;
    auto status = [&] {
        auto display = store ? DisplaySettings{cfg.opts.model, cfg.opts.thinking, cfg.opts.chatgpt} : display_settings(a);
        auto model = !store && (a.cont || !a.resume.empty()) ? a.flags.value("model", "session model") : display.model;
        auto effort = display.thinking;
        auto label = model + " / " + effort + (persistent ? " | persist" : "") + (recall == "off" ? "" : " | memory " + recall) + (branch.empty() ? "" : " | git " + branch);
        if (!store) return label + (a.cont || !a.resume.empty() ? " | resume" : " | new") + " | /help";
        auto& m = store->meta();
        label += std::format(" | {} tok | ctx {}", m.value("input_tokens", 0LL) + m.value("output_tokens", 0LL),
                             m.value("last_context_tokens", 0LL));
        if (cfg.opts.chatgpt) label += " | plan";
        else if (m.value("cost_known", false)) label += std::format(" | ~${:.4f}", m.value("cost_usd", 0.0));
        else label += " | $ ?";
        return label;
    };
    auto read_prompt = [&] {
        branch = branch_label();
        auto display = store ? DisplaySettings{cfg.opts.model, cfg.opts.thinking, cfg.opts.chatgpt} : display_settings(a);
        bool resuming = !store && (a.cont || !a.resume.empty());
        prompt.model = resuming ? a.flags.value("model", "session model") : display.model;
        prompt.effort = display.thinking;
        prompt.branch = branch;
        prompt.mode = resuming ? "resume" : "";
        if (persistent) prompt.mode += " persist";
        if (recall != "off") prompt.mode += " memory " + recall;
        prompt.context = 0;
        prompt.trim = prefs.value("auto_trim_tokens", 0LL);
        prompt.usage.clear();
        prompt.followup = store || resuming;
        if (store) {
            auto& m = store->meta();
            prompt.context = m.value("last_context_tokens",0LL);
            prompt.usage = std::format("{} tok",m.value("input_tokens",0LL)+m.value("output_tokens",0LL));
            if (cfg.opts.chatgpt) prompt.usage += " · plan";
            else if (m.value("cost_known",false)) prompt.usage += std::format(" · ${:.4f}",m.value("cost_usd",0.0));
        }
        auto task = editor.read(interrupts.token(),style,prompt);
        prompt.outcome = "● Ready";
        prompt.failed = false;
        return task;
    };
    auto tools = [&] {
        if (last_tool.empty()) { write("No tool result yet.\n", true, Ink::muted); return; }
        render_tool(last_tool, [&](std::string_view text, Ink ink) { write(std::string(text), true, ink); });
    };
    TerminalReply reply([](std::string_view span, Ink ink) { write(std::string(span), false, ink); }, live && colors());
    auto recap = [&](const SessionInfo& selected) {
        auto rows = history(selected.dir);
        std::vector<std::wstring> previous;
        for (size_t i = rows.size() > 100 ? rows.size()-100 : 0; i < rows.size(); ++i) {
            auto task = rows.at(i).at("task").get<std::string>();
            auto first = task.find_first_not_of(" \t\n\r");
            if (first != task.npos && task[first] != '/' && task.size() <= 65536) {
                for (auto& ch : task) if (static_cast<unsigned char>(ch) < 32 && ch != '\n') ch = ' ';
                previous.push_back(widen(task));
            }
        }
        editor.recall(std::move(previous));
        write(std::format("Resuming {} | {} exchanges | /history  /handoff\n", selected.id.substr(0, 10), rows.size()), true, Ink::heading);
        if (!rows.empty()) {
            write("Last task: " + excerpt(rows.back().at("task").get<std::string>(), 120) + "\n", true);
            write("Result: " + excerpt(rows.back().at("reply").get<std::string>(), 260) + "\n", true, Ink::muted);
        }
    };
    std::string timing_mode = prefs.value("timing_mode", ui ? "off" : "brief");
    bool streaming = false, log_warning = false;
    std::string deferred;
    auto flush_timings = [&] {
        streaming = false;
        if (!deferred.empty()) { write(deferred, true, Ink::muted); deferred.clear(); }
    };
    Sink emit = [&](const Json& event) {
        auto kind = event.at("type").get<std::string>();
        if (kind == "timing" || kind == "timing_summary") {
            // Keep instrumentation out of model history and the command journal.
            // A trace write failure must not discard a completed tool result.
            try { append_log(info.dir / "log/timeline.jsonl", event); }
            catch (const std::runtime_error&) {
                if (!log_warning) write("Cannot save timeline; trace may be incomplete.\n", true, Ink::warning);
                log_warning = true;
            }
            if (a.json) { write(encoded(event)); return; }
            const bool summary = kind == "timing_summary";
            auto action = event.value("action", "");
            if (timing_mode == "off" || (timing_mode == "brief" && !summary &&
                action != "provider" && action != "bash" && action != "backoff")) return;
            if (streaming) deferred += timing_line(event);
            else {
                footer.hide();
                write(timing_line(event), true, summary ? Ink::accent : Ink::muted);
            }
            if (ui && (action == "backoff" || action == "prepare")) footer.show("Thinking | " + status(), true);
            return;
        }
        if (kind != "text" && kind != "tool_output") {
            auto record = event;
            record["time_ms"] = unix_ms();
            append_log(info.dir / "log/journal.jsonl", record);
        }
        if (kind == "tool_output" && !a.json) return;
        if (ui) footer.hide();
        if (a.json) write(encoded(event));
        else if (kind == "text" && live) { streaming = true; reply.delta(event.at("text").get_ref<const std::string&>()); }
        else if (kind == "workspace" && !ui) {
            write(std::format("Workspace: {} files changed · {} excluded · before {}  /diff  /undo\n",
                 event.at("files").get<size_t>(), event.at("excluded").get<size_t>(),
                 event.at("snapshot").get<std::string>().substr(0,12)), true, Ink::accent);
        }
        else if (kind == "session" && !ui) write("Session " + id + "\n", true, Ink::muted);
        else if (kind == "tool_start") {
            auto desc = event.value("description", "");
            auto command = event.at("command").get<std::string>();
            if (command.size() > 300) {
                size_t end = 300;
                while (end && (command[end] & 0xc0) == 0x80) --end;
                command = command.substr(0, end) + "…";
            }
            if (ui) operation = excerpt(desc.empty() ? command : desc,240);
            else write((desc.empty() ? "$ " + command : desc) + "\n", true, Ink::heading);
        } else if (kind == "tool_end" && a.interactive) {
            last_tool = event.at("result").get<std::string>();
            if (ui) {
                style.operation(operation,last_tool);
                operation.clear();
                if (expanded) tools();
            } else if (expanded) tools();
            else {
                auto pos = last_tool.rfind("[exit ");
                if (pos != last_tool.npos && last_tool.size()-pos > 80) pos = last_tool.npos;
                auto exit = pos == last_tool.npos ? "[no exit status]" : last_tool.substr(pos);
                write("  " + exit + "  /tools last\n", true, exit.starts_with("[exit 0,") ? Ink::muted : Ink::warning);
            }
        } else if (kind == "retry") write("Retrying provider request…\n", true, Ink::warning);
        else if (event.contains("message") && !(ui && kind == "meter")) write(event.at("message").get<std::string>() + "\n", true,
            kind == "meter" ? Ink::muted : Ink::warning);
        if (ui && store && kind != "session" && kind != "context_edit") {
            if (kind == "tool_start") footer.show("Running · " + operation, true);
            else if (kind == "text") footer.show("Writing | " + status());
            else footer.show((kind == "retry" ? "Retry wait | " : "Thinking | ") + status(), true);
        }
    };
    if (a.interactive) {
        if (ui) {
            style.header(prompt.project, FHWIN_VERSION, login_status(a.home,true));
        } else {
            write("\n  fhwin  " FHWIN_VERSION "   /   " + utf8(cwd) + "\n", true, Ink::heading);
            write("  /model   /thinking   /persist   /context   /timeline   /help   /quit\n", true, Ink::muted);
            write("  " + status() + "\n\n", true);
            write(login_status(a.home), true, Ink::muted);
        }
        if (a.cont || !a.resume.empty()) {
            try {
                auto selected = select_session(a, cwd);
                a.cont = false; a.resume = selected.id;
                if (a.persistent) { prefs["session"] = selected.id; save_preferences(a, cwd, prefs); }
                recap(selected);
            } catch (const std::exception& e) { if (!a.handoff.empty()) throw; write(std::string(e.what()) + " Use /new for a fresh session.\n", true, Ink::warning); }
        }
        acknowledge_restart(a.handoff);
    }
    for (;;) {
        if (a.interactive) {
            if (!ui) write("> ", true, Ink::accent);
            a.task = ui ? read_prompt() : line();
            if (auto pos = a.task.find_first_not_of(" \t"); pos != std::string::npos && a.task[pos] == '/')
                a.task = a.task.substr(pos, a.task.find_last_not_of(" \t") + 1 - pos);
            if (a.task.empty() || a.task == "/quit") return 0;
        }
        try {
            const bool improving = a.interactive && (a.task == "/improve" || a.task.starts_with("/improve "));
            if (improving) {
                if (a.task.size() <= 9) throw std::invalid_argument("Use /improve GOAL in the fhwin source checkout.");
                if (a.no_snapshots || a.flags.value("paper",false) || (store && cfg.opts.paper) || source_root() != cwd || !trusted(a.home,cwd))
                    throw std::runtime_error("Use a trusted fhwin checkout with snapshots enabled outside paper mode.");
                if (!store && (a.cont || !a.resume.empty()) &&
                    Json::parse(read_file(select_session(a,cwd).dir / "config.json")).value("paper",false))
                    throw std::invalid_argument("Start a normal session before /improve.");
                write("Start an agent task to modify this checkout? Provider usage and host commands apply. Type yes: ",true,Ink::warning);
                if (line() != "yes") continue;
                a.task = "Improve the local fhwin source for this goal: " + a.task.substr(9) +
                    "\nInspect the relevant benchmark and implementation. Make a focused change with regression tests. "
                    "Do not weaken tests, change benchmark workloads, publish, activate or restart anything. "
                    "Explain expected impact and tradeoffs. The host will offer a separate evaluation.";
            }
            // Reserve terminal commands before touching model history, project trust or the shell.
            if (a.interactive && a.task.starts_with('/')) {
                auto space = a.task.find(' ');
                auto cmd = a.task.substr(0, space);
                auto arg = space == a.task.npos ? std::string{} : a.task.substr(space+1);
                if (a.task == "/help") { write(commands, true); continue; }
                if (a.task == "/status") { write(login_status(a.home) + status() + "\n"); continue; }
                if (a.task == "/new") { fresh(); continue; }
                if (cmd == "/prompt" || cmd == "/runtime") {
                    Options preview;
                    if (!store) {
                        preview = preview_runtime(a, cwd);
                        preview.verbosity = verbosity;
                    }
                    auto& options = store ? cfg.opts : preview;
                    if (cmd == "/runtime" && arg.empty()) {
                        write(describe_runtime(options, a, cwd, recall, prefs.value("auto_trim_tokens", 0LL)));
                    } else if (cmd == "/prompt" && arg.empty()) {
                        write(options.session.empty() ? "Base template (path and image label resolved on creation):\n"
                                                      : "Session system instructions:\n", true, Ink::heading);
                        const auto effective = request_prompt(options);
                        write(effective.instructions + (effective.instructions.ends_with('\n') ? "" : "\n"));
                    } else if (cmd == "/prompt" && arg == "migrate") {
                        if (options.session.empty() || options.control_window)
                            throw std::invalid_argument("Select a non-control session first.");
                        write("Back up and replace this session's system instructions with the FreeHand base? "
                              "History and transcript format stay unchanged. Type yes: ", true, Ink::warning);
                        if (line() != "yes") continue;
                        auto backup = migrate_prompt(options, store != nullptr);
                        write(backup.empty() ? "Already using the base prompt.\n" : "Prompt migrated. Backup: " + utf8(backup) + "\n");
                    } else throw std::invalid_argument("Use /prompt, /prompt migrate or /runtime.");
                    continue;
                }
                if (cmd == "/sessions") {
                    for (const auto& entry : sessions(a.home, cwd))
                        write(entry.id + ((store ? id : a.resume) == entry.id ? "  *\n" : "\n"));
                    continue;
                }
                if (cmd == "/theme") {
                    if (arg.empty()) arg = choose({"titanium","violet","contrast"},"Theme");
                    if (arg.empty()) continue;
                    if (arg == "default") arg = "titanium";
                    if (arg != "titanium" && arg != "violet" && arg != "contrast") throw std::invalid_argument("Invalid theme.");
                    prefs["theme"] = theme = arg;
                    style.theme(theme);
                    save_preferences(a,cwd,prefs);
                    write("Theme: " + theme + "\n",true,Ink::heading);
                    continue;
                }
                if (cmd == "/browse") {
                    if (!ui) throw std::invalid_argument("Open /browse in a Windows console.");
                    std::vector<std::string> rows;
                    if (arg == "sessions") {
                        auto entries = sessions(a.home,cwd);
                        for (auto& entry : entries) rows.push_back(entry.id + "  " + excerpt(read_file(entry.dir / "task.md"),120));
                        if (rows.empty()) { write("No saved sessions.\n"); continue; }
                        auto i = browse("Resume session",rows,0,interrupts.token());
                        if (i < 0) continue;
                        cmd = "/resume"; arg = entries[i].id;
                    } else if (arg == "diff") {
                        Workspace ws(a.home,cwd,store ? id : a.resume);
                        auto changes = ws.diff("");
                        for (auto& ch : changes) rows.push_back(std::string(1,ch.kind()) + "  " + ch.name);
                        if (rows.empty()) { write("No changes.\n"); continue; }
                        int i = 0;
                        while ((i = browse("Changes",rows,i,interrupts.token())) >= 0) {
                            auto& ch = changes[i];
                            auto d = line_diff(ws.contents(ch.before),ws.contents(ch.after));
                            if (d.lines.empty()) d.lines.push_back(d.note);
                            browse(ch.name,d.lines,0,interrupts.token());
                        }
                        continue;
                    } else {
                        auto append = [&](const std::string& text) {
                            std::istringstream input(text);
                            for (std::string row; std::getline(input,row);) rows.push_back(std::move(row));
                        };
                        if (arg == "tools") append(last_tool);
                        else if (arg.empty()) {
                            if (!store && !a.cont && a.resume.empty()) throw std::invalid_argument("Select a conversation first.");
                            for (auto& exchange : history(store ? info.dir : select_session(a,cwd).dir)) {
                                append("YOU  " + exchange.at("task").get<std::string>());
                                append("ASSISTANT  " + exchange.at("reply").get<std::string>());
                            }
                        } else throw std::invalid_argument("Use /browse [sessions|diff|tools].");
                        if (rows.empty()) write("Nothing to view.\n");
                        else browse(arg.empty() ? "Conversation" : "Last tool",rows,static_cast<int>(rows.size()-1),interrupts.token());
                        continue;
                    }
                }
                if (cmd == "/memory") {
                    if (arg == "auto notes" || arg == "auto history" || arg == "auto off") {
                        if (arg != "auto off") {
                            write("Send matching local notes" + std::string(arg == "auto history" ? " and other project session excerpts" : "") +
                                " to the provider on each request until exit? Type yes: ", true, Ink::warning);
                            if (line() != "yes") continue;
                        }
                        recall = arg.substr(5);
                    } else write(memory_command(a.home,cwd,arg));
                    write("Automatic recall: " + recall + " (this process only)\n",true,Ink::muted);
                    continue;
                }
                if (cmd == "/history" && (arg == "search" || arg.starts_with("search "))) {
                    show_search(a,cwd,arg.size() > 7 ? arg.substr(7) : "");
                    continue;
                }
                if (cmd == "/snapshot" || cmd == "/filehistory" || cmd == "/snapshots" || cmd == "/restore" || cmd == "/undo" || cmd == "/redo" ||
                    cmd == "/changes" || cmd == "/review" || cmd == "/diff") {
                    auto current = store ? id : a.cont || !a.resume.empty() ? select_session(a,cwd).id : std::string{};
                    Workspace workspace(a.home,cwd,current);
                    workspace_command(workspace,cmd,arg,[&](std::string_view text, Ink ink) {
                        if (style.styled() && ((ink == Ink::accent && text.starts_with('+')) ||
                                               (ink == Ink::error && text.starts_with('-')))) style.diff_line(text);
                        else write(std::string(text),true,ink);
                    },line);
                    continue;
                }
                if (cmd == "/performance" || cmd == "/branch") {
                    if (!store && !a.cont && a.resume.empty()) throw std::invalid_argument("Select a conversation with /resume ID first.");
                    auto selected = store ? info : select_session(a,cwd);
                    if (cmd == "/performance") { write(format_performance(performance(selected.dir))); continue; }
                    auto fork = branch_session(selected,cwd,store.get());
                    write("Branched to " + fork.id + ". Workspace shared.\n",true,Ink::accent);
                    cmd = "/resume"; arg = fork.id;
                }
                if (cmd == "/resume") {
                    if (arg.empty()) throw std::invalid_argument("Use /resume ID. See /sessions.");
                    auto selector = a;
                    selector.cont = false; selector.resume = arg;
                    auto selected = select_session(selector, cwd);
                    if (persistent) { prefs["session"] = selected.id; save_preferences(a, cwd, prefs); }
                    store.reset(); shell.reset(); provider.reset(); id.clear(); last_tool.clear(); editor.recall({});
                    a.cont = auto_resume = false; a.resume = selected.id;
                    a.flags.erase("model"); a.flags.erase("prices");
                    recap(selected);
                    continue;
                }
                if (cmd == "/context") {
                    if (arg == "auto" || arg.starts_with("auto ")) {
                        if (arg.size() > 5) {
                            int64_t threshold = 0;
                            if (arg != "auto off") {
                                auto end = arg.data()+arg.size();
                                auto parsed = std::from_chars(arg.data()+5, end, threshold);
                                if (parsed.ec != std::errc{} || parsed.ptr != end || threshold <= 0)
                                    throw std::invalid_argument("Use /context auto TOKENS or /context auto off.");
                            }
                            prefs["auto_trim_tokens"] = threshold;
                            save_preferences(a, cwd, prefs);
                            if (store) cfg.opts.auto_trim_tokens = threshold;
                        }
                        auto threshold = prefs.value("auto_trim_tokens", 0LL);
                        write("Automatic local trim: " + (threshold > 0 ? std::to_string(threshold) + " tokens" : "off") + "\n");
                        continue;
                    }
                    if (!store && !a.cont && a.resume.empty()) throw std::invalid_argument("Start a task or select a session with /resume ID.");
                    auto selected = store ? info : select_session(a, cwd);
                    if (arg.empty() || arg == "stats" || arg == "preview") {
                        auto stats = store ? context_stats(store->items(), store->meta()) : saved_context_stats(selected.dir);
                        write(format_context(stats));
                        if (arg == "preview") for (const auto& candidate : stats.at("candidates"))
                            write(std::format("  item {}: {} text bytes\n", candidate.at("index").get<size_t>(),
                                              candidate.at("text_bytes").get<size_t>()));
                        write("  /context preview | trim | compact | edit | snapshot | history | restore ID | recall ID N | auto\n", true, Ink::muted);
                        continue;
                    }
                    if (arg == "history") {
                        auto entries = context_history(selected.dir);
                        if (entries.empty()) write("No context snapshots yet.\n");
                        for (const auto& entry : entries) write(entry + "\n");
                        continue;
                    }
                    if (arg != "trim" && arg != "compact" && arg != "edit" && arg != "snapshot" && !arg.starts_with("restore ") && !arg.starts_with("recall "))
                        throw std::invalid_argument("Use /context stats, trim, compact, edit, snapshot, history, restore ID, or auto.");
                    // A local operation on a resumed session needs the writer lock,
                    // not credentials, a shell, or permission to run commands.
                    std::unique_ptr<ISessionStore> temporary;
                    if (!store) {
                        info = selected;
                        auto saved = Json::parse(read_file(info.dir / "config.json"));
                        if (saved.contains("control_window")) throw std::runtime_error("A fixed-control trial is read-only.");
                        temporary = open_session(info.dir, emit, saved.value("paper", false) ? saved.value("wire", "responses") : "");
                        import_history(info.dir);
                    }
                    auto& active = store ? *store : *temporary;
                    active.checkpoint();
                    if (arg == "snapshot") {
                        write("Saved context: " + save_context(selected.dir, active.items(), "manual") + "\n");
                    } else if (arg == "trim") {
                        auto plan = trim_outputs(active.items());
                        if (!plan.trimmed) { write("No eligible tool outputs. Keeping the last eight.\n"); continue; }
                        active.replace_context(std::move(plan.items), "trim");
                        write(std::format("Trimmed {} outputs; removed {} text bytes. No API request.\n", plan.trimmed, plan.bytes_saved));
                    } else if (arg == "edit") {
                        edit_transcript(selected.dir);
                        write("Save the file in Notepad, then press Enter here to load it: ", true, Ink::accent);
                        line();
                        active.checkpoint();
                    } else if (arg.starts_with("recall ")) {
                        auto separator = arg.find(' ', 7);
                        if (separator == arg.npos) throw std::invalid_argument("Use /context recall SNAPSHOT_ID ITEM_INDEX.");
                        size_t index = 0;
                        auto end = arg.data()+arg.size();
                        auto parsed = std::from_chars(arg.data()+separator+1, end, index);
                        if (parsed.ec != std::errc{} || parsed.ptr != end) throw std::invalid_argument("Invalid item index.");
                        recall_output(active, selected.dir, arg.substr(7, separator-7), index);
                        write("One result restored. No command was replayed.\n");
                    } else if (arg.starts_with("restore ")) {
                        auto saved = load_context(selected.dir, arg.substr(8));
                        write("Replace working context only? Current context will be backed up. Type yes: ", true, Ink::warning);
                        if (line() != "yes") continue;
                        active.replace_context(std::move(saved), "restore");
                        write("Working context restored. No commands were replayed.\n");
                    } else {
                        write("Summarize older messages with the selected provider? This uses plan or API tokens. Type yes: ", true, Ink::warning);
                        if (line() != "yes") continue;
                        Config temporary_settings;
                        std::unique_ptr<IProvider> summary_provider;
                        if (!store) {
                            temporary_settings = settings(a, selected.dir, true);
                            summary_provider = temporary_settings.opts.chatgpt ? plan_provider(a.home, temporary_settings.profile)
                                : make_provider(temporary_settings.base, std::move(temporary_settings.api_key), temporary_settings.opts.api);
                        }
                        footer.show("Summarizing older context", true);
                        compact_context(active, store ? cfg.opts : temporary_settings.opts,
                            store ? *provider : *summary_provider, interrupts.token(), emit);
                        footer.hide();
                        write("Summary installed. Two recent requests retained. /context history lists backups.\n");
                    }
                    footer.hide();
                    continue;
                }
                if (cmd == "/history" || cmd == "/handoff") {
                    if (!store && !a.cont && a.resume.empty()) throw std::invalid_argument("Select a conversation with /resume ID first.");
                    show_history(history(store ? info.dir : select_session(a, cwd).dir), cmd == "/handoff" ? "last" : arg);
                    continue;
                }
                bool handshake = false;
                if (cmd == "/update") {
                    auto root = source_root();
                    if (arg == "status") {
                        write("Running: " + utf8(running_exe()) + "\n");
                        if (fs::exists(root / "out/local/active.json")) write("Selected: " + utf8(active_build(root,handshake)) + "\n");
                        else write("No managed builds yet. Use /update.\n");
                        continue;
                    }
                    if (arg != "restart") {
                        if (!arg.empty() && arg != "rollback" && arg != "evaluate" && arg != "accept")
                            throw std::invalid_argument("Use /update [status|restart|rollback|evaluate|accept].");
                        auto action = arg == "evaluate" ? "Evaluate" : arg == "accept" ? "Accept" : arg.empty() ? "Build" : "Rollback";
                        write(std::string(action) + " using local scripts in " + utf8(root) + " as your Windows user? Type yes: ", true, Ink::warning);
                        if (line() != "yes") continue;
                        run_update(root,action);
                        if (interrupts.token().stop_requested()) return 130;
                        if (arg == "evaluate") continue;
                    }
                    arg = utf8(active_build(root,handshake));
                    cmd = "/restart";
                }
                if (cmd == "/restart") {
                    auto selected = store ? id : (a.cont || !a.resume.empty() ? select_session(a, cwd).id : std::string{});
                    if (!arg.empty()) {
                        write("Run this build with your Windows account? " + arg + "\nType yes to confirm: ", true, Ink::warning);
                        if (line() != "yes") continue;
                    }
                    // Release the writer before the successor can open the same session.
                    a.resume = selected; a.cont = false;
                    if (store) store->checkpoint();
                    store.reset(); shell.reset(); provider.reset(); id.clear();
                    restart_host(a, cwd, arg, selected,handshake || arg.empty());
                    return 0;
                }
                if (cmd == "/timeline") {
                    if (arg == "live" || arg == "brief" || arg == "off") {
                        timing_mode = arg;
                        prefs["timing_mode"] = arg; save_preferences(a, cwd, prefs);
                        write("Live timings: " + arg + "\n", true);
                    } else if (arg.empty() || arg == "all") {
                        if (!store && !a.cont && a.resume.empty()) throw std::invalid_argument("No current session. Run a task or use fhwin timeline.");
                        show_timeline(store ? info.dir : select_session(a, cwd).dir, arg.empty(), false);
                    } else throw std::invalid_argument("Use /timeline [all|live|brief|off].");
                    continue;
                }
                if (cmd == "/tools") {
                    if (arg == "last") { tools(); continue; }
                    if (arg.empty()) expanded = !expanded;
                    else if (arg == "on" || arg == "off") expanded = arg == "on";
                    else throw std::invalid_argument("Use /tools on, off or last.");
                    write(expanded ? "Tool results expanded.\n" : "Tool results collapsed.\n", true);
                    continue;
                }
                if (cmd == "/persist" || cmd == "/persistent") {
                    if (arg == "on" || arg == "off") {
                        persistent = arg == "on";
                        prefs["persistent"] = persistent;
                        if (!persistent) {
                            prefs.erase("session");
                            if (!store && auto_resume) {
                                a.resume.clear(); auto_resume = false;
                                if (!a.flags.contains("model") && prefs.contains("model")) a.flags["model"] = prefs.at("model");
                            }
                        }
                        else if (store) prefs["session"] = id;
                        save_preferences(a, cwd, prefs);
                    } else if (!arg.empty()) throw std::invalid_argument("Use /persist on or /persist off.");
                    write(std::string("Project persistence: ") + (persistent ? "on" : "off") + " (/persist on|off)\n", true);
                    continue;
                }
                if (cmd == "/verbosity") {
                    if (arg.empty()) arg = choose(verbosity_levels, "Final answer detail: " + verbosity);
                    if (arg.empty()) continue;
                    if (std::find(verbosity_levels.begin(), verbosity_levels.end(), arg) == verbosity_levels.end())
                        throw std::invalid_argument("Use /verbosity concise, normal, detailed or engineering.");
                    prefs["verbosity"] = arg;
                    save_preferences(a, cwd, prefs);
                    verbosity = arg;
                    if (store) cfg.opts.verbosity = arg;
                    write("Verbosity: " + arg + " (standard interactive sessions)\n", true, Ink::accent);
                    continue;
                }
                if (cmd == "/thinking") {
                    if (arg.empty()) arg = choose({"default", "none", "minimal", "low", "medium", "high", "xhigh"}, "Thinking effort");
                    if (arg.empty()) continue;
                    if (!valid_thinking(arg)) throw std::invalid_argument("Invalid thinking effort. See /help.");
                    prefs["thinking"] = arg;
                    save_preferences(a, cwd, prefs);
                    a.flags["thinking"] = arg;
                    if (store) cfg.opts.thinking = arg;
                    write("Thinking: " + arg + "\n", true, Ink::accent);
                    continue;
                }
                if (cmd == "/model") {
                    if (arg.empty()) {
                        std::vector<std::string> choices{"default"};
                        if (display_settings(a).plan) {
                            auto models = plan_models(a.home, interrupts.token());
                            choices.insert(choices.end(), models.begin(), models.end());
                        } else choices.push_back(display_settings(a).model);
                        arg = choose(choices, "Model (custom ID: /model NAME)");
                    }
                    if (arg.empty()) continue;
                    if (arg.size() > 200 || arg.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-:/") != arg.npos)
                        throw std::invalid_argument("Invalid model ID.");
                    if (arg == "default") { prefs.erase("model"); a.flags.erase("model"); }
                    else { prefs["model"] = arg; a.flags["model"] = arg; }
                    write("Model: " + arg + "\n", true, Ink::accent);
                    if (!store || cfg.opts.model != arg) fresh();
                    else save_preferences(a, cwd, prefs);
                    continue;
                }
                if (a.task == "/trust") { confirm_trust(a.home, cwd); continue; }
                if (a.task == "/logout") sign_out(a.home, interrupts.token());
                else if (a.task == "/login" || a.task.starts_with("/login ")) {
                    if (!login(a.home, a.task == "/login" ? "" : a.task.substr(7), interrupts.token())) continue;
                } else {
                    write(commands, true);
                    continue;
                }
                fresh();
                continue;
            }
            auto original_task = a.task;
            if (!store) {
                const bool project_trusted = trusted(a.home, cwd);
                if (!project_trusted && !a.allow_exec)
                    throw std::runtime_error("Host execution is off. Use /trust in fhwin, fhwin trust, or --allow-host-exec. "
                                             "Commands can access files and the network.");
                bool resume = a.cont || !a.resume.empty();
                info = select_session(a, cwd);
                cfg = settings(a, info.dir, resume);
                cfg.opts.verbosity = verbosity;
                cfg.opts.auto_trim_tokens = prefs.value("auto_trim_tokens", 0LL);
                provider = cfg.opts.chatgpt ? plan_provider(a.home, cfg.profile)
                                            : make_provider(cfg.base, std::move(cfg.api_key), cfg.opts.api);
                shell = make_shell(cfg.bash, cwd, info.dir, cfg.key_env, a.direct_bash, !cfg.opts.paper && !a.no_snapshots);
                if (!resume) {
                    auto first_task = (cfg.opts.paper || a.no_project_context) ? a.task : with_project_context(cwd, a.task, project_trusted);
                    create_session(cfg, cwd, a.task);
                    a.task = std::move(first_task);
                }
                for (const char* path : {".state", "log", "log/outputs"}) ensure_dir(info.dir / path);
                id = info.id;
                auto opened = open_session(info.dir, emit, cfg.opts.control_window ? "fixed" : cfg.opts.paper ? cfg.opts.api : "");
                // Read the frozen prompt under the session writer lock, after any migration.
                if (resume) cfg.opts.instructions = read_file(info.dir / "prompt.md");
                import_history(info.dir);
                store = std::move(opened);
                if (persistent) { prefs["session"] = id; save_preferences(a, cwd, prefs); }
                emit({{"type", "session"}, {"session", id}, {"directory", utf8(info.dir)}});
                if (cfg.opts.chatgpt) write("Using ChatGPT plan  " + cfg.opts.model +
                    "  Manage usage at https://chatgpt.com/settings/usage\n", true);
            }
            std::unique_ptr<Workspace> workspace;
            if (!cfg.opts.paper && !a.no_snapshots) workspace = std::make_unique<Workspace>(a.home,cwd,id);
            if (ui) { footer.hide(); footer.show("Thinking | " + status(), true); }
            std::function<std::string()> retrieve;
            if (recall != "off") retrieve = [&] {
                try {
                    auto refs = recall_memory(a.home,cwd,original_task,recall == "history",id);
                    if (!refs.empty()) write("Memory: " + std::to_string(refs.size()) + " bytes of references\n", true, Ink::muted);
                    return refs;
                } catch (const std::exception&) {
                    write("Memory unavailable; continuing without references.\n",true,Ink::warning);
                    return std::string{};
                }
            };
            operation.clear();
            auto started = std::chrono::steady_clock::now();
            auto result = submit(cfg.opts, a.task, *store, *provider, *shell, interrupts.token(), emit,
                [&](std::string_view text) { footer.hide(); if (live) reply.finish(text); flush_timings(); }, workspace.get(),retrieve);
            footer.hide();
            try { record_exchange(cfg, original_task, result, store->meta().value("turn", int64_t{}),
                                  workspace ? workspace->evidence() : Json(nullptr)); }
            catch (const std::runtime_error&) { write("History archive write failed; session checkpoint retained.\n", true, Ink::warning); }
            append_log(info.dir / "log/journal.jsonl", {{"type", "finish"}, {"status", result.status}, {"time_ms", unix_ms()}});
            if (live && result.exit_code()) reply.finish();
            flush_timings();
            if (!live || result.exit_code()) report(result, a.json, id);
            if (ui) {
                auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now()-started);
                prompt.failed = result.exit_code() != 0;
                prompt.outcome = std::format("{} in {:.1f}s",prompt.failed ? "× Stopped" : "✓ Done",elapsed.count());
                if (workspace && workspace->evidence().contains("after")) {
                    auto count = workspace->evidence().at("changed_files").get<size_t>();
                    if (count) {
                        try { style.changes(*workspace); }
                        catch (const std::exception&) {
                            write(std::format("{} files changed · /diff to inspect\n",count),true,Ink::warning);
                        }
                    }
                    if (workspace->skipped()) write(std::format("  {} excluded from snapshot · /snapshots\n",workspace->skipped()),true,Ink::muted);
                }
            }
            if (improving && !result.exit_code()) {
                a.task = "/update evaluate";
                write("Run the modified local build scripts, tests and benchmark comparison? Type yes: ",true,Ink::warning);
                if (line() == "yes") run_update(cwd,"Evaluate");
                else write("Review /diff, then /update evaluate or /undo.\n",true);
            }
            if (!a.interactive || result.exit_code() == 130) return result.exit_code();
        } catch (const Cancelled&) {
            footer.hide();
            return 130;
        } catch (const Json::exception&) {
            if (!a.interactive || !a.task.starts_with('/')) throw;
            footer.hide(); write("Invalid local data. Check your saved JSON.\n", true, Ink::error);
        } catch (const std::invalid_argument& e) {
            if (!a.interactive || !a.task.starts_with('/')) throw;
            footer.hide(); write(std::string(e.what()) + "\n", true, Ink::error);
        } catch (const std::runtime_error& e) {
            if (!a.interactive || (store && !a.task.starts_with('/'))) throw;
            footer.hide(); write(std::string(e.what()) + "\n", true, Ink::error);
        }
        if (interrupts.token().stop_requested()) return 130;
    }
}
} // namespace
} // namespace fh::cli

int wmain(int argc, wchar_t** argv) {
    using namespace fh::cli;
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    Args args;
    std::string session;
    try {
        args = parse(argc, argv);
        return run(args, session);
    } catch (const fh::Cancelled&) {
        report({"interrupted", "Cancelled."}, args.json, session);
        return 130;
    } catch (const fh::Json::exception&) {
        report({"error", "Invalid configuration or session data."}, args.json, session);
    } catch (const std::exception& e) {
        report({"error", e.what()}, args.json, session);
    }
    return 2;
}
