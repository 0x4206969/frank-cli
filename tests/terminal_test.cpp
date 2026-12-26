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

TEST_CASE("Long streamed rows finish once and subsequent rows in the same delta stay separate") {
    std::string out;
    TerminalReply reply([&](std::string_view text, Ink) { out += text; }, true);
    reply.delta("```\n");
    for (int i = 0; i < 8192; ++i) reply.delta("abcdefgh");
    REQUIRE(out == "```\n");
    reply.delta("\nx\n```\n| abc");
    reply.delta(" |\n| z |\n# Done");
    reply.finish();
    std::string expected = "```\n";
    for (int i = 0; i < 8192; ++i) expected += "abcdefgh";
    expected += "\nx\n```\n│ abc │\n│ z │\nDone\n";
    CHECK(out == expected);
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

TEST_CASE("Mouse controls require a complete left click on the same visible button") {
    MouseMap map;
    CONSOLE_SCREEN_BUFFER_INFO screen{};
    screen.dwSize = {100,400};
    screen.srWindow = {0,130,99,159};
    map.begin(screen);
    map.add(158,90,96,{Action::send});
    MOUSE_EVENT_RECORD m{{90,158},0,0,0};
    auto click = [&](DWORD button) {
        m.dwButtonState = button;
        CHECK(map.handle(m).click.action == Action::none);
        m.dwButtonState = 0;
        return map.handle(m).click.action;
    };
    CHECK(map.handle(m).click.action == Action::none);
    CHECK(click(RIGHTMOST_BUTTON_PRESSED) == Action::none);
    m.dwControlKeyState = SHIFT_PRESSED;
    CHECK(click(FROM_LEFT_1ST_BUTTON_PRESSED) == Action::none);
    m.dwControlKeyState = 0;
    CHECK(click(FROM_LEFT_1ST_BUTTON_PRESSED) == Action::send);
    m.dwMousePosition.X = 96;
    CHECK(click(FROM_LEFT_1ST_BUTTON_PRESSED) == Action::none);
    m.dwMousePosition = {95,158};
    m.dwButtonState = FROM_LEFT_1ST_BUTTON_PRESSED;
    map.handle(m);
    m.dwMousePosition.Y--;
    m.dwEventFlags = MOUSE_MOVED;
    map.handle(m);
    m = {{95,158},0,0,0};
    CHECK(map.handle(m).click.action == Action::none);
    m.dwButtonState = FROM_LEFT_1ST_BUTTON_PRESSED;
    map.handle(m);
    screen.srWindow.Right = 95;
    REQUIRE_FALSE(map.current(screen));
    map.begin(screen);
    map.add(158,90,96,{Action::send});
    m.dwButtonState = 0;
    CHECK(map.handle(m).click.action == Action::none);
}

TEST_CASE("Mouse hover and high-resolution wheel events only affect rendered options") {
    MouseMap map;
    map.add(10,0,80,{Action::option,7});
    MOUSE_EVENT_RECORD m{{8,10},0,0,MOUSE_MOVED};
    REQUIRE(map.handle(m).repaint);
    REQUIRE(map.hot({Action::option,7}));
    CHECK_FALSE(map.handle(m).repaint);
    m.dwButtonState = MAKELONG(0,WHEEL_DELTA/2);
    m.dwEventFlags = MOUSE_WHEELED;
    CHECK(map.handle(m).scroll == 0);
    CHECK(map.handle(m).scroll == -1);
    m.dwButtonState = static_cast<DWORD>(MAKELONG(0,-WHEEL_DELTA));
    CHECK(map.handle(m).scroll == 1);
    m.dwMousePosition.Y++;
    CHECK(map.handle(m).scroll == 0);
    map.reset();
    CHECK_FALSE(map.hot({Action::option,7}));
}
