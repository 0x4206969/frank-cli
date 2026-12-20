# fhwin

A native Windows 11 x64 coding agent in C++20, inspired by [Microsoft FreeHand](https://github.com/microsoft/FreeHand). This is an independent preview. It uses the OpenAI Responses API, one Git Bash tool, an editable transcript and a usage meter.

The optional **[paper profile and evaluation toolkit](research/README.md)** uses `--paper -p TASK` for the Appendix B loop, raw provider-native transcripts and cost accounting. The build preset `paper` does not force the runtime flag. Legacy sessions keep their own format.

## Run the preview

Extract the ZIP to a directory you control. Install [Git for Windows](https://gitforwindows.org/) if needed. The executable includes its C++ runtime. It can run without Python, Node.js or WSL.

In PowerShell, set `$fh` to the extracted executable and run the offline check from the project you want to work in.

```powershell
$fh = 'C:\Tools\fhwin\fhwin.exe'
& $fh doctor
& $fh --help
```

**Commands run as your Windows account.** They can change files and access the network. The working directory and Job Objects do not provide a sandbox. Use a disposable VM for untrusted projects. The program sends your task, conversation and tool output to your configured provider. Normal model usage can incur charges.

## Sign in from the terminal

```powershell
& $fh
```

Type `/login` at the `>` prompt and press Enter. Signing in works before granting host execution. The login menu offers two methods.

1. **Continue with ChatGPT** opens the default browser. Choose your account and workspace and review plan access. Return to the terminal when prompted. [Eligible accounts](https://developers.openai.com/siwc/token-sharing-open-source) can use their plan or credits without an API key. The browser returns to a temporary listener on this PC at `127.0.0.1`. The listener closes after the callback, cancellation or five minutes. Use `/login new` for another account or workspace.
2. **Enter an OpenAI API key** opens a hidden console prompt. Paste only the key there and press Enter. Escape cancels. The key is checked by the service on the next request. API usage is billed separately. Never include a key as an argument or send it in a task.

Use `/status` to see the current sign-in, `/trust` to approve the current project, and `/quit` to exit. You can also sign in directly from PowerShell.

```powershell
& $fh /login                 # same menu, also accepts fhwin login
& $fh /login chatgpt         # open browser sign-in directly
& $fh /login openai          # hidden API-key prompt
& $fh /status
& $fh --allow-host-exec -p 'Summarize how this project builds'
```

**Storage and sign-out.** Windows DPAPI protects saved credentials for your Windows user under the fhwin data folder. Any program running as you can potentially access them. Signing in or out during a conversation closes that session before the next task. `/logout` or `& $fh logout` clears the saved API key and local OAuth tokens and attempts remote revocation of this installation's saved ChatGPT grants. It keeps registration identifiers and account information for later sign-in. It does not delete API keys on OpenAI's platform or unset environment variables. [Manage ChatGPT usage and access](https://chatgpt.com/settings/usage).

**How fhwin chooses credentials.** Saved login applies only to the default OpenAI endpoint. An explicit `--api-key-env` takes precedence. Without a saved login, the default is `OPENAI_API_KEY`. No automatic switch to API billing occurs when a ChatGPT request is declined. ChatGPT uses the first listed model for the connection unless configured otherwise. API-key sessions default to `gpt-5.4`. Choose a supported Responses model via `--model`. Dollar budgets apply to API pricing only.

`--allow-host-exec` authorizes commands for one invocation. It does not import repository instructions. For a known project, `& $fh trust` asks for confirmation and remembers the canonical directory. Trusted sessions load the first available `AGENTS.md` or `CLAUDE.md` at the project root once, up to 160 KB. Use `& $fh untrust` to remove that permission. Existing sessions retain their history.

### CLI examples

With credentials available and the current folder trusted, use these PowerShell commands.

```powershell
& $fh                                        # interactive session, /quit to exit
& $fh -p 'Run the unit tests'                # final reply on stdout, progress on stderr
& $fh sessions                               # newest local session first
& $fh -c -p 'Explain the failures'            # continue here
& $fh --resume 3abf1 -p 'Show the changes'   # replace the example ID prefix
& $fh --json -p 'Check the build'            # newline-delimited events
& $fh --max-turns 5 --timeout 60 -p 'Inspect the build configuration'
```

Use `-p -` to read UTF-8 input from stdin. In PowerShell 7, for example, run `Get-Content -Raw task.md | & $fh -p -`. For a task, JSON output includes a final `result` with `status`, `summary` and `session`. Exit codes are 0 for success, 1 for a stopped or failed turn, 2 for setup or local errors, and 130 for an interrupted turn. Ctrl+C or Ctrl+Break cancels the current request or command. Inspect changes before resuming an interrupted job.

### Interactive controls

Run `fhwin` in Windows Terminal and type `/help`. The startup banner and live status row show the model, thinking effort and persistence. While a task runs, the row shows activity, total tokens, last context size, and estimated API cost or plan status. Counts update when the provider returns usage. The editor supports Left/Right, Home/End, Delete, Escape to clear, Up/Down for in-memory prompt history, and Tab to cycle slash-command completions. Shift+Enter (or Ctrl+J if your terminal maps Shift+Enter to Enter) inserts a newline, shown as `↵` in the draft. Enter submits.

| Command | Behavior |
| --- | --- |
| `/model` | Select by number or type a Responses model ID. ChatGPT lists visible models from the service. API/custom endpoints accept the model ID you supply. `/model default` removes the project override. Changing model starts a new session, keeping the old one resumable. |
| `/thinking` | Pick `default`, `none`, `minimal`, `low`, `medium`, `high`, or `xhigh`. `/thinking high` changes the next request without resetting history. `default` omits `reasoning.effort`. Support varies by model and provider. |
| `/persist on` | Pin this project’s interactive conversation, starting with the current session or the next one you open. The next interactive launch resumes it on your first task. `/persist off` stops automatic resume; `/persist` shows the setting. |
| `/new` | Start fresh on the next task. Does not delete saved history. |
| `/tools` | Toggle result previews. `/tools on` expands completed command results, `/tools off` collapses them, `/tools last` displays the latest preview. Output can include sensitive data. |
| `/status` | Show sign-in and current session settings. |

Interactive model and effort choices are saved per working directory under `projects.json` in the private data folder. Persistence is opt-in and does not change trust or automatically execute tasks. The pinned session must be closed in other windows and still match the provider and login. Use `/new` if the pin is unavailable. `--persistent` enables pinning; `--new` skips the pin; `-c` and `--resume` explicitly select a session. `-p` does not use interactive preferences or change the pin. Set `--model NAME` and `--thinking LEVEL` for command-line overrides, or `model` and `thinking` in `settings.json` for defaults.

### Terminal output

In a Windows console, interactive sessions and `-p` display model text as it arrives, including progress before commands. The terminal highlights headings, bold text, inline code, bullets, pipe-delimited table rows and unified diffs. Fenced code gets lightweight keyword, string and comment coloring for common languages (including C++, Python, JS, TS and shell). Code and table rows render one line at a time. Commands, usage and errors use separate colors. Providers that only return a complete response still work.

Set `$env:NO_COLOR = '1'` or `$env:TERM = 'dumb'` to stream raw Markdown without styling. Use `Remove-Item Env:NO_COLOR` to re-enable color. Redirected stdout still receives only the final plain Markdown answer; use `--json -p` for a stream of machine-readable events.

### Automatic handoff and exchange history

Run `./start.ps1` in the project directory. It builds the paper preset if missing and starts `fhwin --persistent`. `./start.ps1 -Rebuild` builds and tests first (close the previous copy of that build). For a one-time migration, `./start.ps1 -Resume FULL_SESSION_ID` waits for the previous writer to exit, then selects and pins that session. Ordinary starts need no ID. Running the executable directly respects `/persist off`.

- `/restart` starts a successor console with the same project and session. `/restart D:\path\to\fhwin.exe` switches to a new trusted build after confirmation. The old host releases its lock; background shell jobs do not transfer. One-time execution consent is not carried over.
- `/sessions` lists this project's session IDs. `/resume PREFIX` selects a session; `/new` starts fresh. Provider, project and login checks still apply before submitting a task.
- `/history` lists exchanges. `/history 3` reads the third saved task and reply. `/handoff` shows the latest in full. `fhwin history --resume PREFIX --json` exports private records to stdout, one per line.
- New builds append each returned result and original prompt to `log/history.jsonl` in that session. It is not the editable transcript, a model-generated summary, or a command replay queue. The model still gets only its session transcript. The first use of an older session imports user and assistant messages still present in its saved checkpoint. Already deleted messages cannot be reconstructed. A hard crash can leave an unfinished task without an archive entry.
- **Privacy:** prompts and replies may contain secrets. History remains locally even after transcript edits. Resuming displays a short preview and restores up to 100 prior prompts to the editor. Login and slash commands are not archived as tasks. Keep the data folder private; `/persist off` disables automatic resume, not storage.

### Working context (v0.3)

`/history` is the record of prompts and replies. `/context` is the working set sent to the model. Context edits **do not undo workspace changes**, reduce already-billed tokens or remove anything from the separate history archive. Use `fhwin context [--resume ID] [--json]` for an offline, read-only view of the last checkpoint without credentials or a model call.

| Interactive command | Effect |
| --- | --- |
| `/context` or `/context stats` | Last measured provider input tokens, counts and compact JSON bytes by category, edit and pairing status. Bytes are **not** per-category token counts. The last measurement may predate edits, and includes provider framing, instructions and tools. |
| `/context preview` | Show eligible tool result indices and sizes without changing anything. Indices start at zero. |
| `/context trim` | No network request. Preserve the newest eight tool outputs plus all messages and calls. Shorten older text results of at least 2 KiB to a marked UTF-8-safe head and tail, at most 320 bytes each. The originals stay in the pre-trim snapshot. |
| `/context auto 80000` | Opt into local trimming before a request when the last measured input was at least 80,000 tokens. Use your own threshold. Off by default; `/context auto` shows it and `/context auto off` disables it. Interactive project setting only. It never schedules a summary request or guarantees the next request will fit. |
| `/context compact` | After confirmation, ask the selected provider to summarize the older prefix. May incur charges. The latest two user requests and their following items stay intact. Requires at least one older request. The summary input contains earlier text, calls and results, but no provider reasoning records or active tools. Summary requests count toward usage and are timed. |
| `/context edit` | Open `transcript.json` in Windows Notepad. Save changes and press Enter in the CLI. Keep call and result IDs paired. |
| `/context snapshot` and `/context history` | Save an explicit checkpoint or list the saved IDs, newest first. The action in the ID names what the snapshot **precedes**. |
| `/context recall ID N` | Restore just the result at index N in the pre-trim snapshot ID. Only a matching shortened result can be replaced. No shell is launched. If local auto-trim is enabled, turn it off before recalling an old result to keep it in context. |
| `/context restore ID` | Replace the whole working set after confirmation, backing up the current one. Does not rewind usage counters or replay commands. |

Edits are backed up in `.state/context/ID.json` in the private session. A command-run edit only replaces the prefix that existed before that turn; newer calls and results remain. The next provider request validates the candidate. A history rejection rolls back once, preserving later host additions. Refused, incomplete, tool-bearing or non-shrinking summaries are not installed. Concurrent transcript changes take precedence. The host checks serialized size, not actual token savings. A summary can lose details and the full summary input can still exceed the provider's limit. Try local trimming first. **Snapshots can be large and contain sensitive material**; they are not automatically expired. Keep the data directory private.

Design references: [Microsoft FreeHand's editable transcript](https://github.com/microsoft/FreeHand/blob/main/src/freehand/runtime/agent.py), [optional compactor](https://github.com/microsoft/FreeHand/blob/main/src/freehand/runtime/compaction.py), and the [Freehand paper, Table 8 and ablations](https://arxiv.org/html/2612.02442v1). The paper reports different editing frequencies across tasks, not a universal threshold. This port therefore preserves the model's native edit interface by default. Local selective recall and opt-in text trimming are Windows-host additions. Unlike upstream's token-target compactor, our summary cut uses whole user requests and never intentionally splits a request. There is no automatic paid summarization.

### Action timings

`fhwin` records a separate timeline for each submitted task, including follow-ups in the same session. Use these commands at the interactive prompt:

| Command | Result |
| --- | --- |
| `/timeline` | Replay the last submission, in chronological order. |
| `/timeline all` | Replay the whole session, with a UTC heading for each submission. |
| `/timeline live` | Print every action as it finishes, including checkpoints and output saves. |
| `/timeline brief` | Show provider attempts, retry waits, Bash calls and a summary (default). |
| `/timeline off` | Hide live timings; continue recording. |

While an answer is streaming, the CLI holds timing lines until the response ends so that they don't break up the text. The busy indicator also shows time spent in the current activity. For `-p`, timing lines go to stderr. `--json` includes `timing` and `timing_summary` events before the final `result`. You can inspect a session offline without submitting another task:

```powershell
& $fh timeline                       # latest session here, all submissions
& $fh timeline --resume 3abf1        # replace with an ID or unique prefix
& $fh timeline --json | ConvertFrom-Json |
  Where-Object type -eq timing | Sort-Object duration_us -Descending |
  Select-Object -First 10 turn,action,description,output_file,duration_us
```

Each `log/timeline.jsonl` record has a submission ID and `origin_unix_ms`. Each action has a sequence number, monotonic `start_us` offset, `duration_us`, turn, request index and outcome. **Start is relative to the submission, not the preceding action.** The summary identifies the longest completed action by sequence number. Durations exclude time waiting at the prompt, login and initial session setup. A killed process may leave a partial timeline with no summary. Earlier builds have no timing records.

- **Provider:** one record per attempt, including connection, authentication inside the provider, streaming, synchronous event handling and parsing. `first_byte_us` is time to the first response-body chunk observed by the client, not the HTTP headers. `first_text_us` measures the first nonempty text delta, not hidden model reasoning. `after_first_text_us` is the rest of that attempt. These are milestones within the provider duration, not additional actions. Tool-only or buffered replies may have no text milestone.
- **Bash:** one record per tool invocation, including setup and output capture. `process_us` covers launch through observed process completion or timeout cleanup, `first_output_us` is time to the first preview callback, and `exit_code` is reported when available. Use `output_file` under `log/outputs/` and `call_id` in the journal to inspect the command. Individual commands inside a single compound script and detached work after shell exit are not separately timed. Skipped calls are marked on `validate_tool`, not counted as Bash.
- **Retry wait:** the measured backoff, separate from the failed and subsequent provider attempts. `planned_ms` is the requested delay, not the measured one.
- **Host:** the remainder, including input reconciliation, request preparation, response processing, staging, checkpointing, finalization, logging and gaps between actions. `duration_us = provider_us + bash_us + backoff_us + local_us`; `net_us` excludes retry waits. The timeline is not added to model history. Treat the log as private: it contains IDs, filenames and short interactive tool descriptions, but does not copy raw requests, scripts or tool output.

**Research basis:** [Microsoft FreeHand](https://github.com/microsoft/FreeHand) uses a per-turn meter and a separate [runtime call trace and tool journal](https://github.com/microsoft/FreeHand/blob/main/src/freehand/runtime/agent.py). [Freehand: The Bitter Lesson Comes to Agent Harnesses, Appendix H.1](https://arxiv.org/html/2612.02442v1#A8.SS1) separates model wait and local execution and excludes upstream HTTP backoff for its net-runtime comparison. These Windows measurements are raw client-side observations, not the paper's hardware/API-normalized benchmark. We separate all retry sleeps, including connection retries. Calls in this host execute serially.

### Configuration

The default data folder is `%LOCALAPPDATA%\FreeHandCpp`. Use `FHWIN_HOME` or `--home` to choose a dedicated, private, absolute path on a local fixed drive. New data folders receive a user and SYSTEM access list. Existing folder permissions are preserved. Keep this folder outside your projects.

An optional `settings.json` in the data folder supplies defaults. An example configuration is shown below.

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
- For another Responses-compatible service set `--api-base https://example.org/v1`. The client appends `/responses`. For authenticated custom services explicitly select their own `--api-key-env NAME`. A changed endpoint never automatically receives the default key. Plain HTTP is permitted only on literal loopback addresses and carries no key.
- Session resume requires the original working directory, endpoint, credential variable, ChatGPT registration if applicable, and model. Pass the original custom endpoint options again. The session remembers its initial limits and prices. Command-line overrides on resume apply to that invocation.
- The default OpenAI model uses a local estimate based on [GPT-5.4 standard text rates](https://developers.openai.com/api/docs/models/gpt-5.4) checked on 20 December 2026. A request over 272,000 input tokens uses the long-context rates. Account discounts, regional or priority surcharges, and other services are excluded. Other models and gateways show unknown cost unless usage includes a reported cost or you supply prices.
- To override pricing, set `--prices IN,CACHED,OUT[,WRITE]` in USD per million tokens, with comma-separated numeric rates and no spaces, or set `prices` to the equivalent JSON array. Cache writes default to the input rate. Explicit rates apply at all context sizes.
- `--max-cost USD` or `max_cost_usd` stops before the next request once the estimated session cost reaches its limit. The final request may exceed the limit. A budget requires built-in or configured rates and known past spending. `--max-turns` applies per submission.

### Sessions and recovery

Each folder under `sessions\` contains `task.md`, `prompt.md`, configuration, a provider-native `transcript.json` and logs. The editable file contains an object with an `items` array. The agent can edit this history through `$FREEHAND_SESSION/transcript.json`. Edits are checked before requests and after commands. A rejected history can roll back without losing current command results. Invalid edits are saved under `.state\`. When the provider reports a full context, shorten the transcript while keeping function call and result pairs together, then resume.

Only one process can write a session at once. Pending commands are recorded before launch. A crash with uncertain command effects leaves an interruption record. The host never automatically replays that command. A model can still request new commands after resume. Treat session files as sensitive. They include raw command logs, task text, project contents the model read, and any secrets printed by tools.

Each command gets a fresh Bash process with profiles disabled, a filtered environment, and a timeout of 1–86,400 seconds. Background children may survive across calls and are stopped on host exit. Full merged output stays in `log\outputs\`. The model receives a preview of up to 40,000 characters plus status and truncation information. For native switches that Git Bash converts into paths, apply `MSYS2_ARG_CONV_EXCL='*'` to just the affected command.

## Build from source

Use Visual Studio 2022 Build Tools with Desktop development with C++, a recent Windows SDK, CMake 3.25+, Ninja, Git for Windows and vcpkg. If you have a standalone vcpkg, point `VCPKG_ROOT` at it. Node.js 22+ is needed only for the loopback integration test.

```powershell
.\build.ps1 -Package
.\out\windows\fhwin.exe doctor
```

The build script configures MSVC x64, builds, runs CTest and optionally creates a ZIP under `out\windows\`. Use `-Preset debug` for debugging or `-SkipTests` for an executable-only build without Node.js and Catch2. From an x64 Developer PowerShell with `VCPKG_ROOT` set, the corresponding release commands are `cmake --preset windows`, `cmake --build --preset windows --parallel 4`, and `ctest --preset windows`.

The tests use synthetic responses and a loopback server. They run real Git Bash processes in temporary workspaces, including a forced host exit, process-tree cancellation and a targeted console break. No paid model calls are needed.

## Scope

This preview focuses on the native CLI. It has no desktop or web UI, ACP, MCP, undo, automatic context summarization, or session interchange with the upstream Python app. The ZIP is unsigned. The implementation uses [nlohmann/json](https://github.com/nlohmann/json) and includes its license in the release package. Git for Windows is installed separately.
