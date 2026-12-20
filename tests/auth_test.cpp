#include "cli/auth.hpp"
#include "cli/secret.hpp"
#include "cli/settings.hpp"
#include "win32/files.hpp"
#include <catch2/catch_test_macros.hpp>

namespace {
using namespace fh;
using namespace fh::cli;

struct Fixture : auth_detail::Endpoint {
    fs::path home = fs::temp_directory_path() / ("fh-auth-" + unique_id());
    Args args;
    std::string first_host, issued = "client-fixture", sub = "sub-fixture";
    std::string scope = "openid email chatgpt.tokens.use.direct offline_access";
    bool fail = false, remote = true;
    int refreshes = 0, grants = 0, discoveries = 0, revocations = 0;
    Fixture() {
        private_home(home);
        args.home = home;
    }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(home, ec);
    }
    Authorization browser(std::string_view host, std::string_view client, std::stop_token) override {
        if (first_host.empty()) first_host = host;
        CHECK(first_host == host);
        CHECK(host.starts_with("urn:uuid:"));
        CHECK(host.size() == 45);
        if (!client.empty()) CHECK(client == issued);
        return {"code/1", issued, "verifier", "nonce", "http://127.0.0.1:1234/auth/callback"};
    }
    Json grant(const std::string& form, std::stop_token) override {
        CHECK(form.find("client_id=" + issued) != std::string::npos);
        CHECK(form.find("resource=https%3A%2F%2Fapi.openai.com%2Fv1") != std::string::npos);
        if (form.starts_with("grant_type=refresh_token")) {
            ++refreshes;
            if (fail) throw ProviderError("invalid_grant", "Expired.");
            CHECK(form.find("refresh_token=renew-1") != std::string::npos);
            return {{"access_token","access-2"},{"token_type","Bearer"},{"expires_in",3600},{"refresh_token","renew-2"}};
        }
        ++grants;
        CHECK(form.find("code=code%2F1") != std::string::npos);
        CHECK(form.find("code_verifier=verifier") != std::string::npos);
        return {{"access_token","access-1"},{"token_type","Bearer"},{"scope",scope},{"refresh_token","renew-1"},
                {"expires_in",3600},{"id_token","test-identity"}};
    }
    Json identity(const std::string& id, const std::string& client, const std::string& nonce,
                  std::stop_token) override {
        CHECK(id == "test-identity");
        CHECK(client == issued);
        CHECK(nonce == "nonce");
        return {{"sub",sub},{"email","test@example.invalid"}};
    }
    std::string first_model(const std::string& access, std::stop_token) override {
        ++discoveries;
        CHECK(access == "access-1");
        return "fixture-model";
    }
    bool revoke(const std::string& refresh, const std::string& client, std::stop_token) override {
        ++revocations;
        CHECK(refresh.starts_with("renew-"));
        CHECK(client == issued);
        return remote;
    }
    void expire() {
        auto state = load_profile(home);
        state["accounts"][issued]["expires_at"] = 1;
        save_profile(home, state);
    }
    Login connect() { return auth_detail::sign_in(*this, home, false, {}); }
};

TEST_CASE_METHOD(Fixture, "Plan login binds registration, model, session and refresh to the same profile") {
    auto info = connect();
    REQUIRE(info.enabled);
    CHECK(login_info(home).email == "test@example.invalid");
    auto dir = home / "sessions/test";
    auto cfg = settings(args, dir, false);
    CHECK(cfg.opts.chatgpt);
    CHECK(cfg.opts.model == "fixture-model");
    CHECK_FALSE(cfg.opts.prices);
    CHECK(cfg.api_key.empty());
    create_session(cfg, home, "test");
    CHECK(read_file(dir / "config.json").find("access-1") == std::string::npos);
    CHECK(settings(args, dir, true).profile == info.profile);
    CHECK(auth_detail::access(*this, home, info.profile, {}) == "access-1");
    CHECK(refreshes == 0);
    expire();
    CHECK(auth_detail::access(*this, home, info.profile, {}) == "access-2");
    CHECK(auth_detail::access(*this, home, info.profile, {}) == "access-2");
    CHECK(refreshes == 1);
    CHECK(load_profile(home)["accounts"][issued]["refresh_token"] == "renew-2");
    REQUIRE(auth_detail::sign_out(*this, home, {}));
    CHECK(revocations == 1);
    CHECK(load_profile(home).dump().find("renew-2") == std::string::npos);
    CHECK_THROWS(auth_detail::access(*this, home, info.profile, {}));
    CHECK(connect().profile == info.profile);
}

TEST_CASE_METHOD(Fixture, "A grant without direct usage never falls back to API billing") {
    scope = "openid email chatgpt.tokens.use.direct.extra";
    auto info = connect();
    CHECK_FALSE(info.enabled);
    CHECK(discoveries == 0);
    CHECK_THROWS(settings(args, home / "sessions/not-created", false));
    CHECK_THROWS(auth_detail::access(*this, home, info.profile, {}));
}

TEST_CASE_METHOD(Fixture, "A different subject cannot overwrite an existing ChatGPT registration") {
    auto first = connect();
    sub = "another-subject";
    REQUIRE_THROWS(connect());
    CHECK(login_info(home).profile == first.profile);
    CHECK(load_profile(home)["accounts"][issued]["subject"] == "sub-fixture");
}

TEST_CASE_METHOD(Fixture, "Unusable refresh grants clear only the token set and allow a new login") {
    auto first = connect();
    expire();
    fail = true;
    CHECK_THROWS(auth_detail::access(*this, home, first.profile, {}));
    CHECK_FALSE(login_info(home).enabled);
    CHECK_FALSE(load_profile(home)["accounts"][issued].contains("access_token"));
    CHECK(connect().profile == first.profile);
}

TEST_CASE_METHOD(Fixture, "Only the default service can use a saved login") {
    const auto session = home / "sessions/example";
    remember_key(home, "synthetic-only");
    CHECK(settings(args, session, false).api_key == "synthetic-only");
    args.flags["api_base"] = "https://gateway.example.invalid/v1";
    CHECK(settings(args, session, false).api_key.empty());
    connect();
    auto cfg = settings(args, session, false);
    CHECK_FALSE(cfg.opts.chatgpt);
    CHECK(cfg.api_key.empty());
    remote = false;
    CHECK_FALSE(auth_detail::sign_out(*this, home, {}));
    CHECK(revocations == 2);
    CHECK_FALSE(has_secret(home));
    CHECK(login_info(home).mode.empty());
}
} // namespace
