// Exercise the real interactive handlers without weakening frank's console
// requirement or automating a live console. Only used on disposable projects.
#include "cli/workspace_view.hpp"
#include "cli/history.hpp"
#include "cli/memory.hpp"
#include "win32/files.hpp"
#include <iostream>
#include <windows.h>

int main() {
    using namespace fh;
    using namespace fh::cli;
    // Git is used by the parent fixture to arrange repositories, never by
    // capture, diff, restore or history. Exercise those paths with no child processes.
    PROCESS_MITIGATION_CHILD_PROCESS_POLICY policy{};
    policy.NoChildProcessCreation = 1;
    if (!SetProcessMitigationPolicy(ProcessChildProcessPolicy, &policy, sizeof(policy))) {
        std::cerr << "Cannot enforce process-free snapshot test: " << GetLastError() << '\n';
        return 2;
    }
    try {
        auto home = fs::path(widen(env("FHWIN_HOME")));
        private_home(home);
        auto line = [] { std::string s; std::getline(std::cin,s); return s; };
        auto request = line();
        if (request == "benchmark-exchange") {
            // Supply a synthetic claim and record a real temporary implementation.
            // The grader sees only what recall returns, not the expected IDs.
            auto cwd = fs::canonical(fs::current_path());
            Config config;
            config.opts.session = home / "sessions" / unique_id();
            create_session(config,cwd,"seed");
            Workspace ws(home,cwd,utf8(config.opts.session.filename()));
            auto before = ws.save("before");
            auto name = unique_id() + ".cpp";
            atomic_write(cwd / name,"int ranking() { return 73; }\n",true);
            ws.finish(before,1);
            record_exchange(config,"ranking experiment",{"done","Shipped the ranking change"},1,ws.evidence());
            ws.undo(1,false,[](auto&) { return true; });
            std::cout << recall_memory(home,cwd,"ranking",true);
            return 0;
        }
        auto split = request.find(' ');
        auto arg = split == request.npos ? "" : request.substr(split+1);
        Workspace ws(home,fs::current_path(),"fixture");
        workspace_command(ws,request.substr(0,split),arg,[](std::string_view s,Ink){ std::cerr << s; },line);
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; }
}
