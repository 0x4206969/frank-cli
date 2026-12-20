// Real console integration test. The loopback server and work directory belong
// to e2e.mjs. Only the test CLI's newly created process group receives a break.
#include <windows.h>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>

namespace {
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;

int exercise(const std::wstring& cli, const std::wstring& api) {
    DWORD pid = 0;
    if (GetConsoleProcessList(&pid, 1) != 1 || pid != GetCurrentProcessId()) return 2;
    constexpr auto marker = L"ctrl-marker";
    if (GetFileAttributesW(marker) != INVALID_FILE_ATTRIBUTES) return 3;
    auto line = L"\"" + cli + L"\" --allow-host-exec --api-base \"" + api + L"\" -p ctrl";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(cli.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NEW_PROCESS_GROUP,
                        nullptr, nullptr, &si, &pi)) return 4;
    CloseHandle(pi.hThread);
    Handle child(pi.hProcess, CloseHandle);

    const auto deadline = GetTickCount64() + 15000;
    while (GetFileAttributesW(marker) == INVALID_FILE_ATTRIBUTES) {
        if (GetTickCount64() >= deadline || WaitForSingleObject(child.get(), 25) != WAIT_TIMEOUT) return 5;
    }
    if (!pi.dwProcessId || !GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, pi.dwProcessId)) return 6;
    if (WaitForSingleObject(child.get(), 10000) != WAIT_OBJECT_0) return 7;
    DWORD status = 0;
    if (!GetExitCodeProcess(child.get(), &status) || status != 130) return 8;
    return 0;
}

int launch(const std::wstring& cli, const std::wstring& api) {
    // CREATE_NEW_PROCESS_GROUP is ignored with CREATE_NEW_CONSOLE. Start a
    // private hidden console first and create the CLI group inside it.
    wchar_t self[32768];
    DWORD length = GetModuleFileNameW(nullptr, self, 32768);
    if (!length || length == 32768) return 1;
    const std::wstring path(self, length);
    auto line = L"\"" + path + L"\" --driver \"" + cli + L"\" \"" + api + L"\"";
    Handle job(CreateJobObjectW(nullptr, nullptr), CloseHandle);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        return 1;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(self, line.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE | CREATE_SUSPENDED,
                        nullptr, nullptr, &si, &pi)) return 1;
    Handle driver(pi.hProcess, CloseHandle);
    Handle thread(pi.hThread, CloseHandle);
    if (!AssignProcessToJobObject(job.get(), driver.get())) {
        TerminateProcess(driver.get(), 1);
        return 1;
    }
    if (ResumeThread(thread.get()) == DWORD(-1) || WaitForSingleObject(driver.get(), 30000) != WAIT_OBJECT_0)
        return 1;
    DWORD status = 0;
    if (!GetExitCodeProcess(driver.get(), &status) || status != 0) {
        std::fprintf(stderr, "CTRL_BREAK test driver failed at step %lu\n", status);
        return 1;
    }
    return 0;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    const bool driver = argc == 4 && std::wstring(argv[1]) == L"--driver";
    if ((!driver && argc != 3) || !GetEnvironmentVariableW(L"FHWIN_HOME", nullptr, 0)) return 1;
    const std::wstring cli(argv[argc - 2]), api(argv[argc - 1]);
    constexpr std::wstring_view base = L"http://127.0.0.1:";
    if (cli.find(L'"') != std::wstring::npos || !api.starts_with(base) || !api.ends_with(L"/v1") ||
        api.size() <= base.size() + 3 ||
        api.find_first_not_of(L"0123456789", base.size()) != api.size() - 3) return 1;
    return driver ? exercise(cli, api) : launch(cli, api);
}
