#include "cli/identity.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <algorithm>
#include <cstring>
#include <vector>

namespace fh::cli {
namespace {
[[noreturn]] void reject() {
    // Neither malformed claims nor a JSON parser diagnostic should reach the terminal.
    throw std::runtime_error("Could not verify the OpenAI ID token. Check the system clock and sign in again.");
}

std::string_view field(const Json& item, const char* name) {
    auto it = item.find(name);
    if (it == item.end() || !it->is_string()) reject();
    const auto& text = it->get_ref<const std::string&>();
    if (text.find_first_not_of(" \r\n\t") == std::string::npos || text.find('\0') != text.npos) reject();
    return text;
}

std::vector<UCHAR> decode(std::string_view encoded) {
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    if (encoded.empty() || encoded.size() > 128 * 1024 || encoded.size() % 4 == 1 ||
        encoded.find_first_not_of(alphabet) != encoded.npos) reject();
    // Require canonical unpadded base64url, including any unused low bits.
    auto last = alphabet.find(encoded.back());
    if ((encoded.size() % 4 == 2 && (last & 15)) || (encoded.size() % 4 == 3 && (last & 3))) reject();
    std::string raw(encoded);
    std::replace(raw.begin(), raw.end(), '-', '+');
    std::replace(raw.begin(), raw.end(), '_', '/');
    while (raw.size() % 4) raw += '=';
    DWORD length = static_cast<DWORD>(raw.size());
    std::vector<UCHAR> bytes(length);
    if (!CryptStringToBinaryA(raw.data(), length, CRYPT_STRING_BASE64, bytes.data(), &length, nullptr, nullptr))
        reject();
    bytes.resize(length);
    return bytes;
}

Json decode_object(std::string_view encoded) {
    auto bytes = decode(encoded);
    auto obj = Json::parse(bytes, nullptr, false);
    if (!obj.is_object()) reject();
    return obj;
}

const Json& signing_key(const Json& jwks, std::string_view kid) {
    if (!jwks.contains("keys") || !jwks.at("keys").is_array()) reject();
    const Json* selected = nullptr;
    for (const auto& key : jwks.at("keys")) {
        if (!key.contains("kid") || !key.at("kid").is_string() ||
            key.at("kid").get_ref<const std::string&>() != kid) continue;
        if (selected || field(key, "kty") != "RSA" ||
            (key.contains("alg") && field(key, "alg") != "RS256") ||
            (key.contains("use") && field(key, "use") != "sig")) reject();
        if (key.contains("key_ops")) {
            const auto& ops = key.at("key_ops");
            if (!ops.is_array() || std::find(ops.begin(), ops.end(), "verify") == ops.end()) reject();
        }
        selected = &key;
    }
    if (!selected) reject();
    return *selected;
}

void verify_signature(std::string_view input, std::string_view signature, const Json& key) {
    auto e = decode(field(key, "e"));
    auto n = decode(field(key, "n"));
    auto sig = decode(signature);
    if (e.size() > 8 || e.front() == 0 || n.size() < 256 || n.size() > 2048 ||
        n.front() < 0x80 || n.size() != sig.size()) reject();
    // CNG expects the exponent followed by the modulus, both big-endian as in the JWK.
    BCRYPT_RSAKEY_BLOB info{BCRYPT_RSAPUBLIC_MAGIC, static_cast<ULONG>(n.size() * 8),
                            static_cast<ULONG>(e.size()), static_cast<ULONG>(n.size()), 0, 0};
    std::vector<UCHAR> blob(sizeof(info));
    std::memcpy(blob.data(), &info, sizeof(info));
    blob.insert(blob.end(), e.begin(), e.end());
    blob.insert(blob.end(), n.begin(), n.end());
    BCRYPT_KEY_HANDLE raw{};
    if (BCryptImportKeyPair(BCRYPT_RSA_ALG_HANDLE, nullptr, BCRYPT_RSAPUBLIC_BLOB, &raw, blob.data(),
                            static_cast<ULONG>(blob.size()), 0) < 0) reject();
    std::unique_ptr<void, decltype(&BCryptDestroyKey)> handle(raw, BCryptDestroyKey);
    UCHAR digest[32];
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(input.data())),
                   static_cast<ULONG>(input.size()), digest, sizeof(digest)) < 0) reject();
    BCRYPT_PKCS1_PADDING_INFO padding{BCRYPT_SHA256_ALGORITHM};
    if (BCryptVerifySignature(handle.get(), &padding, digest, sizeof(digest), sig.data(),
                              static_cast<ULONG>(sig.size()), BCRYPT_PAD_PKCS1) < 0) reject();
}

int64_t timestamp(const Json& claims, const char* name) {
    auto it = claims.find(name);
    if (it == claims.end() || !it->is_number_integer() || it->get<int64_t>() < 0) reject();
    return it->get<int64_t>();
}

void check_audience(const Json& claims, std::string_view client) {
    if (client.empty() || !claims.contains("aud")) reject();
    const auto& aud = claims.at("aud");
    if (aud.is_array()) {
        if (std::find(aud.begin(), aud.end(), Json(client)) == aud.end() ||
            !std::all_of(aud.begin(), aud.end(), [](const Json& value) { return value.is_string(); }) ||
            (aud.size() > 1 && !claims.contains("azp"))) reject();
    } else if (field(claims, "aud") != client) reject();
    if (claims.contains("azp") && field(claims, "azp") != client) reject();
}
} // namespace

Json verify_identity(std::string_view id_token, std::string_view client_id, std::string_view nonce,
                     const Json& jwks, int64_t unix_seconds) {
    if (id_token.size() > 128 * 1024) reject();
    auto first = id_token.find('.');
    auto last = id_token.rfind('.');
    if (first == last || id_token.find('.', first + 1) != last) reject();
    auto header = decode_object(id_token.substr(0, first));
    if (field(header, "alg") != "RS256" || header.contains("crit") || header.contains("b64")) reject();
    const auto& key = signing_key(jwks, field(header, "kid"));
    verify_signature(id_token.substr(0, last), id_token.substr(last + 1), key);
    auto claims = decode_object(id_token.substr(first + 1, last - first - 1));
    if (field(claims, "iss") != "https://auth.openai.com") reject();
    field(claims, "sub");
    check_audience(claims, client_id);
    auto issued = timestamp(claims, "iat");
    auto expires = timestamp(claims, "exp");
    if (expires <= unix_seconds || expires <= issued || issued - 5 > unix_seconds ||
        (claims.contains("nbf") && timestamp(claims, "nbf") - 5 > unix_seconds)) reject();
    if (!nonce.empty()) {
        auto actual = field(claims, "nonce");
        if (actual.size() != nonce.size()) reject();
        int mismatch = 0;
        for (size_t i = 0; i < nonce.size(); ++i) mismatch |= actual[i] ^ nonce[i];
        if (mismatch) reject();
    }
    return claims;
}
} // namespace fh::cli
