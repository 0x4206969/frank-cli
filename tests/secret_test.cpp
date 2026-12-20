#include "cli/secret.hpp"
#include "win32/files.hpp"
#include <catch2/catch_test_macros.hpp>

namespace {
using namespace fh;
using namespace fh::cli;

struct TestLogin {
    const fs::path home = fs::temp_directory_path() / ("fh-login-" + unique_id());
    const std::string key = "synthetic-only-key-0123456789";
    const std::string token = "synthetic-only-profile-9876543210";
    const Json profile = {{"test_token", token}, {"label", "Test Ω"}, {"expires", 123}};

    TestLogin() {
        REQUIRE(fs::create_directory(home));
    }

    ~TestLogin() {
        std::error_code ec;
        fs::remove_all(home, ec);
    }
};

TEST_CASE_METHOD(TestLogin, "Windows protects separate key and sign-in records at rest", "[login]") {
    CHECK_FALSE(has_secret(home));
    CHECK_FALSE(has_profile(home));
    CHECK(load_secret(home).empty());
    CHECK(load_profile(home) == Json::object());
    save_secret(home, key);
    save_profile(home, profile);
    CHECK(has_secret(home));
    CHECK(has_profile(home));
    CHECK(load_secret(home) == key);
    CHECK(load_profile(home) == profile);

    size_t files = 0;
    for (const auto& file : fs::directory_iterator(home)) {
        auto raw = read_file(file.path());
        CHECK_FALSE(raw.empty());
        CHECK(raw.find(key) == std::string::npos);
        CHECK(raw.find(token) == std::string::npos);
        ++files;
    }
    CHECK(files == 2);

    save_secret(home, key + "-replaced");
    CHECK(load_secret(home) == key + "-replaced");
    CHECK(load_profile(home) == profile);
    forget_secret(home);
    forget_secret(home);
    CHECK_FALSE(has_secret(home));
    CHECK(load_profile(home) == profile);
    forget_profile(home);
    forget_profile(home);
    CHECK(fs::is_empty(home));
}

TEST_CASE_METHOD(TestLogin, "Login rejects malformed credentials without overwriting existing ones", "[login]") {
    save_secret(home, key);
    save_profile(home, profile);
    CHECK_THROWS(save_secret(home, ""));
    CHECK_THROWS(save_secret(home, key + "\r\n"));
    CHECK_THROWS(save_secret(home, std::string(4097, 'x')));
    CHECK_THROWS(save_profile(home, Json::array()));
    CHECK(load_secret(home) == key);
    CHECK(load_profile(home) == profile);
}

TEST_CASE_METHOD(TestLogin, "Login treats unreadable and mismatched records as errors", "[login]") {
    save_secret(home, key);
    save_profile(home, profile);
    const auto key_file = home / "openai.dpapi";
    const auto profile_file = home / "chatgpt.dpapi";
    const auto encrypted_key = read_file(key_file);
    atomic_write(key_file, read_file(profile_file));
    atomic_write(profile_file, encrypted_key);
    CHECK_THROWS(load_secret(home));
    CHECK_THROWS(load_profile(home));
    atomic_write(key_file, "damaged");
    atomic_write(profile_file, "");
    CHECK_THROWS(load_secret(home));
    CHECK_THROWS(load_profile(home));
    forget_secret(home);
    forget_profile(home);
    CHECK(fs::is_empty(home));
}
} // namespace
