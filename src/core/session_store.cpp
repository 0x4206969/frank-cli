#include "core/context.hpp"
#include "providers/wire.hpp"
#include "core/agent.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <unordered_set>

namespace fh {
namespace {

// Keep the lock independent of the transcript, which Bash can replace mid-turn.
class SessionLock {
    HANDLE handle_;
public:
    explicit SessionLock(const fs::path& dir) {
        const auto name = dir.parent_path().parent_path() / "locks" / (dir.filename().wstring() + L".lock");
        handle_ = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE)
            throw std::runtime_error("Cannot open session lock " + utf8(name));
        OVERLAPPED ov{};
        if (!LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov)) {
            const auto code = GetLastError();
            CloseHandle(handle_);
            if (code == ERROR_LOCK_VIOLATION)
                throw std::runtime_error("Session is busy in another process");
            throw std::runtime_error("Cannot lock session (Windows error " + std::to_string(code) + ")");
        }
    }

    SessionLock(const SessionLock&) = delete;
    SessionLock& operator=(const SessionLock&) = delete;
    ~SessionLock() {
        OVERLAPPED ov{};
        UnlockFileEx(handle_, 0, 1, 0, &ov);
        CloseHandle(handle_);
    }
};

std::string digest(std::string_view bytes) {
    unsigned char hash[32];
    if (bytes.size() > std::numeric_limits<ULONG>::max() ||
        BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                   static_cast<ULONG>(bytes.size()), hash, sizeof(hash)) < 0)
        throw std::runtime_error("Cannot compute transcript digest");
    constexpr char digits[] = "0123456789abcdef";
    std::string hex;
    for (auto v : hash) {
        hex += digits[v >> 4];
        hex += digits[v & 15];
    }
    return hex;
}

bool valid_items(const Json& items) {
    return items.is_array() && std::all_of(items.begin(), items.end(), [](const Json& j) { return j.is_object(); });
}

Json load_state(const fs::path& path) {
    auto j = Json::parse(read_file(path), nullptr, false);
    if (!j.is_object()) throw std::runtime_error("Corrupt session state in " + utf8(path));
    return j;
}

class Session final : public ISessionStore {
    SessionLock lock_;
    const fs::path transcript_, state_, pending_;
    Sink emit_;
    std::string native_;
    Json items_ = Json::array(), meta_ = Json::object(), saved_meta_;
    // While an edit awaits provider validation, also append host-created items
    // to the rollback history so rejecting an edit cannot lose tool results.
    std::optional<Json> rollback_;
    std::string observed_;
    size_t prefix_ = 0;
    bool dirty_ = true;

    void notify(std::string_view action, const std::string& text) {
        if (emit_) emit_({{"type", "context_edit"}, {"action", action}, {"message", text}});
    }

    std::string disk_version(std::string* bytes = nullptr) const {
        if (!fs::exists(transcript_)) return {};
        auto raw = read_file(transcript_);
        auto version = digest(raw);
        if (bytes) *bytes = std::move(raw);
        return version;
    }

    Json snapshot() const {
        if (rollback_) return {{"items", *rollback_}, {"candidate", items_}};
        return {{"items", items_}};
    }

    void restore(Json data, Json meta) {
        if (!meta.is_object() || !data.contains("items") || !valid_items(data["items"]) ||
            (data.contains("candidate") && !valid_items(data["candidate"])))
            throw std::runtime_error("Corrupt session checkpoint");
        meta_ = std::move(meta);
        items_ = std::move(data["items"]);
        if (data.contains("candidate")) {
            rollback_ = std::move(items_);
            items_ = std::move(data["candidate"]);
        }
        prefix_ = items_.size();
        observed_ = meta_.at("transcript_sha256").get<std::string>();
    }

