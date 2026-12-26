#include "cli/runtime.hpp"
#include "cli/integrations.hpp"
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
constexpr auto help = R"(frank  Native Windows coding agent

  frank doctor                      Check the Git Bash installation offline
  frank /login                      Connect ChatGPT or save an OpenAI API key
  frank /login chatgpt | openai     Start the browser or hidden key prompt
  frank /status | /logout           Inspect or clear saved sign-in
  frank trust | untrust             Set execution permission for this directory
  frank sessions                    List resumable sessions for this directory
  frank acp                         Serve Agent Client Protocol v1 over stdio
  frank mcp                         List configured MCP servers
  frank mcp add NAME [--env K=V] -- PROGRAM [ARGS...]
  frank mcp add NAME --url URL [--header K=V]
  frank mcp remove NAME | tools NAME [TOOL] | call NAME TOOL [JSON]
  frank context [--resume ID]       Inspect saved context (also --json)
  frank history [--resume ID]       Show saved exchanges (also --json)
  frank workspace snapshots|files|show|diff|filehistory|changes [--json]
                                    Inspect this project's saved evidence offline
  frank history search "phrase"      Search local exchanges across this project
  frank branch [--resume ID]         Fork a session without changing project files
  frank performance [--resume ID]    Aggregate action timings and usage
  frank benchmark [--baseline|--check]  Native offline suite; save or check baseline
  frank timeline [--resume ID]      Show session action timings (also --json)
  frank -p "task"                   Print only the final answer to stdout
  frank -p -                        Read the task from stdin
  frank -c -p "follow up"           Continue here, or use --resume ID
  frank                             Start an interactive session (/help for controls)

  --project-context                 Include working directory and instruction files in the first message (off by default)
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
  --home PATH                       Private data directory (or FRANK_HOME)
  --timeout SEC                     Default Bash timeout (120, range 1..86400)
  --max-turns N                     Limit model requests per submission (1000)
  --prices IN,CACHED,OUT[,WRITE]    USD per million tokens
  --max-cost USD                    Stop when session reaches budget
  --version | --help

Use /login inside frank or configure OPENAI_API_KEY. Commands run with your permissions,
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
    if (theme == "titanium") {
        if (ink == Ink::heading || ink == Ink::strong) return 14; // bright yellow
        if (ink == Ink::muted) return 7;    // light gray
        if (ink == Ink::code) return 10;    // green
    }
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
        if ((theme == "titanium" || ink != Ink::normal) && colors() && GetConsoleScreenBufferInfo(handle, &screen)) {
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
    std::mutex mutex_;
    std::stop_source stop_;
    std::jthread listener_;
public:
    explicit Interrupts(bool interactive = false) {
        interrupt_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!interrupt_event || !SetConsoleCtrlHandler(interrupt, TRUE))
            throw std::runtime_error("Cannot register Ctrl+C handler.");
        // Some launchers start a process group with Ctrl+C ignored. The flag
        // is inherited and takes precedence even over a registered handler.
        if (interactive) SetConsoleCtrlHandler(nullptr,FALSE);
        listener_ = std::jthread([this](std::stop_token done) {
            while (WaitForSingleObject(interrupt_event, INFINITE) == WAIT_OBJECT_0) {
                if (done.stop_requested()) break;
                source().request_stop();
            }
        });
    }
    ~Interrupts() {
        SetConsoleCtrlHandler(interrupt, FALSE);
        listener_.request_stop();
        SetEvent(interrupt_event);
        listener_.join();
        CloseHandle(interrupt_event);
    }
    std::stop_source source() {
        std::lock_guard lock(mutex_);
        return stop_;
    }
    std::stop_token token() { return source().get_token(); }
    void rearm() {
        // Never reuse a cancelled token for the next prompt or request.
        std::lock_guard lock(mutex_);
        stop_ = std::stop_source{};
    }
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
        if (!is_console(STD_INPUT_HANDLE)) throw std::runtime_error("Run frank /login in a terminal.");
        write("Sign in to Frank\n  1  Continue with ChatGPT (browser)\n  2  Enter an OpenAI API key\n"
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
    write("Signed out. Removed saved API keys and ChatGPT tokens from this frank home.\n");
    if (!revoked) write("Remote revocation was not confirmed. Disconnect frank in ChatGPT settings.\n", true);
    if (!env("OPENAI_API_KEY").empty()) write("OPENAI_API_KEY is still set in your environment.\n", true);
}

