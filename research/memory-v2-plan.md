# memory-v2: fixed offline protocol

Freeze this plan and `tests/memory-v2-tasks.mjs` together before comparing any output. These 30 questions supplement, not replace, the ten v1 host checks. This is a public regression set, not a held-out study. No model, prompt changes or live history. Do not select or tune a production policy on these scores.

## Inputs and labels

Use fresh private homes, deterministic 32-hex session labels (one-based order), 12-hex aliases for random note IDs, and fixed increasing millisecond times in session then exchange order. Create notes in order, applying indicated edits, pins and deletions. Index before session deletion. `other` is in a neighboring project; `exclude` is the current session. `undo` requires a real workspace save/change/undo and disk verification. Memory cannot answer what is on disk now. Branches here are terms in the texts, not actual Git checkouts.

All queries are literal lowercase terms separated by spaces, with no production stop words. Exchange fields are short enough for exact whole-snippet source joins after removing FTS highlighting. Disallow ambiguous joins, missing source data, and deleted, foreign or excluded references. The only retrieval inputs are the query and eligible candidate records, never IDs of tasks, groups, labels or disk contents. Grade by full matching text AND source key; no substring credit. `need` is the set of necessary references, `conflicts` are specific contrary or competing records, not all distractors. `note-pressure` deliberately asks for evidence in the fourth equal-rank note, not a specific semantic match.

## Comparisons

A is actual production `recall_memory` with history enabled. Use its same top note list and `ranked_history` FTS5 pool (30 before exclusions) for the alternatives. Keep original FTS snippets. Notes first, then at most three history references. Same 2,400 UTF-8 bytes for every arm including compact JSON keys, provenance, IDs and LF per line. Skip non-fitting rows. Never add a fifth note. Break ranking ties by FTS position.

- A: unchanged, one exchange per session.
- B: order by ascending FTS position plus twice newest-first time position, one per session. No extra fields.
- C: prefer user snippets unless query contains `assistant`, then preserve FTS order within each tier. One per session. Attach source, time and match type; distinguish note pins from term matches and both. Missing note times stay null.
- D: pure FTS order, allow all three from one session. No extra fields.
- E: same metadata as C. Rank by FTS position plus time position (oldest first on `original` or `first`, newest otherwise), plus two for nonpreferred role as in C. Admit one per distinct session before filling remaining slots in score order. No filtering of unmatched pins.

## Outcomes

Primary: count of nonempty-need questions with **all** required evidence present anywhere, and separately with all required sources explicitly identified (a note's native ID/text/pinned shape already identifies a note). Also report first-reference hits, required records recovered, returns of any labeled conflict, conflicts without complete evidence, missing-question nonempty returns and those with a term match, total bytes, and per-case results. Report actual ranks, including ties as returned; no requirement that an alternative win. Check repeated runs and independently regrade saved evidence. Reject corrupt data and enforce scope, identity, ranking replay and byte caps. No claim about comprehension, authorization, autonomous abstention or latency.
