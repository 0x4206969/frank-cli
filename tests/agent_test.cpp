#include "core/prompt.hpp"
#include "core/interactive.hpp"
#include "core/context.hpp"
#include "core/agent.hpp"
#include "win32/files.hpp"
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

using namespace fh;

TEST_CASE("Meter separates cached input and cache writes and limits cumulative spend") {
    Json meta = Json::object();
    Options options;
    options.prices = Prices{10, 1, 20, 12};
    options.max_cost = 0.001;
    Meter meter(meta, options, Clock::time_point{});
    REQUIRE(meter.budget_stop().empty());
    meter.account({{"input_tokens", 100}, {"output_tokens", 20},
                   {"input_tokens_details", {{"cached_tokens", 30}, {"cache_write_tokens", 10}}}});
    meter.update(Clock::time_point{} + std::chrono::seconds(2));
    REQUIRE(meta.at("cost_usd").get<double>() == Catch::Approx(0.00115));
    REQUIRE_FALSE(meter.budget_stop().empty());
    REQUIRE(meter.line().find("2.0s elapsed") != std::string::npos);
}

TEST_CASE("A long prompt switches the entire request to long-context rates") {
    Json meta = Json::object();
    Options options;
    options.prices = Prices{2.50, 0.25, 15, 2.50};
    options.long_prices = Prices{5, 0.50, 22.50, 5};
    Meter meter(meta, options, Clock::time_point{});
    meter.account({{"input_tokens",272000}, {"output_tokens",0}});
    CHECK(meta.at("cost_usd").get<double>() == Catch::Approx(0.68));
    meter.account({{"input_tokens",272001}, {"output_tokens",2}, {"input_tokens_details", {{"cached_tokens",1}}}});
    CHECK(meta.at("cost_usd").get<double>() == Catch::Approx(2.0400455));
}

namespace {
struct FakeModel final : IProvider {
    std::vector<Json> scripted, seen;
    Json respond(const Json& request, std::stop_token, const Sink&) override {
        seen.push_back(request);
        return scripted.at(seen.size() - 1);
    }
};
struct FakeShell final : IShell {
    std::vector<std::string> executed;
    bool interrupt = false;
    std::string run(const std::string& command, int, const fs::path&, std::stop_token, const Sink&, ShellStats*) override {
        executed.push_back(command);
        if (interrupt) throw Cancelled{};
        return "example\n[exit 0, 0.1s]";
    }
};
Json call(const char* id, const char* args = R"({"command":"example"})") {
    return {{"type","function_call"},{"call_id", id},{"arguments",args},{"name","bash"}};
}
Json assistant(const char* text) {
    return {{"type", "message"}, {"role", "assistant"},
            {"content", Json::array({{{"type","output_text"}, {"text",text}}})}};
}
Json response(std::initializer_list<Json> items, const char* status = "completed") {
    return {{"output", std::vector<Json>(items)}, {"status", status},
            {"usage",{{"input_tokens",80},{"output_tokens",20}}}};
}
struct Harness {
    fs::path home = fs::temp_directory_path() / ("fhwin-test-" + unique_id());
    Options opts;
    std::unique_ptr<ISessionStore> store;
    FakeModel provider;
    FakeShell shell;
    Harness() {
        private_home(home);
        opts.session = home / "sessions" / "example";
        opts.model = "test";
        opts.instructions = freehand_prompt(opts.session, opts.api);
        fs::create_directories(opts.session / "log/outputs");
        fs::create_directories(opts.session / ".state");
        store = open_session(opts.session, {});
    }
    ~Harness() {
        store.reset();
        std::error_code ec;
        fs::remove_all(home, ec);
    }
    Result run() { return submit(opts, "Task", *store, provider, shell, {}, {}); }
};
} // namespace

TEST_CASE_METHOD(Harness, "Invalid Bash arguments and unknown tools generate paired errors without launches") {
    auto other = call("x");
    other["name"] = "elsewhere";
    provider.scripted = {response({call("a", "{"), call("b", R"({"command":"x","timeout_s":0})"),
        call("c", R"({"command":"x","timeout_s":1.5})"), call("d", R"({"command":"x","timeout_s":86401})"),
        call("e", R"({"command":"x","other":1})"), other}), response({assistant("ok")})};
    REQUIRE(run().summary == "ok");
    CHECK(shell.executed.empty());
    const auto& input = provider.seen.at(1).at("input");
    for (size_t i = 1; i <= 6; ++i) {
        CHECK(input[i].at("call_id") == input[i+6].at("call_id"));
        CHECK(input[i+6].at("type") == "function_call_output");
    }
}

