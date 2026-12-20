# memory-v1: offline evidence benchmark

**What is being tested?** Whether the Windows host preserves, finds, hides, restores and isolates specific evidence. Not whether a model understands it. A pass means the fixture behaved as specified, including deliberately lossy cases. `model_accuracy` is null. A passing run can still expose a stale result, an unrelated pinned note or a missing diagnostic.

## Run from the source checkout

Use a trusted Windows test build, Git for Windows and Node 22+. These are source/test tools, not installed CLI commands. Do not pass an untrusted executable. No API credentials, network requests, active sessions, existing project notes or live providers are needed.

```powershell
# After .\build.ps1; substitute your own test build directory if different.
$build = 'out/windows'
ctest --test-dir $build -R '^memory_benchmark$' --output-on-failure
node tests/memory.mjs "$build/fh_memory_probe.exe" --out out/memory-run.json
node tests/memory.mjs --grade out/memory-run.json
```

`--out` creates a **new** UTF-8 file; omit it for a console summary. Use a new filename for each repetition. `--grade` reads only the stored observations, ignores earlier grades and does not execute the probe. It rejects missing or extra case IDs and a different suite version. A failed check, accepted negative control or invalid input exits nonzero. No stored script or command from a result file is run. The runner records the native probe and grader SHA-256 for comparison, not authentication. Regrading trusts the supplied observations and the recorded probe identity.

## What runs

`tests/memory_probe.cpp` links the same `fhcore` as the CLI. It seeds synthetic inputs in fresh temporary projects and private homes. There is one fixed real Bash command for `build_log`, using the wrapper control; other call records are inert fixtures. `interrupted` simulates an unfinished staged write by closing and reopening the store, not by killing a process. The adapter removes temporary directories and omits random note IDs, session IDs, snapshot IDs and local paths from the observations.

`tests/memory.mjs` independently checks expected values, including hashes of the complete and shortened logs, paired calls, source types, byte budgets and archive order. It also corrupts a copy of each case and requires rejection. Cases are public regression fixtures, not a held-out evaluation or a security boundary.

| ID | Test | Example wrong result rejected |
|---|---|---|
| `compiler` | 12 placements of one diagnostic; raw, trimmed and re-opened selective recall; verify the adjacent result stays as it was after trimming | Retrieved target still missing its middle |
| `config` | Save, edit, query old and new terms, then forget a note | Old port returned after edit |
| `decisions` | Two contrary instructions in one session; compare full phrase search to bounded ranked recall, retaining exchange numbers | Duplicated exchange identity |
| `debugging` | Compare notes only with notes plus two other sessions; exclude the current session and re-query after deleting an indexed archive | Deleted source still returned |
| `release` | Keep a user prohibition and a contrary assistant claim in separate archive fields; inspect the ranked snippet | User and assistant fields swapped |
| `missing` | Confirm a known dependency-related match; query an absent library before and after pinning an unrelated note | Unpinned unrelated hit |
| `build_log` | Generate a long log; verify the original by digest, both preview edges, path reference and a known range from the full log | Middle cannot be recovered |
| `isolation` | Same query in `atlas` and `atlas-copy` under one private home, both notes and episodes | Other project's rows returned |
| `reverted` | Change a project file, record the change, reopen the workspace and undo it; compare disk with historical text | Historical value treated as current disk state |
| `interrupted` | Stage two calls with one saved output, reopen twice; check exactly one unknown-effects result, completed output and cleared pending state | Invented success for the unfinished call |

## Observed local results

Three consecutive runs of the same x64 Release test build produced byte-identical saved results. Each passed all ten host contracts and rejected all ten deliberate corruptions. These are determinism checks, not independent samples of model reliability.

### Evidence loss and recovery

The compiler log is 8,192 ASCII bytes with the same diagnostic at byte offset 64, 4096 or 8096. The number of newer tool results is varied independently of the position. The older neighboring result is itself eligible at seven newer results on the target, so the case also checks the window boundary.

| Number of newer outputs | Raw visible | After local trim | After targeted recall |
|---:|---:|---:|---:|
| 0 | 3/3 | 3/3 | 3/3 |
| 7 | 3/3 | 3/3 | 3/3 |
| 8 | 3/3 | 2/3 | 3/3 |
| 15 | 3/3 | 2/3 | 3/3 |
| **Total** | **12/12** | **10/12** | **12/12** |
| **Sum of target text bytes** | **98,304** | **53,388** | **98,304** |

The 45.7% drop applies **only to these target text bytes**, not total context, tokens, cache or spend. Both losses were in old middles. The fixture knows exactly which original item to recall and restores it when shortened, even if the diagnostic was already visible. It does not measure autonomous selection. A separate 100,023-byte log lost its marker at the initial Bash preview stage. The marker was present in the original file: recalling the same preview would not suffice.

### Three distinct reasons to verify a retrieved fact

1. **Recency.** Both exchanges were visible to full history search. The bounded recall path returned the first decision, not its later reversal. It keeps at most one hit per session and does not guarantee recency. Equal-ranked results can vary; the grader records `latest_in_ranked` rather than mandating stale behavior.
2. **Attribution.** The authoritative archive distinguished the task from the reply. The ranked release snippet happened to come from the task here, but lacked a role field. A search hit is not release authorization. No publishing or model decision was attempted.
3. **Current state.** An archived exchange correctly described `experimental` after the file had been undone to `stable`. An unrelated pinned note also surfaced when an absent dependency yielded no unpinned hits. A nonempty reference list does not imply the question has an answer.

The debugging fixture recovered both historical clues only with history enabled. This is a controlled comparison of local retrieval paths, not a recommendation to send more history by default. See the [context review](memory.md) for prospective model tests. A follow-up should compare recency-aware and source-attributed retrieval against this control, include questions explicitly about the **older** state, and keep both alternatives offline until separately approved. See [memory-v2](memory-v2.md) for the completed offline comparison.
