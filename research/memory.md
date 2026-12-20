# Context and memory for long coding sessions

**Recommendation:** keep transcript editing model-controlled and retrieval optional. Before shortening working history, show the user both the space saved and where the first edit would fall. Keep a path back to the original evidence. Neither a large input limit nor a small request body tells us whether an agent will use the right fact.

This review uses the linked paper revisions. Reported model results below are the authors', not fhwin evaluations. The offline checks exercise the host without an inference service.

## What the evidence supports

### When to intervene

- [FreeHand v2](https://arxiv.org/abs/2612.02442v2), §§5.1–5.2 and Appendix E. On AutomationBench the model left history untouched on 97.8–99.8% of tasks. In the GPT-6-astra ablation, replacing self-management with 90%-window compaction raised cost per task on Agents' Last Exam ($2.06 → $2.43) and Terminal-Bench 4 ($3.34 → $3.52) without a statistically detectable accuracy change. The latter is not proof of equivalence. The short-task observation and the ablation involve **different** tasks. Don't infer a universal trigger or add a new reminder to every turn.
- Lindenbauer et al., [The Complexity Trap](https://arxiv.org/abs/2508.21433v3), Fig. 3, Table 1, §§4–6. On SWE-agent / SWE-bench Verified, masking older observations had the lowest mean instance cost in four of five configurations. For Qwen3-Coder 480B, raw / masked / summarized cost $1.29 / $0.61 / $0.64 and solved 53.4 / 54.8 / 53.8%. Don't rank those close solve rates as clear wins. Summarization also changed trajectory length. Their rolling placeholder window is **not** our eight-output, minimum-size, head-and-tail trim. Compare total trajectory cost including summary calls, re-reads and any extra attempts, not just the first shortened request.

These studies vary different decisions: **who** decides to intervene, **when**, and **what** replaces old observations. A fixed summary trigger versus self-editing cannot isolate the effect of the representation. A masking versus summary trial should match triggers and recent history or explicitly report the difference.

### Which details survive

- Liu et al., [Lost in the Middle](https://arxiv.org/abs/2307.03172v3), §§2–3, vary evidence position in multi-document QA and synthetic key lookup. Some models do better at the edges; results vary by model and task. Separate *host omission* (the text is absent) from *model utilization* (the text is present but unused). Rotate the decisive compiler diagnostic across head, middle and tail, both within one output and across turns.
- Yen et al., [HELMET](https://arxiv.org/abs/2410.02694v3), Figs. 3 and 5, compare model rankings across long-context tasks. Simple synthetic recall is a poor proxy for downstream performance. Pair a marker test with a task requiring a correct patch, preservation of a constraint and a passing regression suite. Do not call marker visibility a solve rate.
- Packer et al., [MemGPT](https://arxiv.org/abs/2310.08560v2), §2 and Fig. 7, separate main context from recall and archival storage. Nested lookup can require more than one retrieval. In fhwin, a tool result may already be a preview; snapshot recall restores **that item**, not bytes that never entered it. For a long command use its retained output file. For an old trimmed result use `/context recall ID N`. Neither operation replays a possibly side-effecting command.

### What belongs across sessions

- Wu et al., [LongMemEval](https://arxiv.org/abs/2410.10813v2), Fig. 4, Fig. 5 and Tables 3–4, separate indexing, retrieval and reading. Round-level retrieval and expansion with extracted facts help in their conversational setting. Their update, temporal reasoning and abstention cases are especially useful for coding: which build is active **now**, which was tested **then**, and was a release ever authorized? Score evidence retrieval and final answers separately.
- Xu et al., [A-Mem](https://arxiv.org/abs/2502.12110v11), §3 and Table 3, ablate links and evolving descriptions on conversational QA. This suggests a test for linked decisions, not permission to rewrite user notes. Keep **episodes** (dated exchanges, session and exchange identity) distinct from **facts** (editable project notes). A previous assistant claim is not current workspace state or authorization. Check for stale or deleted notes, cross-project leakage and distractors outranking the latest decision. A pinned note can be returned without a keyword match.

`/memory search` previews local note and history matches. Automatic recall remains off by default. When explicitly enabled, transient references change the outbound input; a local transcript comparison will not see every difference. Do not index raw logs into cross-session memory, automatically promote a summary, or silently send other sessions to a provider.

### Prefixes, recursion and long horizons

- Zheng et al., [SGLang](https://arxiv.org/abs/2312.07104v2), RadixAttention and Fig. 3, show reuse of shared token prefixes with eviction. Replacing an early item can leave much of the text identical while disrupting reuse of the suffix. Gim et al., [Prompt Cache](https://arxiv.org/abs/2311.04934v2), Figs. 1–2, demonstrate a **different** mechanism: reusable modules with explicit position management. An ordinary hosted API cannot be assumed to provide either implementation. Count cache reads and writes from actual provider usage where available, keeping unknown fields unknown.
- Zhang et al., [Recursive Language Models](https://arxiv.org/abs/2512.24601v3), Fig. 2, Table 1 and Observation 4, expose large inputs as programmatically accessible data in a REPL, with optional recursive model calls. Long-tail costs can reverse a median comparison. Reading a selected range from a log is a useful nonrecursive control, **not** an RLM implementation. Any future recursive trial needs a shared total spend, time and depth limit, child-call accounting and an explicit data boundary.
- Kwa et al., [Measuring AI Ability to Complete Long Software Tasks](https://arxiv.org/abs/2503.14499v4), Figs. 2–4 and task distribution limitations, fit success against successful human completion time. A long transcript can be a short job with noisy logs. Stratify by independently measured task difficulty when possible; never substitute model turns, context size or shell time for human task duration.

## Offline checks in this repository

`fhwin context --resume ID --json` reads the last saved checkpoint. `trim_prefix_items` counts complete items before the earliest eligible rewrite; `trim_prefix_bytes` sums their compact JSON sizes, the same convention as `item_bytes` (no array delimiters). With no rewrite the entire item sequence counts. `trim_text_bytes` is different: raw UTF-8 output text reclaimed, not escaped JSON. No transcript is changed by this inspection. The prefix excludes provider framing, tokenization and any reuse within the first changed item. **It is not a cache-hit or cost estimate.**

Run the native checks from a tested build directory:

```powershell
ctest --test-dir PATH_TO_BUILD -R 'Position probes|Local context trim' --output-on-failure
```

The position fixture supplies 32 paired observations, each with a head, a unique middle and a tail separated by two 8 KiB runs of filler. With the current policy 24 older items are abbreviated: all 32 heads and tails remain, but only the eight recent middle markers do. Selective recall of item 32 restores observation 15 (zero-based) without replacing the other 31. The second fixture checks UTF-8 boundaries, unchanged-prefix accounting, no-op repeat trims, checkpoint/reopen, later work, selective recall and restore. These are deterministic visibility and recovery checks, not a model benchmark. The existing `incidents` coding replay exercises a separate omission: the initial Bash preview itself hides a middle event.

The [memory-v1 benchmark](memory-v1.md) extends these checks to ten host-level scenarios, including conflicting history, missing evidence, workspace reversion and interruption.

## Next experiment, not run here

1. Freeze held-out repository tasks with a known good patch, no-op control and regression tests. Include conflicting historical updates, a missing fact, multi-file dependencies and a late failure whose cause appears only in an early log. Balance evidence placement. Use fresh private homes per trial, with only the assigned history seeded.
2. Compare the unmodified self-editing loop against a declared threshold policy. Separately compare masking and summarization at matched safe cut points; do not treat interactive `/context compact` and the paper control as identical. In another experiment vary retrieval alone (off / notes / notes plus history). Freeze shell mode, prompt, model snapshot, effort and limits; alternate order and repeat within task.
3. Record evidence present, retrieved and correctly used separately. Include stale hits, abstentions, wrong-project hits, snapshot restores, repeated commands, task success, regressions, timeouts, turn counts, total latency and provider usage including summaries. Pair by task, retain unsuccessful attempts, report tail costs and cost per verified success. No live requests or default policy changes are part of this review.
