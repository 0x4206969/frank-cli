# workspace-v2: recovering implementation evidence

This offline benchmark asks whether a saved exchange can lead back to the **exact file bytes**, even when a later undo disagrees with the reply and the repository is gone. It is a host correctness test, not a model-quality score or a change to the frozen [memory-v2](memory-v2.md) tasks.

## Reproduce

Use a trusted Windows Release build with tests enabled, current Git for Windows and Node 22+. From the source directory in PowerShell:

```powershell
$build = 'out/windows' # or an isolated Release test directory
ctest --test-dir $build -R '^workspace_v2_benchmark$' -V
node tests/workspace-v2.mjs "$build/fhwin.exe" "$build/fh_workspace_probe.exe"
```

Both commands run the same assertions. The second prints a compact JSON measurement row. No provider, external checkout, API key or network is needed. The test removes its temporary project and private home. The probe is a **test executable for disposable projects**, not an installed utility.

## Coverage and grading

- Node sets up small, real Git repositories. The native probe invokes the production interactive handlers without a live terminal. The grader reads evidence with the actual `fhwin workspace ... --json` command, checks bytes against independent expectations and verifies that capture and restoration leave index bytes alone.
- Cases include non-Git, unborn, clean, staged then edited, deleted, exact staged rename, untracked, detached, linked worktree, subdirectory, conflicted index stages, binary and Unicode paths. The test checks a missing loose blob, excluded files across layers, raw capture without filter execution, deduplication, line selection, selected multi-file restore, refusal, undo and independent edits.
- The probe records a synthetic reply claiming a ranking change shipped, captures a real temporary C++ implementation and undoes it. It returns production `recall_memory` output, not the answer. Node moves `.git` away, follows the recalled before/after IDs, finds the changed path by diff, verifies absence on disk and in the before snapshot, and checks the exact after text. It also checks saved index and binary HEAD bytes. The recall row must fit the existing 2,400-byte budget without embedding the implementation.
- Separate native tests exercise edits during confirmation, changing exclusions, legacy indexes, a branch switch deliberately inserted between Git state reads and recall after undo. `cli_end_to_end` uses a synthetic loopback provider to exercise `fh-history` during the writer lock and verify archive/search references. Run all CTests for those checks.

## Measurements

Capture time covers starting the probe, opening the store, capture and publication, **not** the subsequent CLI query to verify the ID. Show time covers a fresh CLI process, lookup and parsing its JSON. Medians pool heterogeneous scenarios, not repeated hot-cache reads. Storage numbers sum logical file lengths under `workspaces`, not allocated blocks or all application data. The initial reading includes earlier non-Git and unborn snapshots. The edited increment includes the manifest, index entry and new content. The unchanged capture must reuse the same tree and manifest hashes.

Recall overhead is the difference in compact UTF-8 bytes with and without the `workspace` field for one synthetic hit. It is not a token estimate. The selected line comparison counts payload bytes only. These observations do not predict large-repository costs, retrieval ranking quality or whether a model will request the right file. There is no timing pass/fail threshold.

### Example local Release run

One Windows x64 CTest run (Git 2.55.0.windows.3, Node 24.19.0) passed the checks above. This is a tiny fixture, not a production workload.

| Observation | Result |
| --- | ---: |
| Median capture, 11 scenarios | 765 ms |
| Median show, 16 successful lookups | 47 ms |
| Private workspace bytes through first clean capture | 5,221 |
| Increment for identical checkpoint | 588 bytes |
| Increment for edited checkpoint | 3,994 bytes |
| Recall row including newline | 283 bytes |
| Of which, reference overhead | 190 bytes |
| Selected line / complete working text | 9 / 21 bytes |