TEST_CASE_METHOD(Harness, "Refusal takes priority over an otherwise valid command") {
    Json refusal{{"type","message"},{"role","assistant"},{"content",Json::array({{{"type","refusal"}}})}};
    provider.scripted = {response({call("x"), refusal})};
    CHECK(run().status == "refusal");
    CHECK(shell.executed.empty());
    CHECK(store->items().size() == 1);
}

TEST_CASE_METHOD(Harness, "Incomplete response continues without executing an unfinished command") {
    provider.scripted = {response({assistant("partial"), call("x")}, "incomplete"), response({assistant("final")})};
    CHECK(run().summary == "final");
    CHECK(shell.executed.empty());
    CHECK(provider.seen.size() == 2);
}

TEST_CASE_METHOD(Harness, "Cancel mid-batch closes all outstanding call IDs and prevents later calls") {
    shell.interrupt = true;
    provider.scripted = {response({call("x"), call("y")})};
    CHECK(run().exit_code() == 130);
    CHECK(shell.executed.size() == 1);
    store.reset();
    store = open_session(opts.session, {});
    REQUIRE(store->items().size() == 5);
    CHECK(store->items()[3].at("call_id") == "x");
    CHECK(store->items()[4].at("call_id") == "y");
    CHECK_FALSE(fs::exists(opts.session / ".state/pending.json"));
}

TEST_CASE_METHOD(Harness, "Turn limits reset per submission while accounting remains cumulative") {
    opts.max_turns = 1;
    provider.scripted = {response({call("a")}), response({assistant("finished")})};
    CHECK(run().status == "stopped_max_turns");
    CHECK(run().summary == "finished");
    CHECK(store->meta()["turn"] == 2);
    CHECK(store->meta()["input_tokens"] == 160);
    CHECK(store->meta()["cost_known"] == false);
    opts.prices = Prices{10, 1, 15, 10};
    opts.max_cost = 0.25;
    CHECK(run().status == "stopped_max_cost");
    CHECK(provider.seen.size() == 2);
}

TEST_CASE_METHOD(Harness, "A session-level cost limit stops before a second request") {
    opts.prices = Prices{10, 1, 15, 10};
    opts.max_cost = 0.001;
    provider.scripted = {response({call("x")})};
    CHECK(run().status == "stopped_max_cost");
    CHECK(provider.seen.size() == 1);
}

TEST_CASE_METHOD(Harness, "Empty completed replies have a bounded retry count") {
    provider.scripted.assign(3, response({}));
    CHECK(run().status == "error");
    CHECK(provider.seen.size() == 3);
}

TEST_CASE_METHOD(Harness, "Only fresh provider responses can launch commands") {
    atomic_write(opts.session / "transcript.json", Json::array({call("offline")}).dump());
    provider.scripted = {response({assistant("ok")})};
    CHECK(run().status == "done");
    CHECK(shell.executed.empty());
}

TEST_CASE_METHOD(Harness, "Plan requests group Bash in the fhwin namespace and keep call IDs") {
    opts.chatgpt = true;
    auto action = call("plan-call");
    action["namespace"] = "fhwin";
    provider.scripted = {response({action}), response({assistant("ok")})};
    REQUIRE(run().status == "done");
    REQUIRE(shell.executed.size() == 1);
    auto& request = provider.seen.at(1);
    CHECK(request.at("stream") == true);
    CHECK(request.at("store") == false);
    auto& group = request.at("tools").at(0);
    CHECK(group.at("type") == "namespace");
    CHECK(group.at("name") == "fhwin");
    CHECK(group.at("tools").at(0).at("name") == "bash");
    CHECK(request.at("input").at(1).at("namespace") == "fhwin");
    CHECK(request.at("input").at(2).at("call_id") == "plan-call");
}

TEST_CASE_METHOD(Harness, "Stateless replay keeps opaque reasoning and call IDs without item IDs") {
    Json opaque = {{"type","reasoning"}, {"id","rs_1"}, {"summary",Json::array()}, {"encrypted_content","opaque"}};
    Json empty = {{"type","reasoning"}, {"id","rs_2"}, {"encrypted_content",nullptr}};
    auto action = call("c1");
    action["id"] = "fn_1";
    provider.scripted = {response({opaque,empty,action}), response({assistant("summary")})};
    REQUIRE(run().status == "done");
    auto& history = provider.seen.at(1).at("input");
    CHECK_FALSE(history[1].contains("id"));
    CHECK(history[1].at("encrypted_content") == "opaque");
    CHECK(history[2].at("call_id") == "c1");
    CHECK_FALSE(history[2].contains("id"));
    CHECK(history[3].at("call_id") == "c1");
}