bool confirm_trust(const fs::path& home, const fs::path& cwd) {
    write("Trust " + utf8(cwd) + "?\nThis allows model-selected commands "
          "to access your files and network as you. Type yes to proceed: ", true);
    if (line() != "yes") return false;
    set_trust(home, cwd, true);
    write("Trusted this directory.\n");
    return true;
}

constexpr auto commands = R"(  /mouse [on|off]       Click controls in the composer, live dock and viewer (per project)
  /model [ID]           Choose a model; /model default clears the override
  /thinking [titles|full|off]  Show titles, request detailed provider summaries, or hide them
  /effort [LEVEL]       default, none, minimal, low, medium, high, xhigh (also /thinking LEVEL)
  /persist on|off       Remember this project's session across launches
  /new                  Start fresh without deleting previous sessions
  /prompt [migrate]     Inspect instructions or explicitly adopt the base prompt
  /runtime              Inspect the profile and behavioral extensions
  /context [stats]      Context sizes, edit status and potential savings
  /context trim         Shorten older large tool outputs locally
  /context compact      Summarize older exchanges using the provider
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
  /memory                Local notes and search
  /history search WORDS  Search project conversations locally
  /history [N]          List exchanges or read exchange N
  /handoff              Show latest saved task and result
  /sessions  /resume ID List or select project conversations
  /update [status|restart|rollback]  Build, test and switch local versions
  /update evaluate|accept  Measure a candidate or select an eligible proposal
  /restart [frank.exe]  Relaunch this session, optionally with a trusted new build
  /timeline [all]        Show last submission or the whole session
  /timeline live|brief|off  Show every step, key actions, or no live timings
  /tools [on|off|last]  Expand or collapse tool results; replay the latest
  /login  /logout  /trust  /status  /help  /quit
  /: search commands by name or purpose   Esc: undo a completion
  Shift+Enter or Ctrl+J: newline   Tab: complete   Esc: close menu or clear draft
  Ctrl+R search prompts · Ctrl+O peek at output · Ctrl+←/→ move by word
  While working: Enter steers · Ctrl+Q or Ctrl+Enter queues · ↑ takes back · Ctrl+C stops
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
    if (a.action == "acp" || a.action == "mcp") {
        private_home(a.home);
        return a.action == "acp" ? run_acp(a) : run_mcp(a);
    }
    if (a.action == "help") { write(help); return 0; }
    if (a.action == "version") { write("frank " FRANK_VERSION "\n"); return 0; }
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
            throw std::invalid_argument("Run frank /login or frank /logout directly, without -p.");
    }
    widen(a.task);
    SessionInfo info;
    Config cfg;
    std::unique_ptr<IProvider> provider;
    std::unique_ptr<Mcp> mcp;
    std::unique_ptr<IShell> shell;
    std::unique_ptr<ISessionStore> store;
    Interrupts interrupts(a.interactive);
    const bool live = !a.json && is_console(STD_OUTPUT_HANDLE);
    const bool ui = live && a.interactive && is_console(STD_ERROR_HANDLE) && env("TERM") != "dumb";
    Editor editor;
    ConsoleStyle style(ui && colors());
    Footer footer(ui, ui && colors());
    auto while_working = [&](auto&& work) {
        if (ui) editor.while_working(footer,interrupts.source(),work);
        else work();
    };
    PromptStatus prompt;
    prompt.project = utf8(cwd.filename());
    if (prompt.project.empty()) prompt.project = utf8(cwd);
    prompt.outcome = "● Ready";
    std::string operation;
    Json prefs = a.interactive ? project_preferences(a, cwd) : Json::object();
    if (prefs.contains("mouse")) editor.mouse = prefs.at("mouse").get<bool>() ? MouseMode::on : MouseMode::off;
    theme = prefs.value("theme","default");
    if (ui && theme == "default") theme = "titanium";
    style.theme(theme);
    bool persistent = a.persistent || prefs.value("persistent", false);
    bool expanded = false;
    bool auto_resume = false;
    std::string last_tool;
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
    auto viewer = [&](const std::string& title, const std::vector<std::string>& rows, int selected) {
        return browse(title,rows,selected,interrupts.token(),editor.mouse);
    };
    auto choose = [&](const std::vector<std::string>& choices, const std::string& title) {
        if (!ui) return pick(choices,title);
        int selected = viewer(title,choices,0);
        return selected < 0 ? std::string{} : choices[selected];
    };
    std::string branch;
    auto status = [&] {
        auto display = store ? DisplaySettings{cfg.opts.model, cfg.opts.thinking, cfg.opts.chatgpt} : display_settings(a);
        auto model = !store && (a.cont || !a.resume.empty()) ? a.flags.value("model", "session model") : display.model;
        auto effort = display.thinking;
        auto label = model + " / " + effort + (persistent ? " | persist" : "") + (branch.empty() ? "" : " | git " + branch);
        if (!store) return label + (a.cont || !a.resume.empty() ? " | resume" : " | new") + " | /help";
        auto& m = store->meta();
        label += std::format(" | {} tok | ctx {}", m.value("input_tokens", 0LL) + m.value("output_tokens", 0LL),
                             m.value("last_context_tokens", 0LL));
        if (cfg.opts.chatgpt) label += " | plan";
        else if (m.value("cost_known", false)) label += std::format(" | ~${:.4f}", m.value("cost_usd", 0.0));
        else label += " | $ ?";
        return label;
    };
    auto update_usage = [&] {
        if (store) {
            auto& m = store->meta();
            prompt.context = m.value("last_context_tokens",0LL);
            prompt.usage = std::format("{} tok",m.value("input_tokens",0LL)+m.value("output_tokens",0LL));
            if (cfg.opts.chatgpt) prompt.usage += " · plan";
            else if (m.value("cost_known",false)) prompt.usage += std::format(" · ${:.4f}",m.value("cost_usd",0.0));
        }
    };
    bool advance_queue = false;
    std::string thinking_display = prefs.value("show_thinking","titles");
    auto read_prompt = [&] {
        branch = branch_label();
        auto display = store ? DisplaySettings{cfg.opts.model, cfg.opts.thinking, cfg.opts.chatgpt} : display_settings(a);
        bool resuming = !store && (a.cont || !a.resume.empty());
        prompt.model = resuming ? a.flags.value("model", "session model") : display.model;
        prompt.effort = display.thinking;
        prompt.summaries = thinking_display;
        prompt.branch = branch;
        prompt.mode = resuming ? "resume" : "";
        if (persistent) prompt.mode += " persist";
        prompt.turnStart = {};
        prompt.context = 0;
        prompt.usage.clear();
        prompt.followup = store || resuming;
        update_usage();
        auto task = editor.read(interrupts.token(),style,prompt,advance_queue,last_tool);
        advance_queue = false;
        prompt.outcome = "● Ready";
        prompt.failed = false;
        return task;
    };
    auto tools = [&] {
        if (last_tool.empty()) { write("No tool result yet.\n", true, Ink::muted); return; }
        render_tool(last_tool, [&](std::string_view text, Ink ink) { write(std::string(text), true, ink); });
    };
    // Markdown can split a single delta into dozens of tiny spans. Coalesce
    // adjacent runs before touching the dock, without delaying the next delta.
    std::string runText;
    Ink runInk = Ink::normal;
    bool afterTools = false;
    // The meter closes one model turn, including all its tools. This state
    // is display-only, independent of the model-visible meter and transcript.
    struct TurnDisplay {
        Clock::time_point started = Clock::now();
        size_t actions = 0, failed = 0;
        bool replied = false;
    } turn;
    auto flush_text = [&] {
        if (runText.empty()) return;
        if (afterTools) {
            if (!runText.starts_with('\n')) runText.insert(0,1,'\n');
            afterTools = false;
        }
        auto writing = footer.before_text(runText);
        write(std::move(runText),false,runInk);
        runText.clear();
    };
    TerminalReply reply([&](std::string_view span, Ink ink) {
        if (!ui) { write(std::string(span),false,ink); return; }
        if (ink != runInk) flush_text();
        runInk = ink;
        runText += span;
    }, live && colors());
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
    // Display only provider-supplied public summaries. Never interpret opaque
    // reasoning items, append display text to the transcript, or change effort.
    bool streaming = false, log_warning = false;
    std::string deferred;
    std::string summary_preview;
    bool preview_shown = false;
    auto show_summary = [&](std::string_view text, bool complete) {
        if (!ui || thinking_display == "off") return;
        auto first = text.find_first_not_of(" \r\n\t");
        if (first == text.npos) return;
        text.remove_prefix(first);
        auto end = text.starts_with("**") ? text.find("**",2) : text.npos;
        std::string_view title;
        if (end != text.npos) {
            title = text.substr(2,end-2);
            text.remove_prefix(end+2);
        } else {
            if (!complete) return; // A heading may be split across deltas.
            end = text.find_first_of("\r\n");
            title = text.substr(0,end);
            text.remove_prefix(title.size());
        }
        if (!complete || thinking_display == "titles") {
            if (!streaming) footer.show(prompt,excerpt(std::string(title),240),true);
            preview_shown = true;
            return;
        }
        // Print the confirmed public part once, never both a preview and its
        // completed copy. Don't interrupt an answer that is already streaming.
        std::string block = " ◇ " + std::string(title) + "\n";
        std::istringstream lines{std::string(text)};
        for (std::string line; std::getline(lines,line);)
            if (line.find_first_not_of(" \t\r") != line.npos) block += " │ " + line + "\n";
        if (streaming) deferred += block;
        else {
            footer.hide();
            write(block,true,Ink::muted);
            footer.show(prompt,"Thinking",true);
        }
    };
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
            if (ui && (action == "backoff" || action == "prepare")) footer.show(prompt,"Thinking",true);
            return;
        }
        if (kind == "reasoning_summary_complete") {
            show_summary(event.at("text").get_ref<const std::string&>(),true);
            return;
        }
        if (kind == "reasoning_summary_end" || kind == "retry") {
            summary_preview.clear(); preview_shown = false;
            if (kind != "retry") return;
        }
        if (kind != "text" && kind != "tool_output" && kind != "reasoning_summary") {
            auto record = event;
            record["time_ms"] = unix_ms();
            append_log(info.dir / "log/journal.jsonl", record);
        }
        if (kind == "reasoning") return; // Bounded journal copy, not a second display event.
        if (ui && kind == "reasoning_summary") {
            if (!preview_shown && thinking_display != "off" && summary_preview.size() < 1024) {
                summary_preview += event.at("text").get_ref<const std::string&>().substr(0,1024);
                show_summary(summary_preview,false);
            }
            return;
        }
        if (kind == "tool_output" && !a.json) {
            if (ui) footer.tool_output(event.at("text").get_ref<const std::string&>());
            return;
        }
        if (ui && kind == "meter") {
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-turn.started);
            auto round = std::chrono::milliseconds(event.value("round_ms",elapsed.count()));
            update_usage();
            footer.hide();
            style.turn(event.at("turn").get<int64_t>(),turn.actions,turn.failed,turn.replied,round,
                       std::chrono::milliseconds(event.value("task_ms",round.count())));
            turn = {};
            prompt.turnStart = turn.started;
            footer.show(prompt,"Thinking",true);
            return;
        }
        if (ui && (kind == "workspace" || kind == "session")) return;
        if (ui && kind != "text" && kind != "tool_start") footer.hide();
        if (a.json) write(encoded(event));
        else if (kind == "text" && live) {
            streaming = true;
            reply.delta(event.at("text").get_ref<const std::string&>());
            flush_text();
        }
        else if (kind == "workspace") {
            write(std::format("Workspace: {} files changed · {} excluded · before {}  /diff  /undo\n",
                 event.at("files").get<size_t>(), event.at("excluded").get<size_t>(),
                 event.at("snapshot").get<std::string>().substr(0,12)), true, Ink::accent);
        }
        else if (kind == "steer") write("› " + event.at("text").get<std::string>() + "\n", true, Ink::accent);
        else if (kind == "session") write("Session " + id + "\n", true, Ink::muted);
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
                ++turn.actions;
                if (event.value("failed",false)) ++turn.failed;
                style.operation(operation,last_tool);
                afterTools = true;
                operation.clear();
                if (expanded) tools();
            } else if (expanded) tools();
            else {
                auto pos = last_tool.rfind("[exit ");
                if (pos != last_tool.npos && last_tool.size()-pos > 80) pos = last_tool.npos;
                auto exit = pos == last_tool.npos ? "[no exit status]" : last_tool.substr(pos);
                write("  " + exit + "  /tools last\n", true, exit.starts_with("[exit 0,") ? Ink::muted : Ink::warning);
            }
        } else if (kind == "retry") {
            if (event.contains("reason"))
                write(std::format("{} Retrying {} {}/{} in {} ms…\n",event.at("reason").get<std::string>(),
                     event.at("layer").get<std::string>(),event.at("attempt").get<unsigned>(),
                     event.at("max_retries").get<unsigned>(),event.at("delay_ms").get<unsigned>()),true,Ink::warning);
            else write("Retrying provider request…\n", true, Ink::warning);
        }
        else if (event.contains("message")) write(event.at("message").get<std::string>() + "\n", true,
            kind == "meter" ? Ink::muted : Ink::warning);
        if (ui && store && kind != "session" && kind != "context_edit") {
            if (kind == "tool_start") footer.show(prompt,"Running · " + operation,true,true);
            else if (kind == "text") footer.show(prompt,"Writing");
            else footer.show(prompt,kind == "retry" ? "Retry wait" : "Thinking",true);
        }
    };
    if (a.interactive) {
        if (ui) {
            style.header(prompt.project, branch_label(), FRANK_VERSION, login_status(a.home,true));
        } else {
            write("\n  Frank  " FRANK_VERSION "   /   " + utf8(cwd) + "\n", true, Ink::heading);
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
                    if (!store) preview = preview_runtime(a, cwd);
                    auto& options = store ? cfg.opts : preview;
                    if (cmd == "/runtime" && arg.empty()) {
                        write(describe_runtime(options, a, cwd));
                    } else if (cmd == "/prompt" && arg.empty()) {
                        write(options.session.empty() ? "Base template (path and image label resolved on creation):\n"
                                                      : "Session system instructions:\n", true, Ink::heading);
                        write(options.instructions + (options.instructions.ends_with('\n') ? "" : "\n"));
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
                        auto i = viewer("Resume session",rows,0);
                        if (i < 0) continue;
                        cmd = "/resume"; arg = entries[i].id;
                    } else if (arg == "diff") {
                        Workspace ws(a.home,cwd,store ? id : a.resume);
                        auto changes = ws.diff("");
                        for (auto& ch : changes) rows.push_back(std::string(1,ch.kind()) + "  " + ch.name);
                        if (rows.empty()) { write("No changes.\n"); continue; }
                        int i = 0;
                        while ((i = viewer("Changes",rows,i)) >= 0) {
                            auto& ch = changes[i];
                            auto d = line_diff(ws.contents(ch.before),ws.contents(ch.after));
                            if (d.lines.empty()) d.lines.push_back(d.note);
                            viewer(ch.name,d.lines,0);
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
                        else viewer(arg.empty() ? "Conversation" : "Last tool",rows,static_cast<int>(rows.size()-1));
                        continue;
                    }
                }
                if (cmd == "/memory") {
                    write(memory_command(a.home,cwd,arg));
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
                    if (!store && !a.cont && a.resume.empty()) throw std::invalid_argument("Start a task or select a session with /resume ID.");
                    auto selected = store ? info : select_session(a, cwd);
                    if (arg.empty() || arg == "stats" || arg == "preview") {
                        auto stats = store ? context_stats(store->items(), store->meta()) : saved_context_stats(selected.dir);
                        write(format_context(stats));
                        if (arg == "preview") for (const auto& candidate : stats.at("candidates"))
                            write(std::format("  item {}: {} text bytes\n", candidate.at("index").get<size_t>(),
                                              candidate.at("text_bytes").get<size_t>()));
                        write("  /context preview | trim | compact | edit | snapshot | history | restore ID | recall ID N\n", true, Ink::muted);
                        continue;
                    }
                    if (arg == "history") {
                        auto entries = context_history(selected.dir);
                        if (entries.empty()) write("No context snapshots yet.\n");
                        for (const auto& entry : entries) write(entry + "\n");
                        continue;
                    }
                    if (arg != "trim" && arg != "compact" && arg != "edit" && arg != "snapshot" && !arg.starts_with("restore ") && !arg.starts_with("recall "))
                        throw std::invalid_argument("Use /context stats, trim, compact, edit, snapshot, history, restore ID, or recall ID N.");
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
                                : make_provider(temporary_settings.base, std::move(temporary_settings.api_key), temporary_settings.opts.api, temporary_settings.opts.paper);
                        }
                        footer.show(prompt,"Summarizing older context",true);
                        while_working([&] {
                            compact_context(active, store ? cfg.opts : temporary_settings.opts,
                                store ? *provider : *summary_provider, interrupts.token(), emit);
                        });
                        footer.hide();
                        advance_queue = !interrupts.token().stop_requested();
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
                        if (!store && !a.cont && a.resume.empty()) throw std::invalid_argument("No current session. Run a task or use frank timeline.");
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
                if (cmd == "/mouse") {
                    if (!arg.empty()) {
                        if (arg != "on" && arg != "off") throw std::invalid_argument("Use /mouse on or /mouse off.");
                        prefs["mouse"] = arg == "on";
                        save_preferences(a,cwd,prefs);
                        editor.mouse = arg == "on" ? MouseMode::on : MouseMode::off;
                    }
                    write(editor.mouse == MouseMode::on
                        ? "Mouse: on · Shift+drag to select in Windows Terminal · /mouse off to release.\n"
                        : "Mouse clicks: off · /mouse on to enable.\n",true,Ink::accent);
                    continue;
                }
                if (cmd == "/thinking" && !valid_thinking(arg)) {
                    if (arg.empty()) arg = choose({"titles", "full", "off"}, "Reasoning summaries");
                    if (arg.empty()) continue;
                    if (arg != "titles" && arg != "full" && arg != "off")
                        throw std::invalid_argument("Use /thinking titles, full or off; /effort sets reasoning effort.");
                    prefs["show_thinking"] = arg;
                    save_preferences(a, cwd, prefs);
                    thinking_display = arg;
                    write("Reasoning summaries: " + arg + "\n",true,Ink::accent);
                    continue;
                }
                if (cmd == "/effort" || cmd == "/thinking") {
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
                    throw std::runtime_error("Host execution is off. Use /trust in frank, frank trust, or --allow-host-exec. "
                                             "Commands can access files and the network.");
                bool resume = a.cont || !a.resume.empty();
                info = select_session(a, cwd);
                cfg = settings(a, info.dir, resume);
                provider = cfg.opts.chatgpt ? plan_provider(a.home, cfg.profile)
                                            : make_provider(cfg.base, std::move(cfg.api_key), cfg.opts.api, cfg.opts.paper);
                mcp = cfg.opts.paper ? nullptr : std::make_unique<Mcp>(a.home, cwd, info.dir);
                shell = make_shell(cfg.bash, cwd, info.dir, cfg.key_env, a.direct_bash,
                                   !cfg.opts.paper && !a.no_snapshots, mcp ? mcp->endpoint() : "");
                if (!resume) {
                    auto first_task = (!cfg.opts.paper && a.project_context)
                        ? with_project_context(a.home, cwd, a.task, project_trusted) : a.task;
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
                if (cfg.opts.chatgpt && !ui) write("Using ChatGPT plan  " + cfg.opts.model +
                    "  Manage usage at https://chatgpt.com/settings/usage\n", true);
            }
            std::optional<Workspace> workspace;
            std::function<Workspace&()> open_workspace;
            if (!cfg.opts.paper && !a.no_snapshots)
                open_workspace = [&]() -> Workspace& { return workspace.emplace(a.home, cwd, id); };
            turn = {};
            if (ui) {
                prompt.turnStart = turn.started;
                prompt.model = cfg.opts.model;
                prompt.effort = cfg.opts.thinking;
                update_usage();
                footer.show(prompt,"Thinking",true);
            }
            operation.clear();
            summary_preview.clear(); preview_shown = false;
            afterTools = false;
            auto started = std::chrono::steady_clock::now();
            Result result;
            while_working([&] {
                if (ui) cfg.opts.take_steering = [&] { return editor.take_steering(footer); };
                cfg.opts.detailed_summary = thinking_display == "full";
                result = submit(cfg.opts, a.task, *store, *provider, *shell, interrupts.token(), emit,
                    [&](std::string_view text) {
                        turn.replied = !text.empty();
                        if (live) reply.finish(text);
                        flush_text();
                        if (!deferred.empty()) footer.hide();
                        flush_timings();
                        if (ui && !text.empty()) footer.show(prompt,"Writing");
                    }, open_workspace);
            });
            try { record_exchange(cfg, original_task, result, store->meta().value("turn", int64_t{}),
                                  workspace ? workspace->evidence() : Json(nullptr)); }
            catch (const std::runtime_error&) { footer.hide(); write("History archive write failed; session checkpoint retained.\n", true, Ink::warning); }
            append_log(info.dir / "log/journal.jsonl", {{"type", "finish"}, {"status", result.status}, {"time_ms", unix_ms()}});
            footer.hide();
            if (live && result.exit_code()) { reply.finish(); flush_text(); }
            flush_timings();
            if (!live || result.exit_code()) report(result, a.json, id);
            if (ui) {
                auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now()-started);
                prompt.failed = result.exit_code() != 0;
                prompt.outcome = std::format("{} in {:.1f}s",prompt.failed ? "× Stopped" : "✓ Done",elapsed.count());
                if (workspace && workspace->evidence().contains("after")) {
                    auto count = workspace->evidence().at("changed_files").get<size_t>();
                    if (count) {
                        write("\n",true);
                        try { style.changes(*workspace); }
                        catch (const std::exception&) {
                            write(std::format("{} files changed · /diff to inspect\n",count),true,Ink::warning);
                        }
                    }
                    if (workspace->skipped()) write(std::format("  {} excluded from snapshot · /snapshots\n",workspace->skipped()),true,Ink::muted);
                }
            }
            if (!a.interactive) return result.exit_code();
            advance_queue = !result.exit_code() && !interrupts.token().stop_requested();
            interrupts.rearm();
        } catch (const Cancelled&) {
            footer.hide();
            if (!a.interactive) return 130;
            if (live) { reply.finish(); flush_text(); }
            flush_timings();
            write("Interrupted.\n", true, Ink::warning);
            interrupts.rearm();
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
