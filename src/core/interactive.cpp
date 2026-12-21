#include "core/interactive.hpp"
#include "core/prompt.hpp"

namespace fh {
namespace {
// Microsoft FreeHand 200c7d9586, session.py and runtime/progress.py.
// Copyright (c) Microsoft Corporation. See src/prompts/Microsoft-FreeHand-LICENSE.txt.
constexpr std::string_view interactive = R"fh(
This is an interactive session with a person. A reply without a tool call ends your turn and is shown to them; their next message continues the session.

## Progress updates
Before your first tool call, state in one sentence what you are about to do. While working, give short updates at
key moments: when you find something, change direction, or hit a blocker. Brief is good; silent is not. One sentence
per update is almost always enough. Use the person's language.
Share useful findings, decisions and next steps, not your internal deliberation. Group related operations into one
update rather than narrating each tool call. Do not invent progress or repeat an update when nothing has changed.
Before a lengthy operation, briefly say what you are doing and why. If work remains, include your update with the
next tool call in the same response: a reply without a tool call ends your turn. Finish with the result, not a promise
to keep working.
)fh";
constexpr std::string_view reminder = R"fh([harness] The user hasn't heard from you in a while. As you continue, keep them updated when there's something to tell: a finding, a change of plan, or a blocker. One short sentence is enough; don't narrate internal deliberation or invent progress. If work remains, include the update with your next tool call in the same response.)fh";
}

RequestPrompt request_prompt(const Options& opts) {
    RequestPrompt result{opts.instructions, false};
    if (!opts.interactive || opts.paper || opts.control_window) return result;
    // Never silently change saved custom or legacy prompts. An empty path is a /prompt preview.
    if (opts.session.empty() ? opts.instructions != prompt_template()
                             : opts.instructions != freehand_prompt(opts.session, opts.api)) return result;
    result.progress = true;
    result.instructions += interactive;
    return result;
}

void ProgressReminder::observe(std::string_view text, Clock::time_point now) {
    if (text.find_first_not_of(" \t\r\n\v\f") == text.npos) {
        ++silent_;
    } else {
        silent_ = sent_ = 0;
        since_ = now;
    }
}

std::string_view ProgressReminder::note(Clock::time_point now) {
    if (!silent_ || sent_ >= 3) return {};
    if (silent_ < 5 && now - since_ < std::chrono::seconds(60)) return {};
    ++sent_;
    silent_ = 0;
    since_ = now;
    return reminder;
}
} // namespace fh
