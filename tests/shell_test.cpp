#include "win32/files.hpp"

#include <windows.h>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <fstream>

namespace {
using namespace fh;

struct Workspace {
    fs::path root = fs::temp_directory_path() / (L"fh shell Ω " + widen(unique_id()));
    fs::path work = root / "work dir", session = root / "session dir";
    fs::path log = session / "log/outputs/first.txt";
    std::unique_ptr<IShell> shell;

    Workspace() {
        if (!fs::create_directory(root)) throw std::runtime_error("Can't create test folder");
        fs::create_directory(work);
        fs::create_directories(log.parent_path());
        atomic_write(session / "transcript.json", "{}");
        auto exe = std::wstring(32768, L'\0');
        exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
        fs::copy_file(fs::path(exe).parent_path() / "shell_helper.exe", work / "helper.exe");
    }
    bool start(bool direct) {
        const auto wrapper = find_bash({});
        const auto git = fs::canonical(wrapper).parent_path().parent_path();
        // The wrapper is always supported. On configured or non-mingw64 installs
        // the direct mode must refuse to bypass it, not approximate its settings.
        if (direct && (fs::exists(git / "etc/git-bash.config") || !fs::is_regular_file(git / "mingw64/bin/git.exe"))) {
            REQUIRE_THROWS_AS(make_shell(wrapper, work, session, "FH_TEST_SECRET", true), std::invalid_argument);
            return false;
        }
        shell = make_shell(wrapper, work, session, "FH_TEST_SECRET", direct);
        return true;
    }
    ~Workspace() {
        shell.reset();
        std::error_code ec;
        for (int i = 0; i < 50; ++i) {
            fs::remove_all(root, ec);
            if (!ec) break;
            Sleep(20);
        }
    }
    DWORD pid() {
        for (int i = 0; i < 250; ++i) {
            DWORD value = 0;
            if (std::ifstream(work / "worker.pid") >> value) return value;
            Sleep(20);
        }
        throw std::runtime_error("No native helper PID");
    }
};

bool running(DWORD pid, DWORD wait_ms = 0) {
    auto process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process) return false;
    auto status = WaitForSingleObject(process, wait_ms);
    CloseHandle(process);
    return status == WAIT_TIMEOUT;
}

TEST_CASE("Git Bash discovery ignores bare executable names", "[shell]") {
    auto bash = find_bash({});
    CHECK(bash.is_absolute());
    CHECK(find_bash(bash) == bash);
    CHECK_THROWS(find_bash("bash.exe"));
}

TEST_CASE_METHOD(Workspace, "Bash supports long UTF-8 scripts, private environment and combined output", "[shell]") {
    if (!start(GENERATE(false, true))) return;
    std::string command = "#" + std::string(74'000, 'x') + "\r\n";
    command += R"(test -f "$FREEHAND_SESSION/transcript.json" || exit 3
test -z "$FH_TEST_SECRET" || exit 4
test -f ./helper.exe || exit 5
cat <<'TEXT'
literal $HOME " Ω
TEXT
printf 'stderr\n' >&2
MSYS2_ARG_CONV_EXCL='*' ./helper.exe /help
exit 23
)";
    SetEnvironmentVariableW(L"FH_TEST_SECRET", L"synthetic");
    std::string events;
    auto result = shell->run(command, 10, log, {}, [&](const Json& event) { events += event.at("text").get<std::string>(); });
    SetEnvironmentVariableW(L"FH_TEST_SECRET", nullptr);
    CHECK(result.starts_with("literal $HOME \" Ω\nstderr\n/help\n[exit 23,"));
    CHECK(read_file(log) == "literal $HOME \" Ω\nstderr\n/help");
    CHECK(events == read_file(log));
    CHECK(fs::is_empty(session / ".state"));
}

TEST_CASE_METHOD(Workspace, "A supervised command can use nested Windows jobs", "[shell]") {
    if (!start(GENERATE(false, true))) return;
    CHECK(shell->run("./helper.exe nested", 10, log, {}, {}).starts_with("[exit 0,"));
}

TEST_CASE_METHOD(Workspace, "Bash progress can span UTF-8 character boundaries", "[shell]") {
    if (!start(GENERATE(false, true))) return;
    std::string live;
    auto command = R"(printf '\342'; sleep .3; printf '\202\254')";
    auto result = shell->run(command, 10, log, {}, [&](const Json& event) {
        live += event.at("text").get<std::string>();
    });
    CHECK(live == "€");
    CHECK(result.starts_with("€\n[exit 0,"));
}

