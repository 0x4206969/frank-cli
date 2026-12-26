// Walk the real line editor and the separate no-echo prompt in a private console.
// The child sees an empty, disposable home and no provider configuration.
#include <windows.h>
#include <cstdio>
#include <fstream>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
constexpr auto sample = L"sk-synthetic-fhwin-only-0123456789abcdef";

bool type_keys(HANDLE input, std::wstring_view line) {
    std::vector<INPUT_RECORD> events;
    for (auto ch : line) {
        INPUT_RECORD event{};
        event.EventType = KEY_EVENT;
        auto& key = event.Event.KeyEvent;
        key.bKeyDown = TRUE;
        key.wRepeatCount = 1;
        key.uChar.UnicodeChar = ch;
        auto scan = VkKeyScanW(ch);
        key.wVirtualKeyCode = scan == -1 ? VK_PACKET : LOBYTE(scan);
        if (scan != -1 && (HIBYTE(scan) & 1)) key.dwControlKeyState = SHIFT_PRESSED;
        if (scan != -1 && (HIBYTE(scan) & 2)) key.dwControlKeyState |= LEFT_CTRL_PRESSED;
        events.push_back(event);
        key.bKeyDown = FALSE;
        events.push_back(event);
    }
    DWORD written = 0;
    return WriteConsoleInputW(input, events.data(), static_cast<DWORD>(events.size()), &written)
        && written == events.size();
}

bool press(HANDLE input, WORD key, DWORD modifiers = 0) {
    INPUT_RECORD events[2]{};
    for (auto& event : events) {
        event.EventType = KEY_EVENT;
        event.Event.KeyEvent.dwControlKeyState = modifiers;
        event.Event.KeyEvent.wVirtualKeyCode = key;
        event.Event.KeyEvent.wRepeatCount = 1;
    }
    events[0].Event.KeyEvent.bKeyDown = TRUE;
    DWORD written = 0;
    return WriteConsoleInputW(input,events,2,&written) && written == 2;
}

bool type_line(HANDLE input, std::wstring line) {
    return type_keys(input, line + L'\r');
}

// Read the active buffer (including temporary picker screens), then click the
// rendered label rather than assuming a specific console width or origin.
bool click(HANDLE input, std::wstring_view label, int offset = 1, bool twice = false) {
    auto deadline = GetTickCount64()+3500;
    do {
        Sleep(15);
        Handle out(CreateFileW(L"CONOUT$",GENERIC_READ,FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr,OPEN_EXISTING,0,nullptr),CloseHandle);
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if (!GetConsoleScreenBufferInfo(out.get(),&info)) continue;
        auto r = info.srWindow;
        std::wstring row(r.Right-r.Left+1,L' ');
        for (SHORT y = r.Bottom; y >= r.Top; --y) {
            DWORD n;
            if (!ReadConsoleOutputCharacterW(out.get(),row.data(),static_cast<DWORD>(row.size()),{r.Left,y},&n)) break;
            auto pos = row.find(label);
            if (pos == row.npos) continue;
            INPUT_RECORD events[4]{};
            for (int i = 0; i < 4; ++i) {
                events[i].EventType = MOUSE_EVENT;
                auto& m = events[i].Event.MouseEvent;
                m.dwMousePosition = {static_cast<SHORT>(r.Left+pos+offset),y};
                if (i%2 == 0) m.dwButtonState = FROM_LEFT_1ST_BUTTON_PRESSED;
                if (i == 2) m.dwEventFlags = DOUBLE_CLICK;
            }
            DWORD count = twice ? 4 : 2;
            return WriteConsoleInputW(input,events,count,&n) && n == count;
        }
    } while (GetTickCount64() < deadline);
    return false;
}

std::wstring screen() {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(out, &info)) return {};
    auto length = static_cast<DWORD>(info.dwSize.X) * (info.dwCursorPosition.Y + 1);
    std::wstring text(length, L'\0');
    DWORD n = 0;
    if (!ReadConsoleOutputCharacterW(out, text.data(), length, {0, 0}, &n)) return {};
    text.resize(n);
    return text;
}

