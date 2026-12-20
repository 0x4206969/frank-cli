#include <windows.h>
#include <cstdio>
#include <fstream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::string action = argv[1];
    if (action == "worker") {
        std::ofstream("worker.pid") << GetCurrentProcessId() << '\n';
        Sleep(30'000);
    } else if (action == "nested") {
        BOOL supervised = FALSE;
        if (!IsProcessInJob(GetCurrentProcess(), nullptr, &supervised) || !supervised) return 3;
        auto job = CreateJobObjectW(nullptr, nullptr);
        if (!job || !AssignProcessToJobObject(job, GetCurrentProcess())) return 4;
        CloseHandle(job);
    } else {
        std::printf("%s", argv[1]);
    }
}
