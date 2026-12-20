#pragma once
#include <vector>
#include "fh.hpp"
#include "cli/browser.hpp"

namespace fh::cli {
struct Login {
    std::string mode, profile, email, model;
    bool enabled{};
};
std::vector<std::string> plan_models(const fs::path& home, std::stop_token stop);
Login login_info(const fs::path& home);
void remember_key(const fs::path& home, const std::string& key);
bool logout(const fs::path& home, std::stop_token stop);
Login login_chatgpt(const fs::path& home, bool fresh, std::stop_token stop);
std::unique_ptr<IProvider> plan_provider(fs::path home, std::string profile);

namespace auth_detail {
// Only synthetic test exchanges substitute these boundaries.
struct Endpoint {
    virtual ~Endpoint() = default;
    virtual Authorization browser(std::string_view host, std::string_view client, std::stop_token stop);
    virtual Json grant(const std::string& form, std::stop_token stop);
    virtual Json identity(const std::string& token, const std::string& client, const std::string& nonce,
                          std::stop_token stop);
    virtual std::string first_model(const std::string& access, std::stop_token stop);
    virtual bool revoke(const std::string& refresh, const std::string& client, std::stop_token stop);
};
Login sign_in(Endpoint& service, const fs::path& home, bool fresh, std::stop_token stop);
std::string access(Endpoint& service, const fs::path& home, const std::string& profile, std::stop_token stop);
bool sign_out(Endpoint& service, const fs::path& home, std::stop_token stop);
} // namespace auth_detail
} // namespace fh::cli