// A viewport-only resize may not deliver a buffer event. With the slash
// menu open, wait for the right-aligned hint to reflow without another key.
bool resize_menu() {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO original{};
    if (!GetConsoleScreenBufferInfo(out,&original)) return false;
    auto resize = [&](SMALL_RECT rect) {
        if (!SetConsoleWindowInfo(out,TRUE,&rect)) return false;
        auto until = GetTickCount64()+3000;
        do {
            Sleep(15);
            CONSOLE_SCREEN_BUFFER_INFO info{};
            if (!GetConsoleScreenBufferInfo(out,&info)) return false;
            auto text = screen();
            auto pos = text.find(L"› /the");
            size_t stride = info.dwSize.X;
            if (pos == text.npos || pos < 2*stride) continue;
            auto state = text.substr(pos-2*stride,stride);
            auto menu = text.substr(pos-stride,stride);
            std::wstring meta(stride,L' ');
            DWORD n = 0;
            COORD below{0,static_cast<short>(info.dwCursorPosition.Y+1)};
            if (!ReadConsoleOutputCharacterW(out,meta.data(),info.dwSize.X,below,&n)) continue;
            auto hint = text.find(L"Terminal colors");
            if (below.Y == info.srWindow.Bottom && info.dwCursorPosition.X == 6 &&
                static_cast<size_t>(info.dwCursorPosition.Y) == pos/stride &&
                hint != text.npos && hint == text.rfind(L"Terminal colors") && text.find(L"/login") != text.npos &&
                state.find(L"Esc close") == static_cast<size_t>(rect.Right-rect.Left)-wcslen(L"Esc close") &&
                menu.starts_with(L"→ /theme") && meta.find(L"project") != meta.npos) return true;
        } while (GetTickCount64() < until);
        return false;
    };
    auto narrow = original.srWindow;
    narrow.Right = narrow.Left+42;
    return resize(narrow) && resize(original.srWindow);
}

