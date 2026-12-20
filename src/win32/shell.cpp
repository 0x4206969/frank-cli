#include "win32/files.hpp"
#include "win32/git.hpp"

#include <windows.h>
#include <algorithm>
#include <chrono>
#include <format>
#include <map>
#include <system_error>
#include <type_traits>
#include <vector>

namespace fh {
namespace {
using namespace std::chrono;
using Clock = steady_clock;

void check(bool ok, const char* operation) {
    if (!ok) throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), operation);
}

struct Close {
    void operator()(HANDLE h) const noexcept { CloseHandle(h); }
};
using Handle = std::unique_ptr<void, Close>;

Handle handle(HANDLE value, const char* operation) {
    check(value && value != INVALID_HANDLE_VALUE, operation);
    return Handle(value);
}

std::wstring variable(const wchar_t* name) {
    DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (!size) return {};
    std::wstring result(size, L'\0');
    DWORD count = GetEnvironmentVariableW(name, result.data(), size);
    if (count >= size) throw std::runtime_error("Environment changed while launching Bash");
    result.resize(count);
    return result;
}

bool git_bash(const fs::path& path) {
    if (!path.is_absolute() || _wcsicmp(path.filename().c_str(), L"bash.exe") != 0 ||
        _wcsicmp(path.parent_path().filename().c_str(), L"bin") != 0) return false;
    std::error_code error;
    return fs::is_regular_file(path, error) &&
           fs::is_regular_file(path.parent_path() / "git.exe", error) &&
           fs::is_regular_file(path.parent_path().parent_path() / "usr/bin/bash.exe", error);
}

// Experimental fast path for standard x64 Git for Windows. The wrapper also
// supports other layouts and MSYS overrides; don't silently approximate those.
fs::path direct_root(const fs::path& wrapper) {
    auto root = fs::canonical(wrapper).parent_path().parent_path();
    if (!git_bash(wrapper) || !fs::is_regular_file(root / "mingw64/bin/git.exe") ||
        !fs::is_regular_file(root / "usr/bin/bash.exe") || fs::exists(root / "etc/git-bash.config"))
        throw std::invalid_argument("--direct-bash requires standard x64 Git without etc/git-bash.config; omit the flag.");
    return root;
}

// Keep the child independent of shell startup overrides and provider credentials.
std::wstring environment(const fs::path& session, const fs::path& script, const std::wstring& key_env,
                         const fs::path& root, const fs::path& project) {
    auto less = [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; };
    std::map<std::wstring, std::wstring, decltype(less)> vars;
    for (auto name : {L"APPDATA", L"FHWIN_WORKER", L"COMSPEC", L"HOMEDRIVE", L"HOMEPATH", L"INCLUDE", L"LIB", L"LIBPATH",
                      L"LOCALAPPDATA", L"NUMBER_OF_PROCESSORS", L"OS", L"PATH", L"PATHEXT", L"PROCESSOR_ARCHITECTURE",
                      L"ProgramData", L"ProgramFiles", L"ProgramFiles(x86)", L"ProgramW6432", L"SystemDrive",
                      L"SystemRoot", L"TEMP", L"TMP", L"USERNAME", L"USERPROFILE", L"VCToolsInstallDir",
                      L"VSINSTALLDIR", L"WINDIR", L"WindowsSdkDir", L"WindowsSDKVersion"}) {
        if (_wcsicmp(name, key_env.c_str()) != 0) {
            if (auto v = variable(name); !v.empty()) vars.emplace(name, std::move(v));
        }
    }
    if (!root.empty()) {
        // Recreate git-wrapper's full-path setup using only the filtered block.
        // Never import the host's HOME, MSYS options, startup hooks or secrets.
        auto get = [&](const wchar_t* name) {
            auto it = vars.find(name);
            return it == vars.end() ? std::wstring{} : it->second;
        };
        auto home = get(L"HOMEDRIVE") + get(L"HOMEPATH");
        wchar_t system[MAX_PATH]{};
        auto length = GetSystemDirectoryW(system, MAX_PATH);
        std::error_code ec;
        if (!length || length >= MAX_PATH || !fs::path(home).is_absolute() ||
            _wcsicmp(home.c_str(), system) == 0 || !fs::is_directory(home, ec)) home = get(L"USERPROFILE");
        if (!fs::path(home).is_absolute() || home.size() + 7 >= 4096)
            throw std::runtime_error("Unsupported HOME for --direct-bash; omit the flag.");
        vars[L"HOME"] = home;
        vars[L"MSYSTEM"] = L"MINGW64";
        vars[L"PLINK_PROTOCOL"] = L"ssh";
        vars[L"EXEPATH"] = (root / L"bin").native();
        vars[L"PATH"] = (root / L"mingw64\\bin").native() + L";" + (root / L"usr\\bin").native() +
                        L";" + (fs::path(home) / L"bin").native() + L";" + get(L"PATH");
    }
    if (!project.empty()) {
        std::wstring exe(32768,0);
        auto n = GetModuleFileNameW(nullptr,exe.data(),static_cast<DWORD>(exe.size()));
        check(n && n < exe.size(), "Finding history executable");
        exe.resize(n);
        vars[L"FHWIN_HISTORY_EXE"] = fs::path(exe).generic_wstring();
        vars[L"FHWIN_HISTORY_PROJECT"] = project.generic_wstring();
        vars[L"FHWIN_HOME"] = session.parent_path().parent_path().generic_wstring();
    }
    vars[L"FREEHAND_SCRIPT"] = script.generic_wstring();
    vars[L"FREEHAND_SESSION"] = session.generic_wstring();
    vars[L"LANG"] = L"C.UTF-8";
    std::wstring block;
    for (const auto& [key, value] : vars) {
        block += key + L"=" + value;
        block.push_back(L'\0');
    }
    return block; // std::wstring's terminating NUL supplies the second NUL.
}

