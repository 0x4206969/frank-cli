# What do historical workspace references cost?

**Historical comparison.** Git-backed capture has since been removed. The current snapshot feature only saves working files. On this machine the default preserved the exact implementation in every targeted lookup, with little change to warm edit latency. Git capture also preserved staged and committed bytes, at a median additional **0.97–1.58 seconds per edit**. Both kinds of references consumed enough recall space to displace history under note pressure.

This compares `58bbcb1` (parent, filesystem snapshots) with `42a7954` (default: filesystem snapshots with exchange links; Git: `--git-snapshots`). History recall is a separate opt-in. No client selection, application settings, live model, or user archives are involved.

## Reproduce

Use trusted Windows x64 Release test builds from the two revisions in separate directories. Required targets: `frank`, `fh_memory_probe`, `fh_memory_v2_probe`, and on the current revision `fh_workspace_probe`. Run from the checkout containing these research scripts, on an otherwise idle machine. Use a short local TEMP path if the native suite hits Windows path-length limits. The study writes JSONL to stdout and deletes the temporary repositories and homes. Use a fresh output filename.

```powershell
$old = 'D:\baseline\out\windows'  # substitute your parent build directory
$new = 'out\windows'
node research/workspace-paired.mjs $old $new | Set-Content -Encoding utf8 out/paired.jsonl
node research/workspace-paired.mjs --summary out/paired.jsonl
node research/workspace-budget.mjs $old $new
foreach ($build in @($old,$new)) {
    node tests/memory.mjs "$build/fh_memory_probe.exe"
    node tests/memory-v2.mjs "$build/fh_memory_v2_probe.exe"
}
node tests/workspace-v2.mjs "$new/frank.exe" "$new/fh_workspace_probe.exe"
```

Local run: Windows 10.0.26200, MSVC 19.44, Git for Windows 2.55.0, Node 24.19.0. Both builds used the same static dependencies. The parent was compiled from a Git archive. The first native attempt exceeded Windows path limits before producing a sample; the native block was run separately with short private paths (`--native-only`) and appended to the completed edit/search/recall rows. The runner now uses short paths for that block. This is a local comparison, not a general speed guarantee.

## Request cost

Each arm has a separate real Git project, a staged `policy.cpp` that also differs on disk, and 31 or 255 other distinct 4 KiB files. A loopback Responses fixture asks Bash to replace one function and returns a short reply without its value. Each request starts a new CLI process and session; workspace history accumulates. The first request per arm is excluded from warm medians. The twelve subsequent matched edits cycle through all six arm orders twice. The numbers include Windows process starts and local HTTP, **not** model wait time. Both checkpoints are included, not just one save.

| Files | Measurement (median) | Parent | Default | Git |
|---:|---|---:|---:|---:|
| 32 | Edit wall time (ms) | 250.3 | 246.9 | 1,214.9 |
| 32 | Before + after (ms) | 38.2 | 37.0 | 1,000.6 |
| 32 | Workspace growth per edit (bytes) | 3,054 | 3,350 | 18,050 |
| 32 | Indexed history search (ms) | 37.9 | 36.9 | 37.4 |
| 256 | Edit wall time (ms) | 348.3 | 353.3 | 1,953.2 |
| 256 | Before + after (ms) | 138.3 | 141.7 | 1,747.1 |
| 256 | Workspace growth per edit (bytes) | 21,578 | 21,876 | 135,068 |
| 256 | Indexed history search (ms) | 33.0 | 33.1 | 33.5 |

- **Paired** wall deltas (median of differences, not difference of medians): default minus parent +0.3 ms and +6.6 ms. Individual deltas had both signs, including one +107 ms on 256 files. We cannot rule out small regressions or infer cold-start or tail performance. Git minus default was +968 ms and +1,584 ms, slower in every pair. Almost all the extra time was in the two capture phases, which include Git subprocesses and consistency rechecks.
- Storage sums logical lengths under `workspaces` only, not disk blocks, session logs or SQLite. Edited snapshots add tree and manifest data even when most file bytes deduplicate. The independent [workspace-v2](workspace-v2.md) unchanged-capture check added 588 bytes in its smaller fixture.
- Search times cover `history search TAG --json` in a fresh process against 13 sessions after one indexing query. They are **not** timings for automatic memory recall or large archives.

### Native baseline

The existing native suite exercises ordinary filesystem capture, not Git. Five alternating pairs, nine measured samples per case after warm-up, median of five run medians. No case exceeded the project's slowdown threshold (both >25% and >250 µs). Do not interpret differences in small cases as optimizations.

| Microseconds | Parent | Default |
|---|---:|---:|
| Atomic 64 KiB | 8,149 | 7,906 |
| Bash startup | 59,808 | 59,392 |
| Checkpoint and resume | 10,021 | 10,010 |
| Render 1,000 lines | 161 | 96 |
| Snapshot 32 files | 24,625 | 24,074 |
| Trim 4 MiB | 257 | 247 |

## Can a remembered claim lead to the right source?

The grader replays actual fixture archives through the corresponding build's production `recall_memory` path (arm A of the existing probe, equal-width session aliases). It asks by unique experiment tag, not by snapshot ID. The reply simply says “Shipped the change.” A no-match control must return nothing. For the new builds the grader undoes the last edit and verifies disk contents. It then replaces the working file with the original and moves `.git` away before resolving any links. The grader follows only the recalled IDs, discovers the changed path by diff, and compares exact bytes against independent expectations.

- All three modes matched **24/24** tagged exchanges across the two project sizes. The parent returned no workspace links. This is not a claim that the parent never saved the files.
- Default and Git each recovered **24/24** exact before/after pairs. Git additionally recovered the distinct HEAD and staged contents for **24/24** and identified the correct commit. These are twelve repeated variants at two sizes, not 24 independent reasoning tasks.
- Opening the diff and then the working version took median 63/64 ms (default) and 64/75 ms (Git) for 32/256 files, including two CLI launches, excluding the initial recall and other validation reads. Direct operator inspection works with filesystem snapshots. The in-Bash `fh-history` helper is currently enabled by `--git-snapshots`.

## Is the recall budget adequate?

Both builds passed [memory-v1](memory-v1.md) 10/10 and produced identical [memory-v2](memory-v2.md) summaries without references. The separate `workspace-budget.mjs` experiment reuses the 30 questions and passes only setup to the native probes. It attaches representative fixed-width dummy IDs to every history exchange in the two new modes to measure capacity, not object availability. Production recall returned the same ordered evidence keys on every question: **19/25** answerable questions had all required records, **24/31** required records were present. Aggregate payloads across the 30 questions were 7,785 / 12,426 / 14,454 bytes (parent / default / Git). These are bytes, not tokens.

Real tagged fixture rows were 102 / 221 / 273 bytes. In a separate stress query (`policy`) matching all 13 sessions, four pinned notes took priority under the fixed 2,400-byte limit:

| Pinned note text | Parent history rows | Default | Git |
|---|---:|---:|---:|
| None | 3 | 3 | 3 |
| 4 × 400 bytes | 3 | 2 | 2 |
| 4 × 450 bytes | 3 | 1 | 1 |
| 4 × 500 bytes | 2 | 0 | 0 |

The last case left 216 bytes after note metadata: a 221-byte row could not fit. A useful next test is to resolve workspace metadata on demand by session and exchange when a full reference would displace a hit. For Git, measure fewer subprocess launches without dropping rechecks. Until then use `/snapshot git` for occasional index evidence and `--git-snapshots` when the entire edit history needs it. These results validate host retrieval **given a matching exchange**, not model choice among ambiguous claims or a gain in answer accuracy.
