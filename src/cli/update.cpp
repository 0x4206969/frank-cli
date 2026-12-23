#include "cli/update.hpp"
#include "win32/files.hpp"
#include <windows.h>

namespace fh::cli {
fs::path running_exe() {
    std::wstring path(32768, L'\0');
    auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) throw std::runtime_error("Cannot locate frank.exe.");
    path.resize(length);
    return local_path(fs::canonical(path));
}

fs::path source_root() {
    // Never choose a build script from the open project or PATH.
    auto out = running_exe().parent_path().parent_path();
    if (out.filename() == L"local") out = out.parent_path();
    auto root = out.parent_path();
    if (out.filename() != L"out" || !fs::is_regular_file(root / "update.ps1") ||
        !fs::is_regular_file(root / "src/cli/main.cpp"))
        throw std::runtime_error("Use /update from an out build of the Frank source checkout.");
    return root;
}

fs::path active_build(const fs::path& root, bool& handshake) {
    auto dir = root / "out/local";
    auto state = Json::parse(read_file(dir / "active.json")).at("active");
    auto id = state.at("id").get<std::string>();
    handshake = id != "windows" && id != "recovery";
    if (handshake && (id.size() != 32 || id.find_first_not_of("0123456789abcdef") != id.npos))
        throw std::runtime_error("Invalid build ID.");
    auto exe = (handshake ? dir : root / "out") / id / "frank.exe";
    if (!fs::exists(exe)) exe = exe.parent_path() / "fhwin.exe"; // Pre-rename rollback, still hash checked.
    if (fs::canonical(exe) != exe || digest(read_file(exe)) != state.at("sha256").get<std::string>())
        throw std::runtime_error("Local build verification failed.");
    return exe;
}

void run_update(const fs::path& root, std::string_view action) {
    if (action != "Build" && action != "Rollback" && action != "Evaluate" && action != "Accept") throw std::invalid_argument("Invalid update action.");
    wchar_t system[MAX_PATH];
    auto length = GetSystemDirectoryW(system, MAX_PATH);
    if (!length || length >= MAX_PATH) throw std::runtime_error("Cannot locate Windows PowerShell.");
    auto exe = fs::path(system) / L"WindowsPowerShell/v1.0/powershell.exe";
    auto command = L"\"" + exe.native() + L"\" -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File \""
                 + (root / "update.ps1").native() + L"\" -Action " + widen(action);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,root.c_str(),&si,&process))
        throw std::runtime_error("Cannot launch Windows PowerShell.");
    CloseHandle(process.hThread);
    DWORD code = 1;
    auto ok = WaitForSingleObject(process.hProcess,INFINITE) == WAIT_OBJECT_0 && GetExitCodeProcess(process.hProcess,&code);
    CloseHandle(process.hProcess);
    if (!ok || code) throw std::runtime_error("Update failed. Staying in this session.");
}

void acknowledge_restart(const std::string& id) {
    if (id.empty()) return;
    auto event = OpenEventW(EVENT_MODIFY_STATE,FALSE,(L"Local\\fhwin-" + widen(id)).c_str());
    if (!event) throw std::runtime_error("Restart expired.");
    auto ok = SetEvent(event);
    CloseHandle(event);
    if (!ok) throw std::runtime_error("Cannot acknowledge restart.");
}
}
