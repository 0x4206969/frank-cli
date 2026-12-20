#include "core/git_snapshot.hpp"
#include <charconv>
#include <set>
#include <sstream>

namespace fh {
namespace {
using View = std::string_view;
void require(bool ok) {
    if (!ok) throw std::runtime_error("Invalid or inconsistent Git snapshot data.");
}
View take(View& data, char separator) {
    auto n = data.find(separator);
    require(n != data.npos);
    auto part = data.substr(0,n);
    data.remove_prefix(n+1);
    return part;
}
bool oid(View s) {
    return (s.size() == 40 || s.size() == 64) && s.find_first_not_of("0123456789abcdef") == s.npos;
}
std::string line(std::string data) {
    if (data.ends_with('\n')) data.pop_back();
    require(data.find_first_of("\r\n") == data.npos);
    return data;
}
struct State {
    std::string root, branch, head, tree, index;
    bool operator==(const State&) const = default;
};
State read_state(const GitReader& git) {
    State s;
    s.root = line(git.run(Plumbing::root));
    require(!s.root.empty());
    // Do not allow a core.worktree override to expand the project scope.
    auto top = fs::canonical(widen(s.root));
    for (auto p = git.cwd; !fs::equivalent(p,top); p = p.parent_path()) require(p != p.root_path());
    s.branch = line(git.run(Plumbing::branch));
    s.head = line(git.run(Plumbing::head));
    require(s.branch.empty() || s.branch.starts_with("refs/heads/"));
    require(s.head.empty() ? !s.branch.empty() : oid(s.head));
    if (!s.head.empty()) s.tree = git.run(Plumbing::tree);
    s.index = git.run(Plumbing::index);
    return s;
}

// Size-check the entire batch before requesting any content. Only a content
// digest from the private store is usable for subsequent inspection.
using Objects = std::map<std::string,std::string>;
void read_blobs(const GitReader& git, Objects& objects, size_t total,
                const std::function<std::string(View)>& store) {
    std::string ids;
    for (auto& [id,_] : objects) ids += id + '\n';
    if (ids.empty()) return;
    auto sizes = git.run(Plumbing::sizes,ids);
    View rows(sizes);
    ids.clear();
    size_t limit = 0;
    for (auto& [id,hash] : objects) {
        auto row = take(rows,'\n');
        require(take(row,' ') == id);
        if (row == "missing") continue; // Partial checkout: never fetch an absent blob.
        require(take(row,' ') == "blob");
        size_t bytes{};
        auto end = row.data()+row.size();
        auto parsed = std::from_chars(row.data(),end,bytes);
        require(parsed.ec == std::errc{} && parsed.ptr == end);
        if (bytes > snapshot_file_limit || bytes > snapshot_total_limit-total) continue;
        total += bytes;
        limit += bytes + id.size()+32;
        ids += id + '\n';
        hash = std::to_string(bytes);
    }
    require(rows.empty());
    if (ids.empty()) return;
    auto data = git.run(Plumbing::blobs,ids,limit);
    View rest(data);
    for (auto& [id,hash] : objects) {
        if (hash.empty()) continue;
        size_t bytes = std::stoull(hash);
        require(take(rest,'\n') == id + " blob " + hash && rest.size() > bytes && rest[bytes] == '\n');
        hash = store(rest.substr(0,bytes));
        rest.remove_prefix(bytes+1);
    }
    require(rest.empty());
}
std::string delta(const std::string& a, const std::string& b) {
    return a == b ? "" : a.empty() ? "A" : b.empty() ? "D" : "M";
}
}

GitCapture capture_git(const GitReader& git, const FileTree& working, size_t working_bytes,
                       const std::function<bool(const std::string&)>& eligible,
                       const std::function<std::string(View)>& store,
                       const std::function<void()>& recheck) {
    auto s = read_state(git);
    GitCapture capture;
    auto& files = capture.files;
    auto& info = capture.summary;
    info = {{"available",true},{"branch",s.branch.empty() ? "" : s.branch.substr(11)},
            {"head",s.head},{"detached",s.branch.empty()},{"unborn",s.head.empty()},
            {"parents",Json::array()},{"subdirectory",!fs::equivalent(git.cwd, widen(s.root))}};
    if (!s.head.empty()) {
        std::istringstream commits(git.run(Plumbing::parents));
        std::string id;
        commits >> id; require(id == s.head);
        while (commits >> id) { require(oid(id)); info["parents"].push_back(id); }
    }
    Objects objects;
    size_t excluded = 0, unavailable = 0;
    static constexpr const char* layers[]{"staged","base","ours","theirs"};
    auto parse = [&](View data, bool index) {
        while (!data.empty()) {
            auto path = take(data,'\0');
            auto meta = take(path,'\t');
            auto mode = take(meta,' ');
            auto second = take(meta,' ');
            auto id = index ? second : meta;
            require(oid(id));
            if (index) require(meta.size()==1 && meta[0]>='0' && meta[0]<='3');
            std::string name(path);
            if (!eligible(name)) { ++excluded; continue; }
            auto layer = index ? layers[meta[0]-'0'] : "head";
            auto& file = files[name];
            require(!file.contains(layer) && files.size() <= snapshot_count_limit);
            file[layer] = {{"oid",id},{"mode",mode}};
            if (mode == "100644" || mode == "100755") objects.try_emplace(std::string(id));
        }
    };
    parse(s.tree,false);
    parse(s.index,true);
    read_blobs(git,objects,working_bytes,store);
    recheck();
    if (s != read_state(git)) throw std::runtime_error("Git changed during snapshot. Retry when idle.");
    for (auto& [name,key] : working) files[name]["working"] = {{"hash",key}};
    require(files.size() <= snapshot_count_limit);
    std::map<std::string,std::vector<std::string>> removed, added;
    size_t changed = 0, conflicts = 0;
    for (auto& [name,file] : files.items()) {
        for (auto& [layer,obj] : file.items()) {
            if (layer == "working") continue;
            auto it = objects.find(obj.at("oid").get_ref<const std::string&>());
            if (it != objects.end() && !it->second.empty() && (obj["mode"] == "100644" || obj["mode"] == "100755"))
                obj["hash"] = it->second;
            else ++unavailable;
        }
        auto get = [&](const char* layer, const char* field) {
            return file.contains(layer) ? file.at(layer).value(field,"!") : std::string{};
        };
        auto head = get("head","oid"), index = get("staged","oid"), hash = get("staged","hash");
        auto x = delta(head,index), y = delta(hash,get("working","hash"));
        if (file.contains("base") || file.contains("ours") || file.contains("theirs")) {
            x = y = "U"; ++conflicts;
        } else {
            if (x.empty() && get("head","mode") != get("staged","mode")) x = "M";
            if (x == "D") removed[head].push_back(name);
            if (x == "A") added[index].push_back(name);
            if (hash == "!") y = "unknown";
            if (y == "A") y = "?";
        }
        if (!x.empty() || !y.empty()) ++changed;
        file["index_change"] = x;
        file["working_change"] = y;
    }
    // Exact, unambiguous staged moves only. Never infer authorship or similarity.
    for (auto& [id,paths] : removed) {
        auto it = added.find(id);
        if (paths.size() == 1 && it != added.end() && it->second.size() == 1) {
            files[it->second.front()]["renamed_from"] = paths.front();
            files[paths.front()]["renamed_to"] = it->second.front();
        }
    }
    info["comparison"] = "raw_bytes";
    info["dirty"] = changed != 0;
    info["changed_paths"] = changed;
    info["conflicts"] = conflicts;
    info["excluded_entries"] = excluded;
    info["unavailable_versions"] = unavailable;
    info["partial"] = excluded || unavailable;
    return capture;
}
}