TEST_CASE_METHOD(Workspace, "Bash retains background jobs across commands until shutdown", "[shell]") {
    if (!start(GENERATE(false, true))) return;
    auto result = shell->run("nohup ./helper.exe worker >worker.log 2>&1 &", 10, log, {}, {});
    REQUIRE(result.starts_with("[exit 0,"));
    auto child = pid();
    auto next = shell->run("test -s worker.pid", 10, log.parent_path() / "next.txt", {}, {});
    REQUIRE(next.starts_with("[exit 0,"));
    REQUIRE(running(child));
    shell.reset();
    CHECK_FALSE(running(child, 5000));
}

TEST_CASE_METHOD(Workspace, "Bash timeout terminates native descendants", "[shell]") {
    if (!start(GENERATE(false, true))) return;
    auto result = shell->run("./helper.exe worker & sleep 25 & wait", 3, log, {}, {});
    REQUIRE(result.find("[killed after 3s timeout]") != std::string::npos);
    CHECK_FALSE(running(pid(), 5000));
}

TEST_CASE_METHOD(Workspace, "Cancellation terminates Bash and prevents later launches", "[shell]") {
    if (!start(GENERATE(false, true))) return;
    std::stop_source stop;
    auto command = "./helper.exe worker & while ! test -s worker.pid; do sleep .05; done; echo ready; wait";
    auto cancel = [&](const Json& event) {
        if (event.at("text").get<std::string>().find("ready") != std::string::npos) stop.request_stop();
    };
    REQUIRE_THROWS_AS(shell->run(command, 10, log, stop.get_token(), cancel), Cancelled);
    CHECK_FALSE(running(pid(), 5000));
    auto next = log.parent_path() / "next.txt";
    CHECK_THROWS_AS(shell->run("echo bad", 10, next, stop.get_token(), {}), Cancelled);
    CHECK_FALSE(fs::exists(next));
}

TEST_CASE_METHOD(Workspace, "Bash limits previews while retaining original bytes", "[shell]") {
    if (!start(GENERATE(false, true))) return;
    auto command = R"(printf 'head\377Ω'; head -c 4100000 /dev/zero | tr '\0' a; printf 'Ωtail')";
    auto result = shell->run(command, 15, log, {}, {});
    CHECK(result.starts_with("head�Ω"));
    CHECK(result.find("Ωtail\n[exit 0,") != std::string::npos);
    CHECK(result.find(utf8(log)) != std::string::npos);
    CHECK(result.size() < 41'000);
    CHECK(fs::file_size(log) == 4'100'013);
}

TEST_CASE_METHOD(Workspace, "Fresh Bash modes agree on the standard Git environment and reset shell state", "[shell]") {
    const auto probe = R"(printf '%s\n' "$0" "$BASH" "$PATH" "$HOME" "$MSYSTEM" "$EXEPATH" "$PLINK_PROTOCOL" "$PWD" "$LANG" "$SHLVL"
command -v git && command -v cat && git --version || exit 4
shopt -q login_shell || exit 5
[[ ! -v FH_LEAK && -f ./helper.exe && -f "$FREEHAND_SCRIPT" ]] || exit 6
if declare -F prior; then exit 7; fi
if read line; then exit 8; fi
)";
    std::string control;
    for (bool direct : {false,true}) {
        if (!start(direct)) return;
        auto first = log.parent_path() / unique_id();
        REQUIRE(shell->run("export FH_LEAK=1; prior() { :; }; cd ..; umask 077", 10, first, {}, {}).starts_with("[exit 0,"));
        auto next = log.parent_path() / unique_id();
        auto result = shell->run(probe, 10, next, {}, {});
        REQUIRE(result.find("[exit 0,") != std::string::npos);
        if (!direct) control = read_file(next);
        else CHECK(read_file(next) == control);
    }
}

TEST_CASE_METHOD(Workspace, "Direct launch rejects nonstandard Git installations", "[shell]") {
    fs::create_directories(work / "bin");
    fs::create_directories(work / "usr/bin");
    for (auto file : {"bin/bash.exe", "bin/git.exe", "usr/bin/bash.exe"}) atomic_write(work / file, "");
    auto bash = find_bash(work / "bin/bash.exe");
    CHECK_THROWS_AS(make_shell(bash,work,session,"",true), std::invalid_argument);
    fs::create_directories(work / "mingw64/bin");
    atomic_write(work / "mingw64/bin/git.exe", "");
    fs::create_directories(work / "etc");
    atomic_write(work / "etc/git-bash.config", "MSYS=example");
    CHECK_THROWS_AS(make_shell(bash,work,session,"",true), std::invalid_argument);
}
} // namespace
