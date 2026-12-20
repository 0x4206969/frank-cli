#pragma once
#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace fh::cli {
enum class Ink { normal, heading, strong, code, muted, accent, warning, error };

// Stream prose immediately; buffer individual code and table rows for styling.
class TerminalReply {
public:
    using Paint = std::function<void(std::string_view, Ink)>;
    TerminalReply(Paint paint, bool styled) : paint_(std::move(paint)), styled_(styled) {}
    void delta(std::string_view text);
    void finish(std::string_view reply = {});
private:
    void render(std::string_view text, bool flush);
    Paint paint_;
    bool styled_;
    std::string received_, pending_, language_;
    bool start_ = true, fenced_ = false;
    bool heading_ = false, strong_ = false, code_ = false;
};
void render_tool(std::string_view text, const TerminalReply::Paint& paint);
} // namespace fh::cli
