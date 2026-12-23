#include <winsock2.h>
#include "providers/responses.hpp"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <future>
#include <thread>
#include <vector>

using namespace fh;
using namespace fh::responses;

TEST_CASE("Responses stream decodes arbitrary byte boundaries and preserves provider item order") {
    const std::string wire =
        "\xef\xbb\xbf: comment\r\n\r\n"
        "event: response.output_text.delta\r\ndata: {\"delta\":\r\ndata: \"🙂 Ω\"}\r\n\r\n"
        "data: {\"type\":\"response.output_item.done\",\"output_index\":1,"
        "\"item\":{\"type\":\"function_call\",\"call_id\":\"a\",\"arguments\":\"{}\"}}\n\n"
        "data: {\"type\":\"response.output_item.done\",\"output_index\":0,"
        "\"item\":{\"type\":\"reasoning\",\"encrypted_content\":\"opaque\"}}\r\r"
        "data: {\"type\":\"response.completed\",\"response\":{\"status\":\"completed\","
        "\"usage\":{\"output_tokens\":7}}}\n\ndata: [DONE]\n\n";
    for (std::size_t step : {std::size_t(1), std::size_t(7), wire.size()}) {
        std::vector<Json> events;
        Stream stream([&](const Json& event) { events.push_back(event); });
        for (std::size_t offset = 0; offset < wire.size(); offset += step)
            stream.feed(std::string_view(wire).substr(offset, step));
        auto response = stream.finish();
        REQUIRE(response["output"].size() == 2);
        CHECK(response["output"][0]["encrypted_content"] == "opaque");
        CHECK(response["output"][1]["call_id"] == "a");
        CHECK(response["usage"]["output_tokens"] == 7);
        REQUIRE(events.size() == 1);
        CHECK(events[0]["type"] == "text");
        CHECK(events[0]["text"] == "🙂 Ω");
    }
}

TEST_CASE("Replayed Responses items replace only their explicit index within one stream") {
    Stream stream({});
    auto done = [&](const char* text, int index = -1) {
        Json event{{"type","response.output_item.done"},{"item",{{"type","message"},{"text",text}}}};
        if (index >= 0) event["output_index"] = index;
        CHECK_FALSE(stream.feed("data: " + event.dump() + "\n\n"));
    };
    done("old",1); done("unindexed"); done("first",0); done("updated",1); done("last");
    REQUIRE(stream.feed("event: response.incomplete\ndata: {\"response\":{\"status\":\"incomplete\","
                        "\"output\":[{\"type\":\"message\",\"text\":\"stale\"}]}}\n\n"));
    auto output = stream.finish().at("output");
    REQUIRE(output.size() == 4);
    CHECK(output[0]["text"] == "first");
    CHECK(output[1]["text"] == "updated");
    CHECK(output[2]["text"] == "unindexed");
    CHECK(output[3]["text"] == "last");
}

TEST_CASE("Only successful streams journal completed summary parts, bounded by Unicode character count") {
    std::vector<std::string> saved;
    Stream stream([&](const Json& event) {
        if (event.at("type") == "reasoning") saved.push_back(event.at("text").get<std::string>());
    });
    auto frame = [&](Json event) { return stream.feed("data: " + event.dump() + "\n\n"); };
    auto delta = [&](const std::string& text) {
        CHECK_FALSE(frame({{"type","response.reasoning_summary_text.delta"},{"delta",text}}));
    };
    delta("**Title"); delta("**\nSummary");
    CHECK_FALSE(frame({{"type","response.reasoning_summary_part.done"}}));
    std::string prefix(19999, 'a');
    delta(prefix); delta("🙂discarded");
    CHECK_FALSE(frame({{"type","response.reasoning_summary_part.done"}}));
    delta("unfinished");
    CHECK(saved.empty());
    REQUIRE(frame({{"type","response.completed"},{"response",{{"status","completed"},{"output",Json::array()}}}}));
    stream.finish();
    REQUIRE(saved.size() == 2);
    CHECK(saved[0] == "**Title**\nSummary");
    CHECK(saved[1] == prefix + "🙂");
}

TEST_CASE("A proposed function call alone cannot complete a Responses stream") {
    Stream stream({});
    REQUIRE_FALSE(stream.feed(
        "data: {\"type\":\"response.output_item.done\",\"output_index\":0,"
        "\"item\":{\"type\":\"function_call\",\"call_id\":\"a\"}}\n\n"));
    SECTION("dropped stream") { CHECK_THROWS_AS(stream.finish(), ProviderError); }
    SECTION("terminal marker alone") { CHECK_THROWS_AS(stream.feed("data: [DONE]\n\n"), ProviderError); }
    SECTION("malformed event") { CHECK_THROWS_AS(stream.feed("data: {truncated\n\n"), ProviderError); }
    SECTION("provider failure") {
        CHECK_THROWS_AS(stream.feed("event: response.failed\ndata: {\"response\":{\"error\":{}}}\n\n"),
                        ProviderError);
    }
    SECTION("refusal supersedes calls") {
        stream.feed("event: response.refusal.delta\ndata: {\"delta\":\"declined\"}\n\n");
        REQUIRE(stream.feed("event: response.completed\ndata: {\"response\":{\"status\":\"completed\","
                            "\"usage\":{\"output_tokens\":10}}}\n\n"));
        auto refusal = stream.finish();
        REQUIRE(refusal["output"].size() == 1);
        CHECK(refusal["output"][0]["type"] == "refusal");
        CHECK(refusal["usage"]["output_tokens"] == 10);
    }
    SECTION("mismatched terminal status") {
        CHECK_THROWS_AS(stream.feed("event: response.completed\ndata: {\"response\":{\"status\":\"failed\"}}\n\n"),
                        ProviderError);
    }
}