    // A publish record is a redo log for a checkpoint across three files.
    // A crash between replacements can leave any prefix of this sequence on disk.
    void publish(const Json& record, const std::string& document) {
        const auto current = disk_version();
        const auto target = meta_.at("transcript_sha256").get<std::string>();
        if (current != record.at("source").get<std::string>() && current != target) {
            throw std::runtime_error("Transcript changed during checkpoint. Save transcript.json elsewhere "
                                     "and remove it from this session before resuming.");
        }
        if (current != target) atomic_write(transcript_, document);
        atomic_write(state_ / "transcript.last_good.json", record.at("snapshot").dump());
        atomic_write(state_ / "meta.json", meta_.dump(2));
        fs::remove(pending_);
        observed_ = target;
        prefix_ = items_.size();
        saved_meta_ = meta_;
        dirty_ = false;
    }

    std::string document() const {
        if (native_ == "fixed") return "[]\n";
        if (!native_.empty()) return wire::messages(native_, items_).dump(2) + "\n";
        return Json{{"items", items_}}.dump(2) + "\n";
    }

    void adopt(Json edit, std::string_view reason, const std::string& id) {
        if (!rollback_) rollback_ = items_;
        const auto kept = edit.size(), before = prefix_, tail = items_.size() - prefix_;
        const auto before_bytes = Json(items_.begin(), items_.begin() + before).dump().size();
        const auto after_bytes = edit.dump().size();
        for (size_t i = prefix_; i < items_.size(); ++i) edit.push_back(std::move(items_[i]));
        const auto note = "Loaded edited transcript.json (" + std::to_string(before) + " to " +
            std::to_string(kept) + " items, " + std::to_string(before_bytes) + " to " + std::to_string(after_bytes) +
            " bytes; " + std::to_string(tail) + " active items retained). Snapshot: " + id;
        if (native_.empty()) edit.push_back(message("developer", note));
        items_ = std::move(edit);
        prefix_ = kept;
        dirty_ = true;
        meta_["context_edits"] = meta_.value("context_edits", 0LL) + 1;
        meta_["context_snapshot"] = id;
        if (emit_) emit_({{"type", "context_edit"}, {"action", "adopted"}, {"message", note},
                          {"reason", reason}, {"snapshot", id}, {"items_before", before}, {"items_after", kept},
                          {"bytes_before", before_bytes}, {"bytes_after", after_bytes}, {"tail", tail}});
    }

    void recover() {
        auto record = load_state(pending_);
        restore(record.at("snapshot"), record.at("meta"));
        if (record.at("phase") == "publish") {
            const auto raw = document();
            if (digest(raw) != observed_) throw std::runtime_error("Corrupt pending checkpoint");
            if (!fs::exists(transcript_)) record["source"] = "";
            publish(record, raw);
            notify("recovered", "Completed an interrupted checkpoint.");
            return;
        }

        prefix_ = record.at("prefix").get<size_t>();
        if (record.at("phase") != "executing" || prefix_ > items_.size())
            throw std::runtime_error("Corrupt pending turn");
        // Only calls from the staged provider response have authority. Never
        // schedule a command on restart, even if its output file is absent.
        std::unordered_set<std::string> answered;
        const auto end = items_.size();
        for (size_t i = prefix_; i < end; ++i) {
            if (items_[i].value("type", "") == "function_call_output")
                answered.insert(items_[i].at("call_id").get<std::string>());
        }
        for (size_t i = prefix_; i < end; ++i) {
            if (items_[i].value("type", "") != "function_call") continue;
            auto id = items_[i].at("call_id").get<std::string>();
            if (answered.insert(id).second)
                append({{"type", "function_call_output"}, {"call_id", id},
                        {"output", "[interrupted before a result was saved, effects unknown. Inspect state before retrying.]"}});
        }
        meta_["status"] = "interrupted";
        checkpoint();
        notify("recovered", "Recovered an interrupted turn without replaying commands.");
    }

public:
    Session(const fs::path& dir, const Sink& emit, std::string native)
        : lock_(dir), transcript_(dir / "transcript.json"), state_(dir / ".state"),
          pending_(state_ / "pending.json"), emit_(emit), native_(std::move(native)) {
        if (fs::exists(pending_)) {
            recover();
        } else if (fs::exists(state_ / "meta.json") || fs::exists(state_ / "transcript.last_good.json")) {
            restore(load_state(state_ / "transcript.last_good.json"), load_state(state_ / "meta.json"));
            saved_meta_ = meta_;
            dirty_ = false;
        }
    }