TEST_CASE_METHOD(Harness, "Position probes distinguish active evidence from recoverable evidence") {
    // Same amount of text and same markers, different positions relative to
    // the eight-output retention window. This tests visibility, not model QA.
    store->append(message("user", "Keep all release constraints"));
    const std::string pad(8192, 'x');
    for (int i = 0; i < 32; ++i) {
        auto id = std::to_string(i);
        store->append(call(id.c_str()));
        store->append({{"type","function_call_output"}, {"call_id",id},
                       {"output","HEAD " + pad + " MIDDLE-" + id + " " + pad + " TAIL"}});
    }
    store->checkpoint();
    auto plan = trim_outputs(store->items());
    REQUIRE(plan.trimmed == 24);
    for (size_t i = 0; i < 32; ++i) {
        const auto& text = plan.items.at(2*i+2).at("output").get_ref<const std::string&>();
        CHECK(text.find("HEAD ") != text.npos);
        CHECK(text.ends_with(" TAIL"));
        CHECK((text.find(" MIDDLE-" + std::to_string(i) + " ") != text.npos) == (i >= 24));
    }
    auto snapshot = store->replace_context(std::move(plan.items), "trim");
    auto expected = store->items();
    // Recover the missing middle of one specific old observation, not its neighbors.
    expected.at(32) = load_context(opts.session, snapshot).at(32);
    recall_output(*store, opts.session, snapshot, 32);
    REQUIRE(store->items().size() == expected.size() + 1);
    CHECK(store->items().back().at("role") == "developer"); // edit receipt
    for (size_t i = 0; i < expected.size(); ++i) CHECK(store->items().at(i) == expected.at(i));
    CHECK(store->items().at(32).at("output").get<std::string>().find(" MIDDLE-15 ") != std::string::npos);
    CHECK(shell.executed.empty());
    CHECK(provider.seen.empty());
}

TEST_CASE_METHOD(Harness, "Local context trim preserves tool pairs, UTF-8, and eight newest outputs") {
    auto large = std::string(319, 'A') + "🌍" + std::string(2000, 'x') + "🌍" + std::string(319, 'z');
    store->append(message("user", "Keep all requests"));
    for (int i = 0; i < 10; ++i) {
        auto id = std::to_string(i);
        store->append(call(id.c_str()));
        store->append({{"type", "function_call_output"}, {"call_id", id}, {"output", large}});
    }
    store->checkpoint();
    auto original = store->items();
    auto stats = context_stats(original, store->meta());
    auto plan = trim_outputs(original);
    CHECK(stats.at("trim_candidates") == 2);
    CHECK(stats.at("trim_text_bytes") == plan.bytes_saved);
    CHECK(stats.at("trim_prefix_items") == 2);
    CHECK(stats.at("trim_prefix_bytes") == original[0].dump().size() + original[1].dump().size());
    CHECK(store->items() == original);
    REQUIRE(plan.trimmed == 2);
    CHECK(plan.items[2].at("output") == "[Archived tool output; original item 2 in pre-trim snapshot]\n" +
          std::string(319, 'A') + "\n…\n" + std::string(319, 'z'));
    CHECK(paired_calls(plan.items));
    CHECK_NOTHROW(plan.items.dump());
    CHECK(trim_outputs(plan.items).trimmed == 0);
    auto trimmed = context_stats(plan.items, store->meta());
    CHECK(trimmed.at("trim_prefix_items") == plan.items.size());
    CHECK(trimmed.at("trim_prefix_bytes") == trimmed.at("item_bytes"));
    for (size_t i = 0; i < original.size(); ++i)
        if (i != 2 && i != 4) CHECK(plan.items[i] == original[i]);
    auto id = store->replace_context(std::move(plan.items), "trim");
    CHECK(load_context(opts.session, id) == original);
    CHECK(store->meta().at("edit_pending") == true);
    CHECK_THROWS(load_context(opts.session, "../../transcript"));
    CHECK_THROWS(store->replace_context(Json::array({call("x")}), "bad"));
    store.reset();
    store = open_session(opts.session, {});
    store->append(message("user", "newer work"));
    store->checkpoint();
    REQUIRE_THROWS(recall_output(*store, opts.session, id, 1));
    recall_output(*store, opts.session, id, 2);
    REQUIRE_THROWS(recall_output(*store, opts.session, id, 2));
    CHECK(store->items().at(2) == original.at(2));
    CHECK(store->items().at(4) != original.at(4));
    CHECK(store->items().dump().find("newer work") != std::string::npos);
    auto before_restore = store->items();
    auto redo = store->replace_context(load_context(opts.session, id), "restore");
    CHECK(load_context(opts.session, redo) == before_restore);
    CHECK(store->items().at(2) == original.at(2));
    CHECK(context_history(opts.session).size() == 3);
    CHECK(shell.executed.empty());
}

