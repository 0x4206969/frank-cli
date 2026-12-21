#pragma once
#include "fh.hpp"
#include <windows.h>

namespace fh {
struct Close {
    void operator()(HANDLE h) const noexcept { CloseHandle(h); }
};
using Handle = std::unique_ptr<void, Close>;
struct Child {
    Handle job, process;
};
// Atomically assign the job and restrict inheritance to these three handles.
Child launch_child(const fs::path& exe, std::wstring line, const fs::path& cwd, std::wstring env,
                   HANDLE input, HANDLE output, HANDLE error);
std::wstring quote_argument(std::wstring_view value);
}
