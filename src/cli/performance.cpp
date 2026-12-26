#include "cli/performance.hpp"
#include "cli/terminal.hpp"
#include "cli/timings.hpp"
#include "core/context.hpp"
#include "core/workspace.hpp"
#include "win32/files.hpp"
#include <algorithm>
#include <format>
#include <map>

namespace fh::cli {
Json performance(const fs::path& session) {
    struct Stats { int64_t total = 0, count = 0, peak = 0; };
    std::map<std::string, Stats> actions;
    std::vector<Json> top;
    size_t submissions = 0, incomplete = 0;
    int64_t elapsed = 0, measured = 0;
    std::string pending;
    read_timeline(session, false, [&](const Json& event) {
        auto id = event.at("submission").get<std::string>();
        if (!pending.empty() && id != pending) ++incomplete;
        pending = id;
        auto us = event.at("duration_us").get<int64_t>();
        if (event.at("type") == "timing_summary") {
            elapsed += us;
            ++submissions;
            pending.clear();
            return;
        }
        auto name = event.at("action").get<std::string>();
        auto& stat = actions[name];
        ++stat.count;
        stat.total += us;
        stat.peak = std::max(us,stat.peak);
        measured += us;
        // Most events cannot enter the slowest five. Avoid building JSON for them.
        if (top.size() == 5 && us <= top.back().at("duration_us")) return;
        auto pos = std::upper_bound(top.begin(),top.end(),us,[](int64_t value,const Json& row) {
            return value > row.at("duration_us");
        });
        top.insert(pos,Json{{"action",name},{"duration_us",us},{"submission",id},{"seq",event.at("seq")}});
        if (top.size() > 5) top.pop_back();
    });
    if (!pending.empty()) ++incomplete;
    auto rows = Json::array();
    for (auto& [name,s] : actions)
        rows.push_back({{"action",name},{"count",s.count},{"duration_us",s.total},{"max_us",s.peak},
                        {"percent",measured ? 100.0*static_cast<double>(s.total)/static_cast<double>(measured) : 0.0}});
    std::sort(rows.begin(),rows.end(),[](const Json& a,const Json& b){ return a.at("duration_us") > b.at("duration_us"); });
    auto meta = Json::parse(read_file(session / ".state/meta.json"));
    return {{"session",utf8(session.filename())},{"cost_known",meta.value("cost_known",false)},{"cost_usd",meta.value("cost_usd",0.0)},
            {"submissions",submissions},{"incomplete",incomplete},{"elapsed_us",elapsed},{"measured_us",measured},
            {"actions",rows},{"slowest",top},{"input_tokens",meta.value("input_tokens",0LL)},
            {"cached_tokens",meta.value("cached_tokens",0LL)},{"output_tokens",meta.value("output_tokens",0LL)}};
}
std::string format_performance(const Json& r) {
    auto in = r.at("input_tokens").get<int64_t>(), cached = r.at("cached_tokens").get<int64_t>();
    auto text = std::format("Session performance: {} complete, {} partial | {:.3f}s complete wall time\n"
        "Usage: {} in, {} out, {} cached ({:.1f}%)\n  Action                 Count    Total ms      Peak ms   % measured\n",
        r.at("submissions").get<size_t>(),r.at("incomplete").get<size_t>(),r.at("elapsed_us").get<double>()/1e6,
        in,r.at("output_tokens").get<int64_t>(),cached,in ? 100.0*static_cast<double>(cached)/static_cast<double>(in) : 0.0);
    for (auto& row : r.at("actions"))
        text += std::format("  {:<22} {:5} {:11.2f} {:12.2f} {:9.1f}%\n",row.at("action").get<std::string>(),
            row.at("count").get<int64_t>(),row.at("duration_us").get<double>()/1000,row.at("max_us").get<double>()/1000,
            row.at("percent").get<double>());
    text += "Slowest actions (submission / step)\n";
    for (auto& row : r.at("slowest"))
        text += std::format("  {} / #{}  {}  {:.2f}ms\n",row.at("submission").get<std::string>().substr(0,8),
            row.at("seq").get<size_t>(),row.at("action").get<std::string>(),row.at("duration_us").get<double>()/1000);
    return text;
}

namespace {
struct Scratch {
    fs::path path, cleanup;
    explicit Scratch(const fs::path& home)
        : path(home / ("bench-"+unique_id())), cleanup(extended_local_path(path)) {
        if (!fs::create_directory(path)) throw std::runtime_error("Cannot create benchmark workspace.");
    }
    ~Scratch() { std::error_code ec; fs::remove_all(cleanup,ec); }
};
Json measure(const std::function<void()>& action) {
    std::vector<int64_t> samples;
    action(); // warm-up, not a sample
    for (int i = 0; i < 9; ++i) {
        auto start = Clock::now();
        action();
        samples.push_back(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count());
    }
    auto sorted = samples;
    std::sort(sorted.begin(),sorted.end());
    return {{"median_us",sorted[4]},{"max_us",sorted.back()},{"samples_us",samples}};
}
}

Json regressions(const Json& baseline, const Json& measured) {
    if (baseline.at("suite") != measured.at("suite") || baseline.at("cases").size() != measured.at("cases").size())
        throw std::runtime_error("Incompatible benchmark baseline. Save a new one.");
    auto failures = Json::array();
    for (const auto& [name,row] : measured.at("cases").items()) {
        auto previous = baseline.at("cases").at(name).at("median_us").get<double>();
        auto latest = row.at("median_us").get<double>();
        if (latest > previous*1.25 && latest-previous > 250)
            failures.push_back({{"case",name},{"baseline_us",previous},{"current_us",latest}});
    }
    return failures;
}

Json benchmark(const Args& a) {
    auto baseline = a.home / (a.direct_bash ? "benchmark-direct-v1.json" : "benchmark-v1.json");
    if (a.benchmark_check && !fs::exists(baseline)) throw std::runtime_error("Run benchmark --baseline on this machine first.");
    Scratch tmp(a.home);
    auto repo = tmp.path / "project", home = tmp.path / "private";
    private_home(home);
    ensure_dir(repo);
    std::string block(65536,'x');
    for (int i = 0; i < 32; ++i) atomic_write(repo / std::to_string(i),block + std::to_string(i));
    auto shell_dir = tmp.path / "shell";
    auto shell = make_shell(configured_bash(a),repo,shell_dir,"",a.direct_bash);
    Json cases;
    cases["bash_startup"] = measure([&] {
        ShellStats stats;
        shell->run(":",10,shell_dir / "log/outputs" / unique_id(),{},{},&stats);
        if (stats.failed || stats.timed_out || stats.exit_code) throw std::runtime_error("Bash benchmark failed.");
    });
    cases["atomic_64k"] = measure([&] {
        atomic_write(tmp.path / "test",block);
        if (read_file(tmp.path / "test") != block) throw std::runtime_error("File round trip failed.");
    });
    Workspace ws(home,repo,"benchmark");
    cases["snapshot_32_files"] = measure([&] { ws.save(); });
    Json items = Json::array();
    for (int i = 0; i < 64; ++i) items.push_back({{"type","function_call_output"},{"output",block}});
    cases["trim_4mb"] = measure([&] {
        if (trim_outputs(items).trimmed != 56) throw std::runtime_error("Trim benchmark failed.");
    });
    auto session = home / "sessions" / unique_id();
    ensure_dir(session); ensure_dir(session / ".state");
    cases["checkpoint_resume"] = measure([&] {
        auto s = open_session(session,{});
        if (s->items().empty()) s->append(message("user",block));
        s->meta()["marker"] = unique_id();
        s->checkpoint(); s.reset();
        if (open_session(session,{})->items().size() != 1) throw std::runtime_error("Resume failed.");
    });
    cases["render_1000_lines"] = measure([&] {
        size_t bytes = 0;
        TerminalReply render([&](std::string_view span,Ink) { bytes += span.size(); },true);
        for (int i = 0; i < 1000; ++i) render.delta("- **Result** `example` rendered locally.\n");
        render.finish();
        if (!bytes) throw std::runtime_error("Rendering benchmark failed.");
    });
    Json report = {{"suite",1},{"direct_bash",a.direct_bash},{"time_ms",unix_ms()},{"cases",cases},{"regressions",Json::array()},
                   {"mode",a.baseline ? "baseline" : a.benchmark_check ? "check" : "measure"}};
    if (a.baseline) atomic_write(baseline,report.dump(2));
    if (a.benchmark_check) report["regressions"] = regressions(Json::parse(read_file(baseline)),report);
    return report;
}
std::string format_benchmark(const Json& report) {
    std::string text = "Offline benchmark (" + report.at("mode").get<std::string>() +
        (report.value("direct_bash",false) ? ", direct Bash" : "") + ") · 9 samples\n";
    for (auto& [name,row] : report.at("cases").items())
        text += std::format("  {:<22} median {:9.3f}ms  max {:9.3f}ms\n",name,
                            row.at("median_us").get<double>()/1000,row.at("max_us").get<double>()/1000);
    for (auto& failure : report.at("regressions"))
        text += std::format("  REGRESSION {}: {:.0f} -> {:.0f} us\n",failure.at("case").get<std::string>(),
                            failure.at("baseline_us").get<double>(),failure.at("current_us").get<double>());
    return text;
}
} // namespace fh::cli
