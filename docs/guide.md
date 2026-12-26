# Frank user guide

[Project overview](../README.md) · [Build from source](#build-from-source) · [Sign in](#sign-in-from-the-terminal) · [CLI examples](#cli-examples) · [Interactive controls](#interactive-controls) · [Configuration](#configuration) · [Sessions and recovery](#sessions-and-recovery)

An independent native C++20 port of [Microsoft FreeHand](https://github.com/microsoft/FreeHand/tree/200c7d95865d81901c6dc2d9a33a64de433e7803) for Windows 11 x64. This is a preview, not Microsoft’s application. It uses the OpenAI Responses API, one Git Bash tool, an editable transcript and a usage meter.

The optional **[paper profile and evaluation toolkit](../research/README.md)** uses `--paper -p TASK` for the Appendix B loop, raw provider-native transcripts and cost accounting. The build preset `paper` does not force the runtime flag. Legacy sessions keep their own format.

New development and paper sessions share the exact Microsoft FreeHand **base prompt**. [Runtime audit and paired benchmarks](../research/fidelity.md) describe what still differs from Microsoft's interactive app and from the paper. The Microsoft and pi-mono MIT notices are included in source and releases. [Function-level comparisons](../tests/compare-runtime.md) use the upstream Python source in tests only.

## Run the preview

Extract the ZIP to a directory you control. Install [Git for Windows](https://gitforwindows.org/) if needed. The executable includes its C++ runtime. It can run without Python, Node.js or WSL.

In PowerShell, set `$frank` to the extracted executable and run the offline check from the project you want to work in.

```powershell
$frank = 'C:\Tools\frank\frank.exe'
& $frank doctor
& $frank --help
```

**Commands run as your Windows account.** They can change files and access the network. The working directory and Job Objects do not provide a sandbox. Use a disposable VM for untrusted projects. The program sends your task, conversation and tool output to your configured provider. Normal model usage can incur charges.

## Sign in from the terminal

```powershell
& $frank
```

Type `/login` at the `>` prompt and press Enter. Signing in works before granting host execution. The login menu offers two methods.

1. **Continue with ChatGPT** opens the default browser. Choose your account and workspace and review plan access. Return to the terminal when prompted. [Eligible accounts](https://developers.openai.com/siwc/token-sharing-open-source) can use their plan or credits without an API key. The browser returns to a temporary listener on this PC at `127.0.0.1`. The listener closes after the callback, cancellation or five minutes. Use `/login new` for another account or workspace.
2. **Enter an OpenAI API key** opens a hidden console prompt. Paste only the key there and press Enter. Escape cancels. The key is checked by the service on the next request. API usage is billed separately. Never include a key as an argument or send it in a task.

Use `/status` to see the current sign-in, `/trust` to approve the current project, and `/quit` to exit. You can also sign in directly from PowerShell.

```powershell
& $frank /login                 # same menu, also accepts frank login
& $frank /login chatgpt         # open browser sign-in directly
& $frank /login openai          # hidden API-key prompt
& $frank /status
& $frank --allow-host-exec -p 'Summarize how this project builds'
```

**Storage and sign-out.** Windows DPAPI protects saved credentials for your Windows user under the frank data folder. Any program running as you can potentially access them. Signing in or out during a conversation closes that session before the next task. `/logout` or `& $frank logout` clears the saved API key and local OAuth tokens and attempts remote revocation of this installation's saved ChatGPT grants. It keeps registration identifiers and account information for later sign-in. It does not delete API keys on OpenAI's platform or unset environment variables. [Manage ChatGPT usage and access](https://chatgpt.com/settings/usage).

**How frank chooses credentials.** Saved login applies only to the default OpenAI endpoint. An explicit `--api-key-env` takes precedence. Without a saved login, the default is `OPENAI_API_KEY`. No automatic switch to API billing occurs when a ChatGPT request is declined. ChatGPT uses the first listed model for the connection unless configured otherwise. API-key sessions default to `gpt-5.4`. Choose a supported Responses model via `--model`. Dollar budgets apply to API pricing only.

`--allow-host-exec` authorizes commands for one invocation. It does not import repository instructions. For a known project, `& $frank trust` asks for confirmation and remembers the canonical directory. Trust alone does not add instructions to a prompt. Use `& $frank untrust` to remove that permission. Existing sessions retain their history.

### CLI examples

With credentials available and the current folder trusted, use these PowerShell commands.

```powershell
& $frank                                        # interactive session, /quit to exit
& $frank -p 'Run the unit tests'                # final reply on stdout, progress on stderr
& $frank sessions                               # newest local session first
& $frank -c -p 'Explain the failures'            # continue here
& $frank --resume 3abf1 -p 'Show the changes'   # replace the example ID prefix
& $frank --json -p 'Check the build'            # newline-delimited events
& $frank --max-turns 5 --timeout 60 -p 'Inspect the build configuration'
```

Use `-p -` to read UTF-8 input from stdin. In PowerShell 7, for example, run `Get-Content -Raw task.md | & $frank -p -`. For a task, JSON output includes a final `result` with `status`, `summary` and `session`. Exit codes are 0 for success, 1 for a stopped or failed turn, 2 for setup or local errors, and 130 for an interrupted turn. Ctrl+C or Ctrl+Break cancels the current request or command. Inspect changes before resuming an interrupted job.

### Interactive controls

Run `frank` from PowerShell in Windows Terminal. Frank uses normal terminal scrollback and text selection. Type `/` to find commands by name or purpose, `/theme` to choose colors, or `/mouse on` to enable clickable controls. Type `/quit` to return to the shell.

![Frank CLI with project details and shortcuts on the left, a gold pixel portrait on the right and a framed prompt below](../assets/frank-terminal.png)

**Reading the prompt:** The welcome screen shows the project, Git branch when available, sign-in status and shortcuts next to Frank. At 53 columns and 18 rows or larger, type after `›` inside the frame. The lower edge shows keyboard hints as you type. Open suggestions with `/` or search past prompts with Ctrl+R. The status line below shows the model, effort, project, branch and usage as space permits. While a task runs, the top line shows activity and the lower line shows how to steer or queue a follow-up. Smaller windows use a compact prompt.

**Timing and usage:** The timer keeps counting through thinking, writing and running commands, then resets for the next turn. Each completed turn leaves a row below its reply or command descriptions with the turn number, action and failure counts when applicable, and total elapsed time including model and tool time. The final “Done in” time covers the whole task. These rows appear only in the terminal. Context, token counts, and estimated API cost or plan status update when the provider returns usage.

**While Frank works:** Type or paste a follow-up at any time during a model request or Bash command. The draft preview uses `│` for the caret and `↵` for a newline. Press **Enter** to steer: the correction goes to the next model request, after any in-flight response and its commands finish. It does not interrupt a running command. Press **Ctrl+Q** or **Ctrl+Enter** for a separate task, run in submission order after the active task succeeds. Prefer Ctrl+Q if Windows Terminal intercepts Ctrl+Enter or sends it as plain Enter. The activity row counts both kinds. Press **Up** on an empty draft to withdraw the latest pending message and edit it. Shift+Enter inserts a newline; Esc clears only the draft. Slash commands stay in the draft until you press Enter at the idle prompt.

**Mouse controls:** By default, only the viewer uses the mouse wheel. Type `/mouse on` to enable clickable controls for this project. `/mouse` shows the saved setting; `/mouse off` releases capture, including wheel input in the viewer. In Windows Terminal, hold **Shift** while dragging to select ordinary text when mouse reporting is active. If your terminal intercepts a gesture, use the keyboard or turn capture off.

- Click in the idle draft to place the caret. **Commands** opens slash suggestions; **History** searches previous prompts. Scroll over the list and click a row to fill the draft **without running it**. **Send** submits a regular message. Slash commands still require Enter.
- Click the model, effort or thinking setting to open its picker. **Changes** opens the changed files. **Output** previews the last result; **More** opens it in the viewer. Inspecting work preserves the draft and caret.
- In a full-screen list, click a row and **Select**, or double-click it. **Back** returns without choosing. While Frank works, use **Stop**, **Output**/**Hide**, or type a follow-up to reveal **Steer** and **Queue**. Controls that do not fit are omitted. All keyboard shortcuts remain available.

**Keyboard shortcuts in PowerShell and Windows Terminal:** Frank handles these keys directly while its editor is active. No profile edits are needed.

| Shortcut | What it does |
| --- | --- |
| **Ctrl+R** at the prompt | Search up to 100 recent prompts in this session, newest first. Type to filter, use ↑/↓ or Ctrl+R to cycle, then Enter to put the full match in the editor **without sending**. Esc restores your draft and caret. |
| **Ctrl+O** while a command runs | Peek at up to three recent lines from the live preview (first 40,000 bytes). Press again to hide. The panel closes automatically when the command ends. |
| **Ctrl+O** at the prompt | Peek at the last command result, up to five lines. Ctrl+O or Esc closes the panel. Use `/tools last` for more. Command output may contain sensitive text. |
| **Ctrl+← / Ctrl+→** | Move by whitespace-separated words in the editor or a live draft. |
| **Ctrl+Backspace / Ctrl+Delete** | Delete the previous or next word. Ctrl+W also deletes the previous word if your terminal forwards it. |

**Stop a turn:** Ctrl+C or Ctrl+Break cancels the active request or command and returns to the same conversation. If a turn stops or fails, unsent prompts and any unfinished draft return to the editor as separate drafts for review instead of sending automatically. It does not undo changes already made; check `/diff` before continuing. In one-shot mode (`-p`), cancellation exits with code 130.

**Find a command:** Type `/` and a name prefix. If no command starts with your search, Frank searches descriptions, too: try `/reasoning` for `/thinking` or `/checkpoint` for `/snapshot` and `/snapshots`. Use Up/Down to select and Tab to fill or cycle. Enter fills a partial match first; it only runs a command already in the draft. Esc undoes a completion or closes the suggestions.

**Editing a draft:** Shift+Enter (or Ctrl+J if your terminal maps Shift+Enter to Enter) inserts a newline. Enter submits. The composer wraps and grows upward to five rows before scrolling. Each submitted message has one `›` marker; wrapped lines and explicit newlines align under the text. Spacing is display-only, not added to model input. Up/Down move between lines, including wrapped lines. Up on the first line and Down on the last browse prompt history. Returning to your draft restores the cursor. Left/Right, Home/End and Delete edit the draft; Esc clears it when the suggestions are closed. Tab cycles slash-command completions.

| Command | Behavior |
| --- | --- |
| `/prompt` | Show the system instructions in use or the saved session selected for resume. Before creation, show the template with its two placeholders. This is not the tool schema, conversation or transient memory. |
| `/runtime` | Show the profile, prompt match, tool and transcript format, first-message prefix, summaries, meter and snapshots. No provider request. |
| `/prompt migrate` | After `yes`, back up this session’s prompt under `.state/prompt-<id>.md` and adopt the current base for subsequent calls. No transcript conversion, new model, replay or history deletion. Backups are private; to revert, close the session and copy the backup over its `prompt.md`. |
| `/model` | Select by number or type a Responses model ID. ChatGPT lists visible models from the service. API/custom endpoints accept the model ID you supply. `/model default` removes the project override. Changing model starts a new session, keeping the old one resumable. |
| `/thinking [titles\|full\|off]` | Choose how to display public provider summaries. `titles` (default) shows a temporary activity title; `full` requests `detailed` public summaries on interactive Responses calls and prints each confirmed part once in the console; `off` hides it. Saved by project. The provider may still return only a heading or no summary. This setting does not change reasoning effort or the system prompt. The session journal records completed public summary parts (up to 20,000 characters each) only after a successful response, independent of display mode. |
| `/effort` or `/thinking LEVEL` | Pick `default`, `none`, `minimal`, `low`, `medium`, `high`, or `xhigh`. `/thinking high` changes the next request without resetting history. New sessions use `high` unless configured. `default` falls back to `medium` for standard interactive and headless Responses requests. In paper mode it omits the effort field. Support varies by model and provider. |
| `/persist on` | Pin this project’s interactive conversation, starting with the current session or the next one you open. The next interactive launch resumes it on your first task. `/persist off` stops automatic resume; `/persist` shows the setting. |
| `/new` | Start fresh on the next task. Does not delete saved history. |
| `/tools` | Toggle result previews. `/tools on` expands completed command results, `/tools off` collapses them, `/tools last` displays the latest preview. Output can include sensitive data. |
| `/status` | Show sign-in and current session settings. |

**Why might `/thinking full` show just a heading?** `full` requests detail, not a minimum length. Frank previews streamed titles, then checks completed public summary parts for the same output item. If the provider replaces an item, its old summaries are discarded. If the provider returns only a title, there is no body to display. The CLI does not invent an explanation or make another model call. See [OpenAI’s reasoning guide](https://developers.openai.com/api/docs/guides/reasoning/#reasoning-summaries).

Standard interactive and `-p` sessions use the exact Microsoft FreeHand base prompt. Only the transcript path and provider image label are substituted. `/prompt` shows the instructions sent to the model. The client never adds interactive instructions or progress reminders. `/thinking full` sets the Responses summary detail separately from the prompt.

The CLI and ACP send your text without adding a working directory, instruction files or MCP notices by default. `--no-project-context` remains accepted for compatibility. In the CLI, explicitly pass `--project-context` to prefix the first message with the working directory and personal `AGENTS.md` from the data folder if present. In trusted directories this also includes instructions from the nearest Git root down to the working directory (outside Git, only the working directory). Each directory contributes `AGENTS.md` or, if absent, `CLAUDE.md` (160 KB combined limit). Review these files before opting in.

A new branch gets the current base prompt with its own path; resuming an existing session keeps its saved prompt.

Standard Responses requests send an opaque session ID as `prompt_cache_key` and the same ID in UUID format as the `session_id` header and enable parallel tool-call proposals (commands still run sequentially). Interactive Responses requests ask for `summary: auto`; the provider decides how much to return. `--paper` omits both cache key and summary.

Interactive model and effort choices are saved per working directory under `projects.json` in the private data folder. Persistence is opt-in and does not change trust or automatically execute tasks. The pinned session must be closed in other windows and still match the provider and login. Use `/new` if the pin is unavailable. `--persistent` enables pinning; `--new` skips the pin; `-c` and `--resume` explicitly select a session. `-p` does not use interactive preferences or change the pin. Set `--model NAME` and `--thinking LEVEL` for command-line overrides, or `model` and `thinking` in `settings.json` for defaults.

### Terminal output

In a Windows console, interactive sessions and `-p` display model text as it arrives, including progress before commands. The terminal highlights headings, bold text, inline code, bullets, pipe-delimited table rows and unified diffs. Fenced code gets lightweight keyword, string and comment coloring for common languages (including C++, Python, JS, TS and shell). Code and table rows render one line at a time. Commands, usage and errors use separate colors. Providers that only return a complete response still work.

Set `$env:NO_COLOR = '1'` or `$env:TERM = 'dumb'` to stream raw Markdown without styling. Use `Remove-Item Env:NO_COLOR` to re-enable color. Redirected stdout still receives only the final plain Markdown answer; use `--json -p` for a stream of machine-readable events.

### Run the native command from any project

If you have a personal directory on PATH (for example, `$HOME\.local\bin`), you can copy a tested source build there. From the source checkout, after building:

```powershell
$exe = & .\update.ps1 Resolve
[IO.File]::Copy($exe, "$HOME\.local\bin\frank.exe", $false)  # refuses to overwrite
Set-Location 'D:\Projects\My App'
frank doctor       # confirm the project and trust setting offline
frank              # start in this directory
frank performance  # inspect the most recent session after exiting
```

This standalone copy stays at the same build until you replace it. To follow the source checkout's selected build automatically, use `start.ps1` instead.

### Automatic handoff and exchange history

From the source checkout, use `-Project` to work in another folder without changing the calling shell's location:

```powershell
.\start.ps1 -Project 'D:\Projects\My App'
.\start.ps1 -Project ..\another-project
```

Without `-Project`, the launcher uses the current directory. Paths are literal and relative to the calling directory. Each directory has its own trust setting, session history and pinned conversation. Use `/performance` after a task to inspect its session timings.

The launcher uses the verified local selection, builds if missing and starts `frank --persistent`. `./start.ps1 -Rebuild` builds and tests a new, separate copy first. For a one-time migration, `./start.ps1 -Resume FULL_SESSION_ID` waits for the previous writer to exit, then selects and pins that session. Ordinary starts need no ID. Running the executable directly respects `/persist off`.

- `/restart` starts a successor console with the same project and session. `/restart D:\path\to\frank.exe` switches to a new trusted build after confirmation. The old host releases its lock; background shell jobs do not transfer. One-time execution consent is not carried over.
- `/sessions` lists this project's session IDs. `/resume PREFIX` selects a session; `/new` starts fresh. Provider, project and login checks still apply before submitting a task.
- `/history` lists exchanges. `/history 3` reads the third saved task and reply. `/handoff` shows the latest in full. `frank history --resume PREFIX --json` exports private records to stdout, one per line.
- New builds append each returned result and original prompt to `log/history.jsonl` in that session. It is not the editable transcript, a model-generated summary, or a command replay queue. Use `/memory search WORDS` to look up old exchanges locally. The host does not automatically add them to new requests. The first use of an older session imports user and assistant messages still present in its saved checkpoint. Already deleted messages cannot be reconstructed. A hard crash can leave an unfinished task without an archive entry.
- **Privacy:** prompts and replies may contain secrets. History remains locally even after transcript edits. Resuming displays a short preview and restores up to 100 prior prompts to the editor. Login and slash commands are not archived as tasks. Keep the data folder private; `/persist off` disables automatic resume, not storage.

### Local updates from a source checkout (v0.6 preview)

You can keep working in the same conversation as the CLI evolves. From the frank source directory in PowerShell:

```powershell
.\update.ps1 Status
.\update.ps1 Build    # fresh x64 Release + CTest + startup check; select only on success
.\start.ps1           # launch the selected build with persistence enabled
```

Already in an older host? Run the build in another terminal. Use `./update.ps1 Resolve` to print its full path, then `/restart FULL_PATH_TO_FRANK.EXE` in the old host. This avoids starting two writers. In the new host:

| Command | Behavior |
| --- | --- |
| `/update` | Confirm execution of **local build scripts**, build and select a fresh candidate, then confirm restart separately. Declining restart keeps this console running. |
| `/update status` | Show running and selected executables. |
| `/update restart` | Switch to the selected build without rebuilding. |
| `/update rollback` | Select the previous executable and offer a restart. From PowerShell use `./update.ps1 Rollback`. This does **not** undo file edits or session changes. |
| `/update evaluate` | Compare the selected binary with a freshly tested one without switching. |
| `/update accept` | Select a qualifying evaluated binary, then offer a restart. |

Source commands locate the checkout relative to the **running executable**, not the project being edited. They neither pull nor publish code. Build tools may fetch missing dependencies. Source builds require the development prerequisites below, including Node and Git. Local builds reuse an existing static `out/windows/vcpkg_installed` when available. Run a normal Windows preset build to refresh those dependencies if the manifest changes.

Each build gets a separate `out/local/<id>` directory. A single updater lock serializes changes. Selection uses an atomic `active.json` replacement with SHA-256 verification; on first use the launcher recognizes an existing `recovery` or `windows` build. This protects against accidental corruption, **not** a malicious checkout or user who can rewrite the scripts and hashes. Use a trusted checkout. Builds remain on disk: only delete old directories that are neither running, selected, previous nor pending review. If the selection record is damaged, launch a known-good binary directly. A managed restart waits up to 30 seconds for the successor console to initialize and load the session recap. This is not a provider health check. Legacy builds and arbitrary explicit paths do not acknowledge startup. The old host stays available on a detected startup failure; use rollback if needed.

### Local project notes

`/memory` lists private project notes. Use `/memory save TEXT`, `/memory edit ID TEXT`, `/memory forget ID`, `/memory pin ID`, `/memory unpin ID`. Notes are stored in plaintext under the private home, outside the project. Limit: 500 notes, 600 UTF-8 bytes each. Do not store credentials. `/memory search WORDS` previews ranked notes and FTS5 conversation excerpts locally. Matching is keyword based, not embeddings. Pinned notes get priority even when query terms do not match.

Search results stay local. The host does not insert notes or other conversations into model requests.

### Console browser

`/browse` opens the conversation in a temporary full-screen Windows console buffer. `/browse sessions` selects a project session; `/browse diff` selects a changed file and shows changed lines; `/browse tools` inspects the last tool result. Type to filter, use arrows, Page Up/Down, Home/End or the mouse wheel, Left/Right for long lines, Enter to select, Esc to return. `/model`, `/thinking` and `/theme` use the same picker. `/model NAME` still accepts custom IDs. The default palette is `titanium`, with warm light-gray replies and input, yellow headings and emphasis, muted gray secondary text, and green code and success indicators, adapted from [Tern’s bundled Oh My Pi colors](https://github.com/stencil-hq/tern/blob/5803524438263d8d76024bfbcf373c4b27eaf4f1/app/tern/themes/omp.json). Switch with `/theme titanium` (also `/theme default`), `/theme violet` or `/theme contrast`. Ctrl+V or Shift+Insert inserts clipboard text into the draft. Multiline pastes stay together for review; press Enter separately to send. The editor also recognizes bracketed pastes and bursts of pasted lines from terminals that intercept Ctrl+V.

### Parallel workers (explicit host execution)

From a **trusted Git repository** with a commit, in PowerShell:

```powershell
& 'D:\path\to\parallel.ps1' -Frank 'D:\path\to\frank.exe' `
    -Tasks @('Add unit tests for the parser','Update command documentation') `
    -MaxTurns 8 -DeadlineSeconds 900 -AllowHostExec
```

This runs two to four independent, billable `frank -p` processes using your ordinary provider configuration, each in its own detached worktree at the same HEAD. Uncommitted changes are **not included**. This is filesystem separation for development, **not a sandbox**: workers can run commands as you, access the network, other files, and shared Git metadata. Do not use it with untrusted projects. Each worker has its own session, context, workspace recovery and turn limit. An optional API-only `-TotalBudgetUsd` divides a soft spend cap equally (requires pricing; an individual request can overshoot). On timeout or worker failure the script attempts to stop outstanding process trees. No automatic merge, publishing or worktree deletion.

Inspect `summary.json` in the printed temporary directory for wall time, token and cost data and per-worker timings. Review `frank history`, `git status`, commits and untracked files in each worktree. Overlap warnings compare changed paths, not semantic conflicts or ignored files. Save any wanted changes before `git worktree remove PATH`. Remove temporary reports separately when finished.

### Compare local builds

Use `/update evaluate` in a trusted checkout. It builds, runs CTest, then alternates the selected and candidate executables three times on the native benchmark suite. Compare the median of each program's three medians. Eligibility requires at least one improvement over both 10% and 50 microseconds, and no slowdown over both 25% and 250 microseconds. The per-build `comparison.json` contains the evidence; results depend on load and do not establish overall task quality. A failed gate does not select the build or revert your files. Review the tests, `/diff`, and measurements before `/update accept`; use `/undo` for source recovery. The ordinary `/update` path is for functional updates, not performance gating.

### Optional per-user ZIP installation

Verify the downloaded ZIP against a trusted checksum before extracting. Run `./install.ps1` **from the extracted package** to install the CLI and worker script under `%LOCALAPPDATA%\Programs\frank`. Launch with `& "$env:LOCALAPPDATA\Programs\frank\frank.ps1"`. Run the installer from a later verified ZIP to switch versions, or `./install.ps1 -Rollback` to select the prior one. Use the same `-Destination` each time if customized. Installs do not edit PATH, require elevation, register services or touch session data. The research toolkit stays in the ZIP. To uninstall, close running copies and remove only the dedicated installation directory. ZIP builds do not run the source updater.

**Check which build will run.** The installer does not modify PATH. Close old Frank sessions with `/quit`. For the default installation:

```powershell
Get-Command frank -All -ErrorAction SilentlyContinue
$launcher = "$env:LOCALAPPDATA\Programs\frank\frank.ps1"
& $launcher --version
& $launcher doctor
```

If a different `frank` is first on PATH, use the explicit launcher above. `./start.ps1` and `/update` are for a source checkout, not a ZIP installation. To uninstall, close Frank and remove only the dedicated installation folder after checking its contents. Keep your separate data directory for sessions and recovery. Rollback changes the selected program, not the data it has written. See the [changelog](../CHANGELOG.md) for candidate limitations.

### Working context (v0.3)

`/history` is the record of prompts and replies. `/context` is the working set sent to the model. Context edits **do not undo workspace changes**, reduce already-billed tokens or remove anything from the separate history archive. Use `frank context [--resume ID] [--json]` for an offline, read-only view of the last checkpoint without credentials or a model call.

| Interactive command | Effect |
| --- | --- |
| `/context` or `/context stats` | Last measured provider input tokens, counts and compact JSON bytes by category, edit and pairing status. For a proposed local trim, see the complete items and JSON bytes before the first change (`trim_prefix_items`, `trim_prefix_bytes`). An early change may reduce prefix reuse. These are **not** cache-hit estimates or per-category token counts. The last measurement may predate edits, and includes provider framing, instructions and tools. |
| `/context preview` | Show eligible tool result indices and sizes without changing anything. Indices start at zero. |
| `/context trim` | No network request. Preserve the newest eight tool outputs plus all messages and calls. Shorten older text results of at least 2 KiB to a marked UTF-8-safe head and tail, at most 320 bytes each. The originals stay in the pre-trim snapshot. |
| `/context compact` | After confirmation, ask the selected provider to summarize the older prefix. May incur charges. The latest two user requests and their following items stay intact. Requires at least one older request. The summary input contains earlier text, calls and results, but no provider reasoning records or active tools. Summary requests count toward usage and are timed. They use Microsoft’s structured checkpoint instructions, with a separate template when splitting a task. For standard sessions with a known window, each part reserves 1,024 tokens beyond the estimated input and instructions. The output cap is the remaining space or 16,384 tokens, whichever is smaller. If fewer than 256 tokens remain, the part is not sent and the original history is preserved. Plan requests omit the explicit output cap. |
| `/context edit` | Open `transcript.json` in Windows Notepad. Save changes and press Enter in the CLI. Keep call and result IDs paired. |
| `/context snapshot` and `/context history` | Save an explicit checkpoint or list the saved IDs, newest first. The action in the ID names what the snapshot **precedes**. |
| `/context recall ID N` | Restore just the result at index N in the pre-trim snapshot ID. Only a matching shortened result can be replaced. No shell is launched. |
| `/context restore ID` | Replace the whole working set after confirmation, backing up the current one. Does not rewind usage counters or replay commands. |

See the [memory and context review](../research/memory.md) for what trimming hides, how to recover evidence and why smaller history does not guarantee lower cost. The [memory-v1 benchmark](../research/memory-v1.md) tests these behaviors offline with disposable projects. The [memory-v2 comparison](../research/memory-v2.md) measures retrieval coverage, source attribution and conflicting evidence under the same byte limit.

Edits are backed up in `.state/context/ID.json` in the private session. A command-run edit only replaces the prefix that existed before that turn; newer calls and results remain. The next provider request validates the candidate. A history rejection rolls back once, preserving later host additions. Refused, incomplete, tool-bearing or non-shrinking summaries are not installed. Concurrent transcript changes take precedence. The host compares estimated token counts, not billed token savings. A summary can lose details and the full summary input can still exceed the provider's limit. Try local trimming first. **Snapshots can be large and contain sensitive material**; they are not automatically expired. Keep the data directory private.

Design references: [Microsoft FreeHand's editable transcript](https://github.com/microsoft/FreeHand/blob/main/src/freehand/runtime/agent.py), [optional compactor](https://github.com/microsoft/FreeHand/blob/main/src/freehand/runtime/compaction.py), and the [Freehand paper, Table 8 and ablations](https://arxiv.org/html/2612.02442v1). The paper reports different editing frequencies across tasks, not a universal threshold. This port therefore preserves the model's native edit interface by default. Local search and manual text trimming are Windows-host additions. A known context window can trigger a paid fallback summary before overflow (see [context budgets](#context-budgets)). **Emergency recovery can incur a charge**: if the provider actually rejects an overlong request, the host may make one or two tool-free requests before retrying. The pinned upstream algorithm targets ~20,000 recent tokens, keeps complete tool groups, rolls previous summaries into the older history and separately summarizes the beginning of a split task. It rechecks spending before each request and archives the original in `/context history`. A second overflow stops without repeating the summary. It skips recovery if no safe cut exists or there is no turn left to retry. The fixed-window research control stays separate.

A provider rejection specifically identifying incompatible image or reasoning history can trigger one archived repair and retry. Configuration, access and content-policy errors do not trigger this repair. A failed provider retry restores the previous history, without re-running earlier commands.

### Provider retries

If a Responses stream ends early or reports a recoverable failure before assistant text arrives, Frank retries the same request up to five times. Each attempt starts with an empty response buffer. Commands proposed by an unsuccessful attempt are discarded; commands from earlier completed turns are not run again. A repeated request can still incur provider charges. The console shows the retry category, attempt, limit and delay. Press Ctrl+C to cancel, including during a wait.

HTTP server errors have a separate allowance of four retries per stream. Connection failures before a response have a two-retry limit per call. Server delays over 30 seconds, invalid credentials, quota failures, refusals and partial assistant text stop automatic replay. For a partial reply, inspect the output before continuing. Use `/timeline` to inspect retry waits; raw provider diagnostics are not printed because they can echo private request contents.

### Workspace recovery

Text-only replies never lock or scan the project. A normal development request (interactive or `-p`) saves one **before** checkpoint when the model first requests commands, before any command runs, and one **after** checkpoint when the request finishes, including ordinary failures and cancellation. This protects the working files as they were immediately before the first command, not while the model was thinking. The two scans appear as `workspace_before` and `workspace_after` in the timeline. `--paper` omits this extra work; `--no-snapshots` explicitly opts out for a normal invocation. Snapshots do not require Git and never change the index, commits or branches.

| In the terminal | What it does |
| --- | --- |
| `/changes` | List added, modified and deleted files and line counts for the last captured request. |
| `/diff` or `/review` | Browse that diff with `n`, `p`, a file number, or Enter to close. Text has line numbers and colors. Binary and large files are labeled, not decoded. |
| `/diff all` | Compare the first before checkpoint of the selected session with **current disk**, including independent changes. Without a selected session it starts at the project's first captured request. |
| `/snapshot` | Save a manual checkpoint, even before starting a conversation. |
| `/snapshots` | Browse project checkpoints newest first and enter a unique ID prefix to compare. `/diff ID` also compares that checkpoint with disk. |
| `/undo [N]`, `/redo [N]` | Reverse or reapply the last N **file-changing** requests/restores across the project. Unrelated paths are left alone. New changes discard the redo stack, not saved checkpoints. |
| `/restore ID` | Preview a **full** checkpoint restore, including independent files. `D` means deletion; paths changed since the latest capture are marked. |

**Before confirming**, check the complete path list. Undo/redo refuses conflicts, including intervening edits between requests. A full restore is intentionally different: it can remove newer files or overwrite your own changes. All three require typing `yes`, recheck disk after confirmation, and save a backup first. Writes are atomic per file, not across the whole tree. If a write fails, frank attempts to roll back earlier writes. If the process dies, inspect `/snapshots` and `/diff ID` for the preceding `backup` or `before` checkpoint. No commands are replayed. Restoring files never changes model context or usage. Avoid concurrent editors/builds during capture and restore: this is not filesystem isolation. Changes made **during** a request, including background jobs, cannot be attributed to an author.

**Privacy and coverage:** Use a dedicated `FRANK_HOME` outside the project. Snapshots live in `workspaces/<project hash>` there, with SHA-256 deduplication and one writer per project. Contents are local, not encrypted or automatically expired. The scanner includes untracked files. Before first use, add sensitive or generated file/directory names to `.frankignore` in the project root (UTF-8 with or without a BOM, one literal basename per line, applies at all depths, `#` for comments, no paths or wildcards). Default exclusions include Git metadata, `out`, `build`, `node_modules`, common credential/config filenames, some common key signatures and linked files/directories. These are heuristics, **not a guarantee** against capturing secrets. For sensitive projects disable capture. Use a private, access-controlled directory and do not publish it. With all instances closed you can remove the project's workspace store to permanently discard its recovery history.

**Generated directories:** Frank also skips top-level directories explicitly listed as `captures/` or `/output/` in the project root’s `.gitignore`. A later literal `!captures/` cancels that rule. This is not a full Git matcher: nested rules, file patterns and globs do not exclude files, and a negated wildcard can cancel earlier directory rules. Only regular, unlinked root `.gitignore` files up to 1 MiB are read for rules. Frank does not consult the Git index: even tracked files under those directories are outside snapshot coverage. A rule for `captures/` does not exclude `src/captures/`. Use `.frankignore` for private data and exclusions you want applied at every depth.

**If a snapshot reaches a limit**, Frank reports which limit and the largest contributor scanned so far. Check that the named folder contains only generated or disposable data before excluding it. Add just the folder name (for example, `captures`, without a trailing slash) to `.frankignore`, then try `/snapshot` again. For a large source tree, run Frank in a smaller project folder instead.

Only regular files up to 16 MiB are covered, not empty directories, links, metadata, alternate streams, the Git database or files outside this directory. The capture limits are 50,000 files, 256 MiB scanned and 50,000 excluded entries per scan. A skipped directory counts as one excluded entry. Excess totals, unreadable files or an unavailable before checkpoint prevent commands from running; if the after scan fails, the before checkpoint remains. Structural file/directory swaps, case-only renames and locked/read-only paths may require manual recovery. Text previews are limited to 1 MiB combined, 2,000 changed lines and 500 bytes per line; large comparisons use a labeled changed-span estimate. These preview limits do not truncate stored bytes.

### Working-file history

Snapshots save eligible files as they exist on disk, without running Git, creating worktrees, or reading the Git index or objects. Only the separate parallel-worker command creates worktrees. Linked worktrees are separate projects. Starting in a subdirectory limits capture to that subtree. Use Git itself for commit and staging history; an earlier staging area cannot be reconstructed from a working-file snapshot.

Use `/snapshot` to save a checkpoint and `/snapshots` to find its ID. For example:

```text
/snapshot files ID
/snapshot show ID src/app.cpp --lines 20:50
/filehistory src/app.cpp
/diff OLDER NEWER src/app.cpp
/restore OLDER src/app.cpp "tests/app test.cpp"
```

Use project-relative names, `/` separators, double quotes for spaces and unique ID prefixes. `--lines FIRST:LAST` is inclusive and 1-based for UTF-8 text. Diffs compare **file contents**, not mode changes. File history follows the exact path, not renames.

`/restore ID PATH...` restores **only the selected working paths**, never a branch, commit or index. It compares each target with the latest saved working version and disk. If disk differs from both, it refuses the whole operation rather than merging or overwriting. A selected path absent from the target can be deleted. New checkpoints distinguish captured omissions from deletions; older checkpoints did not record omissions, so selective restore refuses deletions from those. Inspect the preview and type `yes` to save a backup and apply. **Omitting all paths selects full restore**, including independent changes.

#### Offline inspection and memory

Run in the same project directory, using the same private home. No provider, Git checkout or active session is required to read published snapshots. `--json` produces one JSON object per line, including full SHA-256 content references, UTF-8 `text` or binary `base64` for `show`. Substitute real IDs and paths:

```powershell
frank workspace snapshots --json
frank workspace files ID --json
frank workspace show ID src/app.cpp --lines 20:50 --json
frank workspace diff OLDER NEWER --json
frank workspace filehistory src/app.cpp --json
frank workspace changes --session SESSION_ID --json
```

`/history N`, `frank history --json`, and JSON history search can include a `workspace` reference with before/after IDs, a working change count and, for older records only, an optional commit. A failed after capture may leave only a before ID. Use `changes` for paired request edits, `snapshots` for all checkpoints. An archived reply is a claim: compare the linked bytes and check current disk separately, especially after undo. Neither the author of an edit nor a passing test result can be inferred from these records.

With automatic workspace snapshots enabled, agent Bash gets `fh-history` as a read-only shorthand for `frank workspace`, including `fh-history snapshots --session current --json`. You can ask the agent to use it. It reads already published data for the active directory, even during a request. No new provider tool or prompt is installed. No file body is injected by the references, but **requested output can enter model context and logs** like any Bash output. Bash runs as you, not in a sandbox.

#### Existing Git-aware snapshots

Remove `--git-snapshots` from launch scripts and use `/snapshot` instead of `/snapshot git`. Existing checkpoints remain readable without a Git checkout. Only snapshots that already contain Git evidence support `show` with `--head`, `--staged`, `--base`, `--ours` or `--theirs` and comparisons such as `/diff ID ID src/app.cpp --from staged --to working`. Missing versions are not fetched. Restore always targets working files. Tightening `.frankignore` hides matching paths from inspection but does not erase stored objects or logs. See the [offline workspace-v2 benchmark](../research/workspace-v2.md).

### Branching and local history search

- `/branch` creates and switches to an independent continuation. `frank branch [--resume ID] [--json]` forks the latest or selected session and prints the new ID. Resume with the original provider options. The child inherits transcript, exchange archive, configuration, usage and budget, not running tools, old output files, timeline or context backups. Its prompt points to its own transcript. Pending edits need validation first. **Branches share the project files and undo stack**, not a Git worktree.
- `/history search build failure` or `frank history search "build failure" --json` searches this directory's saved tasks and replies, not raw tool logs. It returns up to 30 ranked literal phrase matches with snippets, session IDs and exchange numbers. Use `/resume ID` then `/history N` to read one. No model or remote search service is used.
- Windows SQLite FTS5 indexes exchanges on demand in `history-<project hash>.sqlite` under the private home. Changed archives are refreshed and removed sessions dropped on the next search. Treat indexes as private, like transcripts; close frank and delete an index to rebuild it. Deleting a session does not erase its copies in other branches.

### Native performance checks

Use `/performance` or `frank performance [--resume ID] [--json]` for session action counts, totals, peaks, the five slowest individual steps and cache usage. Percentages use recorded action time, including partial submissions, not idle gaps or summary rows. Wall time sums completed submissions only. A branch starts a fresh timeline but inherits the parent's token counters.

```powershell
& $frank benchmark                 # offline, disposable project, no API calls
& $frank benchmark --baseline      # explicitly replace this home's benchmark-v1.json
& $frank benchmark --check --json  # exit 3 on regression, 2 on missing/incompatible data
```

The Windows release workflow also requires [pinned Microsoft comparisons](../tests/compare-runtime.md#replay-microsofts-own-offline-ci-fixtures). It blocks release artifacts if the native executable differs on a checked field or has a slower median than Microsoft's Python runtime on the file-writing fixture, any of ten scripted tasks, or all coding trials pooled. These are fresh process timings on the same Windows runner, not measurements of model quality or of Microsoft's Linux production stack.

Each case runs one warm-up and nine timed samples. Cases exercise real Git Bash startup, 64 KiB atomic file round trips, deduplicated scans of 32 files, 4 MiB context trimming, session checkpoint/resume and rendering 1,000 lines to a memory sink. A regression requires a median increase of **both** more than 25% and more than 250 µs. Compare the same machine and build type under similar load; repeat suspicious results before drawing conclusions. On pull requests CI builds a compatible base on the **same runner** and runs the comparison automatically. Regressions generate warnings and a JSON artifact rather than blocking on noisy runner timings. A base predating the suite produces measurements only.

For end-to-end testing from source, see [paired runtime comparisons and coding tasks](../tests/compare-runtime.md). The ten offline tasks use scripted model replies and independent file and behavior checks. They test the clients, not model accuracy.

### Action timings

Each submitted task starts its own timer, including follow-ups, queued tasks, and the first task after a restart. Time spent waiting for the next task does not count. Tool calls, retries, and steering while a task is running stay on the same timer.

Each turn shows the round duration and the **task total** when space permits. The existing `[harness]` meter also shows the current UTC date and time. In `--json` output, `round_ms` measures the latest round and `task_ms` is the sum of this task’s rounds in milliseconds. Turn numbers, token usage, and costs still span the session. Paper and fixed-control runs keep their original meters.

`frank` records a separate timeline for each submitted task, including follow-ups in the same session. Use these commands at the interactive prompt:

| Command | Result |
| --- | --- |
| `/timeline` | Replay the last submission, in chronological order. |
| `/timeline all` | Replay the whole session, with a UTC heading for each submission. |
| `/timeline live` | Print every action as it finishes, including checkpoints and output saves. |
| `/timeline brief` | Show provider attempts, retry waits, Bash calls and a summary (default outside the interactive editor). |
| `/timeline off` | Hide detailed timings; keep the compact tool rows and turn totals (interactive default). Timings are still recorded. |

While an answer is streaming, the CLI holds timing lines until the response ends so that they don't break up the text. The busy indicator also shows time spent in the current activity. For `-p`, timing lines go to stderr. `--json` includes `timing` and `timing_summary` events before the final `result`. You can inspect a session offline without submitting another task:

```powershell
& $frank timeline                       # latest session here, all submissions
& $frank timeline --resume 3abf1        # replace with an ID or unique prefix
& $frank timeline --json | ConvertFrom-Json |
  Where-Object type -eq timing | Sort-Object duration_us -Descending |
  Select-Object -First 10 turn,action,description,output_file,duration_us
```

Each `log/timeline.jsonl` record has a submission ID and `origin_unix_ms`. Each action has a sequence number, monotonic `start_us` offset, `duration_us`, turn, request index and outcome. **Start is relative to the submission, not the preceding action.** The summary identifies the longest completed action by sequence number. Durations exclude time waiting at the prompt, login and initial session setup. A killed process may leave a partial timeline with no summary. Earlier builds have no timing records.

- **Provider:** one record per attempt, including connection, authentication inside the provider, streaming, synchronous event handling and parsing. `first_byte_us` is time to the first response-body chunk observed by the client, not the HTTP headers. `first_text_us` measures the first nonempty text delta, not hidden model reasoning. `after_first_text_us` is the rest of that attempt. These are milestones within the provider duration, not additional actions. Tool-only or buffered replies may have no text milestone.
- **Bash:** one record per tool invocation, including setup and output capture. `process_us` covers launch through observed process completion or timeout cleanup, `tool_us` also includes script and log setup but stops before rendering the result, `first_output_us` is time to the first preview callback, and `exit_code` is reported when available. Use `output_file` under `log/outputs/` and `call_id` in the journal to inspect the command. Individual commands inside a single compound script and detached work after shell exit are not separately timed. Skipped calls are marked on `validate_tool`, not counted as Bash.
- **Retry wait:** the measured backoff, separate from the failed and subsequent provider attempts. `planned_ms` is the requested delay, not the measured one.
- **Host:** the remainder, including input reconciliation, request preparation, response processing, staging, checkpointing, finalization, logging and gaps between actions. `duration_us = provider_us + bash_us + backoff_us + local_us`; `net_us` excludes all retry waits. For paper comparisons use [the benchmark timing contract](../research/README.md#timing-contract): `paper_net_us` excludes only measured HTTP 429/5xx waits. The timeline is not added to model history. Treat the log as private: it contains IDs, filenames and short interactive tool descriptions, but does not copy raw requests, scripts or tool output.

**Research basis:** [Microsoft FreeHand](https://github.com/microsoft/FreeHand) uses a per-turn meter and a separate [runtime call trace and tool journal](https://github.com/microsoft/FreeHand/blob/main/src/freehand/runtime/agent.py). [Freehand: The Bitter Lesson Comes to Agent Harnesses, Appendix H.1](https://arxiv.org/html/2612.02442v1#A8.SS1) separates model wait and local execution and excludes upstream HTTP backoff for its net-runtime comparison. These Windows measurements are raw client-side observations, not the paper's hardware/API-normalized benchmark. We separate all retry sleeps, including connection retries. Calls in this host execute serially.

### Editor integration (ACP)

Sign in using the CLI and run `frank trust` in the workspace after reviewing its instructions. Configure a trusted ACP v1 editor to launch **the executable** `frank.exe` with argument `acp`. Standard input/output carry newline-delimited JSON-RPC, not a terminal UI. The editor must supply an absolute working directory. Do not expose this process to untrusted clients: it runs local commands and can launch client-supplied MCP servers without a per-command prompt.

Supported methods: `initialize`, `session/new`, `session/load`, `session/prompt`, `session/cancel`. Use the full session ID and same directory to replay history without rerunning commands. One prompt runs at a time per session. Different sessions can run concurrently. Supports text, resource references, embedded text and supported images, not audio. Resource links are not fetched. Configure authentication outside ACP.

### MCP tools

Register only trusted programs and endpoints. In PowerShell, replacing the example paths and tool names:

```powershell
& $frank mcp add local -- node 'C:\tools\server.mjs'
& $frank mcp add docs --url https://example.com/mcp --header 'Authorization=Bearer ${DOCS_TOKEN}'
& $frank mcp
& $frank mcp tools local
& $frank mcp tools local status
& $frank mcp call local status '{}'
& $frank mcp remove local
```

Global definitions live under `mcp_servers` in `settings.json`. Use `${NAME}` rather than raw secrets in `--header` or `--env` values. Use an executable, not a shell command string, for stdio. Streamable HTTP supports JSON and event-stream replies over HTTPS (plain HTTP only on numeric loopback); legacy SSE servers are not supported. Restart the CLI to pick up configuration changes.

The model still has one tool: Bash. Server names and usage are not added to the prompt. When configured, the shell provides `freehand mcp` for discovery, `freehand mcp tools SERVER [TOOL]` and `freehand mcp call SERVER TOOL 'JSON'`. Tool results are visible to the model. ACP `mcpServers` bindings last for that session; provide them again on load. The host saves their names, not editor-provided command lines, environment or headers. Avoid name collisions with global servers.

### Context budgets

`/runtime` reports the effective policy. Example `settings.json` fragment for optional earlier summaries:

```json
{
  "compaction": {
    "enabled": true,
    "threshold_tokens": 120000,
    "reserve_tokens": 16384,
    "keep_recent_tokens": 20000,
    "model_overrides": {
      "openai-responses/gpt-5.4": {"threshold_tokens": 300000}
    }
  }
}
```

The default `enabled: false` disables the early threshold, **not** the fallback at the known model window minus the reserve. Set top-level `context_window` to a positive token count for a custom window or `null` to disable window-based fallback. Unknown models have no inferred window. When both thresholds apply, the lower one wins. Summaries use the configured provider and can incur charges. Estimates can differ from provider usage; overflow recovery remains available. The context backup and tool-pair rules above still apply.

### Configuration

The default data folder is `%LOCALAPPDATA%\FrankCLI`. If it does not exist and a `FreeHandCpp` directory is already present, Frank uses that directory in place, including its existing sign-in, project trust and sessions. `--home` takes priority over `FRANK_HOME`, then legacy `FHWIN_HOME`. Both `.frankignore` and `.fhwinignore` are honored for snapshots. Use `FRANK_HOME` or `--home` to choose a dedicated, private, absolute path on a local fixed drive. New data folders receive a user and SYSTEM access list. Existing folder permissions are preserved. Keep this folder outside your projects.

Three consecutive responses with no assistant text or tool calls stop the task, even if the provider marks them `incomplete`. Partial text or a tool call resets the count. Usage still counts toward the session budget.

New standard interactive sessions have no default turn cap. Standard `-p` and paper sessions default to 1,000 turns. A saved numeric limit, `--max-turns`, or a configured limit still applies. The following optional `settings.json` example sets an explicit cap.

```json
{
  "model": "gpt-5.4",
  "api_base": "https://api.openai.com/v1",
  "api_key_env": "OPENAI_API_KEY",
  "bash_timeout_s": 120,
  "max_turns": 1000
}
```

- Supply a full path to Git's `bin\bash.exe` via `--bash` or the `bash` setting if discovery fails.
- `--direct-bash` is an experimental, per-invocation shortcut for standard x64 Git for Windows. It starts a **new** `usr\bin\bash.exe` for every command with the normal filtered environment plus Git's path and home setup. Supply the usual `bin\bash.exe` wrapper path to `--bash` even in this mode. Omit `--direct-bash` for the default wrapper, custom installers or `etc\git-bash.config`. Compare `frank benchmark` and `frank benchmark --direct-bash` offline; the two modes use separate saved baselines. See [paired launch measurements](../research/bash.md).
- For another Responses-compatible service set `--api-base https://example.org/v1`. The client appends `/responses`. For authenticated custom services explicitly select their own `--api-key-env NAME`. A changed endpoint never automatically receives the default key. Plain HTTP is permitted only on literal loopback addresses and carries no key.
- Session resume requires the original working directory, endpoint, credential variable, ChatGPT registration if applicable, and model. Pass the original custom endpoint options again. The session remembers its initial limits and prices. Command-line overrides on resume apply to that invocation.
- The default OpenAI model uses a local estimate based on [GPT-5.4 standard text rates](https://developers.openai.com/api/docs/models/gpt-5.4) checked on 20 December 2026. A request over 272,000 input tokens uses the long-context rates. Account discounts, regional or priority surcharges, and other services are excluded. The [pinned Microsoft rates](https://github.com/microsoft/FreeHand/blob/200c7d95865d81901c6dc2d9a33a64de433e7803/src/freehand/runtime/agent.py#L96-L193) cover all 52 built-in names, including gateway aliases and per-model long-context thresholds, in `--paper` runs. Names are resolved only for accounting; the wire model is unchanged. An omitted output count on an input-only usage report means zero. Explicit price overrides win; see [historical repricing](../research/README.md#timing-contract). Other gateways outside `--paper` show unknown cost unless usage includes a reported cost or you supply prices.
- To override pricing, set `--prices IN,CACHED,OUT[,WRITE]` in USD per million tokens, with comma-separated numeric rates and no spaces, or set `prices` to the equivalent JSON array. Cache writes default to the input rate. Explicit rates apply at all context sizes.
- `--max-cost USD` or `max_cost_usd` stops before the next request once the estimated session cost reaches its limit. The final request may exceed the limit. A budget requires built-in or configured rates and known past spending. `--max-turns` applies per submission.

### Sessions and recovery

Each folder under `sessions\` contains `task.md`, `prompt.md`, configuration, an editable `transcript.json` and logs. Development sessions use an object with an `items` array; paper sessions use a native array. The agent can edit this history through `$FREEHAND_SESSION/transcript.json`. Edits are checked before requests and after commands. A rejected history can roll back without losing current command results. Invalid edits are saved under `.state\`. When the provider reports a full context, shorten the transcript while keeping function call and result pairs together, then resume.

Only one process can write a session at once. Pending commands are recorded before launch. A crash with uncertain command effects leaves an interruption record. The host never automatically replays that command. A model can still request new commands after resume. Treat session files as sensitive. They include raw command logs, task text, project contents the model read, and any secrets printed by tools.

Each command gets a fresh Bash process with profiles disabled, a filtered environment, and a timeout of 1–86,400 seconds. Background children may survive across calls and are stopped on host exit. Full merged output stays in `log\outputs\`. The model receives a preview of up to 40,000 characters plus status and truncation information. For native switches that Git Bash converts into paths, apply `MSYS2_ARG_CONV_EXCL='*'` to just the affected command.

## Build from source

Use Visual Studio 2022 Build Tools with Desktop development with C++, a recent Windows SDK, CMake 3.25+, Ninja, Git for Windows and vcpkg. If you have a standalone vcpkg, point `VCPKG_ROOT` at it. Node.js 22+ is required for the test suite, not for running frank.

```powershell
.\build.ps1 -Package
.\out\windows\frank.exe doctor
```

The build script configures MSVC x64, builds, runs CTest and optionally creates a ZIP under `out\windows\`. Use `-Preset debug` for debugging or `-SkipTests` for an executable-only build without Node.js and Catch2. From an x64 Developer PowerShell with `VCPKG_ROOT` set, the corresponding release commands are `cmake --preset windows`, `cmake --build --preset windows --parallel 4`, and `ctest --preset windows`.

The tests use synthetic responses and a loopback server. They run real Git Bash processes in temporary workspaces, including a forced host exit, process-tree cancellation and a targeted console break. No paid model calls are needed.

### Release checks

The Windows workflow scans full history with checksum-pinned Gitleaks, builds and tests the CLI, scans the unpacked ZIP, verifies the version, and uploads a ZIP, SHA-256 sidecar and benchmark JSON. Pushes and pull requests **do not create releases**. To stage a draft after review, run **Frank CLI** manually on `main` with the draft option selected. Only that job gets repository write permission. It rechecks the checksum and requests an unpublished draft for the tested commit. Review the draft, tag and artifacts before publishing manually.

## Scope

This preview focuses on the native CLI. It has no desktop or web UI or session interchange with the upstream Python app. The ZIP is unsigned. The implementation uses [nlohmann/json](https://github.com/nlohmann/json) and includes its license in the release package. Git for Windows is installed separately.