TEST_CASE("Final response carries incomplete status and usage through to the loop") {
    Stream stream({});
    CHECK(stream.feed("event: response.incomplete\ndata: {\"response\":{\"status\":\"incomplete\","
                      "\"output\":[],\"usage\":{\"input_tokens\":50}}}\n\n"));
    auto response = stream.finish();
    CHECK(response["status"] == "incomplete");
    CHECK(response["usage"]["input_tokens"] == 50);
    CHECK(decode_json(response.dump()) == response);
    CHECK_THROWS_AS(decode_json("{}"), ProviderError);
    CHECK_THROWS_AS(decode_json("truncated"), ProviderError);
    CHECK_THROWS_AS(decode_json(R"({"status":"completed","output":{}})"), ProviderError);
}

TEST_CASE("Only history-specific provider failures report history rejection") {
    CHECK(classify_error(400, {{"param", "input[2].content"}}).code == "history_rejected");
    CHECK(classify_error(400, {{"param", "reasoning.effort"}}).code == "error");
    CHECK(classify_error(400, {{"code", "context_length_exceeded"}, {"param", "input"}}).code == "context_full");
    CHECK(classify_error(400, {{"code", "content_policy_violation"}}).code == "refusal");
    CHECK(classify_error(400, {{"message","prompt is too long"}}).code == "context_full");
    CHECK(classify_error(400, {{"param","input"}, {"message","unsupported reasoning effort"}}).code == "error");
    CHECK(classify_error(422, {{"code","invalid_image"}}).code == "image_rejected");
    CHECK(classify_error(400, {{"code","invalid_encrypted_content"}}).code == "reasoning_rejected");
    CHECK(classify_error(403, {{"message","invalid image"}}).code == "error");
    auto error = classify_error(401, {{"message", "provider echoed fake_example_token"}});
    CHECK(std::string(error.what()).find("fake_example_token") == std::string::npos);
}

TEST_CASE("Provider validates destinations and cancellation before sending anything") {
    for (auto base : {"http://example.test/v1", "http://127.0.0.1.example.test/v1",
                      "https://user:pass@example.test", "https://example.test#fragment",
                      "https://example.test/?api_key=ignored", "https://example.test\n", "invalid"}) {
        INFO(base);
        CHECK_THROWS_AS(make_provider(base, ""), ProviderError);
    }
    CHECK_THROWS_AS(make_provider("https://example.test/v1", "example\ninvalid"), ProviderError);
    std::stop_source source;
    source.request_stop();
    for (auto base : {"http://127.0.0.1:23456/v1/", "http://[::1]:23456/v1"}) {
        auto provider = make_provider(base, "");
        CHECK_THROWS_AS(provider->respond(Json::object(), source.get_token(), {}), Cancelled);
    }
}

TEST_CASE("Cancellation releases a pending WinHTTP read on a stalled loopback stream") {
    using namespace std::chrono_literals;
    WSADATA data{};
    REQUIRE(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    struct Winsock { ~Winsock() { WSACleanup(); } } winsock;
    struct Socket {
        SOCKET fd;
        ~Socket() { if (fd != INVALID_SOCKET) closesocket(fd); }
    };
    Socket listener{socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    REQUIRE(listener.fd != INVALID_SOCKET);
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int size = sizeof(local);
    REQUIRE(bind(listener.fd, reinterpret_cast<sockaddr*>(&local), size) == 0);
    REQUIRE(getsockname(listener.fd, reinterpret_cast<sockaddr*>(&local), &size) == 0);
    REQUIRE(listen(listener.fd, 1) == 0);

    auto address = "http://127.0.0.1:" + std::to_string(ntohs(local.sin_port)) + "/v1";
    auto provider = make_provider(address, "fake-key");
    std::promise<void> received;
    std::stop_source stop;
    auto pending = std::async(std::launch::async, [&] {
        provider->respond(Json::object(), stop.get_token(), [&](const Json& event) {
            if (event.at("type") == "text") received.set_value();
        });
    });
    struct Cancel {
        std::stop_source& source;
        ~Cancel() { source.request_stop(); }
    } cleanup{stop};

    fd_set readers{};
    FD_SET(listener.fd, &readers);
    timeval timeout{5, 0};
    REQUIRE(select(0, &readers, nullptr, nullptr, &timeout) == 1);
    Socket peer{accept(listener.fd, nullptr, nullptr)};
    REQUIRE(peer.fd != INVALID_SOCKET);
    DWORD limit = 5000;
    REQUIRE(setsockopt(peer.fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&limit), sizeof(limit)) == 0);
    std::string request;
    while (!request.ends_with("\r\n\r\n{}")) {
        char bytes[2048];
        int n = recv(peer.fd, bytes, sizeof(bytes), 0);
        REQUIRE(n > 0);
        request.append(bytes, n);
    }
    CHECK(request.find("fake-key") == std::string::npos);
    const std::string start = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                              "Connection: close\r\n\r\ndata: {\"type\":\"response.output_text.delta\","
                              "\"delta\":\"first\"}\r\n\r\n";
    int length = static_cast<int>(start.size());
    REQUIRE(send(peer.fd, start.c_str(), length, 0) == length);
    REQUIRE(received.get_future().wait_for(5s) == std::future_status::ready);
    // Let the client request the next block while the peer remains open.
    std::this_thread::sleep_for(50ms);
    stop.request_stop();
    REQUIRE(pending.wait_for(3s) == std::future_status::ready);
    CHECK_THROWS_AS(pending.get(), Cancelled);
}
