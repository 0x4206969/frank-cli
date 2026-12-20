#include "cli/timings.hpp"
#include <format>

namespace fh::cli {
namespace {
std::string duration(const Json& e, const char* key) {
    auto us = e.at(key).get<int64_t>();
    if (us < 1000) return std::format("{}us", us);
    if (us < 1000000) return std::format("{:.2f}ms", static_cast<double>(us) / 1000);
    return std::format("{:.3f}s", static_cast<double>(us) / 1000000);
}
} // namespace

std::string timing_line(const Json& e) {
    if (e.at("type") == "timing_summary") {
        return std::format("  {} total | provider {} | Bash {} | retry wait {} | host {}\n"
                           "  Slowest: {} ({}) | excluding retry wait: {} | {}\n",
            duration(e, "duration_us"), duration(e, "provider_us"), duration(e, "bash_us"),
            duration(e, "backoff_us"), duration(e, "local_us"), e.at("slowest").get<std::string>(),
            duration(e, "slowest_us"), duration(e, "net_us"), e.at("status").get<std::string>());
    }
    auto label = e.at("action").get<std::string>();
    if (e.contains("attempt")) label += " attempt " + std::to_string(e.at("attempt").get<unsigned>());
    if (e.contains("output_file")) label += " " + e.at("output_file").get<std::string>();
    if (e.contains("description")) label += " — " + e.at("description").get<std::string>();
    if (e.contains("exit_code")) label += " exit " + std::to_string(e.at("exit_code").get<unsigned long>());
    if (e.contains("process_us")) label += " | process " + duration(e, "process_us");
    if (e.at("status") != "ok") label += " [" + e.at("status").get<std::string>() + "]";
    if (e.contains("first_byte_us")) label += " | first byte " + duration(e, "first_byte_us");
    if (e.contains("first_text_us")) label += " | first text " + duration(e, "first_text_us");
    if (e.contains("after_first_text_us")) label += " | after first text " + duration(e, "after_first_text_us");
    if (e.contains("first_output_us")) label += " | first output " + duration(e, "first_output_us");
    return std::format("  #{:<3} +{:>9}  {:>10}  T{} {}\n", e.at("seq").get<unsigned>(),
        duration(e, "start_us"), duration(e, "duration_us"), e.at("turn").get<int64_t>(), label);
}

void read_timeline(const fs::path& session, bool latest, const Sink& show) {
    auto file = session / "log/timeline.jsonl";
    if (!fs::exists(file)) throw std::runtime_error("No recorded timings for this session.");
    auto data = read_file(file);
    std::string_view lines(data);
    // Skip previous submissions without materializing every event in the session.
    if (latest) {
        auto end = lines.find_last_not_of("\r\n");
        if (end != lines.npos) {
            auto last = lines.rfind('\n', end) + 1;
            auto tail = Json::parse(lines.substr(last), nullptr, false);
            if (tail.is_object() && tail.contains("submission")) {
                auto id = tail.at("submission").get<std::string>();
                while (last > 1) {
                    auto previous = lines.rfind('\n', last-2) + 1;
                    if (lines.substr(previous, last-previous).find(id) == lines.npos) break;
                    last = previous;
                }
                lines.remove_prefix(last);
            }
        }
    }
    bool incomplete = false;
    while (!lines.empty()) {
        auto end = lines.find('\n');
        auto row = lines.substr(0, end);
        lines.remove_prefix(end == lines.npos ? lines.size() : end + 1);
        if (row.empty()) continue;
        auto e = Json::parse(row, nullptr, false);
        if (!e.is_object() || (e.value("type", "") != "timing" && e.value("type", "") != "timing_summary")) {
            incomplete = true;
            continue;
        }
        show(e);
    }
    if (incomplete) throw std::runtime_error("Some timing records are incomplete or damaged.");
}
} // namespace fh::cli