int exercise(const std::wstring& cli, std::wstring base, bool resume = false) {
    DWORD pid;
    if (GetConsoleProcessList(&pid, 1) != 1 || pid != GetCurrentProcessId()) return 2;
    auto home = fs::current_path().parent_path() / "data";
    if ((!resume && fs::exists(home)) || !SetEnvironmentVariableW(L"FHWIN_HOME", home.c_str()) ||
        !SetEnvironmentVariableW(L"OPENAI_API_KEY", L"")) return 3;
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD initial;
    if (!GetConsoleMode(input, &initial) || !(initial & ENABLE_ECHO_INPUT)) return 4;
    auto line = L"\"" + cli + L"\"";
    if (!base.empty()) {
        if (!base.starts_with(L"http://127.0.0.1:")) return 18;
        line += L" --allow-host-exec --api-base " + base;
    }
    Handle ready(nullptr,CloseHandle);
    if (resume) {
        std::wstring nonce = std::to_wstring(GetCurrentProcessId());
        nonce.insert(0,32-nonce.size(),L'0');
        ready.reset(CreateEventW(nullptr,TRUE,FALSE,(L"Local\\fhwin-" + nonce).c_str()));
        if (!ready || GetLastError() == ERROR_ALREADY_EXISTS) return 45;
        line += L" --handoff " + nonce;
    }
    // Simulate launching from an existing PowerShell window, including stale
    // text below the cursor that simply moving home would leave behind.
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO before{};
    DWORD written = 0;
    constexpr std::wstring_view shell = L"PowerShell startup\r\nPS> .\\start.ps1\r\n";
    if (!WriteConsoleW(output,shell.data(),static_cast<DWORD>(shell.size()),&written,nullptr) ||
        !GetConsoleScreenBufferInfo(output,&before) ||
        !WriteConsoleOutputCharacterW(output,L"STALE",5,{0,before.srWindow.Bottom},&written)) return 73;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // Exercise an inherited ignore-Ctrl+C setting, as in a new process group.
    if (resume && !SetConsoleCtrlHandler(nullptr,TRUE)) return 83;
    if (!CreateProcessW(cli.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return 5;
    CloseHandle(pi.hThread);
    Handle child(pi.hProcess, CloseHandle);

    DWORD mouseMode = (initial | ENABLE_EXTENDED_FLAGS | ENABLE_MOUSE_INPUT) &
                      ~(ENABLE_QUICK_EDIT_MODE | ENABLE_VIRTUAL_TERMINAL_INPUT);
    bool mouse = false;
    size_t cursor = 0;
    auto expect = [&](const wchar_t* expected, bool hidden = false) {
        const auto until = GetTickCount64() + 8000;
        do {
            auto text = screen();
            if (text.find(sample) != text.npos) return false;
            auto pos = text.find(expected, cursor);
            DWORD mode = 0;
            if (pos != text.npos && GetConsoleMode(input, &mode) &&
                (hidden ? !(mode & ENABLE_ECHO_INPUT) : mode == (mouse ? mouseMode : initial))) {
                cursor = pos + wcslen(expected);
                return true;
            }
        } while (GetTickCount64() < until && WaitForSingleObject(child.get(), 15) == WAIT_TIMEOUT);
        return false;
    };

    auto ready_prompt = [&](const wchar_t* state) {
        auto saved = cursor;
        bool found = expect(state);
        cursor = saved;
        return found;
    };
    // The footer is below the transcript writer's cursor during an active turn.
    auto in_dock = [&](std::wstring_view value, int above = 0) {
        auto until = GetTickCount64()+5000;
        do {
            CONSOLE_SCREEN_BUFFER_INFO info{};
            if (!GetConsoleScreenBufferInfo(output,&info)) return false;
            std::wstring row(info.dwSize.X,L' ');
            if (ReadConsoleOutputCharacterW(output,row.data(),info.dwSize.X,{0,static_cast<short>(info.srWindow.Bottom-above)},&written) &&
                row.find(value) != row.npos) return true;
        } while (GetTickCount64() < until && WaitForSingleObject(child.get(),15) == WAIT_TIMEOUT);
        return false;
    };

    // Transient composer rows are replaced when the draft is submitted.
    // Only advance the transcript search offset past committed content.
    if (!expect(L"/login")) return 6;
    auto committed = cursor;
    auto prompt = resume ? L"› Ask a follow-up" : L"› What would you like to work on?";
    if (!expect(before.srWindow.Right-before.srWindow.Left < static_cast<int>(wcslen(prompt)) ? L"› Ask Frank" : prompt)) return 56;
    CONSOLE_SCREEN_BUFFER_INFO after{};
    if (!GetConsoleScreenBufferInfo(output,&after)) return 74;
    auto count = DWORD(after.dwSize.X)*(after.srWindow.Bottom-after.srWindow.Top+1);
    std::wstring visible(count,L' ');
    if (!ReadConsoleOutputCharacterW(output,visible.data(),count,{0,after.srWindow.Top},&written) ||
        visible.find(L"PowerShell startup") != visible.npos || visible.find(L"STALE") != visible.npos) return 75;
    int w = after.srWindow.Right-after.srWindow.Left;
    int h = after.srWindow.Bottom-after.srWindow.Top+1;
    if (visible.find(L"Frank CLI") == visible.npos) return 75;
    constexpr int draft = 1, activity = 1, liveDraft = 0;
    if (visible.find(L"Shortcuts") != visible.npos || visible.find_first_of(L"┌└") != visible.npos ||
        visible.find(L"● Ready") != visible.npos || visible.find(L"ctx ") != visible.npos) return 110;
    if (after.dwCursorPosition.Y != after.srWindow.Bottom-draft || after.dwCursorPosition.X != 2 ||
        !in_dock(L"project")) return 76;
    if (!resume) {
        // The portrait stays beside the welcome text, never in the editor.
        bool portrait = w >= 45 && h >= 16;
        int header = portrait ? 8 : 1;
        size_t stride = after.dwSize.X;
        auto art = visible.find_first_of(L"▄▀█");
        if ((art != visible.npos) != portrait) return 111;
        if (portrait && (art >= stride || visible.find(L"Frank CLI") != 3*stride+21 ||
                         visible.find(L"/login")/stride != 4)) return 112;
        if (w >= 50 && h >= 4 && (!in_dock(L"/ commands",draft) ||
            visible.substr(header*stride,(h-header-2)*stride).find_first_not_of(L' ') != visible.npos)) return 138;
    }
    cursor = committed;
    if (resume && WaitForSingleObject(ready.get(),1000) != WAIT_OBJECT_0) return 46;
    if (!base.empty()) {
        if (!resume) {
            if (!type_line(input, L"/runtime") || !expect(L"Microsoft FreeHand")) return 47;
            if (!type_line(input, L"/prompt") || !expect(L"{transcript_path}")) return 48;
            if (!type_line(input, L"/model fixture") || !expect(L"Model: fixture")) return 19;
            if (!type_line(input, L"/thi\t high") || !expect(L"Thinking: high")) return 20;
            if (!type_line(input, L"/thinking full") || !expect(L"Reasoning summaries: full")) return 106;
            if (!type_line(input, L"/persist on") || !expect(L"Project persistence: on")) return 21;
            // Combine unmarked and bracketed terminal pastes into one turn.
            // Split the bracketed text across reads, even inside CRLF.
            auto draftStart = cursor;
            if (!type_keys(input,L"line one\rline two") || !expect(L"  line two")) return 80;
            cursor = draftStart;
            if (!type_keys(input,L"\033[200~\r")) return 81;
            Sleep(60);
            if (!type_keys(input,L"\n\r/quit\r\n\tlast line\033[201~") || !expect(L"  last line")) return 82;
            if (!type_keys(input,L"\r") || !expect(L"◇ Fixture title") || !expect(L"│ Fixture detail") || !expect(L"FULL_END") ||
                !expect(L"exit 1,") || !expect(L"preview.txt") || !expect(L"STREAM_SUCCESS")) return 22;
            if (!expect(L"1 changed file") || !expect(L"+1") || !expect(L"preview.txt") ||
                !expect(L"/diff") || !expect(L"Done in")) return 58;
            auto transcript = screen();
            if (transcript.find(L"Turn 1 ·") != transcript.npos || transcript.find(L"Turn 2 ·") != transcript.npos ||
                transcript.find(L"s task total") != transcript.npos) return 107;
            auto start = transcript.find(L"› line one");
            if (start == transcript.npos || transcript.find(L"  line two") != start+after.dwSize.X ||
                transcript.find(L"› line two") != transcript.npos) return 77;
            // Browsing history from the middle of a draft restores the caret too.
            committed = cursor;
            if (!type_keys(input,L"ab") || !press(input,VK_LEFT) || !press(input,VK_UP) || !expect(L"› line one")) return 64;
            cursor = committed;
            if (!press(input,VK_DOWN) || !type_keys(input,L"!") || !expect(L"› a!b") || !press(input,VK_ESCAPE)) return 65;
            cursor = committed;
            // Look at a result without committing the draft or printing the preview in scrollback.
            if (!type_keys(input,L"alpha beta") || !press(input,VK_LEFT,LEFT_CTRL_PRESSED) ||
                !press(input,'O',LEFT_CTRL_PRESSED) || !in_dock(L"│ PREVIEW_RESULT",draft+2) ||
                !press(input,VK_ESCAPE) || !in_dock(L"› alpha beta",draft)) return 101;
            if (!press(input,'R',LEFT_CTRL_PRESSED) || !type_keys(input,L"nomatch") ||
                !in_dock(L"No matching prompts",draft+1) || !press(input,VK_RETURN) ||
                !press(input,VK_ESCAPE) || !type_keys(input,L"!") || !in_dock(L"› alpha !beta",draft)) return 102;
            if (!press(input,VK_END) || !press(input,VK_BACK,LEFT_CTRL_PRESSED) ||
                !type_keys(input,L"gamma delta") || !press(input,VK_HOME) || !press(input,VK_RIGHT,LEFT_CTRL_PRESSED) ||
                !press(input,VK_DELETE,LEFT_CTRL_PRESSED) || !in_dock(L"› alpha delta",draft)) return 103;
            // A case-insensitive match in a later line restores the entire draft, not a flattened label.
            if (!press(input,'R',LEFT_CTRL_PRESSED) || !type_keys(input,L"LaSt") ||
                !in_dock(L"→ line one↵line two",draft+1) || !press(input,VK_RETURN) ||
                !in_dock(L"› line one",draft+4) || !in_dock(L"  last line",draft) || !press(input,VK_ESCAPE)) return 104;
        } else {
            if (!type_line(input, L"/runtime") || !expect(L"legacy or custom")) return 49;
            if (!type_line(input, L"/prompt") || !expect(L"saved console fixture")) return 50;
            if (!type_line(input, L"/prompt migrate") || !expect(L"Type yes:") || !type_line(input,L"no")) return 51;
            if (!type_line(input, L"/context") || !expect(L"Working context:")) return 26;
            if (!type_line(input, L"/context snapshot") || !expect(L"Saved context:")) return 27;
            if (!type_line(input, L"/history 1") || !expect(L"STREAM_SUCCESS")) return 25;
            if (!type_line(input,L"/timeline brief") || !expect(L"Live timings: brief")) return 108;
            if (!type_line(input, L"followup") || !expect(L"RESUME_SUCCESS") ||
                !expect(L"Turn 3 · Replied") || !expect(L"s task total") || !ready_prompt(L"Done in")) return 23;
            if (!type_line(input,L"/timeline off") || !expect(L"Live timings: off")) return 109;
            if (!type_line(input, L"/prompt migrate") || !expect(L"Type yes:") ||
                !type_line(input, L"yes") || !expect(L"Prompt migrated.")) return 52;
            if (!type_line(input, L"/runtime") || !expect(L"Microsoft FreeHand")) return 53;
            if (!type_line(input, L"third task") || !expect(L"THIRD_SUCCESS") || !ready_prompt(L"Done in")) return 28;
            if (!type_line(input, L"/context compact") || !expect(L"Type yes:")) return 29;
            if (!type_line(input, L"yes") || !expect(L"Summary installed")) return 30;
            if (!type_line(input, L"after summary") || !expect(L"AFTER_SUCCESS") || !ready_prompt(L"Done in")) return 31;
            if (!type_line(input, L"/performance") || !expect(L"Session performance:")) return 39;
            if (!type_line(input, L"/history search followup") || !expect(L"[followup]")) return 40;
            // The test driver and its child are alone in this private console.
            if (!type_line(input,L"/mouse on") || !in_dock(L"[Commands]",draft+1)) return 120;
            mouse = true;
            if (!type_keys(input,L"stall") || !click(input,L"[Send]") || !expect(L"WAITING_STREAM")) return 84;
            if (!type_keys(input,L"\033[200~draft\rtesX\033[201~") || !press(input,VK_LEFT) ||
                !press(input,VK_DELETE) || !type_keys(input,L"t") || !in_dock(L"draft↵test│",liveDraft) ||
                !type_keys(input,L"\r") || !in_dock(L"1 queued",activity)) return 85;
            if (!in_dock(L"› ↑ recall",liveDraft) || !in_dock(L"[Stop]",activity)) return 139;
            if (!GenerateConsoleCtrlEvent(CTRL_C_EVENT,0) || !expect(L"Interrupted.")) return 86;
            if (!ready_prompt(L"Stopped in")) return 91;
            if (!ready_prompt(L"  test")) return 92;
            if (!type_keys(input,L"!\r")) return 87;
            auto deadline = GetTickCount64()+5000;
            while (!fs::exists("working-marker") && GetTickCount64()<deadline) Sleep(15);
            if (!fs::exists("working-marker") || !type_keys(input,L"nxt") || !press(input,VK_LEFT) ||
                !press(input,VK_LEFT) || !in_dock(L"n│xt",liveDraft)) return 88;
            if (!click(input,L"[Stop]") || !expect(L"Interrupted.") ||
                !ready_prompt(L"Stopped in") || !ready_prompt(L"› nxt")) return 89;
            if (!type_keys(input,L"e\r") || !in_dock(L"› Steer or queue",liveDraft)) return 90;
            deadline = GetTickCount64()+5000;
            while (!fs::exists("finishing-marker") && GetTickCount64()<deadline) Sleep(15);
            // Hold Bash open until two prompts have been queued. A slash command
            // must remain editable across both turns, even after pressing Enter.
            if (!fs::exists("finishing-marker") || !click(input,L"[Output]") || !in_dock(L"│ LIVE_PREVIEW",activity+1) ||
                !click(input,L"[Hide]") || !in_dock(L"[Output]",activity) ||
                !press(input,'O',LEFT_CTRL_PRESSED) || !in_dock(L"│ LIVE_PREVIEW",activity+1) ||
                !press(input,'O',LEFT_CTRL_PRESSED) || !in_dock(L"[Output]",activity)) return 105;
            if (!type_keys(input,L"queued temp") || !press(input,VK_BACK,LEFT_CTRL_PRESSED) ||
                !type_keys(input,L"one") || !press(input,'Q',LEFT_CTRL_PRESSED) || !in_dock(L"1 queued",activity)) return 93;
            if (!type_keys(input,L"\033[200~queued\rtwo\033[201~") || !click(input,L"[Queue]") || !in_dock(L"2 queued",activity)) return 95;
            if (!type_line(input,L"steer") || !in_dock(L"3 queued",activity) || !press(input,VK_UP) ||
                !in_dock(L"steer│",liveDraft) || !type_keys(input,L" now") || !click(input,L"[Steer]") || !in_dock(L"3 queued",activity)) return 97;
            if (!type_line(input,L"/branch") || !in_dock(L"/branch│",liveDraft)) return 96;
            std::ofstream("finish-turn") << "done";
            if (!expect(L"RECOVERED") || !expect(L"› queued one") || !expect(L"FIRST_ANSWER") ||
                !expect(L"› queued") || !expect(L"  two") || !expect(L"SECOND_ANSWER") ||
                !ready_prompt(L"Done in") || !ready_prompt(L"› /branch")) return 94;
            if (!type_keys(input,L"\r") || !expect(L"Branched to ")) return 41;
        }
        if (!type_line(input, L"/quit") || WaitForSingleObject(child.get(), 5000) != WAIT_OBJECT_0) return 24;
        if (resume) return 0;
        auto session = fs::directory_iterator(home / "sessions")->path();
        std::ofstream(session / "prompt.md") << "saved console fixture";
        int result = exercise(cli, base, true);
        if (result) return result;
        for (const auto& file : fs::directory_iterator(session / ".state")) {
            if (file.path().filename().string().starts_with("prompt-")) {
                std::string backup;
                std::getline(std::ifstream(file.path()), backup);
                return backup == "saved console fixture" ? 0 : 54;
            }
        }
        return 55;
    }
    // Mouse capture is scoped to the interactive surface, not the shell.
    if (!type_line(input,L"/mouse on") || !in_dock(L"[Commands]",draft+1)) return 111;
    DWORD actual = 0;
    if (!GetConsoleMode(input,&actual) || actual != mouseMode) return 112;
    if (!click(input,L"[Commands]") || !click(input,L"All commands") || !in_dock(L"› /help",draft)) return 113;
    if (!press(input,VK_ESCAPE) || !press(input,VK_ESCAPE) || !press(input,VK_ESCAPE) ||
        !type_keys(input,L"ab\ncd") || !click(input,L"› ab",3) || !type_keys(input,L"!") ||
        !in_dock(L"› a!b",draft+1)) return 114;
    // Click through an actual picker and check that both draft and insertion point survive.
    if (!click(input,L"[Thinking:") || !click(input,L"  full") || !click(input,L"[Select]") ||
        !in_dock(L"[Thinking: full]") || !type_keys(input,L"?") || !in_dock(L"› a!?b",draft+1)) return 115;
    if (!click(input,L"[Thinking:") || !click(input,L"[Back]") || !in_dock(L"› a!?b",draft+1)) return 116;
    if (!click(input,L"[Thinking:") || !click(input,L"→ titles",2,true) || !in_dock(L"[Thinking: titles]")) return 117;
    if (!press(input,VK_ESCAPE) || !type_line(input,L"/mouse off") || !in_dock(L"/ commands",draft) ||
        !GetConsoleMode(input,&actual) || actual != initial) return 118;
    // Some terminals consume Ctrl+V and send the clipboard as key events.
    // Even a trailing CR and a line that looks like a command must stay in the draft.
    std::wstring report = L"Report\r";
    for (int i = 0; i < 300; ++i) report += L"section " + std::to_wstring(i) + L"\r";
    report += L"\r\n/quit\rfinal\r";
    if (!type_keys(input,report) || !expect(L"305/305")) return 78;
    if (!expect(L"› section 299") || !expect(L"  /quit") || !expect(L"  final") || !press(input,VK_ESCAPE)) return 79;
    cursor = committed;
    // Up/Down keep the preferred column across short rows. The continuation
    // is indented under the draft without adding shortcut rows.
    if (!type_keys(input,L"abcd\nx\n1234") ||
        !in_dock(L"  x",draft+1) || !in_dock(L"1234",draft) ||
        !press(input,VK_UP) || !press(input,VK_UP) ||
        !type_keys(input,L"!") || !expect(L"› abcd!")) return 62;
    cursor = committed;
    if (!press(input,VK_DOWN) || !press(input,VK_DOWN) || !type_keys(input,L"?") ||
        !expect(L"  x  ") || !expect(L"  1234?") || !press(input,VK_ESCAPE)) return 63;
    cursor = committed;
    // A soft-wrapped row has the same navigation as an explicit newline.
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE),&info)) return 66;
    int available = info.srWindow.Right-info.srWindow.Left-3;
    if (available < 8 || !type_keys(input,std::wstring(available+3,L'z')) || !press(input,VK_UP) ||
        !type_keys(input,L"!") || !expect(L"› zzz!zzz") || !press(input,VK_ESCAPE)) return 67;
    cursor = committed;
    // Description matches fill the draft, never execute a command. Esc undoes
    // completion and returns to the exact search (including capitalization).
    if (!type_keys(input,L"/Reasoning") || !expect(L"→ /thinking")) return 68;
    cursor = committed;
    if (!type_keys(input,L"\r") || !expect(L"› /thinking")) return 69;
    cursor = committed;
    if (!press(input,VK_ESCAPE) || !expect(L"› /Reasoning") || !press(input,VK_ESCAPE) ||
        !press(input,VK_ESCAPE)) return 70;
    cursor = committed;
    if (!type_keys(input,L"/checkpoint") || !expect(L"1/2") || !press(input,VK_DOWN) ||
        !type_keys(input,L"\t") || !expect(L"› /snapshots")) return 71;
    cursor = committed;
    if (!type_keys(input,L"\t") || !expect(L"› /snapshot ") || !press(input,VK_ESCAPE) ||
        !press(input,VK_ESCAPE) || !press(input,VK_ESCAPE)) return 72;
    cursor = committed;
    if (!type_keys(input,L"/the") || !expect(L"Terminal colors")) return 57;
    if (!resize_menu()) return 59;
    cursor = committed;
    // Send the filter only after the picker takes ownership of input, not
    // as one multiline paste into the composer.
    if (!type_line(input,L"\t")) return 42;
    DWORD pickerMode = initial;
    auto deadline = GetTickCount64()+3000;
    while (GetConsoleMode(input,&pickerMode) && pickerMode == initial && GetTickCount64() < deadline) Sleep(10);
    if (pickerMode == initial || !type_line(input,L"vio") || !expect(L"Theme: violet")) return 42;
    if (!type_line(input,L"/theme titanium") || !expect(L"Theme: titanium")) return 60;
    if (!type_line(input,L"/theme default") || !expect(L"Theme: titanium")) return 61;
    if (!type_line(input,L"/memory save architecture decision") || !expect(L"Memory updated:")) return 43;
    if (!type_line(input,L"/memory search architecture") || !expect(L"architecture decision")) return 44;
    // Checkpoint and recovery are local commands: no login, trust or model needed.
    if (!type_line(input, L"/snapshot") || !expect(L"Saved workspace: ") || !expect(L"excluded entries")) return 32;
    auto buffer = screen();
    auto pos = buffer.find(L"Saved workspace: ");
    if (pos == buffer.npos) return 33;
    auto point = buffer.substr(pos + std::wstring_view(L"Saved workspace: ").size(), 12);
    std::ofstream("new.txt") << "preview";
    if (!type_line(input,L"/diff " + point) || !expect(L"preview") || !type_line(input,L"q")) return 34;
    if (!type_line(input,L"/restore " + point) || !expect(L"Type yes:") || !type_line(input,L"no") ||
        !expect(L"No changes applied") || !fs::exists("new.txt")) return 35;
    if (!type_line(input,L"/restore " + point) || !expect(L"Type yes:") || !type_line(input,L"yes") ||
        !expect(L"Workspace updated") || fs::exists("new.txt")) return 36;
    if (!type_line(input,L"/undo") || !expect(L"Type yes:") || !type_line(input,L"yes") ||
        !expect(L"Workspace updated") || !fs::exists("new.txt")) return 37;
    if (!type_line(input,L"/redo") || !expect(L"Type yes:") || !type_line(input,L"yes") ||
        !expect(L"Workspace updated") || fs::exists("new.txt")) return 38;
    const auto file = home / "openai.dpapi";
    // Both cancellation keys must restore echo without retaining partial input.
    for (wchar_t cancel : {L'\x1b', L'\x03'}) {
        if (!type_line(input, L"/login openai") || !expect(L"OpenAI API key", true)) return 15;
        committed = cursor;
        if (!type_keys(input, std::wstring(sample) + cancel) || !expect(L"› What would you like to work on?") || fs::exists(file)) return 16;
        cursor = committed;
    }
    if (!type_line(input, L"/login") || !expect(L"Choose 1, 2 or 3")) return 17;
    if (!type_line(input, L"2") || !expect(L"OpenAI API key", true)) return 7;
    if (!type_line(input, sample) || !expect(L"API key saved")) return 8;
    if (!fs::is_regular_file(file) || !fs::file_size(file)) return 9;
    if (!type_line(input, L"/status") || !expect(L"OpenAI API key")) return 10;
    if (!type_line(input, L"/logout") || !expect(L"Signed out") || fs::exists(file)) return 11;
    if (!type_line(input,L"/mouse on") || !in_dock(L"[Commands]",draft+1)) return 119;
    if (!type_line(input, L"/quit") || WaitForSingleObject(child.get(), 5000) != WAIT_OBJECT_0) return 12;
    DWORD status = 0;
    if (!GetExitCodeProcess(child.get(), &status) || status != 0) return 13;
    if (!GetConsoleMode(input,&actual) || actual != initial) return 121;
    if (fs::exists(home / "sessions") && !fs::is_empty(home / "sessions")) return 14;
    return 0;
}

