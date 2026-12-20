#pragma once
#include "fh.hpp"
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
    int64_t time_ms;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Checkpoint, id, tree, session, kind, time_ms)

// Owns the project writer lock from before capture through after capture, or
// through preview, confirmation and restore. Never takes a session lock.
class Workspace {
public:
    using Confirm = std::function<bool(const Changes&)>;
    Workspace(const fs::path& home, const fs::path& cwd, std::string session);
    Workspace(const Workspace&) = delete;
    ~Workspace();
    const auto& snapshots() const { return points_; }
    Checkpoint save(std::string kind = "manual");
    Changes finish(const Checkpoint& before);
    Changes diff(std::string_view selector = {}) const;
    std::string contents(const std::string& hash) const;
    bool undo(size_t count, bool redo, const Confirm& confirm);
    bool restore(std::string_view prefix, const Confirm& confirm);
    size_t skipped() const { return skipped_; }
private:
    using Tree = std::map<std::string, std::string>;
    struct Lock;
    std::unique_ptr<Lock> lock_;
    fs::path root_, dir_;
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
    Checkpoint remember(const Tree& tree, std::string kind);
    static Changes compare(const Tree& from, const Tree& to);
    bool apply(const Tree& from, const Tree& to, size_t cursor, bool restoring, const Confirm& confirm);
};
} // namespace fh
