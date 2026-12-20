#pragma once
#include <functional>
#include <stop_token>
#include <string>
#include <string_view>

namespace fh::cli {
struct Authorization {
    std::string code, client_id, verifier, nonce, redirect_uri;
};

std::string form_encode(std::string_view value);
Authorization authorize(std::string_view host_id, std::string_view saved_client_id, std::stop_token stop);

namespace browser_detail {
// The opener is injected so tests exercise the real loopback flow without starting a browser.
Authorization authorize_with(std::string_view host_id, std::string_view saved_client_id, std::stop_token stop,
                             const std::function<void(const std::string&)>& open);
std::string challenge(std::string_view verifier);
} // namespace browser_detail
} // namespace fh::cli
