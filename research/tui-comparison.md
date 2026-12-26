# Frank terminal design: editing, activity and review

Desk study of public docs and implementation at the linked revisions, not a usability trial or a performance ranking. The images belong to their respective projects. No external agent needs to run to compare them.

## What to borrow

| Reference | Observed behavior | Frank decision |
| --- | --- | --- |
| [Pi · interactive screen][pi-img] | [Fullscreen by default, normal scrollback optional][pi]. Search commands with `/`, paths with `@`. [Up/Down reach history at editor boundaries][keys]. `Enter` while busy steers; a follow-up is separately queued. | Borrow the editor and search. Keep normal scrollback initially; don't overload Enter while busy. File lookup is a separate, explicit action, not an always-on scan. |
| [Oh My Pi · command demo][omp-img] | [A focused overlay returns to the composer][omp]. [Detailed, concise and hidden tool activity; recoverable drafts][omp-keys]. [History appends and live row replacements are distinct operations][frames]. | Keep the composer alive behind menus. Show compact successes and explicit failures. Don't promise to expand text the terminal already scrolled away; open a separate inspector. |
| [T3 Code · desktop and mobile][t3-img] | Graphical, not a terminal renderer. [Diff source selector, line comments collected in the composer][review]. [Grouped work exposes failure at the summary level][group]. [Opening details anchors the reader rather than following new output][anchor]. | Start review at the selected exchange, not today's disk. Let the user insert a visible path + line reference into their draft. No permanent sidebar, worktree manager or automatic attachment. |
| [Codex · Windows paste handling][paste] | Some terminals deliver multiline paste as a burst of characters and Enter events; [the composer][composer] distinguishes editing, completion and submission. | Test physical keys, clipboard actions and terminal-initiated paste separately. A pasted `/undo` or newline must not execute a command. Prefer explicit paste boundaries; timing alone can't guarantee intent. |

## Current Windows layout

