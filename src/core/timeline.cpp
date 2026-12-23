#include "core/timeline.hpp"
#include "win32/files.hpp"
#include <cmath>

namespace fh {
Timeline::Timeline(const Sink& emit, Json* paper_meta, Clock::time_point origin)
    : emit_(emit), paper_meta_(paper_meta), id_(unique_id()), epoch_ms_(unix_ms()), origin_(origin) {
    epoch_ms_ -= offset() / 1000;
    if (paper_meta_) {
        paper_meta_->emplace("t0", static_cast<double>(epoch_ms_) / 1000);
        paper_meta_->emplace("model_calls", 0);
        paper_meta_->emplace("model_latency_s", 0.0);
        paper_meta_->emplace("throttle_waits", 0);
        paper_meta_->emplace("throttle_wait_s", 0.0);
    }
}

Timeline::~Timeline() {
    // Do not hide the original exception if a storage or output operation fails.
    if (!closed_) try { finish("error"); } catch (...) {}
}

int64_t Timeline::offset() const {
    return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - origin_).count();
}

void Timeline::begin(std::string_view action, Json detail) {
    end();
    phase_ = {{"type", "timing"}, {"submission", id_}, {"seq", ++seq_}, {"turn", turn},
              {"request", request}, {"action", action}, {"origin_unix_ms", epoch_ms_}};
    phase_.update(detail);
    phase_["start_us"] = offset();
}

Json Timeline::respond(IProvider& provider, const Json& body, std::stop_token stop, const Sink& emit) {
    unsigned wire = 1;
    auto start_request = [&] { begin("provider", {{"attempt", wire}}); };
    start_request();
    auto response = provider.respond(body, stop, [&](const Json& event) {
        const auto& type = event.at("type");
        if (type == "provider_first_byte") { mark("first_byte_us"); return; }
        if (type == "text" && event.at("text") != "") mark("first_text_us");
        if (type == "retry") {
            end("retry");
            if (emit) emit(event);
            begin("backoff", {{"attempt", wire}, {"layer",event.value("layer","request")},
                              {"planned_ms", event.at("delay_ms")}, {"http_status", event.value("http_status", 0)}});
            return;
        }
        if (type == "backoff_end") {
            end(stop.stop_requested() ? "interrupted" : "ok");
            if (!stop.stop_requested()) { ++wire; start_request(); }
            return;
        }
        if (emit) emit(event);
    });
    end();
    return response;
}

void Timeline::shell_result(const ShellStats& stats) {
    if (stats.process_us >= 0) {
        phase_["process_us"] = stats.process_us;
        if (stats.tool_us >= 0) phase_["tool_us"] = stats.tool_us;
        if (!stats.failed && !stats.timed_out) phase_["exit_code"] = stats.exit_code;
    }
    end(stats.failed ? "error" : stats.timed_out ? "timeout" : stats.exit_code ? "nonzero" : "ok");
}

void Timeline::mark(const char* key) {
    if (!phase_.is_null() && !phase_.contains(key))
        phase_[key] = offset() - phase_.at("start_us").get<int64_t>();
}

void Timeline::end(std::string_view status) {
    if (phase_.is_null()) return;
    const auto end = offset();
    auto event = std::exchange(phase_, Json{});
    const auto duration = end - event.at("start_us").get<int64_t>();
    event["duration_us"] = duration;
    event["status"] = status;
    if (event.contains("first_text_us"))
        event["after_first_text_us"] = duration - event.at("first_text_us").get<int64_t>();
    const auto& action = event.at("action").get_ref<const std::string&>();
    if (action == "provider") {
        provider_ += duration;
        // Microsoft Agent.account rounds the running total after each successful call.
        // Keep the unrounded interval for every attempt, including failures, in the trace.
        if (paper_meta_ && status == "ok") {
            auto& m = *paper_meta_;
            m["model_calls"] = m.value("model_calls", 0LL) + 1;
            const double seconds = m.value("model_latency_s", 0.0) + static_cast<double>(duration) / 1e6;
            m["model_latency_s"] = std::nearbyint(seconds * 10) / 10;
        }
    }
    if (action == "bash") bash_ += duration;
    if (action == "backoff") {
        backoff_ += duration;
        auto code = event.value("http_status", 0);
        if (code == 429 || (code >= 500 && code < 600)) {
            excluded_ += duration;
            // Agent._backoff records requested sleep, not timer overshoot. Appendix H
            // diagnostics also retain the actual measured interval in upstream_backoff_us.
            if (paper_meta_ && status == "ok") {
                auto& m = *paper_meta_;
                m["throttle_waits"] = m.value("throttle_waits", 0LL) + 1;
                m["throttle_wait_s"] = m.value("throttle_wait_s", 0.0) + event.at("planned_ms").get<double>() / 1000;
            }
        }
    }
    if (duration >= longest_) {
        longest_ = duration;
        slowest_ = action;
        if (event.contains("output_file")) slowest_ += " " + event.at("output_file").get<std::string>();
        slowest_ += " #" + std::to_string(seq_);
    }
    if (emit_) emit_(event);
}

void Timeline::finish(std::string_view status) {
    if (closed_) return;
    closed_ = true;
    end(status);
    const auto total = offset();
    if (emit_) emit_({{"type", "timing_summary"}, {"submission", id_}, {"origin_unix_ms", epoch_ms_},
                      {"status", status}, {"duration_us", total}, {"provider_us", provider_},
                      {"paper_net_us", total - excluded_}, {"upstream_backoff_us", excluded_},
                      {"paper_exec_us", total - excluded_ - provider_}, {"bash_us", bash_}, {"backoff_us", backoff_}, {"net_us", total - backoff_},
                      {"local_us", total - provider_ - bash_ - backoff_},
                      {"slowest", slowest_}, {"slowest_us", longest_}});
}
} // namespace fh
