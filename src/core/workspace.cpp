#include "core/workspace.hpp"
#include "win32/files.hpp"
#include <windows.h>
#include <algorithm>
#include <set>
#include <sstream>

namespace fh {
namespace {
constexpr size_t snapshot_file_limit = 16 << 20, snapshot_total_limit = 256 << 20, snapshot_count_limit = 50000;
using Names = std::set<std::string>;
std::string lower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
    return s;
}

bool exclude(const std::string& name, const Names& ignored) {
    static const Names skip = {".git", ".hg", ".svn", ".vs", ".idea", ".vscode", "out", "build", "dist",
        "node_modules", "vcpkg_installed", ".venv", "__pycache__", ".cache", "target", ".state", ".fhwin", ".frank", "frankcli",
        ".freehand", "freehandcpp", ".ssh", ".aws", ".azure", ".gnupg", ".kube", ".config", ".docker",
        ".npmrc", ".pypirc", ".netrc", "_netrc", ".gitconfig", ".git-credentials", ".bash_history", ".python_history", "appsettings.json", "config.yaml", "config.yml", "config.toml", "id_rsa", "id_ed25519",
        "id_ecdsa", "id_dsa", "auth.json", "settings.json", "trust.json", "config.json", "session.json",
        "session_handoff.md", "implementation_plan.md", ".fhwinignore", ".frankignore"};
    auto s = lower(name);
    if (skip.contains(s) || ignored.contains(s) || s.starts_with(".env") || s.starts_with("transcript")) return true;
    for (auto part : {"credential", "secret", "token", "password", "api_key", "apikey", "api-key", ".env.", ".sqlite"})
        if (s.find(part) != s.npos) return true;
    for (auto suffix : {".env", ".dpapi", ".pem", ".key", ".pfx", ".p12", ".jks", ".kdbx", ".db", ".log",
                        ".local.json", ".local", ".tfstate", ".tfvars", ".jsonl", ".obj", ".exe", ".dll", ".pdb", ".zip"})
        if (s.ends_with(suffix)) return true;
    return false;
}

struct Exclusions {
    Names names; // Frank ignore files: basenames at any depth.
    Names root_dirs; // Literal directory rules from the root .gitignore only.
    bool operator==(const Exclusions&) const = default;

