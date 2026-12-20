# FreeHand research profile

References: [paper v1](https://arxiv.org/html/2612.02442v1), [Microsoft FreeHand](https://github.com/microsoft/FreeHand), [upstream evaluation guide](https://github.com/microsoft/FreeHand/blob/main/docs/benchmarks.md). The profile follows the paper, not the latest optional CLI features. New sessions use the pinned Microsoft Markdown template for Appendix B, with the session path and native image label substituted. See the [runtime fidelity audit and paired benchmark](fidelity.md). This is an independent Windows implementation, not a release of Microsoft's benchmark runners.

See the [v1/v2 review and six related papers](reading-notes.md), [memory and context review](memory.md), [Bash startup experiment](bash.md) and [paired Windows coding study](coding.md). The official reproduction plan remains pinned to v1. The table checker accepts both revisions.

The [memory-v1 offline evidence benchmark](memory-v1.md) exercises ten cases using the native host and an independent Node grader. It requires a source test build, not a provider. The [memory-v2 comparison](memory-v2.md) adds 30 frozen questions and five retrieval strategies, including the unchanged SQLite control. The [workspace-v2 benchmark](workspace-v2.md) checks retrieval against saved Git and working bytes, even after undo.

## Run the agent

```powershell
.\build.ps1 -Preset paper
$fh = (Resolve-Path .\out\paper\fhwin.exe).Path
& $fh --paper --model gpt-6-astra --thinking high --json -p 'Explain the layout of this directory.'
```

Substitute an available model. Use **a trusted project only**: `--paper` is a runtime profile, not a sandbox. Git Bash can execute programs and access your files and network. Keep the same host trust, authentication and spending controls as normal runs. Never run untrusted benchmark tasks on the workstation. Use a fresh `-p` invocation per trial in an isolated task environment; ordinary persisted interactive sessions are not independent trials. Explicit `--thinking high` avoids overriding discrepancies with any saved preferences. Do not mix the new paper profile into existing wrapped transcripts. Resuming a paper session restores its format; the fixed control cannot be resumed.

The executable is also usable without the paper flag. Product mode keeps project instructions, interactive command descriptions, optional local trims and the `{"items":[...]}` file. The paper profile omits these additions, submits the raw task, and writes a provider-native **array** in `$FREEHAND_SESSION/transcript.json`. Its one action is `bash(command,timeout_s?)`, 120 s by default, integer 1–86,400. Calls run in order, and a completed non-tool reply terminates the loop. Tool previews are capped at 40,000 characters; the full log is retained. The renderer, snapshots, console history, and timing traces do not add tools. ChatGPT plan access may require a namespace around the Bash schema and reports plan usage rather than invented dollar prices; use metered API access for study comparisons.

| Wire | Model family | Image content part in a user message |
|---|---|---|
| `responses` (default) | OpenAI Responses, streaming | `{"type":"input_image","image_url":"data:image/png;base64,..."}` |
| `anthropic` | Anthropic Messages, JSON | `{"type":"image","source":{"type":"base64","media_type":"image/png","data":"..."}}` |
| `chat` | Chat Completions including compatible Gemini gateways, JSON | `{"type":"image_url","image_url":{"url":"data:image/png;base64,..."}}` |

For `--wire anthropic` or `--wire chat`, pass `--paper --model MODEL --api-base BASE --api-key-env ENV_NAME` explicitly on each launch. BASE must be an HTTPS provider base ending immediately **before** `/messages` or `/chat/completions`. Local loopback tests never send credentials. Select a model supporting the chosen effort; Messages uses adaptive thinking, ephemeral caching, and a 32,000 output limit. Native non-Responses transports do not stream deltas. They currently support the text, tool, image and thinking blocks exercised by the paper profile, not arbitrary vendor extensions. The engine converts on-disk native messages into internal Responses-like items for pairing and recovery. The private checkpoint is not the editable array.

**Transcript protocol:** The model can use Bash to add or remove a native image, prune or restructure the prior array. The engine retains the freshly generated calls and results, snapshots the prefix, appends the turn meter, and adopts the new version for the next request. Malformed files and broken pairs trigger feedback. History rejection, including an oversize edit, causes one rollback before retry without replaying the commands. A normal context-full error without a pending edit does not automatically incur a paid summary request. User-initiated changes outside the experiment are possible, but invalidate a controlled comparison.

## What the paper requires

| Section | Implementation or input |
|---|---|
| A | Comparison harness audit, not the agent specification. Use the actual pinned comparison tools, not mock reconstructions. |
| B | `src/core/agent_loop.cpp`, `session_store.cpp`, `meter.cpp`, `src/providers/wire.cpp`, `src/win32/shell.cpp`. Run `tests/paper.mjs` with the executable path to exercise all three APIs offline. |
| C, D | `protocol.py plan` enumerates 175 main rounds, 16 ablation rounds, 30 separate lower-tier rounds and the 440-trial lockstep design. `published.py` checks the published round means against Table 2. |
| E | `--paper --control-window N -p TASK` is a Windows implementation of the fixed 90% control for the Responses API. Pass the real model window, **not** 90% of it. Disables edit adoption and model-facing meter; exposes `view_image` and charges a separate tool-free summary. Uses the last measured input and retains the original task. Both the isolated control prompt and summarizer are local reconstructions, not verbatim upstream prompts. The second control (`codex-tools`) requires a driver with the real Codex prompt, PTY, collaboration and 22-tool integration; a standalone Codex result is not this arm. |
| F | Per-turn journal plus one-round edit rates and conditional means from `analyze.py`. Qualitative case studies require examining real logs. |
| G | `analyze.py` uses tasks, not trials, as independent units. Fixed seed 20261201; 20,000 hierarchical paired bootstraps, independent within-arm rounds, 50,000 two-sided task sign flips with add-one correction. Holm by metric and family and for first-party subsets, asymptotic Wilcoxon and paired t checks, macro/micro strata, sign tests, leave-one-suite-out deltas, ratio of means, 90% intervals against ±3 pp, family and pooled difference-in-differences. Differences are FreeHand minus comparator, including controls. |
| H | `protocol.py times` computes union of request intervals, subtracts upstream 429/5xx retry waits (not all backoff), and reports wall, net, provider and execution time separately. Applies measured `T_llm/rho_api*median_api + T_exec/rho_exec` only with calibration. `runner.py` and `lockstep` enforce common blocks. |

## Evaluation workflow (optional, outside the agent)

Python 3.10+ standard library suffices for planning, exporting, dispatch and checking published tables. Only statistical inference and its tests require `pip install -r research/requirements.txt` in a separate environment. This is **not** a new dependency for fhwin.exe.

```powershell
py -3 research/protocol.py plan
py -3 research/runner.py lockstep tb4 gpt-6-astra TASK_ID
py -3 research/protocol.py export SESSION_DIR tb4 TASK_ID 1 100
py -3 research/analyze.py trials.jsonl
py -3 research/analyze.py all-non-lockstep.jsonl --strict
py -3 research/protocol.py lockstep lockstep.jsonl
py -3 research/test_study.py
curl.exe -fsSL https://arxiv.org/html/2612.02442v1 -o out/freehand-paper.html
py -3 research/published.py out/freehand-paper.html
curl.exe -fsSL https://arxiv.org/html/2612.02442v2 -o out/freehand-v2.html
py -3 research/published.py out/freehand-v2.html
```

The runner is a dry run unless `--execute-driver ABSOLUTE_PATH` names an operator-trusted executable or Python script. It does not interpret executable strings from task records. Supply the official benchmark driver and isolated environments. For each task and model, a worker receives one UTF-8 JSON job line with `group,suite,model,agent,tasks,rounds,reasoning,task,round` and version if specified. The driver prepares a disposable isolated runtime, prints `READY` and flushes, waits for `START`, then launches its assigned agent, times only the agent, runs the **official** verifier, and prints one JSON result line. Use stderr for progress. Drivers must enforce matched hardware/limits, validate exact package versions, supervise child processes and clean up their own VMs/containers. The timeout kills the driver, not a remote environment. For lockstep, the barrier releases five ready drivers together for one model and task; supply both models' blocks. Only complete ten-cell groups with status `done` enter the paired means. Use the same host and route and compare raw net time for these blocks.

`export` accepts the session directory from the CLI `session` event, suite key, canonical task ID, **one-based** round and verifier result in **percentage points** (0–100). It reads the session checkpoint and action trace, not model claims. `cost` is per trial at Appendix C rates for the three frontier IDs (not actual subscription charges); `input_tokens` includes cache hits and writes. Use `--pricing v1` (default, historical) or `--pricing v2` (Astra cache writes at $12.50/M instead of $10/M) on `protocol.py export`. This is a single-model estimate, not fallback accounting. The analyzer rejects mixed cards and treats untagged historical cost records as v1. Unknown prices remain null. To calibrate pass `--probes probes.jsonl --route ID --host ID --concurrency N`. API probes require `kind:"api",model,route,epoch_ms,duration_us,reference_us`, host probes `kind:"host",host,concurrency,duration_us,reference_us`. Supply controlled clean-stream and reference-host measurements (paper: 32-core Zen 3 at concurrency 4). The helper takes median observed/reference ratios, searches matching API buckets of 15/60/180/1440 minutes and rejects missing factors. It does not reconstruct unpublished probe curves.

Each trial record returned by an adapter must include `suite,model,task,round,agent,status,score_pp,net_us`. Add `aligned_us,cost,input_tokens,turns,edits,partial_credit_pp` where measured. Use the exact IDs in the plan. A model failure is **not** missing data: include the official score even for failed trials. Do not pool lockstep, product sessions, or controls into the main family. `--strict` checks the planned non-lockstep grids, task pairing, aligned times and applicable costs. The 42-comparison and 11-comparison families exist only on the complete design. No p-values are inferred from the paper's rounded means.

**Reproduction boundary:** No benchmark datasets, private probes, provider access, historical per-trial logs, official graders, modified Codex control or external agent binaries ship here. The paper used Linux containers and Ubuntu VMs; Git for Windows is not that environment. Offline tests check conformance and synthetic workloads, not the published accuracy, speed, or cost of fhwin.
