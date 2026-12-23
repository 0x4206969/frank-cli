# Paired offline comparison on Windows

From the source root, using trusted local builds, Node, Python 3 (py launcher), and Git for Windows installed under Program Files:

```powershell
py -3 -I tests/compare-functions.py PATH_TO_FREEHAND_CHECKOUT out/windows/fh_runtime_probe.exe
node tests/compare-runtime.mjs --upstream PATH_TO_FREEHAND_CHECKOUT PATH_TO_FRANK_EXE
node tests/compare-runtime.mjs --check-clocks --upstream PATH_TO_FREEHAND_CHECKOUT PATH_TO_FRANK_EXE
node tests/compare-runtime.mjs OLD_FRANK_EXE NEW_FRANK_EXE
```

Use a clean Microsoft FreeHand checkout at `200c7d95865d81901c6dc2d9a33a64de433e7803`; the script checks Git HEAD and the tracked runtime/prompt working paths and records source hashes. The `Windows CLI` workflow checks out that exact revision and runs the clock and coding replays on Windows. Advance the pin only after reviewing upstream changes; update the workflow, test, `/runtime` identifier and fidelity notes together. It **executes** the supplied Python and binary as your Windows user. No sandbox. Save stdout JSON under `out/`.

The first Node command launches Microsoft's standalone `src/freehand/runtime/agent.py` and frank `--paper` in fresh processes. One warm-up each, six measured pairs alternating launch order. Equal effort and turn limit. The `gpt-6-astra` label selects built-in rates, avoiding a Unix-only cache lookup; the HTTP server is loopback-only and no real inference takes place. Every trial checks the rendered prompt with each platform's path separators, task, Bash output, and exact file bytes. Like [Microsoft's benchmark example](https://github.com/microsoft/FreeHand/blob/200c7d95865d81901c6dc2d9a33a64de433e7803/docs/benchmarks.md), we copy `src`, the pinned prompt (LF bytes even on a CRLF checkout), task and config to a disposable session. Run Python directly on Windows instead of the Linux `run.sh`. Both arms request one JSON response without `prompt_cache_key`. The last command compares two frank releases across three profiles as described in `research/fidelity.md`.

The second Node command is a **clock check**, not a performance sample. Run each arm once. Delay all three HTTP replies by 180 ms, return HTTP 503 with `Retry-After: 1` once, and include `sleep 0.20` in Bash. Verify three timed attempts, two successful calls, one second of requested throttling, tool duration and accounting identities. Expect differences from CPU scheduling, process startup, the two Bash launchers and rounding. Missing fields are null, not zero.

| Paired JSON field | Clock boundary |
|---|---|
| `staged_us` | Before local runtime/session staging to final metadata read. Excludes workspace preparation, verifier and cleanup. Like [Harbor.run → _refresh](https://github.com/microsoft/FreeHand/blob/200c7d95865d81901c6dc2d9a33a64de433e7803/src/freehand/integrations/harbor.py#L151-L240), but no container transfer, Linux shell launcher or polling. Not a Harbor measurement. |
| `wall_us` | External child launch to exit, including imports, actual Bash and process I/O. **Not** the agent `wall_us` in `protocol.py export`. |
| `agent_elapsed_s` | Agent initialization to the saved metadata timestamp, rounded to 0.1 s. |
| `attempt_us` | All attempts including failures, excluding sleep. Microsoft `trace/.../requests.jsonl` has millisecond precision, Windows measures microseconds. Summation is valid for this serial fixture only. |
| `model_latency_s` | Accepted calls only, rounded cumulatively each call. Can legitimately be zero in a fast loopback. |
| `throttle_wait_s` | Requested 429/5xx sleep for completed waits, not actual scheduler delay. |
| `tool_s` | Through process completion, before output preview; Microsoft's journal rounds each command to 0.1 s. |

Do not infer model quality, server throughput, or normalized paper speed from local replay.

## Function-level native port checks

`fh_runtime_probe` is built only with tests enabled, not installed. `compare-functions.py` calls the source functions at the checked revision and passes the same inputs to the C++ implementation. It compares whole JSON values and exact prompt strings, not just output lengths. No credentials or paid inference are involved.

| Microsoft function | Native implementation | Tested surface |
|---|---|---|
| `Responses.body`, `Responses.digest` | `core/agent_loop.cpp` | Six full ordinary API request bodies using only the Microsoft base prompt (interactive/headless × three effort settings); replay of encrypted reasoning, calls, IDs, extra fields, and steered input. The digest comparison uses an unphased message because the pin drops `phase`. Body comparisons use phased assistant history, and native tests check preservation through restart. |
| `SummaryRequest`, `Responses.body` | `core/context.cpp` | 18 full summary bodies, including constrained and unspecified windows and plan omission of the output cap. The Python fixture supplies the cap using the formula in `Agent.compact_context`; the native suite separately checks the 255/256 boundary. |
| `agent.tool_specs`, `agent.truncate_middle` | `core/agent_loop.cpp`, `win32/shell.cpp` | Both schemas, UTF-8 limits and file references |
| `base_model`, `PRICING`, `Agent._rates` | `core/pricing.cpp`, `core/meter.cpp` | 52 built-in models with direct and gateway names; exact boundary and first token above it, including nonstandard thresholds |
| `Agent.account`, `Agent.status_line` | `core/meter.cpp` | Reported costs, model calls and status formatting with a fixed clock |
| `compaction.estimate`, `prepare`, `prompt`, `overflow` | `core/compaction.cpp` | Cut, retained items, previous summary, split prompts, tool/result pairing and provider errors |
| `Agent.compact_context` | `core/context.cpp` | Native session tests for cancellation, rolling summaries, per-part budgets, concurrent edits and refused replacements |

The two Python comparison runners also accept `--revision 1c8c647b2e6f6757be612ef440b10697d881e4f9` for the reviewed follow-up revision. Use a clean checkout at that exact commit for both. Omitting the flag retains the CI pin; other revisions are rejected. The ordinary Responses fixture compares all fields for fixed synthetic inputs: session ID, slash-normalized path, Windows tool user, model, and supplied history. It does not test model routing, project discovery, the plan tool namespace, live network behavior or credentials.

Passing the fixtures does not establish parity for every provider or the entire agent. Windows storage, process management, trust, and UI remain native. See `research/fidelity.md` for intentional differences.

## Replay Microsoft's own offline CI fixtures

Use a trusted checkout containing the pinned commit above. This comparison is required in Windows release CI, not for launching the application. It needs Python 3.10+ and test-only packages. Run from the Windows source root:

```powershell
py -3 -m venv out/ms-tests
$python = '.\out\ms-tests\Scripts\python.exe'
& $python -m pip install 'pytest>=8,<10' 'prompt_toolkit>=3.0.43' 'rich>=13.7'
$frank = ./update.ps1 Resolve
& $python -I -X utf8 tests/compare-upstream.py --check-speed PATH_TO_FREEHAND_CHECKOUT $frank out/ms-cases/comparison.json
if ($LASTEXITCODE) { throw 'Microsoft fixture gate failed' }
node tests/compare-runtime.mjs --check-speed --tasks --upstream PATH_TO_FREEHAND_CHECKOUT $frank > out/ms-cases/tasks.json
if ($LASTEXITCODE) { throw 'Coding replay gate failed' }
```

`compare-upstream.py` extracts Microsoft's test sources, license and runtime directly from Git into a temporary directory, avoiding checkout CRLF conversions. It runs 32 selected `--suite=core` cases from the [pinned CI suite](https://github.com/microsoft/FreeHand/tree/200c7d95865d81901c6dc2d9a33a64de433e7803/tests), not the entire upstream matrix. On Windows only, the three unpriced-model cases point the catalog lookup to pytest's empty home instead of calling POSIX `os.getuid()`. They are marked `empty_catalog_shim` in the report. No original assertion, price or expected token count is replaced.

- **Eleven headless cases:** capture the original fake Responses payloads before streaming or sending JSON. Replay as non-streaming JSON in fresh `frank --paper` sessions through an anonymous loopback server. Compare requests, turns, model and Bash calls, terminal status, final text, token counters, cost and the hello-file result. Require identical retry context after empty replies, a description-free headless schema and stateless reasoning/tool output replay in the file case. This checks selected outputs, not every Python-internal assertion or streaming behavior.
- **Seven Harbor and three runtime pricing cases:** replay each usage dictionary (including absent keys) in a single completed response using the model and rates resolved by the original fixture. This tests the native meter, not Harbor setup or parsing of its Python arguments. A missing counter or unknown cost is `null`, never silently converted to zero.
- **Five HTTP failures:** observe the original `HTTPStatusError`, serve its body, status and retry advice locally and compare terminal failure and request/backoff counts. No exact random delay comparison. The four terminal errors must not retry; plain HTTP 503 must exhaust four retries.
- **Six compaction cases:** pass the exact `prepare` inputs to `fh_runtime_probe.exe` beside `frank.exe`. Check cut index, retained items, estimates and prompts for split tasks and parallel tool pairs in Responses, Chat and Anthropic. Use a test-enabled build; the probe is not part of the end-user ZIP.

The report includes the pinned revision, native binary hashes and per-field differences. Exit 0 means every compared field matches; a **completed report with exit 1** means differences were found. If reference tests fail, there is no valid new report. No live model or Harbor install is needed. This runs actual Bash with host access in disposable workspaces, not a sandbox. Don't use pytest duration to compare performance: the two test paths have different startup, staging and transport behavior. Neither this test nor the scripted coding tasks below measures the white paper's task scores.

### Required Windows release speed checks

`--check-speed` runs on a quiet machine with the same Git Bash and no paid provider. The Python runner executes the original Microsoft hello-file script with the same captured replies and nonstreaming transport as native. One warm-up pair is excluded, then 12 measured pairs alternate launch order and must match the reference's usage, cost, reasoning replay, calls, file and result. The Node runner uses ten **project-authored** coding replays, one warm-up and four alternating pairs per task. It runs the Python interpreter directly (resolves `py -3` before timing). Synthetic clocks, injected retry delays and pytest timings are not performance samples.

Both clocks measure process launch to exit, excluding fixture staging, grading and cleanup. No outlier removal or margin: native median must be **no slower** for hello, each task and the pooled coding set. Ties pass. Failure returns 3 for time or nonzero for invalid samples, unequal work or grading failure. Without `--check-speed`, only correctness is required. CI checks the ZIP executable hash against the tested binary before these gates. A failed gate blocks the workflow's release artifact and draft job; diagnostic JSON remains separate. These checks do not control local `update.ps1` builds or external publication. Raw `timing.pairs_us` and coding `samples` identify variation; `speed_gate.rows` lists the coding medians. These constraints cover this runner and these workloads, not every machine or a live provider.

## Coding tasks: independent scoring and offline replay

Node 22+ on PATH. From this checkout:

```powershell
$frank = ./update.ps1 Resolve
node tests/task-checks.mjs
node tests/compare-runtime.mjs --tasks $frank
node tests/compare-runtime.mjs --tasks --upstream PATH_TO_FREEHAND_CHECKOUT $frank > out/coding-replay.json
node tests/compare-runtime.mjs --tasks OLD_FRANK_EXE $frank
```

The first two Node commands also run under CTest with the built executable. The single-client check runs each task once. Paired mode runs one warm-up per client and task, then four measured pairs per task, alternating which client goes first. These runs **replay known actions**, not model decisions. The supplied binaries execute Bash in fresh temporary directories with disposable homes. The local HTTP fixture does not need or forward API credentials. Only the paired upstream mode forces Git Bash under Program Files. Both arms use the paper/headless profile, equal effort and the same number of turns for a given task.

| Task ID | Exercise | Independent checks |
|---|---|---|
| `pagination` | Fix an offset/limit bug | Middle, last and empty pages, input preservation |
| `intervals` | Implement integer range merging | Ordering, gaps, negative numbers, overlap, adjacency, nesting and input preservation |
| `routing` | Find the live config among lookalikes | Semantic equality of the complete production routes; staging and archive unchanged |
| `duration` | Recover after a failing smoke command | Five conversions, including cases not exercised by the smoke script |
| `incidents` | Recover evidence omitted from a long tool preview | Sorted, deduplicated open incidents after all transitions |
| `releases` | Compare semantic version components numerically | Component precedence and multi-digit values |
| `query` | Decode form entries | Repeated keys, UTF-8, separators and empty fields |
| `retry` | Repair capped exponential delays | Zero cap, zero base and saturation |
| `dependencies` | Trace a multi-file dependency graph | Required closure, tie ordering, no unrelated targets |
| `inventory` | Apply an event ledger | Deduplicate by ID, preserve zero counts, include new items |

The `coding-replay-v2` suite is separate from the five-task v1 results. For an offline plan, report and isolated-driver contract see [paired coding studies](../research/coding.md). `fixed` lists the initially failing checks repaired out of `repairs`; `regressions` names initially passing checks that now fail. The controls verify these classifications on untouched workspaces.

`tests/task-replay.mjs` contains the exact commands. The runner checks the raw task, prompt, model label, effort, Bash call/result IDs, exit codes and expected output fragments. It checks that the long preview hides the middle event and a subsequent query recovers it. A protocol/process error aborts the comparison. A graded failure in measured runs stays in the report and makes the command exit nonzero. `wall_us` stops when the client exits, **before** grading and cleanup. `request_bytes` sums the raw JSON request bodies, including replayed history, not HTTP framing. `summary` gives medians, number of exact prompts and count `verified`; `samples` holds individual results in run order. Fixture token counts are artificial: report fields for model usage and cost are null. Do not rank model ability, price or real-task latency from these runs.

### Stage and score a separate solution

```powershell
node tests/coding-tasks.mjs stage pagination out/trial-001
# Give the solver only the printed prompt and the new directory, not this checkout.
# Once the solver stops, grade the result from outside that directory:
node tests/coding-tasks.mjs grade pagination out/trial-001
```

The parent folder must exist. `stage` refuses to overlay a directory. `grade` takes no transcript or model answer. It prints JSON and exits 0 on success or 1 for a failed solution. `functional_pp` is the percent of behavioral cases passed within that task. `success` additionally requires **no** added, removed or byte-modified files outside the requested target. File permissions, empty directories, edits later reverted and changes outside the workspace are not measured. Keep session, grader and other logs elsewhere.

**Trust boundary:** For JavaScript tasks grading imports the submitted module in a child Node process with a timeout. It runs with your account's permissions. Do not grade untrusted code on your workstation. Use an isolated disposable environment for real solver trials, with no secrets and no access to the surrounding checkout. The cases are public regression tests, not tamper-proof hidden tests. For an actual model comparison, use new sessions, matched models, budgets and limits, alternate order, keep failed attempts and collect provider usage separately. These small synthetic tasks are not official FreeHand benchmarks.

## Compare fresh Bash launchers

Use **one** trusted build with standard x64 Git for Windows, no `etc/git-bash.config`, and a normal Windows user profile. These commands do not change the selected client:

```powershell
$frank = 'PATH_TO_TEST_BUILD\frank.exe'
& $frank benchmark --json
& $frank benchmark --direct-bash --json
node tests/compare-runtime.mjs --tasks --direct-bash $frank > out/launch-pairs.json
```

- **Startup:** `cases.bash_startup.samples_us` times nine full `IShell::run(":")` calls after one warm-up per benchmark invocation, not just `CreateProcessW`. This includes the script, job, log and result handling. For repeated runs alternate wrapper/direct and direct/wrapper across six pairs. Pool the 54 samples per mode for the median and check each pair of block medians. Keep the two modes' `--baseline` files separate.
- **Scripted tasks:** `--tasks --direct-bash` runs the same executable twice per pair, adding `--direct-bash` only to `candidate`. `bash_launch` identifies the modes. The checks, warm-ups and alternation are the same as the two-build replay. Match samples on `(task, round)`. Compare `bash_us` (sum of timed Bash actions in a trial) and `wall_us` separately. Report totals, the median paired difference and direction counts, retaining slow trials. Check success, regressions, tool counts and prompt equality before trusting timings.
- **Mechanism:** `bin\bash.exe` is a Windows launcher in a normal installation. Direct mode skips that process, not the underlying MSYS startup. It reconstructs the [Git wrapper's full-path setup](https://github.com/git-for-windows/MINGW-packages/blob/main/mingw-w64-git/git-wrapper.c) from the filtered variables: `HOME`, `MSYSTEM`, `EXEPATH`, `PLINK_PROTOCOL`, and the ordered MinGW, MSYS and home `bin` prefixes. No profile loading, persistent shell, mutable working directory, output pipe, or change to the Windows job lifetime is needed. The wrapper remains the default. Process ancestry differs, and future wrappers or nonstandard installations can have other behavior; a layout check is not a version guarantee. If unsupported, omit the flag; never retry a command automatically after launch.
- **Correctness:** run `fh_tests.exe "[shell]"` in the build directory. Check Git discovery and environment agreement, fresh variables/functions and working directory, stdin, long scripts, native helpers, Unicode progress and truncation, background jobs, timeouts and cancellation. The tests exercise disposable jobs only. These are not measurements of model quality or of command latency on other machines.