int launch(const std::wstring& cli, const fs::path& cwd, std::wstring base) {
    wchar_t self[32768];
    auto length = GetModuleFileNameW(nullptr, self, 32768);
    if (!length || length == 32768) return 1;
    auto line = L"\"" + std::wstring(self, length) + L"\" --driver \"" + cli + L"\"";
    if (!base.empty()) line += L" " + base;
    Handle job(CreateJobObjectW(nullptr, nullptr), CloseHandle);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        return 1;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(self, line.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE | CREATE_SUSPENDED,
                        nullptr, cwd.c_str(), &si, &pi)) return 1;
    Handle driver(pi.hProcess, CloseHandle);
    Handle thread(pi.hThread, CloseHandle);
    if (!AssignProcessToJobObject(job.get(), driver.get())) {
        TerminateProcess(driver.get(), 1);
        return 1;
    }
    if (ResumeThread(thread.get()) == DWORD(-1) || WaitForSingleObject(driver.get(), 45000) != WAIT_OBJECT_0)
        return 1;
    DWORD status = 0;
    if (!GetExitCodeProcess(driver.get(), &status) || status != 0) {
        std::fprintf(stderr, "Console login failed at step %lu\n", status);
        return 1;
    }
    return 0;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if ((argc == 3 || argc == 4) && std::wstring_view(argv[1]) == L"--driver") return exercise(argv[2], argc == 4 ? argv[3] : L"");
    if ((argc != 2 && argc != 3) || !fs::path(argv[1]).is_absolute()) return 1;
    auto cwd = fs::temp_directory_path() / (L"fhwin-login-" + std::to_wstring(GetCurrentProcessId())
                                            + L"-" + std::to_wstring(GetTickCount64()));
    if (!fs::create_directory(cwd)) return 1;
    fs::create_directory(cwd / "project");
    auto result = launch(argv[1], cwd / "project", argc == 3 ? argv[2] : L"");
    std::error_code ec;
    fs::remove_all(cwd, ec);
    return result;
}
