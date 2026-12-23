# Paired coding studies

The Python 3.10+ tool `research/coding.py` is distinct from the paper's official study planner. It uses the ten small public Windows tasks in `tests/coding-tasks.mjs` (Node 22+). [Reading notes](reading-notes.md) describe the design. This is a **driver interface**, not a sandbox, model connector or billing service.

## Offline: plan and analyze

From the source root, with an existing `out` directory:

```powershell
py -3 research/coding.py plan --model offline-placeholder --rounds 2 --trial-cents 5 > out/plan.json
py -3 research/test_coding.py
node tests/compare-runtime.mjs --tasks --upstream PATH_TO_FREEHAND_CHECKOUT PATH_TO_FRANK_EXE > out/replay.json
py -3 research/coding.py report out/replay.json
```

`plan` only enumerates tasks and hashes the suite; it never starts a client. The example's 10 tasks × 2 arms × 2 rounds = 40 trial slots. At a hypothetical five cents per slot the maximum is 200 cents, **not an estimate or a charge**. The first client alternates by task and by round. Use even round counts for equal first positions on each task. `report FILE` accepts the four-round Microsoft-versus-frank `coding-replay-v2` format, not a single-client smoke test. Pricing and token fields are null in replay mode. See [the replay guide](../tests/compare-runtime.md).

## External studies (operator-supplied isolation required)

**Do not run a real solver locally on these files.** Only use an approved, operator-trusted driver running clients and graders inside disposable isolated environments. An external driver can spend money. It must enforce provider-side hard spending limits and terminate its own workloads; the scheduler's budget check is not a provider limit. No driver, credentials, or authorization for live trials come with this tool.

After reviewing the plan and obtaining a budget, the opt-in shape is:

```text
py -3 research/coding.py run NEW_RESULTS_DIR --model PINNED_MODEL --rounds N --trial-cents C --budget-cents B --max-turns T --timeout SECONDS --execute-driver ABSOLUTE_DRIVER_PATH
py -3 research/coding.py report RESULTS_DIR
```

`B` must cover **all** slots at their individual caps, even on resume. The driver receives one UTF-8 JSON job line on stdin. It must:

1. Check `suite_sha256` against the exact bytes of `tests/coding-tasks.mjs`, pin both client builds and the provider snapshot, and provision a fresh isolated workspace and client home for `agent` (`microsoft` or `candidate`). Stage only the `task` using `node tests/coding-tasks.mjs stage ID NEW_DIR` outside the solver environment. Relay just the workspace and printed task, never this checkout, oracle or credentials. Verify the same limits and `reasoning` for both arms.
2. Print `READY` and flush; wait for `START`. Run the assigned headless client with the pinned `model`, `reasoning`, `max_turns`, `timeout_s` and `trial_cents`. Enforce caps inside the driver and at the provider. Do not substitute cheaper models, loop on failed attempts, or perform automatic fallbacks.
3. Stop timing before grading. Isolate the resulting files from the solver and run the trusted `grade` command in a disposable verifier environment. Grading imports submitted JavaScript: it must **not** have host access. Exit 1 with a valid failing grade is a task failure, not a driver failure. If a timeout or model failure leaves partial work, grade it anyway.
4. Return one JSON line, exit 0. Echo `suite,suite_sha256,agent,task,round,model,reasoning`. Set `status` to `done`, `failed`, `timeout`, `turn_limit`, `budget`, `refused` or `oom`. Use the verifier's `success` for `score_pp` (100 or 0), `functional_pp` for `partial_credit_pp`, and lengths of `unexpected` and `regressions` for `unexpected_files` and `regressions`. Supply integer `net_us`, actual `cost` in USD and `turns`. Additional counts: `wall_us,provider_us,exec_us,tool_calls,edits,input_tokens,cached_tokens,cache_write_tokens,output_tokens`. Missing optional metrics stay null. Do not send text logs, transcripts or keys. Print progress to stderr. On infrastructure failure exit nonzero instead of inventing a grade or cost.

A single invocation runs serially. The watchdog allows 60 extra seconds for setup and grading and kills the **driver only**. `manifest.json` pins the job grid, suite and driver file digests, not external executables or remote resources. Pin these inside the driver. Keep the folder private. Identical invocations resume completed records; never share a folder between concurrent runs. A `pending.json` marker blocks automatic replay after a driver error, ambiguous charge or interruption. Reconcile it manually against the isolated job and provider ledger before continuing. Never delete records to improve a result. A missing, duplicate or unmatched slot prevents a paired aggregate.

## Reading a report

`success_pp` averages round success within task then across tasks. `any_round_pp` and `all_rounds_pp` correspond to observed pass@k and pass^k for k equal to the full round count. `functional_pp` is partial credit before file-scope checks. `usd_per_success` divides the cost of **all** attempts by verified successes, or null with no successes or unknown usage. A win/tie/loss compares each task's success counts, not its latency. `paired_delta_pp` is candidate minus Microsoft. Ten public synthetic tasks do not support general superiority claims. Preserve the raw records, report failures and monitor confounders separately.