    bool under_ignored_root(const fs::path& rel) const {
        return !root_dirs.empty() && rel.has_parent_path() && root_dirs.contains(lower(utf8(*rel.begin())));
    }
    bool hides(const fs::path& rel) const {
        if (under_ignored_root(rel)) return true;
        if (!names.empty()) for (auto& part : rel) if (names.contains(lower(utf8(part)))) return true;
        return false;
    }
};

// PowerShell can write a UTF-8 BOM. Do not silently miss the first exclusion.
std::istringstream ignore_lines(const fs::path& file) {
    auto text = read_file(file);
    if (text.starts_with("\xef\xbb\xbf")) text.erase(0,3);
    return std::istringstream(std::move(text));
}

// Only recognize explicit top-level directories, never turn a glob, file
// pattern or nested rule into a project-wide basename exclusion.
Names git_directories(const fs::path& file) {
    Names dirs;
    auto attr = GetFileAttributesW(file.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        fs::hard_link_count(file) != 1 || fs::file_size(file) > (1 << 20)) return dirs;
    auto input = ignore_lines(file);
    for (std::string line; std::getline(input,line);) {
        while (line.ends_with('\r') || line.ends_with(' ')) line.pop_back();
        if (line.empty() || line.front() == '#') continue;
        bool include = line.front() == '!';
        if (include) line.erase(0,1);
        if (line.starts_with('/')) line.erase(0,1);
        if (line.ends_with('/')) line.pop_back();
        else if (!include) continue;
        if (line.starts_with("**/") && include) line.erase(0,3);
        if (line.empty() || line.find('/') != line.npos) continue;
        if (line.find_first_of("\\*?[") != line.npos) {
            // A negated wildcard might re-include any preceding directory.
            if (include) dirs.clear();
            continue;
        }
        if (include) dirs.erase(lower(line));
        else dirs.insert(lower(line));
    }
    return dirs;
}

Exclusions exclusions(const fs::path& root) {
    Exclusions ignored;
    for (auto name : {".frankignore", ".fhwinignore"}) {
        auto file = root / name;
        if (!fs::exists(file)) continue;
        auto input = ignore_lines(file);
        for (std::string line; std::getline(input, line);) {
            if (line.ends_with('\r')) line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            if (line.find_first_of("/\\*?") != line.npos)
                throw std::runtime_error("Use literal file or folder names in the ignore file, one per line.");
            ignored.names.insert(lower(line));
        }
    }
    if (!ignored.names.contains(".gitignore")) ignored.root_dirs = git_directories(root / ".gitignore");
    return ignored;
}

bool sensitive(std::string_view bytes) {
    for (auto marker : {"-----BEGIN " "PRIVATE KEY-----", "-----BEGIN " "RSA PRIVATE KEY-----",
                        "-----BEGIN " "OPENSSH PRIVATE KEY-----", "-----BEGIN " "EC PRIVATE KEY-----",
                        "OPENAI_API_KEY" "=", "GITHUB_TOKEN" "=", "AWS_SECRET_ACCESS_KEY" "="})
        if (bytes.find(marker) != bytes.npos) return true;
    for (std::string_view prefix : {"github_pat_", "sk-", "ghp_", "gho_", "ghs_", "AKIA"}) {
        auto rest = bytes;
        for (auto pos = rest.find(prefix); pos != rest.npos; pos = rest.find(prefix)) {
            rest.remove_prefix(pos + prefix.size());
            if (rest.size() >= 16 && rest.find_first_not_of(
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") >= 16) return true;
        }
    }
    return false;
}

bool hash_ok(const std::string& key) {
    return key.size() == 64 && key.find_first_not_of("0123456789abcdef") == key.npos;
}

// Revalidate saved names even though they came from the private store. Reject
// device/ADS names, traversal, Win32 normalization and ignored path components.
fs::path checked_path(const std::string& name, const Exclusions& ignored) {
    auto rel = fs::path(widen(name));
    if (rel.empty() || rel.has_root_path() || std::any_of(name.begin(),name.end(),[](unsigned char c){ return c < 32; }) || name.find_first_of("\\:<>\"|?*") != name.npos ||
        name.find('\0') != name.npos || utf8(rel) != name) throw std::runtime_error("Invalid snapshot path.");
    if (ignored.under_ignored_root(rel)) throw std::runtime_error("Excluded snapshot path: " + name);
    for (auto& part : rel) {
        auto s = utf8(part);
        auto stem = lower(s.substr(0, s.find('.')));
        while (stem.ends_with(' ')) stem.pop_back();
        if (s.empty() || s.ends_with('.') || s.ends_with(' ') || exclude(s, ignored.names) ||
            stem == "con" || stem == "aux" || stem == "prn" || stem == "nul" || stem == "conin$" || stem == "conout$" ||
            ((stem.starts_with("com") || stem.starts_with("lpt")) && stem.size() == 4 && isdigit((unsigned char)stem[3])))
            throw std::runtime_error("Unsafe or excluded snapshot path: " + name);
    }
    return rel;
}

// TEMP can contain an 8.3 alias. Compare its expanded spelling (which does not
// follow junctions) to the resolved path, but keep the short name for file I/O.
bool matches_directory_name(const fs::path& path) {
    const auto resolved = fs::canonical(path);
    if (resolved == path) return true;
    auto size = GetLongPathNameW(path.c_str(), nullptr, 0);
    if (!size) return false;
    std::wstring expanded(size, L'\0');
    auto n = GetLongPathNameW(path.c_str(), expanded.data(), size);
    if (!n || n >= size) return false;
    expanded.resize(n);
    return fs::path(expanded) == resolved;
}

DWORD attributes(const fs::path& p) {
    auto attr = GetFileAttributesW(p.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        auto code = GetLastError();
        if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND)
            throw std::runtime_error("Cannot inspect " + utf8(p));
    }
    return attr;
}

// Never create a directory during preflight. Inspect parents individually so a
// junction inserted after capture cannot silently direct a restore elsewhere.
fs::path verify(const fs::path& root, const fs::path& rel, const std::string& expected, bool create) {
    auto parent = root;
    ensure_dir(root);
    for (const auto& part : rel.parent_path()) {
        parent /= part;
        auto a = attributes(parent);
        if (a == INVALID_FILE_ATTRIBUTES) {
            if (create) ensure_dir(parent);
            else if (expected.empty()) return root / rel;
            else throw std::runtime_error("Missing directory: " + utf8(parent));
        } else if (!(a & FILE_ATTRIBUTE_DIRECTORY) || (a & FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error("Unsafe directory: " + utf8(parent));
    }
    auto path = root / rel;
    auto a = attributes(path);
    if (a == INVALID_FILE_ATTRIBUTES ? !expected.empty() :
        (expected.empty() || (a & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_READONLY)) ||
         fs::hard_link_count(path) != 1 || fs::file_size(path) > snapshot_file_limit || digest(read_file(path)) != expected))
        throw std::runtime_error("Workspace conflict: " + utf8(rel));
    return path;
}
} // namespace

struct Workspace::Lock {
    HANDLE h;
    explicit Lock(const fs::path& path) : h(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
        OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr)) {
        if (h == INVALID_HANDLE_VALUE) throw std::runtime_error("Workspace busy or lock unavailable.");
    }
    ~Lock() { CloseHandle(h); }
};

Workspace::Workspace(const fs::path& home, const fs::path& cwd, std::string session, bool read_only)
    : root_(local_path(fs::canonical(cwd))), session_(std::move(session)) {
    if (root_ == root_.root_path()) throw std::runtime_error("Select a project, not the entire drive.");
    for (auto& part : root_) if (lower(utf8(part)) == ".git")
        throw std::runtime_error("Do not snapshot inside a Git metadata directory.");
    for (auto p = fs::canonical(home);; p = p.parent_path()) {
        if (fs::equivalent(p, root_)) throw std::runtime_error("Put --home outside the workspace.");
        if (p == p.root_path()) break;
    }
    for (auto p = root_;; p = p.parent_path()) {
        if (fs::equivalent(p, home)) throw std::runtime_error("Do not snapshot inside the private application home.");
        if (p == p.root_path()) break;
    }
    auto key = digest(utf8(root_));
    dir_ = home / "workspaces" / key;
    if (!read_only) {
        lock_ = std::make_unique<Lock>(home / "locks" / (key + ".workspace"));
        ensure_dir(dir_.parent_path()); ensure_dir(dir_); ensure_dir(dir_ / "objects");
    } else {
        // Readers may run inside the agent's Bash job while it holds the lock.
        // index.json is atomically published and its objects are immutable.
        for (auto path : {dir_.parent_path(), dir_, dir_ / "objects"}) {
            if (!fs::exists(path)) return;
            if (attributes(path) & FILE_ATTRIBUTE_REPARSE_POINT || !matches_directory_name(path))
                throw std::runtime_error("Unsafe history storage.");
        }
    }
    auto path = dir_ / "index.json";
    if (!fs::exists(path)) return;
    auto index = Json::parse(read_file(path));
    points_ = index.at("points").get<decltype(points_)>();
    steps_ = index.at("steps").get<decltype(steps_)>();
    cursor_ = index.at("cursor").get<size_t>();
    if (index.at("root") != utf8(root_) || cursor_ > steps_.size()) throw std::runtime_error("Invalid workspace index.");
}
Workspace::~Workspace() = default;

void Workspace::publish() const {
    atomic_write(dir_ / "index.json", Json{{"root", utf8(root_)}, {"points", points_}, {"steps", steps_}, {"cursor", cursor_}}.dump());
}
// Two 64-character digests can push the object filename past MAX_PATH even
// when the storage directory itself fits. Only extend validated object paths.
static fs::path object_path(const fs::path& dir, const std::string& key) {
    auto path = dir / "objects" / key;
    if (path.native().size() < MAX_PATH) return path;
    return extended_local_path(path);
}
std::string Workspace::put(std::string_view data) const {
    auto key = digest(data);
    auto path = object_path(dir_,key);
    if (!fs::exists(path)) atomic_write(path, data);
    else if (digest(read_file(path)) != key) throw std::runtime_error("Damaged snapshot object.");
    return key;
}
std::string Workspace::contents(const std::string& key) const {
    if (key.empty()) return {};
    if (!hash_ok(key)) throw std::runtime_error("Invalid object digest.");
    auto data = read_file(object_path(dir_,key));
    if (digest(data) != key) throw std::runtime_error("Damaged snapshot object.");
    return data;
}

Workspace::Tree Workspace::scan() const {
    if (!lock_) throw std::logic_error("History is read only.");
    // The shell ran between scans. Refuse replaced directories before reading
    // project bytes or writing any more objects.
    for (auto path : {root_, dir_.parent_path(), dir_, dir_ / "objects"}) {
        auto a = attributes(path);
        if (!(a & FILE_ATTRIBUTE_DIRECTORY) || (a & FILE_ATTRIBUTE_REPARSE_POINT) || !matches_directory_name(path))
            throw std::runtime_error("Unsafe workspace directory: " + utf8(path));
    }
    auto ignored = exclusions(root_);
    Tree tree;
    struct Usage { size_t bytes = 0, files = 0, excluded = 0; };
    std::map<std::string,Usage> usage;
    auto group = [&](const std::string& name) -> Usage& {
        auto slash = name.find('/');
        return usage[slash == name.npos ? "" : name.substr(0,slash)];
    };
    auto over_limit = [&](const std::string& limit, size_t Usage::*metric) {
        auto largest = std::max_element(usage.begin(),usage.end(),[&](const auto& a, const auto& b) {
            return a.second.*metric < b.second.*metric;
        });
        auto where = largest->first.empty() ? std::string("project root entries") : "folder '" + largest->first + "'";
        throw std::runtime_error("Snapshot limit exceeded: " + limit + ". Largest contributor scanned so far: " + where +
            ". Add generated file or folder names to .frankignore (one name per line), or run Frank in a smaller folder.");
    };
    size_t total = 0;
    skipped_ = 0;
    omitted_.clear();
    auto omit = [&](const std::string& name) {
        ++group(name).excluded;
        if (++skipped_ > snapshot_count_limit) over_limit(std::to_string(snapshot_count_limit) + " excluded entries", &Usage::excluded);
        omitted_.insert(digest(lower(name)));
    };
    for (fs::recursive_directory_iterator it(root_), end; it != end; ++it) {
        const auto& p = it->path();
        auto a = attributes(p);
        if (a == INVALID_FILE_ATTRIBUTES) throw std::runtime_error("Workspace changed while scanning.");
        auto leaf = utf8(p.filename());
        if (exclude(leaf, ignored.names) || (a & FILE_ATTRIBUTE_REPARSE_POINT) ||
            (it.depth() == 0 && (a & FILE_ATTRIBUTE_DIRECTORY) && ignored.root_dirs.contains(lower(leaf)))) {
            it.disable_recursion_pending(); omit(utf8(p.lexically_relative(root_))); continue;
        }
        if (a & FILE_ATTRIBUTE_DIRECTORY) continue;
        auto name = utf8(p.lexically_relative(root_));
        checked_path(name, ignored);
        auto size = fs::file_size(p);
        if (size > snapshot_file_limit || fs::hard_link_count(p) != 1) { omit(name); continue; }
        auto& bucket = group(name);
        bucket.bytes += size;
        if ((total += size) > snapshot_total_limit)
            over_limit(std::to_string(snapshot_total_limit >> 20) + " MiB total", &Usage::bytes);
        auto data = read_file(p);
        if (data.size() != size) throw std::runtime_error("Workspace changed while scanning.");
        if (sensitive(data)) { omit(name); continue; }
        ++bucket.files;
        if (tree.size() >= snapshot_count_limit) over_limit(std::to_string(snapshot_count_limit) + " files", &Usage::files);
        tree.emplace(name, put(data));
    }
    return tree;
}
Workspace::Tree Workspace::load(size_t i) const {
    if (i >= points_.size()) throw std::runtime_error("Missing snapshot.");
    auto tree = Json::parse(contents(points_[i].tree)).get<Tree>();
    for (auto& [name,key] : tree) {
        checked_path(name, {});
        if (!hash_ok(key)) throw std::runtime_error("Invalid snapshot object.");
    }
    return tree;
}
size_t Workspace::lookup(std::string_view prefix) const {
    size_t found = points_.size();
    for (size_t i = 0; i < points_.size(); ++i) if (points_[i].id.starts_with(prefix)) {
        if (found != points_.size() || prefix.empty()) throw std::invalid_argument("Specify a unique snapshot ID.");
        found = i;
    }
    if (found == points_.size()) throw std::invalid_argument("Unknown snapshot ID.");
    return found;
}
namespace {
bool blocked(const Names& omitted, const std::string& name) {
    if (omitted.empty()) return false;
    for (auto path = fs::path(widen(name)); !path.empty(); path = path.parent_path())
        if (omitted.contains(digest(lower(utf8(path))))) return true;
    return false;
}
// Do not infer a creation/deletion when one side was outside coverage.
// This also keeps an omitted file out of a future undo step.
Changes covered(Changes changes, const Names& before, const Names& after, const Exclusions& ignored = {}) {
    std::erase_if(changes,[&](const Change& ch) {
        if (ignored.hides(fs::path(widen(ch.name)))) return true;
        return (ch.before.empty() && blocked(before,ch.name)) || (ch.after.empty() && blocked(after,ch.name));
    });
    return changes;
}
}
Checkpoint Workspace::remember(const Tree& tree, std::string kind, int64_t turn, std::string before) {
    Checkpoint p;
    p.id = unique_id(); p.tree = put(Json(tree).dump()); p.session = session_;
    p.kind = std::move(kind); p.time_ms = unix_ms(); p.files = tree.size(); p.excluded = static_cast<int64_t>(skipped_);
    p.turn = turn; p.before = std::move(before);
    if (!omitted_.empty()) p.manifest = put(Json{{"schema",2},{"omitted",omitted_}}.dump());
    points_.push_back(p);
    return p;
}
Checkpoint Workspace::save(std::string kind, int64_t turn) {
    auto point = remember(scan(), std::move(kind), turn);
    publish();
    if (point.kind == "before") evidence_ = {{"before",point.id}};
    return point;
}
Changes Workspace::finish(const Checkpoint& before, int64_t turn) {
    auto i = lookup(before.id);
    auto after = scan();
    auto changes = covered(compare(load(i), after),omissions(i),omitted_);
    auto end = remember(after, "after", turn, before.id);
    if (!changes.empty()) {
        steps_.resize(cursor_);
        steps_.emplace_back(i, points_.size()-1);
        ++cursor_;
    }
    publish();
    evidence_ = {{"before",before.id},{"after",end.id},{"changed_files",changes.size()}};
    return changes;
}
Changes Workspace::compare(const Tree& from, const Tree& to) {
    Changes changes;
    for (auto& [path,key] : from) {
        auto it = to.find(path);
        if (it == to.end() || it->second != key)
            changes.push_back({path, key, it == to.end() ? "" : it->second});
    }
    for (auto& [path,key] : to) if (!from.contains(path)) changes.push_back({path, {}, key});
    return changes;
}
Changes Workspace::diff(std::string_view selector) const {
    auto disk = [&](size_t i) {
        auto current = scan();
        return covered(compare(load(i),current),omissions(i),omitted_,exclusions(root_));
    };
    if (!selector.empty() && selector != "all") return disk(lookup(selector));
    for (size_t n = 0; n < points_.size(); ++n) {
        auto i = selector == "all" ? n : points_.size()-1-n;
        if (!session_.empty() && points_[i].session != session_) continue;
        if (selector == "all" && points_[i].kind == "before") return disk(i);
        if (selector.empty() && i && points_[i].kind == "after" && points_[i-1].kind == "before")
            return covered(compare(load(i-1),load(i)),omissions(i-1),omissions(i),exclusions(root_));
    }
    throw std::runtime_error("No matching request snapshots.");
}

Json Workspace::manifest(size_t i) const {
    auto& hash = points_.at(i).manifest;
    if (hash.empty()) return Json::object();
    auto data = Json::parse(contents(hash));
    if (data.at("schema") != 2) throw std::runtime_error("Unknown workspace manifest version.");
    return data;
}
Names Workspace::omissions(size_t i) const {
    auto data = manifest(i);
    return data.value("omitted",Names{});
}
Json Workspace::inventory(std::string_view id) const {
    return read_inventory(lookup(id));
}
Json Workspace::read_inventory(size_t i, Names* omitted) const {
    auto data = manifest(i);
    if (omitted) *omitted = data.value("omitted",Names{});
    auto files = data.contains("files") ? std::move(data["files"]) : Json::object();
    for (auto& [name,key] : load(i)) files[name]["working"] = {{"hash",key}};
    // A project may have tightened its snapshot exclusions since capture. Apply the
    // current policy to every historical layer, including rename references.
    auto ignored = exclusions(root_);
    auto allowed = [&](const std::string& name) {
        return !ignored.hides(checked_path(name,{}));
    };
    for (auto it = files.begin(); it != files.end();) {
        if (!allowed(it.key())) { it = files.erase(it); continue; }
        for (auto field : {"renamed_from","renamed_to"})
            if (it->contains(field) && !allowed(it->at(field).get<std::string>())) it->erase(field);
        ++it;
    }
    return files;
}
Changes Workspace::historical(std::string_view a, std::string_view b, const std::string& path,
                              const std::string& from, const std::string& to) const {
    if (!path.empty()) checked_path(path,exclusions(root_));
    auto select = [&](std::string_view id, const std::string& layer, Names& omitted) {
        auto i = lookup(id);
        if (layer != "working" && !points_[i].git.value("available",false))
            throw std::runtime_error("No Git evidence in that snapshot.");
        auto files = read_inventory(i,&omitted);
        Tree tree;
        for (auto& [name,file] : files.items()) {
            if (!path.empty() && path != name) continue;
            if (layer == "staged" && file.value("index_change","") == "U")
                throw std::runtime_error("Unmerged index: select base, ours or theirs.");
            if (!file.contains(layer)) continue;
            auto& obj = file.at(layer);
            if (!obj.contains("hash")) throw std::runtime_error("Unavailable file version: " + name);
            tree[name] = obj.at("hash").get<std::string>();
        }
        return tree;
    };
    Names left, right;
    auto changes = compare(select(a,from,left),select(b,to,right));
    return covered(std::move(changes),left,right);
}
Json Workspace::file_history(const std::string& name) const {
    checked_path(name,exclusions(root_));
    Json rows = Json::array(), previous;
    for (size_t i = 0; i < points_.size(); ++i) {
        auto& p = points_[i];
        auto files = read_inventory(i);
        Json file = files.contains(name) ? std::move(files.at(name)) : Json(nullptr);
        if (file == previous) continue;
        rows.push_back({{"id",p.id},{"session",p.session},{"time_ms",p.time_ms},{"kind",p.kind},
                        {"file",file},{"change",file.is_null() ? "absent or excluded" : previous.is_null() ? "first seen" : "changed"}});
        previous = std::move(file);
    }
    return rows;
}
bool Workspace::restore_files(std::string_view id, const std::vector<std::string>& names, const Confirm& confirm) {
    if (names.empty() || points_.empty()) throw std::invalid_argument("Select one or more files.");
    auto i = lookup(id);
    auto saved = load(i), base = load(points_.size()-1), current = scan(), target = current;
    auto ignored = exclusions(root_);
    auto skipped = omissions(i);
    auto value = [](const Tree& t, const std::string& name) { return t.contains(name) ? t.at(name) : std::string{}; };
    for (auto& name : names) {
        checked_path(name,ignored);
        if (blocked(skipped,name) || blocked(omitted_,name)) throw std::runtime_error("File was excluded: " + name);
        auto wanted = value(saved,name), disk = value(current,name);
        if (wanted.empty() && disk.empty()) throw std::invalid_argument("No such captured or current file: " + name);
        if (wanted.empty() && points_[i].excluded < 0)
            throw std::runtime_error("Cannot verify absence in a legacy snapshot: " + name);
        if (disk == wanted) continue;
        if (disk != value(base,name)) throw std::runtime_error("Workspace conflict: " + name + ". Independent changes retained.");
        if (wanted.empty()) target.erase(name);
        else target[name] = wanted;
    }
    return apply(current,target,cursor_,true,confirm);
}

bool Workspace::undo(size_t count, bool redo, const Confirm& confirm) {
    if (!count || count > (redo ? steps_.size()-cursor_ : cursor_))
        throw std::invalid_argument("Not enough workspace changes for this operation.");
    const auto current = scan();
    auto target = current;
    auto cursor = cursor_;
    // Simulate the entire sequence before touching disk. An intervening edit
    // between two requests on the same path is a conflict, not part of undo.
    while (count--) {
        auto [a,b] = steps_.at(redo ? cursor++ : --cursor);
        if (!redo) std::swap(a,b);
        for (auto& ch : covered(compare(load(a), load(b)),omissions(a),omissions(b))) {
            auto it = target.find(ch.name);
            if ((it == target.end() ? "" : it->second) != ch.before)
                throw std::runtime_error("Workspace conflict: " + ch.name + ". Independent changes retained.");
            if (ch.after.empty()) target.erase(ch.name);
            else target[ch.name] = ch.after;
        }
    }
    return apply(current, target, cursor, false, confirm);
}
bool Workspace::restore(std::string_view prefix, const Confirm& confirm) {
    auto i = lookup(prefix);
    auto target = load(i);
    auto current = scan();
    auto skipped = omissions(i);
    // Older checkpoints can predate today's directory exclusions. Never
    // write into a directory outside the current recovery scope.
    auto ignored = exclusions(root_);
    std::erase_if(target,[&](const auto& entry) { return ignored.hides(fs::path(widen(entry.first))); });
    // An exclusion at capture is not evidence that the file didn't exist.
    for (auto& [name,key] : current)
        if (!target.contains(name) && blocked(skipped,name)) target[name] = key;
    return apply(current, target, cursor_, true, confirm);
}

bool Workspace::apply(const Tree& from, const Tree& to, size_t cursor, bool restoring, const Confirm& confirm) {
    auto changes = compare(from, to);
    if (changes.empty() && restoring) return false;
    if (restoring) {
        auto latest = load(points_.size()-1);
        for (auto& ch : changes) {
            auto it = latest.find(ch.name);
            ch.independent = (it == latest.end() ? "" : it->second) != ch.before;
        }
    }
    auto ignored = exclusions(root_);
    for (auto& ch : changes) {
        verify(root_, checked_path(ch.name, ignored), ch.before, false);
        (void)contents(ch.after);
    }
    if (!confirm(changes)) return false;
    if (ignored != exclusions(root_) || scan() != from)
        throw std::runtime_error("Workspace changed during confirmation. Nothing restored.");
    auto backup = remember(from, "backup");
    publish(); // durable recovery point even on process termination mid-write
    auto replace = [&](const Change& ch, bool reverse) {
        auto& before = reverse ? ch.after : ch.before;
        auto& after = reverse ? ch.before : ch.after;
        auto data = contents(after);
        auto path = verify(root_, checked_path(ch.name, ignored), before, true);
        if (!after.empty()) atomic_write(path, data, before.empty());
        else if (!DeleteFileW(path.c_str())) throw std::runtime_error("Cannot delete " + ch.name);
    };
    size_t written = 0;
    try {
        for (auto& ch : changes) { replace(ch, false); ++written; }
        auto actual = scan();
        if (actual != to) {
            // Restoring .gitignore can expose or hide untouched files. Only
            // tolerate those visibility changes, never a failed file write.
            auto now = exclusions(root_);
            auto visibility_only = [&](const Change& delta) {
                auto rel = fs::path(widen(delta.name));
                if (delta.before.empty()) return !from.contains(delta.name) && ignored.under_ignored_root(rel);
                return delta.after.empty() && from.contains(delta.name) && from.at(delta.name) == delta.before &&
                       now.under_ignored_root(rel);
            };
            auto differences = compare(to,actual);
            if (ignored.names != now.names ||
                !std::any_of(changes.begin(),changes.end(),[](const Change& ch) { return lower(ch.name) == ".gitignore"; }) ||
                !std::all_of(differences.begin(),differences.end(),visibility_only))
                throw std::runtime_error("Workspace changed while applying recovery.");
        }
        remember(actual, restoring ? "restore" : cursor < cursor_ ? "undo" : "redo");
        if (restoring) {
            steps_.resize(cursor_);
            steps_.emplace_back(points_.size()-2, points_.size()-1);
            ++cursor;
        }
        cursor_ = cursor;
        publish();
    } catch (...) {
        bool partial = false;
        while (written) {
            try { replace(changes[--written], true); }
            catch (...) { partial = true; }
        }
        if (partial) throw std::runtime_error("Partial rollback. Inspect /diff " + backup.id + " before restoring.");
        throw;
    }
    return true;
}
} // namespace fh
