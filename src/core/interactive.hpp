#pragma once
#include "core/agent.hpp"

namespace fh {
struct RequestPrompt {
    std::string instructions;
    bool progress;
};
// Session files store only the base. Inspect and send the same request-time additions.
RequestPrompt request_prompt(const Options& opts);

class ProgressReminder {
    Clock::time_point since_;
    unsigned silent_ = 0, sent_ = 0;
public:
    explicit ProgressReminder(Clock::time_point now) : since_(now) {}
    void observe(std::string_view text, Clock::time_point now);
    std::string_view note(Clock::time_point now);
};
} // namespace fh
