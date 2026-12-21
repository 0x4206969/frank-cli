#pragma once

#include "fh.hpp"
#include <optional>

namespace fh::http {

struct Reply {
    unsigned status{};
    std::optional<unsigned> retry_after_ms;
    bool json{};
};

struct TransientError : ProviderError {
    explicit TransientError(std::string message) : ProviderError("error", std::move(message)) {}
};

// Return true after a terminal event, even when the server holds the socket open.
using Consumer = std::function<bool(const Reply&, std::string_view)>;
enum class Operation { responses, messages, chat, get_json, post_form };

class Client {
public:
    Client(std::string api_base, std::string api_key, Operation op = Operation::responses);
    ~Client();
    Reply send(const std::string& body, std::stop_token stop, const Consumer& consume);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace fh::http
