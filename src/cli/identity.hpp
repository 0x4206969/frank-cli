#pragma once

#include "fh.hpp"
#include <cstdint>

namespace fh::cli {
// Supply the issuer's HTTPS key set. Only a refresh may omit the expected nonce.
Json verify_identity(std::string_view id_token, std::string_view client_id, std::string_view nonce,
                     const Json& jwks, int64_t unix_seconds);
} // namespace fh::cli
