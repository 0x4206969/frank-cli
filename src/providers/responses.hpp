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
    Json finish_json(std::string_view body);
    bool refused() const { return refusal_; }

private:
    Sink emit_;
    std::string line_, event_, data_;
    bool cr_{}, first_{true}, refusal_{};
    bool summary_open_{};
    struct Summary {
        std::string text;
        bool complete{};
        void confirm(std::string snapshot);
    };
    struct Summaries {
        std::string id;
        size_t next{};
        std::map<size_t, Summary> parts;
        void collect(const Json& item);
    };
    // Pending parts move into the output item they belong to. Replacing an
    // indexed item then replaces all its parts, including deleted ones.
    std::map<size_t, Summaries> pending_;
    void summary_event(const Json& packet, std::string_view kind);
    Summaries take_summaries(const Json& item, size_t position);
    void publish(const Summaries& summaries) const;
    struct Item { bool indexed; Json value; Summaries summaries; };
    // Equal positions retain arrival order. Only explicit indices are identities.
    std::multimap<size_t, Item> items_;
    Json result_;

    void line();
    void dispatch();
};

Json decode_json(std::string_view body);
ProviderError classify_error(unsigned status, const Json& error);

} // namespace fh::responses
