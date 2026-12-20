// Offline only. Input: synthetic texts and setup flags, never labels, paths,
// commands or provider options. A is the real CLI path. B-E are test policies.
#include "cli/history.hpp"
#include "cli/memory.hpp"
#include "core/workspace.hpp"
#include "win32/files.hpp"
#include <algorithm>
#include <iostream>
#include <map>
#include <set>
#include <sstream>

namespace {
using namespace fh;
using namespace fh::cli;

std::string label(size_t n, size_t width = 32) {
    auto s = std::to_string(n);
    if (s.size() > width) throw std::invalid_argument("Invalid fixture ID");
    return std::string(width-s.size(), '0') + s;
}
using Words = std::vector<std::string>;
// The frozen vocabulary uses whitespace-separated words only. No user queries.
Words split(const std::string& text) {
    std::istringstream input(text);
    Words words;
    for (std::string word; input >> word;) words.push_back(word);
    return words;
}
bool contains(const Words& words, const std::string& term) {
    return std::find(words.begin(),words.end(),term) != words.end();
}

struct Lab {
    fs::path root = fs::temp_directory_path() / ("fh-memory-v2-" + unique_id());
    fs::path home = root / "private", cwd = root / "atlas";
    std::map<std::string,std::string> aliases;
    Lab() {
        if (!fs::create_directory(root)) throw std::runtime_error("Temporary directory collision");
    }
    ~Lab() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    void seed(const Json& input) {
        private_home(home);
        ensure_dir(cwd);
        size_t n = 0;
        for (const auto& note : input.at("notes")) {
            auto receipt = memory_command(home,cwd,"save " + note.at("text").get<std::string>());
            auto id = receipt.substr(receipt.size()-13,12);
            aliases.emplace(id,label(++n,12)); // aliases cost the same as the actual IDs
            if (note.contains("edit")) memory_command(home,cwd,"edit " + id + " " + note.at("edit").get<std::string>());
            if (note.value("pin",false)) memory_command(home,cwd,"pin " + id);
            if (note.value("forget",false)) memory_command(home,cwd,"forget " + id);
        }
        n = 0;
        for (const auto& exchanges : input.at("sessions")) {
            auto id = label(++n);
            auto project = n == input.value("other",size_t{}) ? root / "atlas-copy" : cwd;
            ensure_dir(project);
            Config cfg;
            auto dir = cfg.opts.session = home / "sessions" / id;
            create_session(cfg,project,"offline fixture");
            // Fixed times avoid ordering sessions by wall clock or filesystem order.
            const auto time = 1700000000000LL + static_cast<int64_t>(n)*1000;
            atomic_write(dir / "session.json",Json{{"id",id},{"cwd",utf8(project)},{"created_ms",time}}.dump());
            std::string rows;
            int exchange = 0;
            for (auto row : exchanges) {
                row["time_ms"] = time + ++exchange;
                rows += row.dump() + "\n";
            }
            atomic_write(dir / "log/history.jsonl",rows);
        }
    }
    Json undo(const Json& change) const {
        auto file = cwd / "mode.txt";
        atomic_write(file,change.at("before").get<std::string>());
        Workspace ws(home,cwd,"offline");
        auto snap = ws.save("before");
        atomic_write(file,change.at("after").get<std::string>());
        ws.finish(snap);
        auto changed = read_file(file);
        auto undone = ws.undo(1,false,[](const Changes&) { return true; });
        return {{"changed",changed},{"undone",undone},{"current",read_file(file)}};
    }
    Json baseline(const std::string& query, const std::string& exclude) const {
        auto text = recall_memory(home,cwd,query,true,exclude);
        std::istringstream input(text);
        Json rows = Json::array();
        for (std::string line; std::getline(input,line);) {
            auto row = Json::parse(line);
            if (row.contains("id")) row["id"] = aliases.at(row.at("id").get<std::string>());
            rows.push_back(std::move(row));
        }
        return {{"rows",rows},{"bytes",text.size()}};
    }
    Json candidates(const Words& words, const std::string& exclude) const {
        Json pool = Json::array();
        std::map<std::string,Json> archives;
        for (const auto& s : sessions(home,cwd)) {
            if (s.id != exclude) archives.emplace(s.id, history(s.dir));
        }
        for (auto hit : ranked_history(home,cwd,words)) {
            auto id = hit.at("session").get<std::string>();
            if (id == exclude) continue;
            const auto& row = archives.at(id).at(hit.at("exchange").get<size_t>()-1);
            // Exact whole-field join for these short bracket-free fixtures only.
            // A production implementation would need the matched FTS column.
            auto text = hit.at("snippet").get<std::string>();
            std::erase(text,'['); std::erase(text,']');
            bool user = row.at("task") == text, assistant = row.at("reply") == text;
            if (user == assistant) throw std::runtime_error("Ambiguous or incomplete snippet");
            hit["source"] = user ? "user" : "assistant";
            hit["time_ms"] = row.at("time_ms");
            hit["match_type"] = "term";
            pool.push_back(std::move(hit));
        }
        return pool;
    }
};

struct Candidate {
    Json row;
    int rank;
    int score;
};
Json compare(char arm, const Words& words, const Json& notes, const Json& pool) {
    bool attribute = arm == 'C' || arm == 'E';
    bool oldest = arm == 'E' && (contains(words,"original") || contains(words,"first"));
    auto preferred = contains(words,"assistant") ? "assistant" : "user";
    std::vector<Candidate> ranked;
    for (const auto& hit : pool) {
        int rank = static_cast<int>(ranked.size());
        auto age = static_cast<int>(std::count_if(pool.begin(),pool.end(),[&](const auto& other) {
            return oldest ? other.at("time_ms") < hit.at("time_ms") : other.at("time_ms") > hit.at("time_ms");
        }));
        int penalty = hit.at("source") == preferred ? 0 : 1;
        int score = rank;
        if (arm == 'B') score += 2*age;
        if (arm == 'C') score = penalty;
        if (arm == 'E') score += age + 2*penalty;
        ranked.push_back({hit,rank,score});
    }
    std::sort(ranked.begin(),ranked.end(),[](const Candidate& a, const Candidate& b) {
        return a.score == b.score ? a.rank < b.rank : a.score < b.score;
    });
    size_t bytes = 0;
    Json rows = Json::array();
    auto add = [&](const Json& row) {
        auto len = row.dump().size()+1;
        if (bytes + len <= 2400) { rows.push_back(row); bytes += len; }
    };
    for (auto note : notes) {
        if (attribute) {
            auto text = split(note.at("text"));
            bool matched = std::any_of(words.begin(),words.end(),[&](const auto& term){ return contains(text,term); });
            note["source"] = "note";
            note["time_ms"] = nullptr;
            note["match_type"] = note.at("pinned") == true ? (matched ? "pin+term" : "pin") : "term";
        }
        add(note);
    }
    std::set<std::string> seen;
    std::vector<Json> selected, deferred;
    for (const auto& candidate : ranked) {
        auto id = candidate.row.at("session").get<std::string>();
        if (arm == 'D' || seen.insert(id).second) selected.push_back(candidate.row);
        else if (arm == 'E') deferred.push_back(candidate.row);
    }
    selected.insert(selected.end(), deferred.begin(), deferred.end());
    for (size_t i = 0; i < std::min<size_t>(3,selected.size()); ++i) {
        auto& row = selected[i];
        if (!attribute) { row.erase("source"); row.erase("time_ms"); row.erase("match_type"); }
        add(row);
    }
    return {{"rows",rows},{"bytes",bytes}};
}

Json observe(const Json& input) {
    Lab lab;
    lab.seed(input);
    auto query = input.at("query").get<std::string>();
    auto exclude = input.contains("exclude") ? label(input.at("exclude").get<size_t>()) : "";
    Json result = Json::object();
    if (input.contains("remove")) {
        result["before_delete"] = lab.baseline(query,exclude);
        fs::remove_all(lab.home / "sessions" / label(input.at("remove").get<size_t>()));
    }
    if (input.contains("undo")) result["disk"] = lab.undo(input.at("undo"));
    auto words = split(query);
    auto control = lab.baseline(query,exclude);
    auto pool = lab.candidates(words,exclude);
    Json notes = Json::array();
    for (const auto& row : control.at("rows")) if (row.contains("id")) notes.push_back(row);
    result["pool"] = pool;
    result["arms"]["A"] = control;
    for (char arm : std::string("BCDE")) result["arms"][std::string(1,arm)] = compare(arm,words,notes,pool);
    fs::remove_all(lab.root);
    return result;
}
} // namespace

int main() try {
    auto inputs = fh::Json::parse(std::cin);
    auto results = fh::Json::array();
    for (const auto& input : inputs) results.push_back(observe(input));
    std::cout << results.dump() << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << "Memory v2 probe failed: " << e.what() << '\n';
    return 1;
}
