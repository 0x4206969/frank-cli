# Paired offline comparison on Windows

From the source root, using trusted local builds, Node, Python 3 (py launcher), and Git for Windows installed under Program Files:

```powershell
node tests/compare-runtime.mjs --upstream PATH_TO_FREEHAND_CHECKOUT PATH_TO_FHWIN_EXE
node tests/compare-runtime.mjs OLD_FHWIN_EXE NEW_FHWIN_EXE
```

Use a clean Microsoft FreeHand checkout at `6c7f58f374badb8b1636b99f519088097da3039f`; the script records source hashes but does not download or validate the checkout. It **executes** the supplied Python and binary as your Windows user. No sandbox. Save stdout JSON under `out/`.

The first command launches Microsoft's standalone `src/freehand/runtime/agent.py` and fhwin `--paper` in fresh processes. One warm-up each, six measured pairs alternating launch order. Equal effort and turn limit. The `gpt-6-astra` label selects built-in rates, avoiding a Unix-only cache lookup; the HTTP server is loopback-only and no real inference takes place. Every trial checks the rendered prompt with each platform's path separators, task, Bash output, and exact file bytes. Wall time includes Python launcher/imports, process startup, session I/O, two fixture responses and real Bash. Upstream session inputs are staged before timing. Missing per-action metrics are null, not zero. Compare wall times, not billing or agent accuracy. The second command compares two fhwin releases across three profiles as described in `research/fidelity.md`.

## Coding tasks: independent scoring and offline replay

Node 22+ on PATH. From this checkout:

```powershell
$fh = ./update.ps1 Resolve
node tests/task-checks.mjs
node tests/compare-runtime.mjs --tasks $fh
node tests/compare-runtime.mjs --tasks --upstream PATH_TO_FREEHAND_CHECKOUT $fh > out/coding-replay.json
node tests/compare-runtime.mjs --tasks OLD_FHWIN_EXE $fh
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
$fh = 'PATH_TO_TEST_BUILD\fhwin.exe'
& $fh benchmark --json
& $fh benchmark --direct-bash --json
node tests/compare-runtime.mjs --tasks --direct-bash $fh > out/launch-pairs.json
```

- **Startup:** `cases.bash_startup.samples_us` times nine full `IShell::run(":")` calls after one warm-up per benchmark invocation, not just `CreateProcessW`. This includes the script, job, log and result handling. For repeated runs alternate wrapper/direct and direct/wrapper across six pairs. Pool the 54 samples per mode for the median and check each pair of block medians. Keep the two modes' `--baseline` files separate.
- **Scripted tasks:** `--tasks --direct-bash` runs the same executable twice per pair, adding `--direct-bash` only to `candidate`. `bash_launch` identifies the modes. The checks, warm-ups and alternation are the same as the two-build replay. Match samples on `(task, round)`. Compare `bash_us` (sum of timed Bash actions in a trial) and `wall_us` separately. Report totals, the median paired difference and direction counts, retaining slow trials. Check success, regressions, tool counts and prompt equality before trusting timings.
- **Mechanism:** `bin\bash.exe` is a Windows launcher in a normal installation. Direct mode skips that process, not the underlying MSYS startup. It reconstructs the [Git wrapper's full-path setup](https://github.com/git-for-windows/MINGW-packages/blob/main/mingw-w64-git/git-wrapper.c) from the filtered variables: `HOME`, `MSYSTEM`, `EXEPATH`, `PLINK_PROTOCOL`, and the ordered MinGW, MSYS and home `bin` prefixes. No profile loading, persistent shell, mutable working directory, output pipe, or change to the Windows job lifetime is needed. The wrapper remains the default. Process ancestry differs, and future wrappers or nonstandard installations can have other behavior; a layout check is not a version guarantee. If unsupported, omit the flag; never retry a command automatically after launch.
- **Correctness:** run `fh_tests.exe "[shell]"` in the build directory. Check Git discovery and environment agreement, fresh variables/functions and working directory, stdin, long scripts, native helpers, Unicode progress and truncation, background jobs, timeouts and cancellation. The tests exercise disposable jobs only. These are not measurements of model quality or of command latency on other machines.
