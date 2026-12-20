#include "cli/history.hpp"
#include "cli/memory.hpp"
#include "win32/files.hpp"
#include <windows.h>
#include <winsqlite/winsqlite3.h>
#include <map>

namespace fh::cli {
namespace {
struct Statement {
    sqlite3_stmt* stmt = nullptr;
    Statement(sqlite3* db, const char* sql) {
        if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK)
            throw std::runtime_error(std::string("History index: ") + sqlite3_errmsg(db));
    }
    ~Statement() { sqlite3_finalize(stmt); }
    Statement(const Statement&) = delete;
    void bind(int i, const std::string& value) {
        if (sqlite3_bind_text(stmt, i, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT) != SQLITE_OK)
            throw std::runtime_error("Cannot bind history index value.");
    }
    bool step() {
        auto code = sqlite3_step(stmt);
        if (code == SQLITE_ROW) return true;
        if (code != SQLITE_DONE) throw std::runtime_error(std::string("History index: ") + sqlite3_errmsg(sqlite3_db_handle(stmt)));
        sqlite3_reset(stmt);
        return false;
    }
    std::string text(int i) const {
        auto data = sqlite3_column_text(stmt, i);
        return data ? reinterpret_cast<const char*>(data) : "";
    }
};
}

static Json search_index(const fs::path& home, const fs::path& cwd, const std::string& query, bool ranked) {
    if (query.empty() || query.size() > (ranked ? 2048u : 1024u)) throw std::invalid_argument("Specify a search phrase (1-1024 bytes).");
    auto path = home / ("history-" + digest(utf8(cwd)) + ".sqlite");
    sqlite3* db{};
    auto rc = sqlite3_open_v2(utf8(path).c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOFOLLOW, nullptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> database(db, sqlite3_close);
    if (rc != SQLITE_OK) throw std::runtime_error("Cannot open project history index.");
    sqlite3_busy_timeout(db, 2000);
    auto exec = [&](const char* sql) {
        if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
            throw std::runtime_error(std::string("History index: ") + sqlite3_errmsg(db));
    };
    // JSONL remains authoritative. Refresh changed archives and drop sessions
    // that no longer belong to the project in a single transaction.
    exec("PRAGMA temp_store=MEMORY; BEGIN IMMEDIATE;"
         "CREATE TABLE IF NOT EXISTS evidence(session TEXT,num TEXT,refs TEXT,PRIMARY KEY(session,num));"
         "CREATE TABLE IF NOT EXISTS sources(id TEXT PRIMARY KEY,stamp TEXT);"
         "CREATE VIRTUAL TABLE IF NOT EXISTS exchanges USING fts5(session UNINDEXED,num UNINDEXED,task,reply);");
    std::map<std::string,std::string> indexed;
    Statement sources(db, "SELECT id,stamp FROM sources");
    while (sources.step()) indexed.emplace(sources.text(0),sources.text(1));
    Statement drop_refs(db, "DELETE FROM evidence WHERE session=?");
    Statement add_refs(db, "INSERT INTO evidence VALUES(?,?,?)");
    Statement remove(db, "DELETE FROM exchanges WHERE session=?");
    Statement forget(db, "DELETE FROM sources WHERE id=?");
    Statement remember(db, "INSERT OR REPLACE INTO sources VALUES(?,?)");
    Statement insert(db, "INSERT INTO exchanges VALUES(?,?,?,?)");
    for (auto& s : sessions(home, cwd)) {
        auto file = s.dir / "log/history.jsonl";
        bool legacy = !fs::exists(file);
        if (legacy) file = s.dir / ".state/transcript.last_good.json";
        if (!fs::exists(file)) continue;
        auto stamp = std::string(legacy ? "L2" : "A2") + std::to_string(fs::last_write_time(file).time_since_epoch().count())
                     + ":" + std::to_string(fs::file_size(file));
        if (auto it = indexed.find(s.id); it != indexed.end()) {
            bool unchanged = it->second == stamp;
            indexed.erase(it);
            if (unchanged) continue;
            drop_refs.bind(1,s.id); drop_refs.step();
            remove.bind(1,s.id); remove.step();
        }
        size_t n = 0;
        for (auto& row : history(s.dir)) {
            insert.bind(1,s.id); insert.bind(2,std::to_string(++n));
            insert.bind(3,row.at("task")); insert.bind(4,row.at("reply")); insert.step();
            if (row.contains("workspace") && row["workspace"].is_object()) {
                add_refs.bind(1,s.id); add_refs.bind(2,std::to_string(n));
                add_refs.bind(3,row["workspace"].dump()); add_refs.step();
            }
        }
        remember.bind(1,s.id); remember.bind(2,stamp); remember.step();
    }
    for (auto& [id,stamp] : indexed) {
        drop_refs.bind(1,id); drop_refs.step();
        remove.bind(1,id); remove.step(); forget.bind(1,id); forget.step();
    }
    exec("COMMIT");
    // Treat input as a literal phrase, never SQL or FTS operators.
    std::string phrase = "\"";
    for (auto c : query) { if (c == '"') phrase += '"'; phrase += c; }
    Statement find(db, "SELECT session,num,snippet(exchanges,-1,'[',']','…',20) FROM exchanges "
                       "WHERE exchanges MATCH ? ORDER BY rank LIMIT 30");
    find.bind(1,ranked ? query : phrase+'"');
    Json hits = Json::array();
    Statement refs(db, "SELECT refs FROM evidence WHERE session=? AND num=?");
    while (find.step()) {
        hits.push_back({{"session",find.text(0)}, {"exchange",sqlite3_column_int64(find.stmt,1)},
                                        {"snippet",excerpt(find.text(2),300)}});
        refs.bind(1,find.text(0)); refs.bind(2,find.text(1));
        while (refs.step()) hits.back()["workspace"] = Json::parse(refs.text(0));
    }
    return hits;
}
Json search_history(const fs::path& home, const fs::path& cwd, const std::string& query) {
    return search_index(home,cwd,query,false);
}
Json ranked_history(const fs::path& home, const fs::path& cwd, const std::vector<std::string>& words) {
    std::string expression;
    for (auto& word : words) {
        if (word.find('"') != word.npos) throw std::invalid_argument("Invalid memory search term.");
        if (!expression.empty()) expression += " OR ";
        expression += '"' + word + '"';
    }
    return search_index(home,cwd,expression,true);
}
} // namespace fh::cli
