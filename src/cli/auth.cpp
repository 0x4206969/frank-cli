#include "cli/auth.hpp"
#include "cli/identity.hpp"
#include "cli/secret.hpp"
#include "win32/http.hpp"
#include "win32/files.hpp"
#include <windows.h>
#include <algorithm>
#include <sstream>

namespace fh::cli {
namespace {
constexpr auto resource = "https://api.openai.com/v1";
constexpr auto token_url = "https://auth.openai.com/api/accounts/oauth/token";
constexpr auto direct = "chatgpt.tokens.use.direct";

// Serialize changes across hosts sharing a data folder, including rotating refresh grants.
class ProfileLock {
    HANDLE handle_ = INVALID_HANDLE_VALUE;
public:
    ProfileLock(const fs::path& home, std::stop_token stop = {}) {
        auto path = home / "locks/auth.lock";
        for (int i = 0; i < 100; ++i) {
            if (stop.stop_requested()) throw Cancelled{};
            handle_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                  FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (handle_ != INVALID_HANDLE_VALUE) return;
            if (GetLastError() != ERROR_SHARING_VIOLATION) break;
            Sleep(50);
        }
        throw std::runtime_error("Sign-in storage is busy or unavailable. Try again.");
    }
    ProfileLock(const ProfileLock&) = delete;
    ~ProfileLock() { CloseHandle(handle_); }
};

struct Response { unsigned status; Json data; };
Response exchange(std::string url, std::stop_token stop, const std::string& form = {},
                  const std::string& bearer = {}) {
    http::Client client(std::move(url), bearer, form.empty() ? http::Operation::get_json : http::Operation::post_form);
    std::string buffer;
    auto reply = client.send(form, stop, [&](const http::Reply&, std::string_view bytes) {
        if (buffer.size() + bytes.size() > 4 * 1024 * 1024) throw std::runtime_error("Sign-in response too large.");
        buffer += bytes;
        return false;
    });
    auto result = Json::parse(buffer, nullptr, false);
    return {reply.status, result.is_object() ? std::move(result) : Json::object()};
}

std::string required(const Json& value, const char* field) {
    auto it = value.find(field);
    if (it == value.end() || !it->is_string() || it->get_ref<const std::string&>().empty())
        throw std::runtime_error("Incomplete sign-in record. Please use /login again.");
    return it->get<std::string>();
}

bool allowed(const Json& account) {
    std::istringstream input(account.value("scope", ""));
    for (std::string scope; input >> scope;) if (scope == direct) return true;
    return false;
}

std::string host_uuid() {
    auto id = unique_id();
    return "urn:uuid:" + id.substr(0,8) + "-" + id.substr(8,4) + "-" + id.substr(12,4) + "-"
        + id.substr(16,4) + "-" + id.substr(20);
}

Login describe(const Json& state) {
    Login info;
    info.mode = state.value("mode", "");
    if (info.mode == "chatgpt") {
        const auto& account = state.at("accounts").at(required(state, "selected"));
        info.email = account.value("email", "");
        info.profile = required(account, "profile");
        info.model = account.value("model", "");
        info.enabled = allowed(account) && account.contains("access_token");
    }
    return info;
}

void clear_tokens(Json& account) {
    for (const auto* key : {"id_token", "access_token", "refresh_token", "scope", "expires_at", "model"})
        account.erase(key);
}

void replace_grant(Json& account, const Json& grant, bool refresh) {
    auto type = required(grant, "token_type");
    if (_stricmp(type.c_str(), "Bearer") || !grant.contains("expires_in") ||
        !grant["expires_in"].is_number_integer() || grant["expires_in"] <= 0 || grant["expires_in"] > 86400)
        throw std::runtime_error("Invalid sign-in token response.");
    account["access_token"] = required(grant, "access_token");
    account["expires_at"] = unix_ms() / 1000 + grant["expires_in"].get<int64_t>();
    // A refresh response may omit an unchanged scope (RFC 6749).
    if (!refresh || grant.contains("scope")) account["scope"] = grant.value("scope", "");
    if (refresh || allowed(account) || grant.contains("refresh_token"))
        account["refresh_token"] = required(grant, "refresh_token");
    else account.erase("refresh_token");
}
} // namespace

namespace auth_detail {
Authorization Endpoint::browser(std::string_view host, std::string_view client, std::stop_token stop) {
    return authorize(host, client, stop);
}

Json Endpoint::grant(const std::string& form, std::stop_token stop) {
    auto r = exchange(token_url, stop, form);
    if (r.status == 200) return r.data;
    const auto error = r.data.value("error", Json{});
    const auto code = error.is_object() ? error.value("code", "") : error.is_string() ? error.get<std::string>() : "";
    if (code == "invalid_grant" || code == "invalid_refresh_token" || code == "token_expired" ||
        code == "refresh_token_expired" || code == "refresh_token_invalidated" || code == "refresh_token_reused")
        throw ProviderError("invalid_grant", "ChatGPT sign-in expired. Please use /login again.");
    throw ProviderError("error", "ChatGPT sign-in failed (HTTP " + std::to_string(r.status) + ").");
}

Json Endpoint::identity(const std::string& token, const std::string& client, const std::string& nonce,
                        std::stop_token stop) {
    auto r = exchange("https://auth.openai.com/.well-known/jwks.json", stop);
    if (r.status != 200) throw std::runtime_error("Could not retrieve OpenAI signing keys.");
    return verify_identity(token, client, nonce, r.data, unix_ms() / 1000);
}

static std::vector<std::string> listed_models(const std::string& access, std::stop_token stop) {
    std::vector<std::string> models;
    auto r = exchange("https://api.openai.com/v1/models", stop, {}, access);
    if (r.status == 200 && r.data.contains("models") && r.data["models"].is_array()) {
        for (const auto& model : r.data["models"]) {
            if (model.is_object() && model.value("visibility", "") == "list" && !model.value("slug", "").empty())
                models.push_back(model.at("slug").get<std::string>());
        }
    }
    if (!models.empty()) return models;
    throw std::runtime_error("ChatGPT is connected but no available model was found. Check plan access and retry.");
}

std::string Endpoint::first_model(const std::string& access, std::stop_token stop) {
    return listed_models(access, stop).front();
}

bool Endpoint::revoke(const std::string& refresh, const std::string& client, std::stop_token stop) {
    auto doc = exchange("https://auth.openai.com/.well-known/openid-configuration", stop);
    auto url = doc.data.value("revocation_endpoint", "");
    if (doc.status != 200 || !url.starts_with("https://auth.openai.com/")) return false;
    auto form = "token=" + form_encode(refresh) + "&token_type_hint=refresh_token&client_id=" + form_encode(client);
    auto r = exchange(url, stop, form);
    return r.status == 200;
}

Login sign_in(Endpoint& service, const fs::path& home, bool fresh, std::stop_token stop) {
    std::string host, saved;
    {
        ProfileLock guard(home, stop);
        auto state = load_profile(home);
        if (!state.contains("host")) {
            state["host"] = host_uuid();
            save_profile(home, state);
        }
        host = required(state, "host");
        if (!fresh) saved = state.value("pending_client", state.value("selected", ""));
    }
    // Never hold the file lock while the human uses the browser.
    auto auth = service.browser(host, saved, stop);
    if (auth.client_id.empty() || auth.client_id == "dynamic_agent_client" ||
        (!saved.empty() && saved != auth.client_id))
        throw std::runtime_error("Unexpected ChatGPT registration.");
    ProfileLock guard(home, stop);
    auto state = load_profile(home);
    if (state.value("host", "") != host) throw std::runtime_error("Sign-in storage changed. Please retry.");
    state["pending_client"] = auth.client_id;
    save_profile(home, state);
    auto grant = service.grant("grant_type=authorization_code&client_id=" + form_encode(auth.client_id) +
        "&code=" + form_encode(auth.code) + "&code_verifier=" + form_encode(auth.verifier) +
        "&redirect_uri=" + form_encode(auth.redirect_uri) + "&resource=" + form_encode(resource), stop);
    auto id = required(grant, "id_token");
    auto claims = service.identity(id, auth.client_id, auth.nonce, stop);
    auto subject = required(claims, "sub");
    auto& account = state["accounts"][auth.client_id];
    if (account.is_object() && required(account, "subject") != subject)
        throw std::runtime_error("The signed-in account does not match the saved registration.");
    if (!account.is_object()) account = Json{{"profile", unique_id()}};
    account["subject"] = subject;
    account["email"] = claims.value("email", "");
    account["id_token"] = id;
    replace_grant(account, grant, false);
    account.erase("model");
    state["selected"] = auth.client_id;
    state["mode"] = "chatgpt";
    state.erase("pending_client");
    save_profile(home, state);
    if (allowed(account)) {
        account["model"] = service.first_model(required(account, "access_token"), stop);
        save_profile(home, state);
    }
    return describe(state);
}

std::string access(Endpoint& service, const fs::path& home, const std::string& profile, std::stop_token stop) {
    ProfileLock guard(home, stop);
    auto state = load_profile(home);
    auto info = describe(state);
    if (info.mode != "chatgpt" || info.profile != profile || !info.enabled)
        throw ProviderError("login_required", "ChatGPT access changed. Check /status and /login.");
    auto client = required(state, "selected");
    auto& account = state["accounts"][client];
    if (account.value("expires_at", int64_t{}) <= unix_ms() / 1000 + 90) {
        try {
            auto grant = service.grant("grant_type=refresh_token&client_id=" + form_encode(client) +
                "&refresh_token=" + form_encode(required(account, "refresh_token")) +
                "&resource=" + form_encode(resource), stop);
            // The refresh grant is bound to the verified account. Never change identity on refresh.
            replace_grant(account, grant, true);
            save_profile(home, state);
        } catch (const ProviderError& e) {
            if (e.code == "invalid_grant") {
                clear_tokens(account);
                save_profile(home, state);
            }
            throw;
        }
    }
    if (!allowed(account)) throw ProviderError("login_required", "ChatGPT plan usage is disabled. Use /login.");
    return required(account, "access_token");
}

bool sign_out(Endpoint& service, const fs::path& home, std::stop_token stop) {
    ProfileLock guard(home, stop);
    auto state = load_profile(home);
    bool confirmed = true;
    if (state.contains("accounts")) {
        for (auto& [client, account] : state["accounts"].items()) {
            if (account.contains("refresh_token")) {
                bool ended = false;
                for (int attempt = 0; attempt < 2 && !ended && !stop.stop_requested(); ++attempt) {
                    if (attempt) Sleep(400);
                    try {
                        ended = service.revoke(required(account, "refresh_token"), client, stop);
                    } catch (const std::exception&) { /* Local sign-out must still complete. */ }
                }
                confirmed &= ended;
            }
            clear_tokens(account);
        }
    }
    forget_secret(home);
    state.erase("mode");
    state.erase("pending_client");
    if (!state.empty() || has_profile(home)) save_profile(home, state);
    return confirmed;
}
} // namespace auth_detail

Login login_info(const fs::path& home) {
    return describe(load_profile(home));
}

void remember_key(const fs::path& home, const std::string& key) {
    ProfileLock guard(home);
    auto state = load_profile(home);
    save_secret(home, key);
    state["mode"] = "key";
    save_profile(home, state);
}

Login login_chatgpt(const fs::path& home, bool fresh, std::stop_token stop) {
    auth_detail::Endpoint endpoint;
    return auth_detail::sign_in(endpoint, home, fresh, stop);
}

std::vector<std::string> plan_models(const fs::path& home, std::stop_token stop) {
    auth_detail::Endpoint endpoint;
    auto token = auth_detail::access(endpoint, home, login_info(home).profile, stop);
    return auth_detail::listed_models(token, stop);
}

bool logout(const fs::path& home, std::stop_token stop) {
    auth_detail::Endpoint endpoint;
    return auth_detail::sign_out(endpoint, home, stop);
}

namespace {
class PlanProvider final : public IProvider {
    fs::path home_;
    std::string profile_;
    auth_detail::Endpoint service_;
public:
    PlanProvider(fs::path home, std::string profile) : home_(std::move(home)), profile_(std::move(profile)) {}
    Json respond(const Json& request, std::stop_token stop, const Sink& emit) override {
        auto token = auth_detail::access(service_, home_, profile_, stop);
        return make_provider(resource, std::move(token))->respond(request, stop, emit);
    }
};
} // namespace

std::unique_ptr<IProvider> plan_provider(fs::path home, std::string profile) {
    return std::make_unique<PlanProvider>(std::move(home), std::move(profile));
}
} // namespace fh::cli
