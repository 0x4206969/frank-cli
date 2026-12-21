# memory-v2: what gets retrieved, and whose evidence is it?

**Allowing multiple exchanges helped more than weighting recent exchanges.** In this offline run, multi-exchange recall recovered all the required evidence on 22 of 25 answerable queries, compared with 19 for the production control. However, the extra results included competing decisions. On the original `runtime` reversal both multi-exchange strategies returned the stale decision **first**. Do not equate retrieval coverage with correct answers.

This adds 30 public synthetic retrieval questions to the separate [v1 host checks](memory-v1.md). The [protocol](memory-v2-plan.md) and `tests/memory-v2-tasks.mjs` were frozen before experiments. `tests/memory-v2.mjs` checks both SHA-256 values before execution or replay. Make a separate version for changes. No production retrieval behavior, provider prompt, automatic recall setting or stored user history is changed.

## Reproduce from a source checkout

Use Node 22+ and a trusted Windows test build. The executables and fixtures are not part of the installed agent. Use a new output name per run.

```powershell
$build = 'out/windows' # or your separate Release test directory
ctest --test-dir $build -R '^memory(_v2)?_benchmark$' --output-on-failure
node tests/memory-v2.mjs "$build/fh_memory_v2_probe.exe" --out out/recall.json
node tests/memory-v2.mjs --grade out/recall.json
```

The first Node command writes the raw observations with exclusive creation. Both commands print a JSON summary with totals and ordered evidence IDs, bytes and scores by case. `1.2.u` means session 1, exchange 2, user; `.a` means assistant; `n.2` means note 2. Source keys in the **grader** do not imply that the returned reference included the role. `--grade` never starts a probe. No credentials, account, model request, project checkout from elsewhere or live sessions required.

## Design and checks

- `tests/memory_v2_probe.cpp` links `fhcore`. The runner strips gold keys, case names and groups before sending setup data on stdin. The native adapter creates isolated private homes, seeds deterministic JSONL exchanges and uses native project notes, history indexing, current-session exclusion and workspace undo. The fixed times describe synthetic chronology, not performance. No fixture commands are executed.
- A is the actual `recall_memory` result with history on. For B–E the probe takes the notes admitted by A and queries the same `ranked_history` FTS5 pool, not unrestricted history. At most four notes, then three history references; compact JSON including IDs, all metadata and LF must fit **2,400 UTF-8 bytes per question**. Aliases for random note IDs preserve their byte cost. This is an offline probe. The CLI only searches this history on request and does not add matches to model requests.
- B adds a newest-first rank penalty to FTS position. C prefers the requested role (user by default). D drops the one-per-session restriction. E combines FTS, chronology, role and a first pass over distinct sessions. C and E attach `source`, `time_ms` and `match_type`. Session and exchange already identify history; note IDs and `pinned` identify notes. Note timestamps are null. `pin`, `term` and `pin+term` distinguish why a note surfaced.
- **Fixture-only provenance:** these snippets fit a whole, bracket-free archive field. The adapter removes highlighting, joins by session/exchange and requires exactly one matching field. This cannot generally attribute partial snippets, quotations or identical task/reply texts. It cannot retrieve the other speaker if SQLite selected only one column. A production design should retain column identity directly rather than guessing from text. Historical statements are evidence, not authorization.
- The independent Node grader validates visible text, source, timestamp, scope, note state, deletion, disk state, ordering, duplicates, metadata and byte counts. It reconstructs the five policies from the observed rank order. It does **not** independently compute SQLite's ranking. It trusts the supplied observations and recorded build identity, not saved grades; file hashes aid comparisons, not authentication. Tied FTS hits can vary across environments.

## Local x64 Release results

Windows 10.0.26200, MSVC 19.44, Node 24.19.0. Three fresh runs produced byte-identical raw reports; offline regrading reproduced the summary. Each run rejected 150 altered arm outputs and 25 altered candidate timestamps. CTest checks the protocol and consistency, not a particular winner or an exact SQLite tie order.

| Strategy | All required /25 | All with explicit sources /25 | Required record first /25 | Records recovered /31 | Any labeled conflict /30 | Conflict without complete evidence /30 | Bytes across 30 |
|---|---:|---:|---:|---:|---:|---:|---:|
| A · Production | 19 | 1 | 18 | 24 | 8 | 4 | 7,785 |
| B · Recency | 17 | 1 | 13 | 22 | 9 | 5 | 7,785 |
| C · Source | 19 | 19 | 19 | 24 | 8 | 4 | 10,735 |
| D · Multi-exchange | 22 | 1 | 18 | 28 | 11 | 2 | 9,162 |
| E · Hybrid | 22 | 22 | 16 | 28 | 11 | 2 | 12,982 |

“First” means the first reference was **one** required record, not that the whole chain fit there. Native notes are already identifiable, so the note-only success counts for attribution even without added fields. A conflict is a specific competing record marked in the fixture, not every irrelevant result or a model error. It can coexist with complete evidence. `undo-current` counts as a conflict without complete evidence: only disk can settle this question. Byte totals are reference payload sizes, not tokens or provider cost.

### Where the approaches differed

- **Current versus earlier state.** B improved current decisions from 1/3 to 3/3, but dropped explicit older-state coverage from 3/4 to 0/4. It also replaced a needed failure report with a later suspicion in `investigation`. Recency alone is a poor default.
- **Who said it?** C moved the user's staging-only instruction ahead of the assistant's contrary deployment claim. Asking for the assistant's claim still put that claim first. C matched A on complete coverage and added 2,950 bytes across the suite. This doesn't test whether a model respects the user instruction.
- **Additional exchanges.** D and E both added `runtime-now`, `transport-now` and `trace-chain`, losing no complete cases relative to A. They also returned conflicts on three additional older-state questions. E's equal weighting of time and FTS position can cancel when the orders are reversed. The FTS tiebreak then leaves stale evidence first. E also demoted the specific branch in both branch queries. D and E matched on coverage, not on ordering or source attribution.
- **Three shared misses.** In `mirrors-first`, the original decision was fourth in the observed ranking, beyond three returned history slots. In `fts-window`, exchange 34 wasn't even a candidate: the 30 hits were exchanges 1–30. Reranking cannot recover absent candidates. In `note-pressure` four equally ranked notes required 2,428 bytes before extra metadata; the deliberately targeted fourth note did not fit. The latter is a capacity check, not a semantic search error.
- **Five questions without sufficient memory.** All strategies returned nothing after note edit/deletion and session deletion. All returned references in the other three cases: an unrelated pin, an incidental `version` match, and the historical `experimental` value after undo to `stable`. Only two had a term match. Labeling pin-only background helps explain inclusion but does not solve the latter two cases.

These are deliberately related, non-independent cases, not estimates of model performance. `model_accuracy` is null. A reasonable next offline test would isolate **attribution without reordering** and **bounded second hits without recency weighting**, with new cases for clipped or ambiguous snippets and evidence outside the candidate window. Freeze those separately. No production policy or live model evaluation follows automatically from this result.
