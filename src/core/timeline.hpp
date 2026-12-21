#pragma once
#include "core/agent.hpp"

namespace fh {
// Single-threaded, non-overlapping phases of one submission. Use wall time
// only to anchor the trace; all intervals share one monotonic origin.
class Timeline {
    const Sink& emit_;
    Json* paper_meta_;
    std::string id_;
    int64_t epoch_ms_;
    Clock::time_point origin_;
    Json phase_;
    int64_t longest_ = 0, provider_ = 0, bash_ = 0, backoff_ = 0;
    std::string slowest_;
    int64_t excluded_ = 0;
    unsigned seq_ = 0;
    bool closed_ = false;
    int64_t offset() const;
public:
    explicit Timeline(const Sink& emit, Json* paper_meta = nullptr, Clock::time_point origin = Clock::now());
    ~Timeline();
    int64_t turn = 0;
    unsigned request = 0;
    void begin(std::string_view action, Json detail = Json::object());
    Json respond(IProvider& provider, const Json& body, std::stop_token stop, const Sink& forward);
    void shell_result(const ShellStats& stats);
    void mark(const char* key);
    void end(std::string_view status = "ok");
    void finish(std::string_view status);
};
} // namespace fh
