#include "cli/update.hpp"
#include "cli/runtime.hpp"
#include "core/prompt.hpp"
#include "cli/memory.hpp"
#include "cli/workspace_view.hpp"
#include "cli/performance.hpp"
#include "cli/history.hpp"
#include "win32/files.hpp"
#include <catch2/catch_test_macros.hpp>
#include <windows.h>

namespace {
using namespace fh;
using namespace fh::cli;
struct Project {
    fs::path tmp = fs::temp_directory_path() / ("fh-recover-" + unique_id());
    fs::path cleanup = extended_local_path(tmp);
    fs::path home = tmp / "private", cwd = tmp / "project", file = cwd / L"draft Ω.txt";
    Project() { private_home(home); ensure_dir(cwd); }
    ~Project() { std::error_code ec; fs::remove_all(cleanup,ec); }
    Workspace open() { return Workspace(home,cwd,"test"); }
};
bool yes(const Changes&) { return true; }

TEST_CASE_METHOD(Project,"Workspace storage accepts short Windows paths for both snapshots and readers") {
    std::wstring short_name(32768, L'\0');
    auto n = GetShortPathNameW(home.c_str(),short_name.data(),static_cast<DWORD>(short_name.size()));
    REQUIRE(n > 0);
    REQUIRE(n < short_name.size());
    short_name.resize(n); // Volumes without 8.3 aliases return the original path.
    atomic_write(file,"saved");
    auto saved = Workspace(short_name,cwd,"test").save();
    CHECK(open().point(saved.id).tree == saved.tree);
    Workspace reader(short_name,cwd,"test",true);
    CHECK(reader.point(saved.id).tree == saved.tree);
}

TEST_CASE_METHOD(Project,"Workspace objects can exceed MAX_PATH in a nested data directory") {
    // Keep the index and lock below MAX_PATH but push both snapshot objects past it.
    if (home.native().size() < 130) home = tmp / std::wstring(130 - tmp.native().size(), L'x');
    private_home(home);
    atomic_write(file,"saved");
    auto first = open().save();
    auto second = open().save();
    CHECK(first.tree == second.tree);
    Workspace reader(home,cwd,"test",true);
    CHECK(reader.contents(digest("saved")) == "saved");
    CHECK_FALSE(reader.inventory(first.id).empty());
}

TEST_CASE_METHOD(Project,"Workspace undo and redo survive restart and preserve binary, untracked and unrelated edits") {
    std::string bytes("\0\xff\0",3);
    atomic_write(file,"uncommitted");
    atomic_write(cwd / "a.bin",bytes);
    {
        auto ws = open();
        REQUIRE_THROWS(open());
        auto first = ws.save("before");
        atomic_write(file,"edited"); fs::remove(cwd / "a.bin");
        ensure_dir(cwd / "new"); atomic_write(cwd / "new/file","added");
        REQUIRE(ws.finish(first).size() == 3);
        auto second = ws.save("before");
        atomic_write(file,"edited again");
        REQUIRE(ws.finish(second).size() == 1);
        CHECK(ws.diff().size() == 1);
        CHECK(ws.diff("all").size() == 3);
        REQUIRE_FALSE(ws.undo(2,false,[](auto&) { return false; }));
        CHECK(read_file(file) == "edited again");
    }
    atomic_write(cwd / "user", "mine");
    REQUIRE(open().undo(2,false,yes));
    CHECK(read_file(file) == "uncommitted");
    CHECK(read_file(cwd / "a.bin") == bytes);
    CHECK_FALSE(fs::exists(cwd / "new/file"));
    CHECK(read_file(cwd / "user") == "mine");
    REQUIRE(open().undo(2,true,yes));
    CHECK(read_file(file) == "edited again");
    CHECK(read_file(cwd / "new/file") == "added");
    CHECK_FALSE(fs::exists(cwd / "a.bin"));
    REQUIRE(open().undo(1,false,yes));
    auto ws = open();
    auto p = ws.save("before"); atomic_write(file,"new direction"); ws.finish(p);
    CHECK_THROWS(ws.undo(1,true,yes));
}

TEST_CASE_METHOD(Project,"Selective restore rechecks all files after confirmation and preserves unrelated edits") {
    auto ws = open();
    auto name = utf8(file.filename());
    atomic_write(file,"old");
    auto p = ws.save();
    atomic_write(file,"new");
    atomic_write(cwd / "a","added");
    ws.save();
    atomic_write(cwd / "other","independent");
    REQUIRE_THROWS(ws.restore_files(p.id,{name,"a"},[&](const Changes& list) {
        CHECK(list.size() == 2);
        atomic_write(file,"mine");
        return true;
    }));
    CHECK(read_file(file) == "mine");
    CHECK(read_file(cwd / "a") == "added");
    CHECK(ws.snapshots().size() == 2);
    REQUIRE_THROWS(ws.restore_files(p.id,{name},yes));
    REQUIRE(ws.restore_files(p.id,{"a"},yes));
    CHECK_FALSE(fs::exists(cwd / "a"));
    CHECK(read_file(file) == "mine");
    CHECK(read_file(cwd / "other") == "independent");
    REQUIRE(ws.undo(1,false,yes));
    CHECK(read_file(cwd / "a") == "added");
}

TEST_CASE_METHOD(Project,"Omissions are not deletions and later exclusions mask historical content") {
    auto ws = open();
    auto path = cwd / "sub" / "item";
    ensure_dir(path.parent_path());
    atomic_write(path,"v1");
    auto first = ws.save();
    atomic_write(cwd / ".fhwinignore","sub\n");
    auto excluded = ws.save();
    CHECK(ws.inventory(first.id).empty());
    CHECK_THROWS(workspace_history(ws,{"show",first.id,"sub/item"},true,""));
    CHECK(ws.diff(first.id).empty());
    fs::remove(cwd / ".fhwinignore");
    atomic_write(path,"v2");
    auto last = ws.save();
    CHECK(ws.historical(first.id,excluded.id,"","working","working").empty());
    CHECK(ws.historical(excluded.id,last.id,"","working","working").empty());
    CHECK(ws.historical(first.id,last.id,"","working","working").size() == 1);
    CHECK_THROWS(ws.restore_files(excluded.id,{"sub/item"},yes));
    CHECK_FALSE(ws.restore(excluded.id,yes));
    CHECK(read_file(path) == "v2");
}

TEST_CASE_METHOD(Project,"Snapshots prune literal gitignored root directories without hiding nested source or files") {
    atomic_write(cwd / ".gitignore","\xef\xbb\xbf" "captures/\r\n/output/\r\naccounts/\ncache/\n!cache/\n*.tmp\nlogs/*\nfile/\n");
    for (auto name : {"Captures","output","accounts","cache","logs","src"}) ensure_dir(cwd / name);
    ensure_dir(cwd / "src/captures");
    for (auto name : {"Captures/session","output/render","accounts/profile"}) atomic_write(cwd / name,"private bytes");
    for (auto name : {"cache/item","logs/notes","src/captures/file","file","draft.tmp"}) atomic_write(cwd / name,"covered");
    auto ws = open();
    auto before = ws.save("before");
    auto files = ws.inventory(before.id);
    CHECK(before.excluded == 3);
    CHECK(files.size() == 6);
    for (auto name : {"cache/item","logs/notes","src/captures/file","file","draft.tmp"}) CHECK(files.contains(name));
    CHECK_FALSE(fs::exists(home / "workspaces" / digest(utf8(fs::canonical(cwd))) / "objects" / digest("private bytes")));
    atomic_write(cwd / "Captures/session","new recording");
    atomic_write(cwd / "src/captures/file","edited");
    auto changes = ws.finish(before);
    REQUIRE(changes.size() == 1);
    CHECK(changes.front().name == "src/captures/file");
    REQUIRE(ws.undo(1,false,yes));
    CHECK(read_file(cwd / "Captures/session") == "new recording");
    CHECK(read_file(cwd / "src/captures/file") == "covered");
}

TEST_CASE_METHOD(Project,"Windows ignore files and later directory exclusions protect existing checkpoints") {
    ensure_dir(cwd / "runs");
    atomic_write(cwd / "runs/result","saved");
    atomic_write(cwd / ".gitignore","");
    auto ws = open();
    auto original = ws.save();
    for (auto name : {".gitignore",".frankignore",".fhwinignore"}) {
        bool git = std::string_view(name) == ".gitignore";
        atomic_write(cwd / name,git ? "runs/\r\n" : "\xef\xbb\xbf" "runs\r\n");
        auto point = ws.save();
        CHECK_FALSE(ws.inventory(original.id).contains("runs/result"));
        CHECK_FALSE(ws.inventory(point.id).contains("runs/result"));
        CHECK_THROWS(ws.restore_files(original.id,{"runs/result"},yes));
        atomic_write(cwd / name,"");
        atomic_write(cwd / "runs/result","independent");
        CHECK_THROWS(ws.restore_files(point.id,{"runs/result"},yes));
        CHECK(read_file(cwd / "runs/result") == "independent");
    }
}

TEST_CASE_METHOD(Project,"Undo and restore of gitignore preserve newly visible and newly hidden files") {
    ensure_dir(cwd / "captures");
    auto recording = cwd / "captures/session";
    atomic_write(recording,"old capture");
    atomic_write(file,"before");
    auto ws = open();
    auto before = ws.save("before");
    atomic_write(cwd / ".gitignore","captures/\n");
    atomic_write(file,"after");
    REQUIRE(ws.finish(before).size() == 2);
    atomic_write(recording,"private edit");
    REQUIRE(ws.undo(1,false,yes));
    CHECK(read_file(recording) == "private edit");
    CHECK(read_file(file) == "before");
    CHECK_FALSE(fs::exists(cwd / ".gitignore"));
    REQUIRE(ws.undo(1,true,yes));
    CHECK(read_file(recording) == "private edit");
    CHECK(read_file(file) == "after");
    REQUIRE(ws.restore(before.id,yes));
    CHECK(read_file(recording) == "private edit");
    CHECK(read_file(file) == "before");
}

TEST_CASE_METHOD(Project,"Pre-manifest workspace indexes retain readable working files without inventing Git layers") {
    atomic_write(file,"original");
    auto p = open().save();
    auto index = home / "workspaces" / digest(utf8(fs::canonical(cwd))) / "index.json";
    auto json = Json::parse(read_file(index));
    for (auto k : {"manifest","git","files","excluded","turn","before"}) json["points"][0].erase(k);
    atomic_write(index,json.dump());
    auto ws = open();
    CHECK(ws.point(p.id).git.empty());
    auto path = utf8(file.filename());
    CHECK(workspace_history(ws,{"show",p.id,path},false,"") == "original");
    CHECK_THROWS(workspace_history(ws,{"show",p.id,path,"--head"},false,""));
    CHECK_THROWS(ws.historical(p.id,p.id,"","head","working"));
    atomic_write(file,"later");
    atomic_write(cwd / "unknown","keep");
    ws.save();
    CHECK_THROWS(ws.restore_files(p.id,{"unknown"},yes));
    REQUIRE(ws.restore_files(p.id,{path},yes));
    CHECK(read_file(cwd / "unknown") == "keep");
    CHECK(read_file(file) == "original");
}

TEST_CASE_METHOD(Project,"Filesystem checkpoints retain existing Git evidence without collecting new layers") {
    atomic_write(file,"working");
    auto old = open().save();
    auto dir = home / "workspaces" / digest(utf8(fs::canonical(cwd)));
    auto index = dir / "index.json";
    auto json = Json::parse(read_file(index));
    auto name = utf8(file.filename());
    // Seed a schema-2 checkpoint as written by the old Git collector.
    Json manifest = {{"schema",2},{"omitted",Json::array()}};
    for (std::string layer : {"head","staged"}) {
        atomic_write(dir / "objects" / digest(layer),layer);
        manifest["files"][name][layer]["hash"] = digest(layer);
    }
    auto data = manifest.dump();
    atomic_write(dir / "objects" / digest(data),data);
    json["points"][0]["manifest"] = digest(data);
    json["points"][0]["git"] = {{"available",true},{"branch","old"}};
    atomic_write(index,json.dump());
    atomic_write(cwd / ".git","gitdir: unavailable");
    auto current = open().save();
    auto ws = open();
    CHECK(ws.point(current.id).git.empty());
    CHECK(ws.point(old.id).git.at("branch") == "old");
    CHECK(workspace_history(ws,{"show",old.id,name,"--head"},false,"") == "head");
    CHECK(workspace_history(ws,{"show",old.id,name,"--staged"},false,"") == "staged");
    CHECK(workspace_history(ws,{"show",current.id,name},false,"") == "working");
    CHECK_THROWS(workspace_history(ws,{"show",current.id,name,"--staged"},false,""));
    CHECK(ws.historical(old.id,current.id,"","working","working").empty());
    CHECK(ws.historical(old.id,current.id,"","staged","working").size() == 1);
}

TEST_CASE_METHOD(Project,"Memory evidence resolves an implementation after undo without recalling file contents") {
    Config config;
    config.opts.session = home / "sessions" / unique_id();
    create_session(config,cwd,"seed");
    Workspace ws(home,cwd,utf8(config.opts.session.filename()));
    atomic_write(file,"baseline");
    auto p = ws.save("before",3);
    atomic_write(file,"temporary implementation");
    ws.finish(p,5);
    record_exchange(config,"ranking experiment",{"done","claimed shipped"},5,ws.evidence());
    REQUIRE(ws.undo(1,false,yes));
    auto recalled = recall_memory(home,cwd,"ranking",true);
    REQUIRE(recalled.size() <= 2400);
    CHECK(recalled.find("temporary implementation") == std::string::npos);
    auto row = Json::parse(recalled);
    CHECK(row.at("exchange") == 1);
    auto& evidence = row.at("workspace");
    CHECK(evidence.at("before") == p.id);
    CHECK(evidence.at("changed_files") == 1);
    auto after = evidence.at("after").get<std::string>();
    CHECK(ws.point(after).turn == 5);
    CHECK(workspace_history(ws,{"show",after,utf8(file.filename())},false,"") == "temporary implementation");
    CHECK(read_file(file) == "baseline");
}

TEST_CASE_METHOD(Project,"Undo rejects external edits before touching any path, including changes during confirmation") {
    auto ws = open();
    atomic_write(file,"v1");
    auto p = ws.save("before");
    atomic_write(file,"v2"); atomic_write(cwd / "a","original"); ws.finish(p);
    SECTION("later user edits") {
        atomic_write(file,"mine");
        CHECK_THROWS(ws.undo(1,false,yes));
    }
    SECTION("during confirmation") {
        CHECK_THROWS(ws.undo(1,false,[&](auto&) { atomic_write(file,"mine"); return true; }));
    }
    SECTION("between submissions") {
        atomic_write(file,"mine");
        p = ws.save("before"); atomic_write(file,"v3"); ws.finish(p);
        CHECK_THROWS(ws.undo(2,false,yes));
        CHECK(read_file(file) == "v3");
        REQUIRE(ws.undo(1,false,yes));
    }
    CHECK(read_file(cwd / "a") == "original");
    CHECK(read_file(file) == "mine");
}

TEST_CASE_METHOD(Project,"Manual checkpoints deduplicate objects, compare by prefix, restore and undo the restore") {
    auto ws = open();
    atomic_write(file,"prior"); atomic_write(cwd / "same","prior");
    auto point = ws.save();
    CHECK(ws.save().tree == point.tree);
    auto objects = home / "workspaces" / digest(utf8(fs::canonical(cwd))) / "objects";
    CHECK(std::distance(fs::directory_iterator(objects),fs::directory_iterator{}) == 2);
    atomic_write(file,"now");
    auto prefix = point.id.substr(0,12);
    CHECK(ws.diff(prefix).size() == 1);
    CHECK_THROWS(ws.restore("",yes));
    REQUIRE(ws.restore(prefix,[](const Changes& list) { return list.size() == 1 && list.front().independent; }));
    CHECK(read_file(file) == "prior");
    REQUIRE(ws.undo(1,false,yes));
    CHECK(read_file(file) == "now");
    atomic_write(objects / digest("prior"),"corrupt");
    CHECK_THROWS(ws.restore(prefix,yes));
    CHECK(read_file(file) == "now");
}

TEST_CASE_METHOD(Project,"Snapshots exclude private, linked and configured files and reject nested storage") {
    auto nested = cwd / "fhhome";
    private_home(nested);
    CHECK_THROWS(Workspace(nested,cwd,"test"));
    fs::remove_all(nested);
    atomic_write(cwd / ".frankignore","extra\n");
    for (auto name : {".git","node_modules","out","extra"}) {
        ensure_dir(cwd / name); atomic_write(cwd / name / "sample","do not snapshot");
    }
    for (auto name : {".env.local","settings.json","private.pem","credentials.json","key.dpapi","id_rsa","my-token.txt"})
        atomic_write(cwd / name,"do not snapshot");
    atomic_write(tmp / "outside","do not snapshot");
    fs::create_hard_link(tmp / "outside",cwd / "linked");
    auto ws = open();
    auto p = ws.save();
    CHECK(ws.contents(p.tree) == "{}");
    for (auto& f : fs::recursive_directory_iterator(home / "workspaces"))
        if (f.is_regular_file()) CHECK(read_file(f.path()).find("do not snapshot") == std::string::npos);
    CHECK(read_file(tmp / "outside") == "do not snapshot");
}

TEST_CASE_METHOD(Project,"Restore rejects paths outside the project even with a rewritten manifest") {
    auto outside = tmp / "outside";
    atomic_write(outside,"independent");
    atomic_write(file,"draft");
    auto p = open().save();
    auto data = home / "workspaces" / digest(utf8(fs::canonical(cwd)));
    auto index = Json::parse(read_file(data / "index.json"));
    // A snapshot in a private home is still not authority to write arbitrary paths.
    for (auto name : {"../outside","a/../../outside","D:/outside","draft:stream",".git/config","CON.txt"}) {
        auto bytes = Json{{name,digest("draft")}}.dump();
        atomic_write(data / "objects" / digest(bytes),bytes);
        index["points"][0]["tree"] = digest(bytes);
        atomic_write(data / "index.json",index.dump());
        CHECK_THROWS(open().restore(p.id,yes));
    }
    CHECK(read_file(outside) == "independent");
}

TEST_CASE_METHOD(Project,"A failed restore rolls back prior writes and retains a durable backup") {
    auto ws = open();
    atomic_write(cwd / "a","old"); atomic_write(cwd / "z","old");
    auto point = ws.save("before");
    atomic_write(cwd / "a","new"); atomic_write(cwd / "z","new"); ws.finish(point);
    HANDLE h = CreateFileW((cwd / "z").c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    CHECK_THROWS(ws.undo(1,false,yes));
    CloseHandle(h);
    CHECK(read_file(cwd / "a") == "new"); CHECK(read_file(cwd / "z") == "new");
    CHECK(ws.snapshots().back().kind == "backup");
    CHECK(ws.undo(1,false,yes));
}

TEST_CASE("Line diff preserves separated hunks and distinguishes binary and newline changes") {
    auto d = line_diff("a\nb\nc\nd\n", "a\nx\nc\nz\n");
    CHECK(d.added == 2); CHECK(d.removed == 2);
    CHECK(d.lines.size() == 4);
    CHECK(line_diff("end","end\n").added == 1);
    CHECK_FALSE(line_diff(std::string("\0",1),"text").note.empty());
    CHECK(line_diff("", "new\n").added == 1);
}

TEST_CASE_METHOD(Project,"Project search uses only local exchanges and drops removed sessions") {
    auto second = tmp / "elsewhere";
    ensure_dir(second);
    auto seed = [&](const fs::path& path) {
        Config config;
        config.opts.session = home / "sessions" / unique_id();
        create_session(config,path,"seed");
        record_exchange(config,"file naming",{"done","Résumé build #5"},1);
        return config;
    };
    auto a = seed(cwd), b = seed(second);
    auto refs = recall_memory(home,cwd,"find build status",true);
    CHECK(refs.find(utf8(a.opts.session.filename())) != std::string::npos);
    CHECK(refs.find(utf8(b.opts.session.filename())) == std::string::npos);
    CHECK(recall_memory(home,cwd,"build",true,utf8(a.opts.session.filename())).empty());
    CHECK(recall_memory(home,cwd,"build",false).empty());
    auto hits = search_history(home,cwd,"résumé build");
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].at("session") == utf8(a.opts.session.filename()));
    CHECK(search_history(home,second,"file naming").at(0).at("session") == utf8(b.opts.session.filename()));
    record_exchange(a,"second request",{"done","new reply"},2);
    CHECK(search_history(home,cwd,"new reply").at(0).at("exchange") == 2);
    fs::remove_all(a.opts.session);
    CHECK(search_history(home,cwd,"new reply").empty());
}

