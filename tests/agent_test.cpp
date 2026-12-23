#include "core/prompt.hpp"
#include "core/compaction.hpp"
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
    REQUIRE(meter.line().find("0.0 min elapsed") != std::string::npos);
}

TEST_CASE("Round clock counts each interval once within the task") {
    using namespace std::chrono_literals;
    Json meta = Json::object();
    Options options;
    const auto t = Clock::time_point{};
    Meter meter(meta, options, t);
    meter.update(t + 2s);
    meta["updated_ms"] = 102000;
    CHECK(meter.close_round().ends_with("+2.0s | 2.0s task | 1970-01-01 00:01:42 UTC"));
    CHECK(meta.at("round_ms") == 2000);
    meter.update(t + 3s); // A checkpoint is not a new task or round.
    meter.update(t + 5500ms);
    meta["updated_ms"] = 105500;
    CHECK(meter.close_round().find("+3.5s | 5.5s task") != std::string::npos);
    CHECK(meta.at("round_ms") == 3500);
    CHECK(meta.at("elapsed_ms") == 5500);
}

TEST_CASE("Paper meter matches Freehand status precision without rounding the underlying elapsed time") {
    Json meta = Json::object();
    Options options;
    options.paper = true;
    Meter meter(meta, options, Clock::time_point{});
    meter.account({{"input_tokens", 1234567}, {"output_tokens", 2000}, {"cost_usd", 1.234},
                   {"input_tokens_details", {{"cached_tokens", 1100}}}});
    meter.update(Clock::time_point{} + std::chrono::milliseconds(65132));
    CHECK(meta.at("elapsed_ms") == 65132);
    CHECK(meta.at("elapsed_s") == 65.1);
    CHECK(meter.close_round() == meter.line());
    CHECK(meter.line() == "[harness] turn 1 | context 1,234,567 tokens | total in 1,234,567 (cached 1,100) out 2,000 | $1.23 | 1.1 min elapsed");
    meta["cost_known"] = false;
    CHECK(meter.line().find(" | 1.1 min elapsed") != std::string::npos);
    CHECK(meter.line().find('$') == std::string::npos);
}

TEST_CASE("Microsoft gateway aliases price the model, not the deployment name") {
    CHECK(base_model("my-gateway-claude-opus-5-5") == "claude-opus-5-5");
    CHECK(base_model("deepseek/deepseek-reasoner") == "deepseek-reasoner");
    CHECK(base_model("Custom/Unknown:version@team") == "Unknown");
    Options o;
    o.model = "team/gw-GPT-6-ASTRA:deployment@account";
    apply_model_prices(o);
    CHECK(o.model == "team/gw-GPT-6-ASTRA:deployment@account");
    REQUIRE(o.long_prices);
    Json meta = Json::object();
    Meter meter(meta, o, {});
    meter.account({{"input_tokens", 300000}});
    CHECK(meta.at("cost_usd") == 6.0);
    CHECK(meta.at("reasoning_tokens") == 0);
    CHECK(meta.at("cost_known") == true);
}

TEST_CASE("Explicit flat prices win and absent details preserve cumulative reasoning usage") {
    Options o;
    o.model = "gpt-6-astra";
    o.prices = Prices{10,1,50,10};
    apply_model_prices(o);
    Json meta = {{"reasoning_tokens", 42}};
    Meter meter(meta, o, {});
    meter.account({{"input_tokens", 300000}});
    CHECK(meta.at("cost_usd") == 3.0);
    CHECK(meta.at("reasoning_tokens") == 42);
    CHECK_FALSE(o.long_prices);
}

TEST_CASE("An unknown bill cannot be erased by the next known response") {
    Options o;
    o.model = "gpt-6-astra";
    o.max_cost = 50;
    apply_model_prices(o);
    for (const auto& usage : {Json::object(), Json{{"input_tokens",-1}}, Json{{"input_tokens",42},{"output_tokens","bad"}}}) {
        Json meta = Json::object();
        Meter meter(meta, o, {});
        meter.account(usage);
        meter.account({{"input_tokens", 100}});
        CHECK(meta.at("cost_known") == false);
        CHECK_FALSE(meter.budget_stop().empty());
    }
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
    CHECK(meta.at("cost_usd").get<double>() == Catch::Approx(2.040046));
}

