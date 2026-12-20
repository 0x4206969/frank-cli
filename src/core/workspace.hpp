#pragma once
#include "core/git_snapshot.hpp"
#include <set>
#include <map>
#include <vector>

namespace fh {
struct Change {
    std::string name, before, after; // empty digest = absent
    bool independent = false;
    char kind() const { return before.empty() ? 'A' : after.empty() ? 'D' : 'M'; }
};
using Changes = std::vector<Change>;
struct Checkpoint {
    std::string id, tree, session, kind;
    int64_t time_ms = 0;
    std::string manifest;
    Json git = Json::object();
    size_t files = 0;
    int64_t excluded = -1; // Older checkpoints did not distinguish omitted from absent.
    int64_t turn = 0;
    std::string before;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Checkpoint, id, tree, session, kind, time_ms, manifest, git, files, excluded, turn, before)

// Owns the project writer lock from before capture through after capture, or
// through preview, confirmation and restore. Never takes a session lock.
class Workspace {
public:
    using Confirm = std::function<bool(const Changes&)>;
    Workspace(const fs::path& home, const fs::path& cwd, std::string session,
              fs::path git_bash = {}, bool read_only = false);
    Workspace(const Workspace&) = delete;
    ~Workspace();
    const auto& snapshots() const { return points_; }
    Checkpoint save(std::string kind = "manual", int64_t turn = 0);
    Changes finish(const Checkpoint& before, int64_t turn = 0);
    const Json& evidence() const { return evidence_; }
    const Checkpoint& point(std::string_view id) const { return points_.at(lookup(id)); }
    Json inventory(std::string_view id) const;
    Changes historical(std::string_view a, std::string_view b, const std::string& path,
                       const std::string& from, const std::string& to) const;
    Json file_history(const std::string& name) const;
    bool restore_files(std::string_view id, const std::vector<std::string>& names, const Confirm& confirm);
    Changes diff(std::string_view selector = {}) const;
    std::string contents(const std::string& hash) const;
    bool undo(size_t count, bool redo, const Confirm& confirm);
    bool restore(std::string_view prefix, const Confirm& confirm);
    size_t skipped() const { return skipped_; }
private:
    using Tree = FileTree;
    struct Lock;
    std::unique_ptr<Lock> lock_;
    fs::path root_, dir_, git_bash_;
    Json evidence_;
    mutable std::set<std::string> omitted_;
    mutable size_t bytes_ = 0;
    std::string session_;
    std::vector<Checkpoint> points_;
    std::vector<std::pair<size_t,size_t>> steps_;
    size_t cursor_ = 0;
    mutable size_t skipped_ = 0;
    void publish() const;
    std::string put(std::string_view data) const;
    Tree scan() const;
    Tree load(size_t i) const;
    size_t lookup(std::string_view prefix) const;
    Checkpoint remember(const Tree& tree, std::string kind, int64_t turn = 0, std::string before = {});
    Json manifest(size_t index) const;
    Json read_inventory(size_t index, std::set<std::string>* omitted = nullptr) const;
    std::set<std::string> omissions(size_t index) const;
    static Changes compare(const Tree& from, const Tree& to);
    bool apply(const Tree& from, const Tree& to, size_t cursor, bool restoring, const Confirm& confirm);
};
} // namespace fh