    const Json& items() const override { return items_; }
    Json& meta() override { return meta_; }

    void append(const Json& item) override {
        items_.push_back(item);
        if (rollback_) rollback_->push_back(item);
        dirty_ = true;
    }

    void reconcile() override {
        std::string raw;
        auto version = disk_version(&raw);
        if (version == observed_) return;

        if (native_ == "fixed") {
            // Fixed-compaction control never imports model-edited history.
            observed_ = std::move(version);
            dirty_ = true;
            return;
        }
        auto edit = Json::parse(raw, nullptr, false);
        if (native_.empty() && edit.is_object() && edit.contains("items")) {
            Json array = std::move(edit["items"]);
            edit = std::move(array);
        }
        if (!native_.empty() && valid_items(edit)) {
            try {
                edit = wire::items(native_, edit);
                if (edit.is_array() && native_ != "responses") (void)wire::messages(native_, edit);
            } catch (const Json::exception&) { edit = nullptr; }
              catch (const ProviderError&) { edit = nullptr; }
        }
        if (!valid_items(edit) || !paired_calls(edit)) {
            if (!version.empty()) atomic_write(state_ / ("invalid-" + version + ".json"), raw);
            const std::string note = "Missing or invalid transcript.json (check JSON and call/result pairs). Retained the previous context.";
            append(message("developer", note));
            notify("invalid", note);
        } else {
            Json previous(items_.begin(), items_.begin() + prefix_);
            auto id = save_context(transcript_.parent_path(), previous, "edit");
            adopt(std::move(edit), "edit", id);
        }
        observed_ = std::move(version);
    }

    // Invoked only between turns. Use the same candidate/rollback checkpoint as
    // external edits. Never overwrite an edit made while a summary was running.
    std::string replace_context(Json items, std::string_view reason) override {
        if (!valid_items(items) || !paired_calls(items)) throw std::invalid_argument("Invalid context or unmatched tool call.");
        if (disk_version() != observed_) throw std::runtime_error("Context changed; kept the external edit. Inspect it before retrying.");
        if (items == items_) return {};
        auto id = save_context(transcript_.parent_path(), items_, reason);
        adopt(std::move(items), reason, id);
        checkpoint();
        return id;
    }

    void stage() override {
        meta_["transcript_sha256"] = observed_;
        meta_["edit_pending"] = rollback_.has_value();
        atomic_write(pending_, Json{{"phase", "executing"}, {"meta", meta_}, {"snapshot", snapshot()},
                                    {"prefix", prefix_}}.dump());
        dirty_ = true;
    }

    void checkpoint() override {
        reconcile();
        if (!dirty_ && saved_meta_ == meta_) return;
        auto raw = document();
        meta_["generation"] = meta_.value("generation", uint64_t{}) + 1;
        meta_["edit_pending"] = rollback_.has_value();
        meta_["transcript_sha256"] = digest(raw);
        Json record{{"phase", "publish"}, {"meta", meta_}, {"snapshot", snapshot()}, {"source", observed_}};
        atomic_write(pending_, record.dump());
        publish(record, raw);
    }

    void accepted() override {
        if (rollback_) {
            rollback_.reset();
            dirty_ = true;
        }
    }

    bool revert() override {
        if (!rollback_) return false;
        items_ = std::move(*rollback_);
        rollback_.reset();
        prefix_ = items_.size();
        const std::string note = "Provider rejected the edited history. Restored the previous context.";
        append(message("developer", note));
        notify("reverted", note);
        return true;
    }
};
} // namespace

std::unique_ptr<ISessionStore> open_session(const fs::path& dir, const Sink& emit, std::string native) {
    return std::make_unique<Session>(dir, emit, std::move(native));
}
} // namespace fh