TEST_CASE_METHOD(Project,"Snapshots preserve the before checkpoint if a request is abandoned") {
    atomic_write(file,"draft");
    auto p = open().save("before");
    atomic_write(file,"incomplete");
    CHECK(open().diff(p.id).size() == 1);
    REQUIRE(open().restore(p.id,yes));
    CHECK(read_file(file) == "draft");
}

TEST_CASE_METHOD(Project,"Performance counts every event and keeps the earliest five on ties") {
    ensure_dir(home / "log");
    ensure_dir(home / ".state");
    atomic_write(home / ".state/meta.json","{}");
    auto log = home / "log/timeline.jsonl";
    int seq = 0;
    for (int duration : {5,2,7,5,8,1,6,5}) {
        append_log(log,{{"type","timing"},{"action","bash"},{"submission","one"},
                        {"duration_us",duration},{"seq",++seq}});
    }
    auto report = performance(home);
    CHECK(report.at("measured_us") == 39);
    CHECK(report.at("actions").at(0).at("count") == 8);
    std::vector<int> order;
    for (auto& row : report.at("slowest")) order.push_back(row.at("seq").get<int>());
    CHECK(order == std::vector<int>{5,3,7,1,4});
}

TEST_CASE("Regression gate requires both relative and absolute increases and a compatible suite") {
    Json base = {{"suite",1},{"cases",{{"shell",{{"median_us",10000}}},{"format",{{"median_us",5}}}}}};
    auto current = base;
    current["cases"]["shell"]["median_us"] = 12500;
    current["cases"]["format"]["median_us"] = 100;
    CHECK(regressions(base,current).empty());
    current["cases"]["shell"]["median_us"] = 12501;
    CHECK(regressions(base,current).size() == 1);
    current["suite"] = 2;
    CHECK_THROWS(regressions(base,current));
}
TEST_CASE_METHOD(Project,"Pre-request prompt migration respects locks, stale previews and the fixed control") {
    Options o;
    o.session = home / "sessions" / unique_id();
    ensure_dir(o.session);
    ensure_dir(o.session / ".state");
    auto prompt = o.session / "prompt.md";
    o.instructions = "legacy";
    atomic_write(prompt, o.instructions);
    auto owner = open_session(o.session, {});
    REQUIRE_THROWS(migrate_prompt(o, false));
    owner.reset();
    o.control_window = 100;
    REQUIRE_THROWS(migrate_prompt(o, false));
    o.control_window = 0;
    atomic_write(prompt, "external edit");
    REQUIRE_THROWS(migrate_prompt(o, false));
    CHECK(read_file(prompt) == "external edit");
    o.instructions = read_file(prompt);
    auto backup = migrate_prompt(o, false);
    CHECK(read_file(backup) == "external edit");
    CHECK(read_file(prompt) == freehand_prompt(o.session, o.api));
    CHECK(migrate_prompt(o, false).empty());
    CHECK_FALSE(fs::exists(o.session / "transcript.json"));
}
} // namespace