[Rendered preview](../assets/frank-terminal.png) · [Controls](../docs/guide.md#interactive-controls)

- The [Codex idle snapshot](https://github.com/openai/codex/blob/f8cc658d4616a071489aa0d2d67a04b57cb20412/codex-rs/tui/src/chatwidget/snapshots/codex_tui__chatwidget__tests__reasoning_shortcut_max_footer.snap) keeps the input marker, model and shortcut separate. Frank puts the keyboard actions on the right so their position doesn't depend on the draft length.
- [Claude Code’s status line](https://code.claude.com/docs/en/statusline) separates project and context information from transient hints. Frank uses thin rules instead of a filled panel and keeps the terminal background. The lower rule costs one row, so it disappears below 53 columns or 18 rows.
- [Pi’s interactive editor](https://raw.githubusercontent.com/earendil-works/pi/main/packages/coding-agent/docs/usage.md) stays useful during tool calls. In Frank’s four-row layout, the draft stays on the same row while the hints change from send/newline to steer/queue. The result remains visible when queued work ends with a slash command in the draft.

The editor keeps native terminal scrollback and text selection by default. The earlier iterations below are historical. The preview renders an 88×21 ConPTY screen buffer in Cascadia Mono, not a pixel capture of Windows Terminal.

## First pass: borderless composer

The normal one-line editor uses **three rows instead of five**: status and a right-aligned hint, the draft, then metadata. That leaves two more rows of transcript in a 24-line window. The prompt marker and indentation work without color. No frame, continuation bar or background fill is drawn. Status, draft and metadata inherit the terminal background. The menu sits directly above the draft, so a selection stays near the caret.

- [Command Line Interface Guidelines: output](https://clig.dev/#output) recommends intentional color and readable uncolored output. Keep the active marker and explicit error text; quiet the model and branch labels.
- [fish prompts](https://fishshell.com/docs/current/prompt.html) separate primary input from right-aligned information. [Starship](https://starship.rs/config/#git-branch) marks truncated names with an ellipsis. Use whole shortcut hints or drop them; never show a dangling separator in place of a branch name.
- [Pi's keybindings][keys] distinguish vertical editing from history at the boundaries. The native renderer and arrow keys now share visual line offsets. A short intermediate line does not erase the preferred column. The status shows the current visual line and total when the draft scrolls.

These are layout and interaction decisions, not measured usability improvements. The HTML sketches illustrate alternatives; the native console tests exercise the real editor.

## Second pass: identity, discovery and accessibility

Three parallel read-only reviews evaluated the existing code and design notes. These were design recommendations, not new user research. The following changes were checked against the native client:

| Review | Decision | Check |
| --- | --- | --- |
| Visual hierarchy | Replace the large logo and verbose login report with two lines: a small ƒ/ mark, name, version and project, then connection state and shortcuts. Keep private account details in /status. Use a single success or failure glyph with elapsed time aligned right. | At 80×24 the prompt, welcome, operations and diffs need no background paint. The right edge remains available for context and timing. |
| Discoverability | Search command descriptions only when the name prefix has no results. Rank exact commands first, keep declaration order for other matches, and show position and total. Accepting a suggestion changes text, not the workspace. | Type /Reasoning, Enter, Esc to restore the query. Type /checkpoint and use Down, Tab and Tab again to cycle through both matches. |
| Accessibility | Avoid reverse video and blue bars in pickers. Use an arrow and a no-results message, not just color. Ignore hidden suggestions and stop the spinner timer while idle. | Check 32×3, 44×12 and 80×24 in ConPTY and run terminal_login with NO_COLOR. The user can type /th at three rows without invisible selection intercepting arrows or Enter. |

The native tests use a private Windows console. ConPTY probes used disposable homes and a synthetic resumed session. These checks cover character cells and key behavior, not pixel appearance, complex Unicode grapheme navigation or screen-reader usability. The HTML examples remain interaction sketches, not screenshots.

## Keeping status separate from scrollback

[Pi][pi] offers a fixed editor and status area in fullscreen mode. [Codex’s bottom pane](https://github.com/openai/codex/blob/main/codex-rs/tui/src/bottom_pane/mod.rs) keeps temporary activity and menus separate from conversation history. [prompt_toolkit](https://github.com/prompt-toolkit/python-prompt-toolkit/blob/main/src/prompt_toolkit/shortcuts/prompt.py) separates continuation prompts from the bottom toolbar.

Frank keeps native scrollback, rather than switching the conversation to an alternate screen. The last visible row belongs to model and usage metadata. Above it, the prompt grows upward while editing; activity replaces the prompt while working. A submitted message has one marker, a two-cell continuation indent and whitespace separating it from the surrounding transcript. Adjacent runs of identical styling share a write within each provider delta, not across deltas. The original task, newlines and saved history are unchanged.

## One scenario for the next preview

Write a two-line follow-up. Press **F2** on a turn with three commands, one failed. Select the failure, see the actual command, exit status and bounded output, not a guessed explanation. Close it and press **F3**. Review the saved file pair from that same turn, select lines, and add an editable note to the draft. Press **Esc**. The draft, prior cursor and selections survive view changes. Only an explicit submit sends anything. Without snapshots, the review says why it is unavailable; it never silently switches to the live directory.

## Scope and implementation order

1. **Composer, then palette.** The editor now handles multiline drafts, wrapping, boundary history and a slash menu. For additional views, store draft and caret independently of focus. Keep edit undo distinct from workspace undo. Use one command description table for Tab, hints and help. A suggestion fills text, never triggers a restore. Esc closes the top view first. Keep Ctrl+J and slash equivalents for hosts that intercept shortcuts.
2. **Rendering.** `src/cli/main.cpp` currently hides and shows the footer around live deltas. Keep a single console writer. Append settled text once; redraw changed composer/status rows together. Merge superseded paints, never discard text or terminal events. Flush on error, finish and cancellation. Stop animation timers while idle. Keep plain and JSON paths independent.
3. **Inspection at the prompt first.** `/browse tools` currently gets `last_tool`, not a list. A true F2 inspector needs a bounded per-turn list of outcomes and on-demand details. Live inspection would need input handling during execution, not just another case in the idle editor. `/browse diff` already defers `line_diff` to selection. `Workspace::diff("")` uses the last matching saved pair; for older exchanges use their explicit IDs. Label these **Changes during request** (not proof of authorship). Label a separately requested disk comparison **Snapshot → disk**. Preserve exclusions, binary/truncation indicators and all recovery confirmations. A review note should name its saved version and line side; never silently send historical code.

## How to decide whether it is fast enough

Compare the existing C++ client and candidate with identical synthetic event streams, console settings and dimensions. Run at 80×24 and 140×40, then resize mid-stream. Measure p50/p95 key-to-console-write latency (not pixel latency), CPU time, writes, rows touched and idle wakeups. Repeat the same edit after 10 and 10,000 completed turns. No history walk, disk scan, Git command or provider call on ordinary typing. No periodic idle paint. Verify Unicode graphemes, paste, rapid typing, attention to failures, focus restoration, `NO_COLOR`, and byte-identical headless outputs. Test Windows Terminal and conhost independently. No performance numbers are inferred from upstream designs.

[pi-img]: https://github.com/earendil-works/pi/blob/992d4b2ea13a9fa7d963e44333e6fa47af1a0292/packages/coding-agent/docs/images/interactive-mode.png
[pi]: https://github.com/earendil-works/pi/blob/992d4b2ea13a9fa7d963e44333e6fa47af1a0292/packages/coding-agent/docs/usage.md
[keys]: https://github.com/earendil-works/pi/blob/992d4b2ea13a9fa7d963e44333e6fa47af1a0292/packages/coding-agent/docs/keybindings.md
[omp-img]: https://github.com/can1357/oh-my-pi/blob/4428cb0c569f19507cea63d0390d4e2ba7706771/assets/slash.webp
[omp]: https://github.com/can1357/oh-my-pi/blob/4428cb0c569f19507cea63d0390d4e2ba7706771/docs/tui.md
[omp-keys]: https://github.com/can1357/oh-my-pi/blob/4428cb0c569f19507cea63d0390d4e2ba7706771/docs/keybindings.md
[frames]: https://github.com/can1357/oh-my-pi/blob/4428cb0c569f19507cea63d0390d4e2ba7706771/docs/tui-core-renderer.md
[t3-img]: https://github.com/pingdotgg/t3code/blob/d658bfd40f11a094adbc5fc39a6a0673a0e7ece4/.github/readme/hero.webp
[review]: https://github.com/pingdotgg/t3code/blob/d658bfd40f11a094adbc5fc39a6a0673a0e7ece4/docs/user/diffs.md
[group]: https://github.com/pingdotgg/t3code/blob/d658bfd40f11a094adbc5fc39a6a0673a0e7ece4/apps/web/src/components/chat/TimelineWorkGroupRows.tsx#L780-L795
[anchor]: https://github.com/pingdotgg/t3code/blob/d658bfd40f11a094adbc5fc39a6a0673a0e7ece4/apps/web/src/components/chat/MessagesTimeline.tsx#L583-L605
[paste]: https://github.com/openai/codex/blob/bbbd405283202f44a80ebe5efae8f9d0ba8881c6/codex-rs/tui/src/bottom_pane/paste_burst.rs
[composer]: https://github.com/openai/codex/blob/bbbd405283202f44a80ebe5efae8f9d0ba8881c6/codex-rs/tui/src/bottom_pane/chat_composer.rs