namespace {
struct FakeModel final : IProvider {
    std::vector<Json> scripted, seen;
    Json respond(const Json& request, std::stop_token, const Sink&) override {
        seen.push_back(request);
        const auto& next = scripted.at(seen.size() - 1);
        if (next.is_string()) throw ProviderError(next.get<std::string>(), "Fixture rejection");
        return next;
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
    fs::path home = fs::temp_directory_path() / ("frank-test-" + unique_id());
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

TEST_CASE_METHOD(Harness, "Empty incomplete and completed responses share the same three-reply limit") {
    opts.max_turns = Options::unlimited_turns;
    auto truncated = response({}, "incomplete");
    truncated["incomplete_details"] = {{"reason","max_output_tokens"}};
    SECTION("Every response is truncated") { provider.scripted.assign(3, truncated); }
    SECTION("Alternating status and whitespace cannot reset the limit") {
        provider.scripted = {truncated, response({assistant(" \n")}), response({assistant("\t")}, "incomplete")};
    }
    auto result = run();
    REQUIRE(result.status == "error");
    CHECK(result.summary.find("3 consecutive responses") != std::string::npos);
    REQUIRE(provider.seen.size() == 3);
    CHECK(provider.seen[0] == provider.seen[2]);
    CHECK(store->meta().at("model_calls") == 3);
    CHECK(store->meta().at("input_tokens") == 240);
    CHECK(shell.executed.empty());
}

TEST_CASE_METHOD(Harness, "Useful partial text or a tool call resets the empty-reply count") {
    auto empty = response({}, "incomplete");
    auto progress = response({assistant("Working")}, "incomplete");
    SECTION("Partial assistant text") {}
    SECTION("Tool call") { progress = response({call("step")}); }
    provider.scripted = {empty, empty, progress, empty, response({assistant("done")})};
    CHECK(run().summary == "done");
    CHECK(provider.seen.size() == 5);
}

TEST_CASE_METHOD(Harness, "Only fresh provider responses can launch commands") {
    atomic_write(opts.session / "transcript.json", Json::array({call("offline")}).dump());
    provider.scripted = {response({assistant("ok")})};
    CHECK(run().status == "done");
    CHECK(shell.executed.empty());
}

TEST_CASE_METHOD(Harness, "Plan requests group Bash in the frank namespace and keep call IDs") {
    opts.chatgpt = true;
    auto action = call("plan-call");
    action["namespace"] = "frank";
    provider.scripted = {response({action}), response({assistant("ok")})};
    REQUIRE(run().status == "done");
    REQUIRE(shell.executed.size() == 1);
    auto& request = provider.seen.at(1);
    CHECK(request.at("stream") == true);
    CHECK(request.at("store") == false);
    auto& group = request.at("tools").at(0);
    CHECK(group.at("type") == "namespace");
    CHECK(group.at("name") == "frank");
    CHECK(group.at("tools").at(0).at("name") == "bash");
    CHECK(request.at("input").at(1).at("namespace") == "frank");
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

TEST_CASE_METHOD(Harness, "Assistant phases survive tool rounds and a reopened Responses session") {
    auto update = assistant("Starting");
    update["phase"] = "commentary";
    update["id"] = "msg_first";
    update["status"] = "completed";
    auto answer = assistant("Finished");
    answer["phase"] = "final_answer";
    provider.scripted = {response({update,call("step")}), response({answer}), response({assistant("Next")})};
    REQUIRE(run().summary == "Finished");
    const auto& replay = provider.seen.at(1).at("input").at(1);
    CHECK(replay.at("phase") == "commentary");
    CHECK_FALSE(replay.contains("id"));
    CHECK_FALSE(replay.contains("status"));
    store.reset();
    store = open_session(opts.session, {});
    REQUIRE(run().summary == "Next");
    std::vector<std::string> phases;
    for (const auto& item : provider.seen.at(2).at("input")) {
        if (item.value("role", "") == "assistant") phases.push_back(item.at("phase").get<std::string>());
        else CHECK_FALSE(item.contains("phase"));
    }
    CHECK(phases == std::vector<std::string>{"commentary", "final_answer"});
    CHECK_FALSE(store->items().at(store->items().size()-2).contains("phase"));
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
        REQUIRE(store->items().size() == 4);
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
            response({Json{{"type", "refusal"}}}), response({assistant(std::string(6000, 'x').c_str())}),
            response({assistant(" \t\n\r\v\f")})};
        for (int i = 0; i < 5; ++i) {
            REQUIRE_THROWS(compact_context(*store, opts, provider, {}));
            CHECK(store->items() == original);
            CHECK(context_history(opts.session).empty());
        }
        CHECK(store->meta()["input_tokens"] == 400);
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

TEST_CASE_METHOD(Harness, "High context usage does not rewrite tool results or spend an extra request") {
    for (int i = 0; i < 9; ++i) {
        auto id = std::to_string(i);
        store->append(call(id.c_str()));
        store->append({{"type", "function_call_output"}, {"call_id", id}, {"output", std::string(4000, 'x')}});
    }
    store->meta()["last_context_tokens"] = 12000;
    provider.scripted = {response({assistant("done")})};
    CHECK(run().status == "done");
    REQUIRE(provider.seen.size() == 1);
    CHECK(provider.seen.front().at("input").at(1).at("output") == std::string(4000, 'x'));
}

TEST_CASE_METHOD(Harness, "A checkpoint failure stops the first command before staging or launch") {
    provider.scripted = {response({call("blocked")})};
    auto blocked = []() -> Workspace& { throw std::runtime_error("workspace busy"); };
    auto result = submit(opts,"request",*store,provider,shell,{},{},{},blocked);
    CHECK(result.status == "error");
    CHECK(result.summary.find("workspace busy") != std::string::npos);
    CHECK(shell.executed.empty());
    CHECK(store->items().size() == 1);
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

TEST_CASE_METHOD(Harness, "Follow-ups start a new clock without changing prior meters or session usage") {
    opts.interactive = true;
    provider.scripted = {response({assistant("first")}), response({assistant("second")})};
    REQUIRE(run().summary == "first");
    const auto saved = store->items().back();
    const auto index = store->items().size() - 1;
    store->meta()["elapsed_ms"] = 120000;
    store->meta()["round_ms"] = 120000;
    store->meta()["paused_ms"] = 60000;
    store->meta()["session_ms"] = 180000;
    store->meta()["updated_ms"] = unix_ms() - 60000;
    SECTION("In the same process") {}
    SECTION("After reopening a saved session") {
        store->checkpoint();
        store.reset();
        store = open_session(opts.session, {});
    }
    REQUIRE(run().summary == "second");
    const auto& request = provider.seen.at(1);
    CHECK(request.at("instructions") == opts.instructions);
    REQUIRE(request.at("input").size() == index + 2);
    CHECK(request.at("input").back() == message("user", "Task"));
    CHECK(request.at("input").at(index) == saved);
    CHECK(store->items().at(index) == saved);
    CHECK(store->meta().at("round_ms").get<int64_t>() < 60000);
    CHECK(store->meta().at("elapsed_ms").get<int64_t>() < 60000);
    CHECK_FALSE(store->meta().contains("paused_ms"));
    CHECK_FALSE(store->meta().contains("session_ms"));
    CHECK(store->meta().at("turn") == 2);
    CHECK(store->meta().at("input_tokens") == 160);
}

TEST_CASE_METHOD(Harness, "Interactive tool turns use only the saved prompt and never inject progress reminders") {
    opts.interactive = true;
    for (auto id : {"one", "two", "three", "four", "five"}) provider.scripted.push_back(response({call(id)}));
    provider.scripted.push_back(response({assistant("done")}));
    REQUIRE(run().summary == "done");
    REQUIRE(provider.seen.size() == 6);
    CHECK(shell.executed.size() == 5);
    for (const auto& request : provider.seen) {
        CHECK(request.at("instructions") == opts.instructions);
        for (const auto& item : request.at("input")) {
            if (item.value("role", "") == "developer") {
                const auto& text = item.at("content").at(0).at("text").get_ref<const std::string&>();
                CHECK(text.starts_with("[harness] turn "));
            }
        }
    }
}

TEST_CASE_METHOD(Harness, "A real overflow summarizes once and never executes the summary or archived commands") {
    opts.max_turns = 2;
    store->append(message("user", std::string(4096, 'x')));
    store->append(assistant("old answer"));
    auto large = std::string(81000, 'r');
    store->append(message("user", "Keep this entire task" + large));
    store->append(assistant("recent answer"));
    store->checkpoint();
    auto original = store->items();
    provider.scripted = {"context_full", response({assistant("Handoff")}), response({assistant("Finished")})};
    SECTION("summary and retry share one meter") {
        CHECK(run().summary == "Finished");
        REQUIRE(provider.seen.size() == 3);
        auto& summary = provider.seen.at(1);
        CHECK(summary.at("tools").empty());
        CHECK(summary.at("max_output_tokens") == 16384);
        CHECK(summary.dump().find(large) == std::string::npos);
        auto last = provider.seen.at(2).at("input").dump();
        CHECK(last.find("Handoff") != std::string::npos);
        CHECK(last.find("Keep this entire task") != std::string::npos);
        CHECK(last.find(large) != std::string::npos);
        CHECK(store->meta()["summary_requests"] == 1);
        CHECK(store->meta()["input_tokens"] == 160);
        CHECK_FALSE(store->meta().at("edit_pending").get<bool>());
    }
    SECTION("no turns left for a retry") {
        opts.max_turns = 1;
        CHECK(run().status == "context_full");
        CHECK(provider.seen.size() == 1);
    }
    SECTION("refuse a summary with calls") {
        provider.scripted[1] = response({call("never")});
        CHECK(run().status == "context_full");
        CHECK(provider.seen.size() == 2);
        CHECK(store->items().at(0) == original.at(0));
        CHECK(store->meta()["input_tokens"] == 80);
    }
    SECTION("cancelled summary retains original") {
        struct CancelSummary : IProvider {
            Json respond(const Json& request, std::stop_token, const Sink&) override {
                if (request.at("tools").empty()) throw Cancelled{};
                throw ProviderError("context_full", "overflow");
            }
        } cancel;
        CHECK(submit(opts,"request",*store,cancel,shell,{},{}).status == "interrupted");
        CHECK(store->items().at(0) == original.at(0));
    }
    SECTION("summary charges stop the retry at the budget") {
        opts.max_cost = .0005;
        opts.prices = Prices{10,1,20,10};
        CHECK(run().status == "stopped_max_cost");
        CHECK(provider.seen.size() == 2);
    }
    SECTION("second overflow stops without making a second summary") {
        provider.scripted[2] = "context_full";
        CHECK(run().status == "context_full");
        CHECK(provider.seen.size() == 3);
        CHECK(store->items().at(0).dump().find("<summary>") != std::string::npos);
        CHECK(load_context(opts.session, context_history(opts.session).at(0)).front() == original.front());
    }
    SECTION("rejection of the replacement restores history without a loop") {
        provider.scripted[2] = "history_rejected";
        CHECK(run().status == "history_rejected");
        CHECK(provider.seen.size() == 3);
        CHECK(store->items().at(0) == original.at(0));
        CHECK_FALSE(store->meta().at("edit_pending").get<bool>());
    }
    CHECK(shell.executed.empty());
}

TEST_CASE_METHOD(Harness, "Overflow midway through one task summarizes the prefix and keeps whole recent tool batches") {
    store->append(message("user", "Original goal"));
    for (auto id : {"old", "recent1", "recent2", "recent3"}) {
        store->append(call(id));
        store->append({{"type","function_call_output"},{"call_id",id},{"output",std::string(30000,'a')}});
        store->append(message("developer", "[harness] turn"));
    }
    provider.scripted = {"context_full",response({assistant("Summary")}),response({assistant("ok")})};
    REQUIRE(run().status == "done");
    const auto& history = provider.seen.at(2).at("input");
    CHECK(paired_calls(history));
    CHECK(provider.seen.at(1).dump().find("Original goal") != std::string::npos);
    CHECK(history.at(0) == message("user", "The conversation history before this point was compacted into the following summary:\n\n<summary>\n## Current Task (Early Messages)\nSummary\n</summary>"));
    CHECK(history.dump().find("recent1") != std::string::npos);
    CHECK(history.dump().find("\"old\"") == std::string::npos);
    CHECK(shell.executed.empty());
}

TEST_CASE_METHOD(Harness, "Provider repair removes only rejected parts and keeps an archive") {
    store->append({{"type","reasoning"},{"encrypted_content","opaque"}});
    auto user = message("user","keep me");
    user["content"].push_back({{"type","input_image"},{"image_url","data:image/png;base64,test"}});
    store->append(user);
    store->checkpoint();
    SECTION("vision") {
        provider.scripted = {"image_rejected", response({assistant("ok")})};
        REQUIRE(run().status == "done");
        auto text = provider.seen.at(1).at("input").dump();
        CHECK(text.find("input_image") == std::string::npos);
        CHECK(text.find("opaque") != std::string::npos);
    }
    SECTION("reasoning") {
        provider.scripted = {"reasoning_rejected",response({assistant("ok")})};
        REQUIRE(run().status == "done");
        auto text = provider.seen.at(1).at("input").dump();
        CHECK(text.find("input_image") != std::string::npos);
        CHECK(text.find("opaque") == std::string::npos);
    }
    SECTION("settings errors must not rewrite history") {
        provider.scripted = {"error"};
        CHECK(run().status == "error");
        CHECK(context_history(opts.session).empty());
        return;
    }
    auto original = load_context(opts.session, context_history(opts.session).at(0));
    CHECK(original.at(1) == user);
    CHECK(store->items().dump().find("keep me") != std::string::npos);
    CHECK(shell.executed.empty());
}

TEST_CASE_METHOD(Harness, "A rolling summary splits task and history without publishing a partial replacement") {
    const std::string prefix = "The conversation history before this point was compacted into the following summary:\n\n<summary>\n";
    store->append(message("user", prefix + "previous checkpoint\n</summary>"));
    store->append(message("user", "old request"));
    store->append(assistant("old reply"));
    store->append(message("user", "current request"));
    store->append(call("old"));
    store->append({{"type","function_call_output"},{"call_id","old"},{"output", std::string(8000,'x')}});
    store->append({{"type","reasoning"},{"encrypted_content","retained"}});
    store->append(call("recent"));
    store->append({{"type","function_call_output"},{"call_id","recent"},{"output", std::string(81000,'z')}});
    store->checkpoint();
    const auto original = store->items();
    opts.max_turns = 2;
    opts.prices = Prices{10,1,20,10};
    provider.scripted = {"context_full",response({assistant(" history ")}),response({assistant(" task ")}),response({assistant("done")})};
    SECTION("both parts use the same timeline and separately billed calls") {
        std::vector<unsigned> requests;
        auto result = submit(opts,"continue",*store,provider,shell,{},[&](const Json& event) {
            if (event.value("action","") == "provider") requests.push_back(event.at("request").get<unsigned>());
        });
        REQUIRE(result.status == "done");
        CHECK(requests == std::vector<unsigned>{1,2,3,4});
        REQUIRE(provider.seen.size() == 4);
        auto first = provider.seen.at(1).at("input").dump();
        auto second = provider.seen.at(2).at("input").dump();
        CHECK(provider.seen.at(1).at("instructions").get<std::string>() == compaction::system_prompt);
        CHECK(provider.seen.at(2).at("instructions").get<std::string>() == compaction::system_prompt);
        CHECK(first.find("## Critical Context") != first.npos);
        CHECK(second.find("Context Needed to Continue") != second.npos);
        CHECK(first.find("previous checkpoint") != first.npos);
        CHECK(first.find("old request") != first.npos);
        CHECK(first.find("current request") == first.npos);
        CHECK(second.find("previous checkpoint") == second.npos);
        CHECK(second.find("current request") != second.npos);
        CHECK(second.find("6000 more characters truncated") != second.npos);
        CHECK(provider.seen.at(1).at("tools").empty());
        CHECK(provider.seen.at(2).at("tools").empty());
        const auto& last = provider.seen.at(3).at("input");
        REQUIRE(last.size() == 5);
        CHECK(last.front() == message("user",prefix + "history\n\n## Current Task (Early Messages)\ntask\n</summary>"));
        for (size_t i = 0; i < 3; ++i) CHECK(last[1+i] == original[6+i]);
        CHECK(store->meta()["model_calls"] == 3);
        CHECK(store->meta()["summary_requests"] == 2);
        CHECK(store->meta()["turn"] == 2);
        CHECK(store->meta()["cost_usd"].get<double>() == Catch::Approx(.0036));
        CHECK(context_history(opts.session).size() == 1);
    }
    SECTION("budget runs out between summaries") {
        opts.max_cost = .001;
        CHECK(run().status == "stopped_max_cost");
        CHECK(provider.seen.size() == 2);
        CHECK(store->meta()["summary_requests"] == 1);
        CHECK(store->items().front() == original.front());
        CHECK(context_history(opts.session).empty());
    }
    SECTION("a tool in the second summary invalidates the entire replacement") {
        provider.scripted[2] = response({call("ignored")});
        CHECK(run().status == "context_full");
        CHECK(provider.seen.size() == 3);
        CHECK(store->items().front() == original.front());
        CHECK(context_history(opts.session).empty());
    }
    CHECK(shell.executed.empty());
}

TEST_CASE_METHOD(Harness, "Steering reaches the next request, even after a final reply") {
    provider.scripted = {response({call("one"),call("two")}), response({assistant("first")}), response({assistant("final")})};
    bool first = false, second = false;
    opts.take_steering = [&]() -> std::vector<std::string> {
        if (shell.executed.size() == 2 && !std::exchange(first,true)) return {"correct", "also"};
        if (provider.seen.size() == 2 && !std::exchange(second,true)) return {"last"};
        return {};
    };
    REQUIRE(run().summary == "final");
    REQUIRE(provider.seen.size() == 3);
    const auto& input = provider.seen.at(1).at("input");
    CHECK(input.at(4).at("call_id") == "two");
    CHECK(input.at(input.size()-2) == message("user","correct"));
    CHECK(input.back() == message("user","also"));
    CHECK(provider.seen.at(2).at("input").back() == message("user","last"));
    CHECK(provider.seen.at(2).at("instructions") == opts.instructions);
}

TEST_CASE_METHOD(Harness,"Context thresholds use the window edge, preserve recent input and never run summary commands") {
    CHECK(opts.context.limit() == 0);
    opts.context.threshold = 900;
    CHECK(opts.context.limit() == 0);
    opts.context.window = 2000;
    opts.context.reserve = 500;
    CHECK(opts.context.limit() == 1500);
    opts.context.enabled = true;
    CHECK(opts.context.limit() == 900);
    opts.context.keep = 1;
    store->append(message("user",std::string(12000,'a')));
    store->append(assistant("old"));
    store->checkpoint();
    SECTION("too little space preserves history without a summary request") {
        provider.scripted = {response({assistant("without summary")})};
        CHECK(run().summary == "without summary");
        REQUIRE(provider.seen.size() == 1);
        CHECK_FALSE(provider.seen.front().at("tools").empty());
        CHECK(provider.seen.front().at("input").at(1) == assistant("old"));
        return;
    }
    opts.context.window = 8192;
    SECTION("success") {
        provider.scripted = {response({assistant("prior summary")}),response({assistant("new")})};
        CHECK(run().summary == "new");
        REQUIRE(provider.seen.size() == 2);
        CHECK(provider.seen.front().at("tools").empty());
        const auto& summary = provider.seen.front();
        CHECK(summary.at("max_output_tokens") == 8192 - 1024 - compaction::estimate(summary.at("input"))
                                               - compaction::estimate(summary.at("instructions")));
        CHECK(provider.seen.back().at("input").dump().find("prior summary") != std::string::npos);
        CHECK(provider.seen.back().at("input").dump().find("Task") != std::string::npos);
        CHECK(store->meta().at("summary_requests") == 1);
    }
    SECTION("invalid summary") {
        provider.scripted = {response({call("never")}),response({assistant("without summary")})};
        CHECK(run().summary == "without summary");
        CHECK(shell.executed.empty());
        CHECK(provider.seen.back().at("input").at(1) == assistant("old"));
    }
}

TEST_CASE("Microsoft summary cap enforces a 256-token minimum and excludes plan output limits") {
    Options opts;
    auto body = summary_request(opts,"abc");
    CHECK(body.at("max_output_tokens") == 16384);
    opts.context.window = compaction::estimate(body.at("input")) + compaction::estimate(body.at("instructions")) + 1024 + 256;
    CHECK(summary_request(opts,"abc").at("max_output_tokens") == 256);
    opts.chatgpt = true;
    CHECK_FALSE(summary_request(opts,"abc").contains("max_output_tokens"));
    --opts.context.window;
    CHECK_THROWS_AS(summary_request(opts,"abc"),std::runtime_error);
    opts.chatgpt = false;
    CHECK_THROWS_AS(summary_request(opts,"abc"),std::runtime_error);
}