Handle write_script(const fs::path& script, std::string_view command) {
    if (command.find('\0') != std::string_view::npos) throw std::invalid_argument("Bash command contains NUL");
    if (command.starts_with("\xEF\xBB\xBF")) command.remove_prefix(3);
    std::string lf;
    lf.reserve(command.size());
    for (size_t i = 0; i < command.size(); ++i) {
        if (command[i] == '\r' && i + 1 < command.size() && command[i + 1] == '\n') continue;
        lf += command[i];
    }
    // Keep ownership through shell exit. The temporary file is also removed on host crash.
    auto file = handle(CreateFileW(script.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                                   FILE_FLAG_DELETE_ON_CLOSE | FILE_ATTRIBUTE_TEMPORARY, nullptr),
                       "Creating the Bash script");
    DWORD written = 0;
    if (lf.size() > MAXDWORD) throw std::length_error("Bash input is too large");
    check(WriteFile(file.get(), lf.data(), static_cast<DWORD>(lf.size()), &written, nullptr),
          "Writing the Bash script");
    if (written != lf.size()) throw std::runtime_error("Incomplete Bash script write");
    return file;
}

Handle new_job() {
    auto job = handle(CreateJobObjectW(nullptr, nullptr), "Creating a Bash job");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    check(SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)),
          "Configuring the Bash job");
    return job;
}

bool active(const Handle& job) {
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
    check(QueryInformationJobObject(job.get(), JobObjectBasicAccountingInformation, &info, sizeof(info), nullptr),
          "Inspecting the Bash job");
    return info.ActiveProcesses != 0;
}

void terminate(const Handle& job, const Handle& process) {
    check(TerminateJobObject(job.get(), 1), "Stopping the Bash job");
    const auto deadline = Clock::now() + 5s;
    if (WaitForSingleObject(process.get(), 5000) != WAIT_OBJECT_0)
        throw std::runtime_error("Git Bash did not terminate in time");
    while (active(job)) {
        if (Clock::now() >= deadline) throw std::runtime_error("Bash process tree did not terminate in time");
        Sleep(10);
    }
}

Handle spawn(const fs::path& exe, const fs::path& cwd, std::wstring env, HANDLE job,
             HANDLE in, HANDLE out, HANDLE err, std::wstring line) {
    HANDLE io[]{in, out, err};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
    std::vector<char> buffer(size);
    auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data());
    check(InitializeProcThreadAttributeList(list, 2, 0, &size), "Preparing Bash launch");
    std::unique_ptr<std::remove_pointer_t<decltype(list)>, decltype(&DeleteProcThreadAttributeList)>
        attributes(list, DeleteProcThreadAttributeList);
    // Attribute assignment happens before even the Git wrapper can spawn its first child.
    check(UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof(job), nullptr, nullptr),
          "Assigning the Bash job");
    check(UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, io, in == err || out == err ? sizeof(HANDLE)*2 : sizeof(io), nullptr, nullptr),
          "Restricting inherited handles");
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = in;
    si.StartupInfo.hStdOutput = out;
    si.StartupInfo.hStdError = err;
    si.lpAttributeList = list;
    PROCESS_INFORMATION pi{};
    check(CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, TRUE,
                         EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW,
                         env.data(), cwd.c_str(), &si.StartupInfo, &pi),
          "Starting child in a Windows job");
    CloseHandle(pi.hThread);
    return Handle(pi.hProcess);
}