TEST_CASE_METHOD(Harness, "Compaction is text-only, charged and reversible without altering the recent tail") {
    store->append(message("user", std::string(3000, 'a')));
    store->append({{"type", "reasoning"}, {"encrypted_content", "never include this"}});
    store->append(call("a"));
    store->append({{"type", "function_call_output"}, {"call_id", "a"}, {"output", "previous output"}});
    store->append(message("user", "recent task"));
    store->append(assistant("recent answer"));
    store->append(message("user", "latest task"));
    store->meta()["last_context_tokens"] = 1250;
    store->checkpoint();
    auto original = store->items();
    provider.scripted = {response({assistant("The tests passed.")})};
    SECTION("accepted summary") {
        Json events = Json::array();
        compact_context(*store, opts, provider, {}, [&](const Json& event) { events.push_back(event); });
        CHECK(events[0]["action"] == "compact_prepare");
        CHECK(events[1]["action"] == "provider");
        CHECK(events.back()["type"] == "timing_summary");
        REQUIRE(provider.seen.size() == 1);
        const auto& request = provider.seen.at(0);
        CHECK(request.at("tools").empty());
        CHECK(request.dump().find("never include this") == std::string::npos);
        CHECK(request.dump().find("recent task") == std::string::npos);
        CHECK(request.dump().find("previous output") != std::string::npos);
        REQUIRE(store->items().size() == 5);
        CHECK(store->items()[0]["role"] == "user");
        for (size_t i = 1; i < 4; ++i) CHECK(store->items()[i] == original[i+3]);
        CHECK(store->meta()["last_context_tokens"] == 1250);
        CHECK(store->meta()["input_tokens"] == 80);
        CHECK(store->meta()["output_tokens"] == 20);
        CHECK(store->revert());
        CHECK(store->items().at(0) == original.at(0));
    }
    SECTION("budget stop") {
        opts.max_cost = 0.1;
        REQUIRE_THROWS(compact_context(*store, opts, provider, {}));
        CHECK(provider.seen.empty());
    }
    SECTION("tool output, incomplete answers, refusals and expansion are never applied") {
        provider.scripted = {response({call("rogue")}), response({assistant("partial")}, "incomplete"),
            response({Json{{"type", "refusal"}}}), response({assistant(std::string(6000, 'x').c_str())})};
        for (int i = 0; i < 4; ++i) {
            REQUIRE_THROWS(compact_context(*store, opts, provider, {}));
            CHECK(store->items() == original);
            CHECK(context_history(opts.session).empty());
        }
        CHECK(store->meta()["input_tokens"] == 320);
    }
    SECTION("an external edit made during inference takes priority") {
        struct Edit final : IProvider {
            fs::path file;
            Json respond(const Json&, std::stop_token, const Sink&) override {
                atomic_write(file, Json::array({message("user", "changed")}).dump());
                return response({assistant("superseded")});
            }
        } editor;
        editor.file = opts.session / "transcript.json";
        REQUIRE_THROWS(compact_context(*store, opts, editor, {}));
        CHECK(store->items().at(0) == message("user", "changed"));
        CHECK(load_context(opts.session, context_history(opts.session).at(0)) == original);
    }
    CHECK(shell.executed.empty());
}

TEST_CASE_METHOD(Harness, "Local pressure policy never spends an extra provider request") {
    for (int i = 0; i < 9; ++i) {
        auto id = std::to_string(i);
        store->append(call(id.c_str()));
        store->append({{"type", "function_call_output"}, {"call_id", id}, {"output", std::string(4000, 'x')}});
    }
    store->meta()["last_context_tokens"] = 12000;
    provider.scripted = {response({assistant("done")})};
    SECTION("default is disabled") { }
    SECTION("above the configured token threshold") { opts.auto_trim_tokens = 10000; }
    SECTION("below the configured token threshold") { opts.auto_trim_tokens = 14000; }
    CHECK(run().status == "done");
    REQUIRE(provider.seen.size() == 1);
    auto trimmed = provider.seen.front().dump().find("Archived tool output") != std::string::npos;
    CHECK(trimmed == (opts.auto_trim_tokens == 10000));
}

