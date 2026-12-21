#pragma once
#include "cli/settings.hpp"

namespace fh::cli {
int run_acp(const Args& a);
int run_mcp(const Args& a);
class Mcp {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    Mcp(const fs::path& home, const fs::path& cwd, const fs::path& dir, const Json& servers = Json::array());
    ~Mcp();
    std::string endpoint() const;
    void save_bindings(const fs::path& dir) const;
    void cancel();
};
}
