#include "cli/identity.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <algorithm>
#include <cstring>
#include <vector>
#include <catch2/catch_test_macros.hpp>

namespace {
using namespace fh;
using cli::verify_identity;

std::string encode(const UCHAR* bytes, DWORD size) {
    DWORD length = 0;
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    REQUIRE(CryptBinaryToStringA(bytes, size, flags, nullptr, &length));
    std::string result(length, '\0');
    REQUIRE(CryptBinaryToStringA(bytes, size, flags, result.data(), &length));
    result.resize(length);
    std::replace(result.begin(), result.end(), '+', '-');
    std::replace(result.begin(), result.end(), '/', '_');
    while (result.ends_with('=')) result.pop_back();
    return result;
}

std::string part(const Json& value) {
    auto text = value.dump();
    return encode(reinterpret_cast<const UCHAR*>(text.data()), static_cast<DWORD>(text.size()));
}

// Generate one in-memory signing key per fixture. No real account data or network access.
struct Issuer {
    std::unique_ptr<void, decltype(&BCryptDestroyKey)> key{nullptr, BCryptDestroyKey};
    Json jwks;
    Json header{{"alg", "RS256"}, {"kid", "synthetic"}};
    Json claims{{"iss","https://auth.openai.com"}, {"aud","app"}, {"sub","example"},
                {"nonce","session"}, {"iat",1000}, {"exp",2000}};

    Issuer() {
        BCRYPT_KEY_HANDLE raw{};
        REQUIRE(BCryptGenerateKeyPair(BCRYPT_RSA_ALG_HANDLE, &raw, 2048, 0) >= 0);
        key.reset(raw);
        REQUIRE(BCryptFinalizeKeyPair(key.get(), 0) >= 0);
        ULONG size = 0;
        REQUIRE(BCryptExportKey(key.get(), nullptr, BCRYPT_RSAPUBLIC_BLOB, nullptr, 0, &size, 0) >= 0);
        std::vector<UCHAR> blob(size);
        REQUIRE(BCryptExportKey(key.get(), nullptr, BCRYPT_RSAPUBLIC_BLOB, blob.data(), size, &size, 0) >= 0);
        BCRYPT_RSAKEY_BLOB info{};
        std::memcpy(&info, blob.data(), sizeof(info));
        auto e = blob.data() + sizeof(info);
        Json pub{{"kty","RSA"}, {"kid","synthetic"}, {"use","sig"}, {"alg","RS256"},
                 {"n", encode(e + info.cbPublicExp, info.cbModulus)}, {"e", encode(e, info.cbPublicExp)}};
        jwks["keys"] = Json::array({pub});
    }

    std::string sign(const Json& payload) {
        auto data = part(header) + "." + part(payload);
        UCHAR digest[32];
        REQUIRE(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(data.data()),
                           static_cast<ULONG>(data.size()), digest, sizeof(digest)) >= 0);
        BCRYPT_PKCS1_PADDING_INFO padding{BCRYPT_SHA256_ALGORITHM};
        UCHAR signature[256];
        ULONG size = 0;
        REQUIRE(BCryptSignHash(key.get(), &padding, digest, sizeof(digest), signature,
                               sizeof(signature), &size, BCRYPT_PAD_PKCS1) >= 0);
        return data + "." + encode(signature, size);
    }
};

TEST_CASE_METHOD(Issuer, "OpenAI identity validates signed claims, audience, and the login nonce") {
    auto signed_id = sign(claims);
    CHECK(verify_identity(signed_id, "app", "session", jwks, 1500) == claims);
    CHECK_THROWS_AS(verify_identity(signed_id, "other", "session", jwks, 1500), std::runtime_error);
    CHECK_THROWS_AS(verify_identity(signed_id, "app", "invalid", jwks, 1500), std::runtime_error);
    CHECK_THROWS_AS(verify_identity(signed_id, "app", "session", jwks, 2000), std::runtime_error);
    CHECK_THROWS_AS(verify_identity(signed_id, "app", "session", jwks, 990), std::runtime_error);
    for (auto name : {"sub", "iss", "iat", "exp", "nonce", "aud"}) {
        auto missing = claims;
        missing.erase(name);
        auto token = sign(missing);
        CHECK_THROWS_AS(verify_identity(token, "app", "session", jwks, 1500), std::runtime_error);
    }
    claims.erase("nonce");
    claims["aud"] = Json::array({"app", "second"});
    claims["azp"] = "app";
    auto refresh = sign(claims);
    CHECK(verify_identity(refresh, "app", "", jwks, 1500) == claims);
    const Json invalid_claims{{"iss", "https://auth.openai.com/"}, {"sub", " "},
                              {"azp", "other"}, {"nbf", 1800}, {"iat", "yesterday"}};
    for (auto [name, value] : invalid_claims.items()) {
        auto invalid = claims;
        invalid[name] = value;
        auto token = sign(invalid);
        CHECK_THROWS_AS(verify_identity(token, "app", "", jwks, 1500), std::runtime_error);
    }
}

TEST_CASE_METHOD(Issuer, "OpenAI identity rejects corrupted signatures and untrusted key selection") {
    auto token = sign(claims);
    auto verify = [&](std::string_view input) { return verify_identity(input, "app", "session", jwks, 1500); };
    auto corrupted = token;
    auto& byte = corrupted[corrupted.rfind('.') + 1];
    byte = byte == 'a' ? 'b' : 'a';
    CHECK_THROWS_AS(verify(corrupted), std::runtime_error);
    CHECK_THROWS_AS(verify("malformed"), std::runtime_error);
    CHECK_THROWS_AS(verify("a.b.c"), std::runtime_error);
    CHECK_THROWS_AS(verify(token + "."), std::runtime_error);
    CHECK_THROWS_AS(verify(token + "="), std::runtime_error);
    header["alg"] = "none";
    auto wrong_alg = sign(claims);
    CHECK_THROWS_AS(verify(wrong_alg), std::runtime_error);
    auto pub = jwks.at("keys")[0];
    for (auto name : {"kid", "use", "alg", "kty", "n", "e"}) {
        jwks["keys"][0] = pub;
        jwks["keys"][0][name] = "invalid";
        CHECK_THROWS_AS(verify(token), std::runtime_error);
    }
    jwks["keys"] = Json::array({pub, pub});
    CHECK_THROWS_AS(verify(token), std::runtime_error);
}
} // namespace
