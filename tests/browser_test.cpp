#include <winsock2.h>
#include "cli/browser.hpp"
#include "fh.hpp"
#include <catch2/catch_test_macros.hpp>
#include <thread>

namespace {
using namespace fh;
using namespace fh::cli;
using namespace fh::cli::browser_detail;
constexpr auto host_id = "urn:uuid:11111111-2222-4333-8444-555555555555";

std::string field(const std::string& url, const std::string& name) {
    auto begin = url.find("&" + name + "=");
    REQUIRE(begin != std::string::npos);
    begin += name.size() + 2;
    return url.substr(begin, url.find('&', begin) - begin);
}

// Use only the ephemeral loopback port, never the authorization server.
std::string callback(const std::string& url, const std::string& query, bool wrong_host = false) {
    auto redirect = field(url, "redirect_uri");
    constexpr std::string_view prefix = "http%3A%2F%2F127.0.0.1%3A";
    REQUIRE(redirect.starts_with(prefix));
    auto port = static_cast<unsigned short>(std::stoi(redirect.substr(prefix.size())));
    auto host = "127.0.0.1:" + std::to_string(port);
    auto request = "GET /auth/callback?" + query + " HTTP/1.1\r\nHost: " +
                   (wrong_host ? "other.invalid" : host) + "\r\n\r\n";
    sockaddr_in server{};
    server.sin_family = AF_INET;
    server.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    server.sin_port = htons(port);
    auto client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    REQUIRE(client != INVALID_SOCKET);
    auto connected = connect(client, reinterpret_cast<sockaddr*>(&server), sizeof(server));
    auto bytes = send(client, request.data(), static_cast<int>(request.size()), 0);
    closesocket(client);
    REQUIRE(connected == 0);
    REQUIRE(bytes == static_cast<int>(request.size()));
    return "http://" + host + "/auth/callback";
}

struct Timeout {
    std::stop_source stop;
    std::jthread watch{[this](std::stop_token token) {
        for (int i = 0; i < 100; ++i) {
            if (token.stop_requested()) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        stop.request_stop();
    }};
};

TEST_CASE("Sign-in encodes reserved characters and uses the RFC 7636 PKCE challenge") {
    CHECK(form_encode("a b+c=%&?~") == "a%20b%2Bc%3D%25%26%3F~");
    CHECK(challenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk") ==
          "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");
}

TEST_CASE_METHOD(Timeout, "Sign-in accepts only the expected loopback state, host, client and PKCE attempt") {
    std::string location, received;
    auto auth = authorize_with(host_id, "", stop.get_token(), [&](const std::string& url) {
        location = url;
        auto state = field(url, "state");
        auto pending = "state=" + state + "&client_id=issued";
        callback(url, pending + "&code=wrong-host", true);
        callback(url, "state=other&error=access_denied");
        callback(url, pending + "&state=other&code=duplicate");
        callback(url, pending + "&code=%2z");
        received = callback(url, pending + "&code=test%2B%2F%3D");
    });
    CHECK(location.starts_with("https://auth.openai.com/api/accounts/authorize?response_type=code&"));
    CHECK(field(location, "client_id") == "dynamic_agent_client");
    CHECK(field(location, "agent_name_hint") == "fhwin");
    CHECK(field(location, "ext_agent_host_id") == form_encode(host_id));
    CHECK(field(location, "scope") ==
          form_encode("openid profile email offline_access resource.invoke chatgpt.tokens.use.direct"));
    CHECK(field(location, "resource") == form_encode("https://api.openai.com/v1"));
    CHECK(field(location, "code_challenge_method") == "S256");
    CHECK(field(location, "code_challenge") == challenge(auth.verifier));
    CHECK(field(location, "state").size() == 43);
    CHECK(auth.verifier.size() == 43);
    CHECK(auth.nonce == field(location, "nonce"));
    CHECK(auth.nonce != field(location, "state"));
    CHECK(auth.client_id == "issued");
    CHECK(auth.code == "test+/=");
    CHECK(auth.redirect_uri == received);
}

TEST_CASE_METHOD(Timeout, "Reauthorization binds the issued client ID and aborts denied or invalid attempts") {
    auto run = [&](std::string_view client, const std::string& result) {
        return authorize_with(host_id, client, stop.get_token(), [&](const std::string& url) {
            if (!client.empty()) {
                CHECK(field(url, "client_id") == form_encode(client));
                CHECK(url.find("agent_name_hint=") == std::string::npos);
            }
            callback(url, "state=" + field(url, "state") + "&" + result);
        });
    };
    CHECK(run("saved", "code=ok").client_id == "saved");
    CHECK_THROWS_AS(run("saved", "code=no&client_id=other"), std::runtime_error);
    CHECK_THROWS_AS(run("", "code=no"), std::runtime_error);
    CHECK_THROWS_AS(run("", "client_id=dynamic_agent_client&code=no"), std::runtime_error);
    CHECK_THROWS_AS(run("saved", "error=access_denied&code=no"), std::runtime_error);
    CHECK_FALSE(stop.stop_requested());
}

TEST_CASE("Cancelling sign-in stops the loopback listener without launching a real browser") {
    std::stop_source stop;
    CHECK_THROWS_AS(authorize_with(host_id, "", stop.get_token(), [&](const auto&) {
        stop.request_stop();
    }), Cancelled);
    CHECK_THROWS_AS(authorize_with(host_id, "", stop.get_token(), [](const auto&) {
        FAIL("Opener called on a cancelled attempt");
    }), Cancelled);
}
} // namespace