TEST_CASE_METHOD(Project,"Local update resolution rejects changed builds and traversal") {
    auto dir = cwd / "out/local";
    auto id = unique_id();
    fs::create_directories(dir / id);
    auto exe = dir / id / "frank.exe";
    atomic_write(exe,"candidate");
    Json state{{"active",{{"id",id},{"sha256",digest("candidate")}}}};
    atomic_write(dir / "active.json",state.dump());
    bool handshake = false;
    CHECK(active_build(fs::canonical(cwd),handshake) == fs::canonical(exe));
    CHECK(handshake);
    atomic_write(exe,"changed");
    CHECK_THROWS(active_build(cwd,handshake));
    state["active"]["id"] = "../" + id;
    atomic_write(dir / "active.json",state.dump());
    CHECK_THROWS(active_build(cwd,handshake));
}

TEST_CASE_METHOD(Project,"Project recall is ranked, bounded, editable and isolated") {
    auto first = memory_command(home,cwd,"save Windows shell startup benchmark");
    auto id = first.substr(first.size()-13,12);
    REQUIRE(recall_memory(home,cwd,"shell",false).find("benchmark") != std::string::npos);
    REQUIRE(recall_memory(home,cwd,"other",false).empty());
    memory_command(home,cwd,"edit " + id + " alternate decision");
    REQUIRE(recall_memory(home,cwd,"shell",false).empty());
    memory_command(home,cwd,"pin " + id);
    CHECK_FALSE(recall_memory(home,cwd,"other",false).empty());
    CHECK(recall_memory(home,tmp,"other",false).empty());
    memory_command(home,cwd,"unpin " + id);
    CHECK(recall_memory(home,cwd,"other",false).empty());
    memory_command(home,cwd,"forget " + id);
    CHECK(recall_memory(home,cwd,"decision",false).empty());
    for (int i=0;i<6;++i) memory_command(home,cwd,"save decision " + std::string(560,'x'));
    CHECK(recall_memory(home,cwd,"decision",true).size() <= 2400);
    CHECK_THROWS(memory_command(home,cwd,"save " + std::string(601,'x')));
}
