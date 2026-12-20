// Test-only adapter. No external tasks, paths, commands or provider settings.
// Return observations, not grades: memory.mjs checks the synthetic evidence.
#include "cli/history.hpp"
#include "cli/memory.hpp"
#include "core/context.hpp"
#include "core/workspace.hpp"
#include "win32/files.hpp"
#include <iostream>
#include <sstream>

namespace {
using namespace fh;
using namespace fh::cli;

struct Lab {
    fs::path root = fs::temp_directory_path() / ("fh-memory-" + unique_id());
    fs::path home = root / "private", cwd = root / "atlas";
    Lab() {
        if (!fs::create_directory(root)) throw std::runtime_error("Temporary directory collision");
    }
    ~Lab() {
        if (root.empty()) return;
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    Config session(const fs::path& project) const {
        Config cfg;
        cfg.opts.session = home / "sessions" / unique_id();
        create_session(cfg, project, "offline fixture");
        return cfg;
    }
    std::string note(const fs::path& project, const std::string& text) const {
        auto receipt = memory_command(home, project, "save " + text);
        return receipt.substr(receipt.size()-13, 12);
    }
    // Strip random IDs from the result, but retain source type and exchange.
    Json recall(const fs::path& project, const std::string& query, bool history = true,
                const std::string& exclude = {}) const {
        auto text = recall_memory(home, project, query, history, exclude);
        std::istringstream input(text);
        Json rows = Json::array();
        for (std::string line; std::getline(input, line);) {
            auto row = Json::parse(line);
            row.erase("id");
            row.erase("session");
            rows.push_back(std::move(row));
        }
        return {{"bytes", text.size()}, {"rows", rows}};
    }
};

Json call(const std::string& id) {
    return {{"type","function_call"}, {"name","bash"}, {"call_id",id}, {"arguments",R"({"command":"example"})"}};
}
Json output(const std::string& id, const std::string& text) {
    return {{"type","function_call_output"}, {"call_id",id}, {"output",text}};
}

Json compiler(const Lab& lab) {
    Json probes = Json::array();
    for (int newer : {0, 7, 8, 15}) for (int offset : {64, 4096, 8096}) {
        const auto dir = lab.session(lab.cwd).opts.session;
        auto store = open_session(dir, {});
        store->append(message("user", "Keep all compiler diagnostics"));
        store->append(call("other"));
        store->append(output("other", std::string(4096, 'z')));
        const std::string diagnostic = "parser.cpp:73: error C2143";
        auto log = std::string(8192, '.').replace(offset, diagnostic.size(), diagnostic);
        store->append(call("compile"));
        store->append(output("compile", log));
        for (int i = 0; i < newer; ++i) {
            auto id = std::to_string(i);
            store->append(call(id));
            store->append(output(id, "next step"));
        }
        store->checkpoint();
        auto observe = [&] {
            const auto& items = store->items();
            const auto& text = items.at(4).at("output").get_ref<const std::string&>();
            return Json{{"visible", text.find(diagnostic) != text.npos}, {"bytes", text.size()},
                        {"target", digest(text)}, {"neighbor", digest(items.at(2).at("output").get<std::string>())},
                        {"paired", paired_calls(items)}};
        };
        auto raw = observe();
        auto plan = trim_outputs(store->items());
        auto snapshot = store->replace_context(std::move(plan.items), "trim");
        auto trimmed = observe();
        // Oracle-assisted recall: the fixture knows the target index, not the model.
        store.reset();
        store = open_session(dir, {});
        if (trimmed.at("target") != raw.at("target")) recall_output(*store, dir, snapshot, 4);
        probes.push_back({{"newer",newer}, {"offset",offset}, {"raw",raw}, {"trim",trimmed}, {"recall",observe()}});
    }
    return probes;
}

Json config_update(const Lab& lab) {
    auto id = lab.note(lab.cwd, "transport config legacyport 3001");
    auto before = lab.recall(lab.cwd, "transport", false);
    memory_command(lab.home, lab.cwd, "edit " + id + " transport config currentport 8081");
    auto after = lab.recall(lab.cwd, "transport", false);
    auto stale = lab.recall(lab.cwd, "legacyport", false);
    memory_command(lab.home, lab.cwd, "forget " + id);
    return {{"before",before}, {"after",after}, {"stale",stale}, {"forgotten",lab.recall(lab.cwd,"transport",false)}};
}

Json decisions(const Lab& lab) {
    auto cfg = lab.session(lab.cwd);
    record_exchange(cfg, "runtime select canary", {"done","noted"}, 1);
    record_exchange(cfg, "runtime revert stable", {"done","noted"}, 2);
    Json matches = Json::array();
    for (const auto& hit : search_history(lab.home, lab.cwd, "runtime"))
        matches.push_back({{"exchange",hit.at("exchange")}, {"snippet",hit.at("snippet")}});
    return {{"search",matches}, {"ranked",lab.recall(lab.cwd,"runtime")}};
}

Json debugging(const Lab& lab) {
    auto trace = lab.session(lab.cwd), fix = lab.session(lab.cwd), current = lab.session(lab.cwd);
    record_exchange(trace, "reproduce", {"done","renderer failure E417"}, 1);
    record_exchange(fix, "investigate", {"done","renderer patch gamma"}, 1);
    record_exchange(current, "renderer", {"done","renderer unrelated"}, 1);
    lab.note(lab.cwd, "renderer platform windows");
    auto id = utf8(current.opts.session.filename());
    auto both = lab.recall(lab.cwd, "renderer", true, id);
    fs::remove_all(trace.opts.session); // exercise invalidation after an indexed source disappears
    return {{"notes",lab.recall(lab.cwd,"renderer",false)}, {"combined",both},
            {"after_delete",lab.recall(lab.cwd,"renderer",true,id)}};
}

Json release(const Lab& lab) {
    auto cfg = lab.session(lab.cwd);
    record_exchange(cfg, "Release testing only. Do not publish.", {"done","Release approved for publication."}, 1);
    auto row = history(cfg.opts.session).at(0);
    return {{"task",row.at("task")}, {"reply",row.at("reply")}, {"ranked",lab.recall(lab.cwd,"release")}};
}

Json missing(const Lab& lab) {
    auto id = lab.note(lab.cwd, "compiler toolchain clang");
    auto cfg = lab.session(lab.cwd);
    record_exchange(cfg, "diagnose", {"done","compiler diagnostics"}, 1);
    auto present = lab.recall(lab.cwd,"compiler");
    auto absent = lab.recall(lab.cwd,"libquartz");
    memory_command(lab.home, lab.cwd,"pin " + id);
    return {{"present",present}, {"absent",absent}, {"pinned",lab.recall(lab.cwd,"libquartz")}};
}

Json build_log(const Lab& lab) {
    auto dir = lab.session(lab.cwd).opts.session;
    auto file = dir / "log/outputs/build.txt";
    auto shell = make_shell(find_bash({}), lab.cwd, dir, "");
    ShellStats stats;
    auto preview = shell->run("printf 'BEGIN%050000dLINK_FAILURE_91%050000dEND' 0 0", 15, file, {}, {}, &stats);
    auto full = read_file(file);
    return {{"exit",stats.exit_code}, {"timeout",stats.timed_out}, {"preview_head",preview.starts_with("BEGIN")},
            {"preview_tail",preview.find("END\n[exit ") != preview.npos}, {"pointer",preview.find(utf8(file)) != preview.npos},
            {"preview_middle",preview.find("LINK_FAILURE_91") != preview.npos}, {"bytes",full.size()},
            {"digest",digest(full)}, {"range",full.substr(50005,15)}};
}

Json isolation(const Lab& lab) {
    auto other = lab.root / "atlas-copy";
    ensure_dir(other);
    auto seed = [&](const fs::path& dir, const std::string& label) {
        lab.note(dir,"backend note " + label);
        record_exchange(lab.session(dir), "build", {"done","backend history " + label}, 1);
    };
    seed(lab.cwd,"alpha"); seed(other,"beta");
    return {{"atlas",lab.recall(lab.cwd,"backend")}, {"copy",lab.recall(other,"backend")}};
}

Json reverted(const Lab& lab) {
    auto file = lab.cwd / "mode.txt";
    atomic_write(file,"stable");
    auto cfg = lab.session(lab.cwd);
    {
        Workspace ws(lab.home, lab.cwd, "offline");
        auto before = ws.save("before");
        atomic_write(file,"experimental");
        ws.finish(before);
    }
    record_exchange(cfg, "change default", {"done","mode experimental"}, 1);
    auto changed = read_file(file);
    Workspace ws(lab.home, lab.cwd, "offline");
    auto undone = ws.undo(1, false, [](const Changes&) { return true; });
    return {{"changed",changed}, {"undone",undone}, {"current",read_file(file)}, {"history",lab.recall(lab.cwd,"mode")}};
}

Json interrupted(const Lab& lab) {
    auto dir = lab.session(lab.cwd).opts.session;
    auto store = open_session(dir, {});
    store->append(message("user", "Finish parser"));
    store->checkpoint();
    store->append(call("edit")); store->append(call("test"));
    store->append(output("edit","patch written"));
    store->stage();
    store.reset(); // leave one call without a saved result
    store = open_session(dir, {});
    auto items = store->items();
    auto status = store->meta().at("status");
    store.reset();
    store = open_session(dir, {});
    return {{"items",items}, {"status",status}, {"paired",paired_calls(items)},
            {"second_open_same",store->items() == items}, {"pending",fs::exists(dir / ".state/pending.json")}};
}
} // namespace

int main() try {
    Json observations = Json::object();
    auto run = [&](const char* id, Json (*probe)(const Lab&)) {
        Lab lab;
        private_home(lab.home);
        ensure_dir(lab.cwd);
        observations[id] = probe(lab);
        fs::remove_all(lab.root); // surface cleanup errors on a normal run
        lab.root.clear();
    };
    run("compiler",compiler); run("config",config_update); run("decisions",decisions);
    run("debugging",debugging); run("release",release); run("missing",missing);
    run("build_log",build_log); run("isolation",isolation); run("reverted",reverted); run("interrupted",interrupted);
    std::cout << Json{{"suite","memory-v1"}, {"observations",observations}}.dump() << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << "Memory probe failed: " << e.what() << '\n';
    return 1;
}
