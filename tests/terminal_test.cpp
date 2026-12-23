#include "cli/terminal.hpp"
#include "cli/console.hpp"
#include <catch2/catch_test_macros.hpp>

using namespace fh::cli;

TEST_CASE("Titanium gives replies a fixed gray foreground rather than the shell color") {
    auto ink = [](Ink role) { return std::wstring_view(titanium_ink(role)); };
    REQUIRE(ink(Ink::normal) == L"\033[38;2;226;223;217m");
    REQUIRE(ink(Ink::heading) == L"\033[38;2;255;207;94m");
    REQUIRE(ink(Ink::strong) == ink(Ink::heading));
    REQUIRE(ink(Ink::code) == L"\033[38;2;122;204;164m");
}

TEST_CASE("Live replies render before the newline and reconcile the final response") {
    std::string out;
    TerminalReply reply([&](std::string_view text, Ink) { out += text; }, true);
    reply.delta("Live");
    REQUIRE(out == "Live");
    reply.finish("Live reply");
    REQUIRE(out == "Live reply\n");
    reply.finish("Buffered reply\n");
    REQUIRE(out == "Live reply\nBuffered reply\n");
}

TEST_CASE("Markdown survives split delimiters and fenced code stays literal") {
    std::string out, heading, strong, code;
    TerminalReply reply([&](std::string_view text, Ink ink) {
        out += text;
        if (ink == Ink::heading) heading += text;
        if (ink == Ink::strong) strong += text;
        if (ink == Ink::code) code += text;
    }, true);
    std::string input = "## Title\n- **Run** `cmd`\n```cpp\n# **literal** `x`\n```\n";
    for (char c : input) reply.delta(std::string_view(&c, 1));
    reply.finish(input);
    REQUIRE(out == "Title\n• Run cmd\n```cpp\n# **literal** `x`\n```\n");
    REQUIRE(heading == "Title");
    REQUIRE(strong == "Run");
    REQUIRE(code == "cmd# **literal** `x`");
}

TEST_CASE("Plain streaming retains Markdown and interrupted turns reset formatting") {
    std::string out;
    TerminalReply plain([&](std::string_view text, Ink ink) {
        REQUIRE(ink == Ink::normal);
        out += text;
    }, false);
    plain.delta("**hello** 🌍");
    plain.finish("**hello** 🌍");
    REQUIRE(out == "**hello** 🌍\n");
    TerminalReply live([&](std::string_view text, Ink) { out += text; }, true);
    live.delta("```\npartial");
    live.finish();
    live.finish("# Next");
    REQUIRE(out.ends_with("partial\nNext\n"));
}

TEST_CASE("Code tokens, table rules and patch hunks use distinct terminal styles") {
    std::string out, headings, green, red, muted;
    auto paint = [&](std::string_view text, Ink ink) {
        out += text;
        if (ink == Ink::heading) headings += text;
        if (ink == Ink::accent) green += text;
        if (ink == Ink::error) red += text;
        if (ink == Ink::muted) muted += text;
    };
    TerminalReply reply(paint, true);
    reply.delta("```py");
    reply.delta("thon\nret");
    reply.delta("urn 'abc' # note\n```\n| key | value |\n| --- | --- |\n");
    reply.finish();
    render_tool("@@ start\n-old\n+new", paint);
    REQUIRE(headings.starts_with("return"));
    REQUIRE(muted.find("# note") != muted.npos);
    REQUIRE(green == "'abc'+new");
    REQUIRE(red == "-old");
    REQUIRE(out.find("│ key │ value │") != out.npos);
    REQUIRE(out.find("┼─────┼") != out.npos);
}