Handle launch(const fs::path& bash, const fs::path& cwd, std::wstring env, HANDLE job, HANDLE out) {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    auto in = handle(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                                 OPEN_EXISTING, 0, nullptr), "Opening NUL for Bash");
    auto line = L"\"" + bash.native() + LR"(" --noprofile --norc -lc "source \"$FREEHAND_SCRIPT\"")";
    return spawn(bash, cwd, std::move(env), job, in.get(), out, out, std::move(line));
}

std::string read_at(HANDLE file, LONGLONG offset, DWORD bytes) {
    LARGE_INTEGER position{};
    position.QuadPart = offset;
    check(SetFilePointerEx(file, position, nullptr, FILE_BEGIN), "Seeking Bash output");
    std::string buffer(bytes, '\0');
    DWORD count = 0;
    check(ReadFile(file, buffer.data(), bytes, &count, nullptr), "Reading Bash output");
    buffer.resize(count);
    return buffer;
}

// With flags zero Windows substitutes U+FFFD for malformed UTF-8 from child programs.
std::string decoded(std::string_view bytes) {
    if (bytes.empty()) return {};
    std::wstring wide(bytes.size(), L'\0');
    const auto length = static_cast<int>(bytes.size());
    int n = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), length, wide.data(), length);
    check(n != 0, "Decoding Bash output");
    return narrow(std::wstring_view(wide.data(), n));
}

// A child can split one character across writes. Leave trailing bytes in the file
// until the next sample, when they can be decoded together.
void defer_partial_utf8(std::string& bytes) {
    if (bytes.empty()) return;
    auto i = bytes.size() - 1;
    while (i > 0 && bytes.size() - i < 4 && (bytes[i] & 0xC0) == 0x80) --i;
    auto first = static_cast<unsigned char>(bytes[i]);
    if (first < 0xC2 || first > 0xF4) return;
    size_t width = first < 0xE0 ? 2 : first < 0xF0 ? 3 : 4;
    if (bytes.size() - i < width) bytes.resize(i);
}