TEST_CASE_METHOD(Harness,"Retrieved memory is transient and never enters a paper request") {
    provider.scripted = {response({assistant("ok")}),response({assistant("ok")})};
    int calls = 0;
    auto fetch = [&]{ ++calls; return "NOTE_MARKER"; };
    REQUIRE(submit(opts,"request",*store,provider,shell,{},{},{},nullptr,fetch).exit_code() == 0);
    CHECK(provider.seen[0]["input"].dump().find("NOTE_MARKER") != std::string::npos);
    CHECK(store->items().dump().find("NOTE_MARKER") == std::string::npos);
    opts.paper = true;
    REQUIRE(submit(opts,"next",*store,provider,shell,{},{},{},nullptr,fetch).exit_code() == 0);
    CHECK(provider.seen[1].dump().find("NOTE_MARKER") == std::string::npos);
    CHECK(calls == 1);
}

TEST_CASE("Prompt substitution leaves placeholder-like directory names intact") {
    const auto session = fs::path(L"C:/example/{image_part}/{transcript_path}");
    auto prompt = freehand_prompt(session, "responses");
    auto path = utf8(session / "transcript.json");
    REQUIRE(prompt.find(path) != prompt.npos);
    CHECK(prompt.find(path) != prompt.rfind(path));
    CHECK(prompt.find("an input_image part") != prompt.npos);
    CHECK_THROWS_AS(freehand_prompt(session, "unsupported"), std::invalid_argument);
}

TEST_CASE("Microsoft progress uses both thresholds, resets on speech, and caps a silent streak") {
    using namespace std::chrono_literals;
    auto t = Clock::time_point{};
    ProgressReminder progress(t);
    CHECK(progress.note(t + 60s).empty()); // No response yet.
    progress.observe(" \t\n", t + 60s);
    CHECK_FALSE(progress.note(t + 60s).empty());
    progress.observe("", t + 61s);
    CHECK(progress.note(t + 119s).empty());
    CHECK_FALSE(progress.note(t + 120s).empty());
    for (unsigned i = 0; i < 5; ++i) {
        progress.observe("", t + 121s);
        CHECK(progress.note(t + 121s).empty() == (i < 4));
    }
    for (unsigned i = 0; i < 10; ++i) progress.observe("", t + 122s);
    CHECK(progress.note(t + 240s).empty());
    progress.observe("Tests passed", t + 241s);
    progress.observe("", t + 242s);
    CHECK(progress.note(t + 300s).empty());
    CHECK_FALSE(progress.note(t + 301s).empty());
}

TEST_CASE_METHOD(Harness, "A reminder rides the next interactive request without a new model call") {
    opts.interactive = true;
    for (auto id : {"one", "two", "three", "four", "five"}) provider.scripted.push_back(response({call(id)}));
    provider.scripted.push_back(response({assistant("done")}));
    REQUIRE(run().summary == "done");
    REQUIRE(provider.seen.size() == 6);
    CHECK(shell.executed.size() == 5);
    CHECK(provider.seen.at(4).at("input").dump().find("hasn't heard") == std::string::npos);
    const auto& note = provider.seen.at(5).at("input").back();
    CHECK(note.at("role") == "developer");
    CHECK(note.dump().find("hasn't heard") != std::string::npos);
}

TEST_CASE_METHOD(Harness, "Final report preferences apply only to standard interactive requests") {
    opts.interactive = true;
    const auto standard = request_prompt(opts);
    CHECK(standard.progress);
    CHECK(standard.instructions.starts_with(opts.instructions + "\nThis is an interactive session"));
    CHECK(standard.instructions.find("## Progress updates") != std::string::npos);
    for (auto level : {"concise", "detailed", "engineering"}) {
        opts.verbosity = level;
        auto instructions = request_prompt(opts).instructions;
        CHECK(instructions.starts_with(standard.instructions));
        CHECK(instructions.size() > standard.instructions.size());
    }
    auto unchanged = [&] {
        auto prompt = request_prompt(opts);
        CHECK_FALSE(prompt.progress);
        CHECK(prompt.instructions == opts.instructions);
    };
    opts.interactive = false;
    unchanged();
    opts.interactive = true;
    opts.paper = true;
    unchanged();
    opts.paper = false;
    opts.instructions = "custom";
    unchanged();
}
