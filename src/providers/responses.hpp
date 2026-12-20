#pragma once

#include "fh.hpp"
#include <map>

namespace fh::responses {

// Incremental SSE decoder. Only a terminal event makes any function calls valid.
class Stream {
public:
    explicit Stream(Sink emit) : emit_(std::move(emit)) {}
    bool feed(std::string_view bytes);
    Json finish();

private:
    Sink emit_;
    std::string line_, event_, data_;
    bool cr_{}, first_{true}, refusal_{};
    std::map<int, Json> items_;
    Json result_;

    void line();
    void dispatch();
};

Json decode_json(std::string_view body);
ProviderError classify_error(unsigned status, const Json& error);

} // namespace fh::responses