std::string preview(HANDLE file, const fs::path& path) {
    LARGE_INTEGER size{};
    check(GetFileSizeEx(file, &size), "Measuring Bash output");
    const auto bytes = size.QuadPart;
    constexpr DWORD edge = 2'000'000;
    auto text = bytes > 2 * edge
        ? decoded(read_at(file, 0, edge)) + "\n…\n" + decoded(read_at(file, bytes - edge, edge))
        : decoded(read_at(file, 0, static_cast<DWORD>(bytes)));
    if (text.size() <= 40'000) return text;
    // Walk UTF-8 boundaries so an emoji counts as one character and cannot be split.
    auto continuation = [](char c) { return (c & 0xC0) == 0x80; };
    size_t left = 0, right = text.size();
    for (int i = 0; i < 20'000; ++i) {
        do { ++left; } while (left < right && continuation(text[left]));
        if (left >= right) return text;
        do { --right; } while (left < right && continuation(text[right]));
        if (left >= right) return text;
    }
    return text.substr(0, left) + "\n…[truncated, full output: " + utf8(path) +
           "]…\n" + text.substr(right);
}

class BashShell final : public IShell {
    fs::path root_, bash_, cwd_, session_;
    bool history_;
    std::wstring key_env_;
    std::vector<Handle> background_;

public:
    BashShell(fs::path bash, fs::path cwd, fs::path session, const std::string& key_env, bool direct, bool history)
        : root_(direct ? direct_root(bash) : fs::path{}),
          bash_(direct ? root_ / L"usr\\bin\\bash.exe" : std::move(bash)),
          cwd_(std::move(cwd)), session_(std::move(session)), history_(history), key_env_(widen(key_env)) {}

    std::string run(const std::string& command, int timeout_s, const fs::path& output,
                    std::stop_token stop, const Sink& emit, ShellStats* stats) override {
        if (stop.stop_requested()) throw Cancelled{};
        if (timeout_s < 1 || timeout_s > 86'400) throw std::invalid_argument("Invalid Bash timeout");
        std::erase_if(background_, [](const auto& job) { return !active(job); });
        const auto state = session_ / ".state";
        const auto logs = session_ / "log";
        if (output.parent_path() != logs / "outputs") throw std::invalid_argument("Invalid Bash log path");
        for (const auto& dir : {session_, state, logs, output.parent_path()}) ensure_dir(dir);
        auto script = state / (unique_id() + ".sh");
        auto source = write_script(script, history_ ?
            "fh-history() { \"$FHWIN_HISTORY_EXE\" workspace \"$@\"; }\n" + command : command);
        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE;
        auto out = handle(CreateFileW(output.c_str(), GENERIC_WRITE, share, &inherit, CREATE_NEW, 0, nullptr),
                          "Creating the Bash log");
        auto reader = handle(CreateFileW(output.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr),
                             "Opening the Bash log");
        auto job = new_job();
        auto cancel = handle(CreateEventW(nullptr, TRUE, FALSE, nullptr), "Creating a Bash cancellation event");
        std::stop_callback callback(stop, [&] { SetEvent(cancel.get()); });
        auto env = environment(session_, script, key_env_, root_, history_ ? cwd_ : fs::path{});
        if (stop.stop_requested()) throw Cancelled{};
        const auto start = Clock::now();
        auto process = launch(bash_, cwd_, std::move(env), job.get(), out.get());
        out.reset();
        HANDLE events[]{cancel.get(), process.get()};
        const auto deadline = start + seconds(timeout_s);
        bool timed_out = false;
        DWORD emitted = 0;
        for (;;) {
            const auto left = ceil<milliseconds>(deadline - Clock::now());
            const auto delay = std::clamp(left, 0ms, emit && emitted < 40'000 ? 100ms : 86'400'000ms);
            DWORD status = WaitForMultipleObjects(2, events, FALSE, static_cast<DWORD>(delay.count()));
            check(status != WAIT_FAILED, "Waiting for Bash");
            if (stop.stop_requested()) {
                terminate(job, process);
                throw Cancelled{};
            }
            if (status == WAIT_TIMEOUT && Clock::now() >= deadline) {
                terminate(job, process);
                timed_out = true;
                break;
            }
            if (emit && emitted < 40'000) {
                auto bytes = read_at(reader.get(), emitted, 40'000 - emitted);
                if (status == WAIT_TIMEOUT && emitted + bytes.size() < 40'000) defer_partial_utf8(bytes);
                if (!bytes.empty()) {
                    emitted += static_cast<DWORD>(bytes.size());
                    emit(Json{{"type", "tool_output"}, {"text", decoded(bytes)}});
                }
            }
            if (status == WAIT_OBJECT_0 + 1) break;
        }
        if (stats) {
            stats->process_us = duration_cast<microseconds>(Clock::now() - start).count();
            stats->timed_out = timed_out;
        }
        std::string result = preview(reader.get(), output);
        if (!result.empty() && result.back() != '\n') result.push_back('\n');
        if (timed_out) return result + std::format("[killed after {}s timeout]", timeout_s);
        DWORD code{};
        check(GetExitCodeProcess(process.get(), &code), "Reading Bash exit code");
        if (stats) stats->exit_code = code;
        // Keep detached descendants alive for later commands in this invocation.
        if (active(job)) background_.push_back(std::move(job));
        return result + std::format("[exit {}, {:.1f}s]", code, duration<double>(Clock::now() - start).count());
    }
};
} // namespace

std::string GitReader::run(Plumbing command, std::string_view input, size_t limit) const {
    const wchar_t* args = nullptr;
    switch (command) {
    case Plumbing::root: args = L"rev-parse --show-toplevel"; break;
    case Plumbing::branch: args = L"symbolic-ref -q HEAD"; break;
    case Plumbing::head: args = L"rev-parse --verify -q HEAD"; break;
    case Plumbing::parents: args = L"rev-list --parents -1 HEAD"; break;
    case Plumbing::tree: args = L"ls-tree -rz HEAD -- ."; break;
    case Plumbing::index: args = L"ls-files --stage -z -- ."; break;
    case Plumbing::sizes: args = L"cat-file --batch-check"; break;
    case Plumbing::blobs: args = L"cat-file --batch"; break;
    }
    auto line = L"\"" + exe.native() + L"\" --no-pager --no-optional-locks --no-lazy-fetch --no-replace-objects "
        L"-c core.fsmonitor=false -c core.hooksPath=NUL -c protocol.allow=never -c core.quotePath=false " + args;
    std::wstring env;
    for (auto key : {L"GIT_CONFIG_GLOBAL=NUL", L"GIT_CONFIG_NOSYSTEM=1", L"GIT_TERMINAL_PROMPT=0"}) {
        env += key; env.push_back(0);
    }
    for (auto key : {L"SystemRoot", L"TEMP", L"TMP", L"USERPROFILE", L"WINDIR"}) {
        env += std::wstring(key) + L"=" + variable(key); env.push_back(0);
    }
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    auto err = handle(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        &inherit, OPEN_EXISTING, 0, nullptr), "Git null device");
    Handle in;
    if (!input.empty()) {
        // Only validated object IDs, never paths or file contents. A seekable
        // input avoids a pipe deadlock when both sides have large batches.
        in = handle(CreateFileW((scratch / unique_id()).c_str(), GENERIC_READ | GENERIC_WRITE, 0, &inherit,
            CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE | FILE_ATTRIBUTE_TEMPORARY, nullptr), "Git batch input");
        DWORD n{};
        check(input.size() <= MAXDWORD && WriteFile(in.get(), input.data(), static_cast<DWORD>(input.size()), &n, nullptr)
            && n == input.size() && SetFilePointerEx(in.get(), {}, nullptr, FILE_BEGIN), "Writing Git input");
    }
    HANDLE r{}, w{};
    check(CreatePipe(&r, &w, &inherit, 65536), "Git output pipe");
    Handle reader(r), writer(w);
    auto job = new_job();
    auto process = spawn(exe, cwd, std::move(env), job.get(), in ? in.get() : err.get(), w, err.get(), std::move(line));
    writer.reset();
    std::string result;
    auto deadline = Clock::now() + 15s;
    for (;;) {
        if (Clock::now() > deadline) throw std::runtime_error("Git capture timed out.");
        DWORD ready{};
        if (!PeekNamedPipe(r, nullptr, 0, nullptr, &ready, nullptr)) {
            if (GetLastError() == ERROR_BROKEN_PIPE) break;
            check(false, "Inspecting Git pipe");
        }
        if (!ready) { WaitForSingleObject(process.get(), 1); continue; }
        if (result.size() + ready > limit) throw std::runtime_error("Git capture size limit exceeded.");
        auto offset = result.size();
        result.resize(offset + ready);
        DWORD n{};
        check(ReadFile(r, result.data()+offset, ready, &n, nullptr), "Reading Git pipe");
        result.resize(offset+n);
    }
    DWORD code{};
    check(WaitForSingleObject(process.get(), 5000) == WAIT_OBJECT_0 && GetExitCodeProcess(process.get(), &code), "Waiting for Git");
    if (code == 1 && (command == Plumbing::branch || command == Plumbing::head) && result.empty()) return {};
    if (code) throw std::runtime_error("Unable to read Git state. Check the repository and Git for Windows version.");
    return result;
}

fs::path find_bash(const fs::path& explicit_path) {
    if (!explicit_path.empty()) {
        if (git_bash(explicit_path)) return explicit_path;
        throw std::runtime_error("Expected an absolute Git for Windows bin/bash.exe path");
    }
    for (auto hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        wchar_t root[32768]{};
        DWORD bytes = sizeof(root);
        if (RegGetValueW(hive, L"SOFTWARE\\GitForWindows", L"InstallPath", RRF_RT_REG_SZ,
                         nullptr, root, &bytes) == ERROR_SUCCESS) {
            auto path = fs::path(root) / "bin/bash.exe";
            if (git_bash(path)) return path;
        }
    }
    for (const auto& root : {fs::path(variable(L"ProgramFiles")), fs::path(variable(L"ProgramFiles(x86)")),
                            fs::path(variable(L"LOCALAPPDATA")) / "Programs"}) {
        auto path = root / "Git/bin/bash.exe";
        if (git_bash(path)) return path;
    }
    throw std::runtime_error("Git Bash not found. Install Git for Windows or specify its bin/bash.exe path.");
}

std::unique_ptr<IShell> make_shell(const fs::path& bash, const fs::path& cwd,
                                  const fs::path& session, const std::string& key_env, bool direct, bool history) {
    return std::make_unique<BashShell>(bash, cwd, session, key_env, direct, history);
}
} // namespace fh
