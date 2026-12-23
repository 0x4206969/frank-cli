#pragma once

#include "fh.hpp"
#include <map>
#include <vector>

namespace fh::responses {

// Incremental SSE decoder. Only a terminal event makes any function calls valid.
class Stream {
public:
    explicit Stream(Sink emit) : emit_(std::move(emit)) {}
    bool feed(std::string_view bytes);
    Json finish();
    bool refused() const { return refusal_; }

private:
    Sink emit_;
    std::string line_, event_, data_;
    bool cr_{}, first_{true}, refusal_{};
    bool summary_open_{};
    std::string summary_;
    size_t summary_chars_{};
    std::vector<std::string> completed_summaries_;
    struct Item { bool indexed; Json value; };
    // Equal positions retain arrival order. Only explicit indices are identities.
    std::multimap<size_t, Item> items_;
    Json result_;

    void line();
    void dispatch();
};

Json decode_json(std::string_view body);
ProviderError classify_error(unsigned status, const Json& error);

} // namespace fh::responses
