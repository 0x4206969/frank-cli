#include "core/agent.hpp"
#include "win32/files.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <windows.h>

namespace {
using namespace fh;

struct TempSession {
    const fs::path home = fs::temp_directory_path() / ("fh-session-" + unique_id());
    const fs::path dir = home / "sessions" / "example";
    const fs::path transcript = dir / "transcript.json";
    const fs::path state = dir / ".state";
    Json events = Json::array();

    TempSession() {
        private_home(home);
        ensure_dir(dir);
        ensure_dir(state);
    }

    auto open() {
        return open_session(dir, [this](const Json& event) { events.push_back(event); });
    }

    ~TempSession() {
        std::error_code ec;
        fs::remove_all(home, ec);
    }
};

const Json task = message("user", "Test the CLI");
const Json old = message("user", "OLD_MARKER");
const Json call = {{"type", "function_call"}, {"name", "bash"}, {"call_id", "a"},
                   {"arguments", R"({"command":"echo 1 >> count.txt"})"}};
const Json output = {{"type", "function_call_output"}, {"call_id", "a"}, {"output", "[exit 0]"}};

TEST_CASE_METHOD(TempSession, "A session has a single writer and can resume after releasing the lock", "[session]") {
    auto s = open();
    REQUIRE_THROWS_WITH(open(), "Session is busy in another process");
    s->append(task);
    s->meta()["turn"] = 4;
    s->checkpoint();
    s.reset();
    s = open();
    CHECK(s->meta()["turn"] == 4);
    CHECK(s->items() == Json::array({task}));
    CHECK(Json::parse(read_file(transcript))["items"] == s->items());
}

TEST_CASE_METHOD(TempSession, "Edits preserve the active tool pair and support rollback after restart", "[session]") {
    auto s = open();
    s->append(old);
    s->append(task);
    s->checkpoint();
    s->accepted();
    s->append(call);
    s->stage();
    const auto edited = Json{{"items", Json::array({task})}};
    atomic_write(transcript, edited.dump());
    s->append(output);
    s->stage();
    s->reconcile();
    const auto meter = message("developer", "turn 1");
    s->append(meter);
    s->checkpoint();
    REQUIRE(s->items().size() == 5);
    CHECK(s->items()[0] == task);
    CHECK(s->items()[1] == call);
    CHECK(s->items()[2] == output);
    CHECK(s->items()[4] == meter);
    CHECK(s->meta()["edit_pending"] == true);
    CHECK(events.at(0)["action"] == "adopted");

    s.reset();
    s = open();
    SECTION("history rejection restores the unedited prefix and all host-owned data once") {
        const auto followup = message("user", "Keep going");
        s->append(followup);
        s->checkpoint();
        REQUIRE(s->revert());
        CHECK_FALSE(s->revert());
        auto expected = Json::array({old, task, call, output, meter, followup});
        REQUIRE(s->items().size() == expected.size() + 1);
        for (size_t i = 0; i < expected.size(); ++i) CHECK(s->items()[i] == expected[i]);
        CHECK(events.back()["action"] == "reverted");
    }
    SECTION("acceptance retires the rollback copy") {
        s->accepted();
        s->checkpoint();
        s.reset();
        s = open();
        CHECK_FALSE(s->revert());
        CHECK(s->items()[0] == task);
        CHECK(s->meta()["edit_pending"] == false);
    }
}

TEST_CASE_METHOD(TempSession, "Malformed edits are kept for diagnosis and a subsequent bare array works", "[session]") {
    auto s = open();
    s->append(old);
    s->checkpoint();
    const std::string bad = "{\"items\":[";
    atomic_write(transcript, bad);
    s->checkpoint();
    CHECK(s->items()[0] == old);
    CHECK(events.at(0)["action"] == "invalid");
    CHECK_FALSE(s->revert());
    bool found = false;
    for (const auto& entry : fs::directory_iterator(state)) {
        if (entry.path().filename().wstring().starts_with(L"invalid-")) found = read_file(entry.path()) == bad;
    }
    CHECK(found);

    atomic_write(transcript, Json::array({task}).dump());
    s->checkpoint();
    CHECK(s->items()[0] == task);
    CHECK(events.back()["action"] == "adopted");
    CHECK(s->meta()["edit_pending"] == true);
}

TEST_CASE_METHOD(TempSession, "Crash recovery keeps completed calls and repairs unfinished calls once", "[session]") {
    auto s = open();
    s->append(old);
    s->append(task);
    s->checkpoint();
    s->append(call);
    auto another = call;
    another["call_id"] = "b";
    s->append(another);
    s->stage();
    atomic_write(transcript, Json::array({task}).dump());
    s->append(output);
    s->stage();
    s.reset();
    s = open();
    CHECK_FALSE(fs::exists(state / "pending.json"));
    CHECK(s->meta()["status"] == "interrupted");
    const auto recovered = s->items();
    REQUIRE(recovered.size() == 6);
    CHECK(recovered[0] == task);
    CHECK(recovered[3] == output);
    CHECK(recovered[4]["type"] == "function_call_output");
    CHECK(recovered[4]["call_id"] == "b");
    CHECK(recovered[4]["output"].get<std::string>().find("interrupted") != std::string::npos);
    s.reset();
    s = open();
    CHECK(s->items() == recovered);
}

TEST_CASE_METHOD(TempSession, "A partially published checkpoint is recoverable after a sharing failure", "[session]") {
    auto s = open();
    s->append(task);
    s->checkpoint();
    s->append(call);
    s->append(output);
    s->meta()["turn"] = 1;
    // Deny replacement of meta.json after the new public transcript was already written.
    const auto h = CreateFileW((state / "meta.json").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    CHECK_THROWS(s->checkpoint());
    CloseHandle(h);
    s.reset();
    REQUIRE(fs::exists(state / "pending.json"));
    REQUIRE(Json::parse(read_file(transcript))["items"].size() == 3);
    SECTION("recreate the missing part of the checkpoint") {
        s = open();
        CHECK(s->items() == Json::array({task, call, output}));
        CHECK(s->meta()["turn"] == 1);
        CHECK_FALSE(fs::exists(state / "pending.json"));
    }
    SECTION("a concurrent edit is preserved alongside the pending write") {
        const auto other = Json::array({old}).dump();
        atomic_write(transcript, other);
        REQUIRE_THROWS(open());
        CHECK(read_file(transcript) == other);
        CHECK(fs::exists(state / "pending.json"));
    }
}
} // namespace

TEST_CASE_METHOD(TempSession, "Broken tool pairs cannot replace the last usable working context", "[session]") {
    auto s = open();
    s->append(task);
    s->checkpoint();
    atomic_write(transcript, Json::array({call}).dump());
    s->checkpoint();
    CHECK(s->items().at(0) == task);
    CHECK_FALSE(s->meta()["edit_pending"].get<bool>());
    CHECK(events.at(0)["action"] == "invalid");
}

TEST_CASE_METHOD(TempSession, "Metadata-only commits retain both sides of a pending edit", "[session]") {
    auto s = open();
    s->append(old);
    s->checkpoint();
    atomic_write(transcript, Json::array({task}).dump());
    s->checkpoint();
    auto generation = s->meta().at("generation").get<uint64_t>();
    const auto good = state / "transcript.last_good.json";
    auto original = read_file(good);
    // Deny replacement: a metadata-only checkpoint must not touch the rollback file.
    auto handle = CreateFileW(good.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(handle != INVALID_HANDLE_VALUE);
    std::unique_ptr<void, decltype(&CloseHandle)> lock(handle, CloseHandle);
    s->meta()["marker"] = 42;
    s->checkpoint();
    s->checkpoint();
    lock.reset();
    CHECK(read_file(good) == original);
    CHECK_FALSE(fs::exists(state / "pending.json"));
    s.reset();
    s = open();
    CHECK(s->meta()["marker"] == 42);
    CHECK(s->meta()["generation"] == generation + 1);
    CHECK(s->items().front() == task);
    REQUIRE(s->revert());
    CHECK(s->items().front() == old);
}

TEST_CASE_METHOD(TempSession, "Failed metadata-only commits leave the last durable checkpoint intact", "[session]") {
    auto s = open();
    s->append(task);
    s->meta()["marker"] = 1;
    s->checkpoint();
    const auto file = state / "meta.json";
    auto handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(handle != INVALID_HANDLE_VALUE);
    std::unique_ptr<void, decltype(&CloseHandle)> lock(handle, CloseHandle);
    s->meta()["marker"] = 2;
    REQUIRE_THROWS(s->checkpoint());
    lock.reset();
    s.reset();
    s = open();
    CHECK(s->meta()["marker"] == 1);
    CHECK(s->items().front() == task);
    CHECK_FALSE(fs::exists(state / "pending.json"));
}
