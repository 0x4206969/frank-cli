#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <nlohmann/json.hpp>

namespace fh {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Sink = std::function<void(const Json&)>;

struct Cancelled : std::runtime_error {
    Cancelled() : std::runtime_error("Interrupted") {}
};
struct ProviderError : std::runtime_error {
    std::string code;
    ProviderError(std::string kind, std::string message)
        : std::runtime_error(std::move(message)), code(std::move(kind)) {}
};

std::wstring widen(std::string_view text);
std::string narrow(std::wstring_view text);
std::string utf8(const fs::path& path);
std::string read_file(const fs::path& path);
void atomic_write(const fs::path& path, std::string_view data, bool create_only = false);

struct ShellStats {
    int64_t process_us = -1;
    int64_t tool_us = -1; // Log and script setup through process exit, before rendering.
    unsigned long exit_code = 0;
    bool timed_out = false;
    bool failed = false;
};

struct IShell {
    virtual ~IShell() = default;
    virtual std::string run(const std::string& command, int timeout_s, const fs::path& output,
                            std::stop_token stop, const Sink& emit, ShellStats* stats = nullptr) = 0;
};

fs::path find_bash(const fs::path& explicit_path);
std::unique_ptr<IShell> make_shell(const fs::path& bash, const fs::path& cwd,
                                   const fs::path& session, const std::string& key_env, bool direct = false, bool history = false, std::string mcp = {});

struct IProvider {
    virtual ~IProvider() = default;
    virtual Json respond(const Json& request, std::stop_token stop, const Sink& emit) = 0;
};

std::unique_ptr<IProvider> make_provider(std::string api_base, std::string api_key, std::string api = "responses", bool paper = false);

struct ISessionStore {
    virtual ~ISessionStore() = default;
    virtual const Json& items() const = 0;
    virtual Json& meta() = 0;
    virtual void reconcile() = 0;
    virtual std::string replace_context(Json items, std::string_view reason) = 0;
    virtual void append(const Json& item) = 0;
    virtual void checkpoint() = 0;
    virtual void stage() = 0;
    virtual void accepted() = 0;
    virtual bool revert() = 0;
};

std::unique_ptr<ISessionStore> open_session(const fs::path& dir, const Sink& emit, std::string native = {});
} // namespace fh
