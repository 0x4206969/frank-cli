# FreeHand research profile

References: [paper v2](https://arxiv.org/html/2612.02442v2), [paper v1](https://arxiv.org/html/2612.02442v1), [Microsoft FreeHand](https://github.com/microsoft/FreeHand), [upstream evaluation guide](https://github.com/microsoft/FreeHand/blob/main/docs/benchmarks.md). The profile follows the paper, not the latest optional CLI features. New sessions use the pinned Microsoft Markdown template for Appendix B, with the session path and native image label substituted. See the [runtime fidelity audit and paired benchmark](fidelity.md). This is an independent Windows implementation, not a release of Microsoft's benchmark runners.

See the [v1/v2 review and six related papers](reading-notes.md), [memory and context review](memory.md), [Bash startup experiment](bash.md) and [paired Windows coding study](coding.md). New paper runs and exports default to v2. Both the historical v1 and v2 plans can be checked against the corresponding arXiv HTML.

The [memory-v1 offline evidence benchmark](memory-v1.md) exercises ten cases using the native host and an independent Node grader. It requires a source test build, not a provider. The [memory-v2 comparison](memory-v2.md) adds 30 frozen questions and five retrieval strategies, including the unchanged SQLite control. The [workspace-v2 benchmark](workspace-v2.md) checks retrieval against saved working files, even after undo. The historical [paired workspace study](workspace-paired.md) measures edit latency, exact historical retrieval and recall-budget pressure against the previous build. See [workspace design experiments](workspace-design.md) for pipe timing and long-history costs.

## Which benchmarks are comparable?

`frank benchmark` measures local regression cases, **not** the paper's official tasks. The interactive Studio UI is not a benchmark runner. For paper comparisons use a fresh headless `--paper` session inside each isolated environment, the official verifier and the same resource limits for every harness. See [Microsoft's evaluation guide](https://github.com/microsoft/FreeHand/blob/main/docs/benchmarks.md).

| Appendix C suite | ID | Tasks × rounds | Main trials across all harnesses | Appendix H common tasks |
|---|---|---:|---:|---:|
| Terminal-Bench 4 | `tb4` | 63 × 5 | 4,095 | 4 |
| Terminal-Bench Science | `science` | 70 × 3 | 2,100 | 2 |
| Agents’ Last Exam | `ale` | 105 × 3 | 3,150 | 9 |
| OSWorld 2.1 | `osworld` | 108 × 3 | 3,240 | 9 |
| AutomationBench | `automation` | 600 × 2 | 12,000 | 20 |

Table 2 schedules **24,585 trials** (5,043 Freehand trials) across 11 settings, 53 harness cells and 175 rounds. Astra and Opus cover all five suites; Carbon covers only TB4. All use high reasoning effort. Figure 3's headline averages **ten** Astra/Opus settings equally, excluding Carbon. From v2's rounded rows the published Freehand averages are 63.22% score, $3.408 per task and 31.71 normalized minutes. **These are not measurements of frank.**

Keep the 1,260 ablation, 1,890 lower-tier, and 440 common lockstep trials separate. `plan --supplement` additionally includes the 1,260 v2 Appendix I trials for Terminus-2 and DeepSeek Harness Minimal; reuse the paper's main Freehand and mini-swe-agent arms. These comparisons do not enter the main 42-test family. Table 4 lists two Pi releases for Science and ALE without specifying the exact assignment. Record the single release actually used, rather than treating the slash-separated list as a release.

## Run the agent

```powershell
.\build.ps1 -Preset paper
$frank = (Resolve-Path .\out\paper\frank.exe).Path
& $frank --paper --model gpt-6-astra --thinking high --json -p 'Explain the layout of this directory.'
```

Substitute an available model. Use **a trusted project only**: `--paper` is a runtime profile, not a sandbox. Git Bash can execute programs and access your files and network. Keep the same host trust, authentication and spending controls as normal runs. Never run untrusted benchmark tasks on the workstation. Use a fresh `-p` invocation per trial in an isolated task environment; ordinary persisted interactive sessions are not independent trials. Explicit `--thinking high` avoids overriding discrepancies with any saved preferences. Do not mix the new paper profile into existing wrapped transcripts. Resuming a paper session restores its format; the fixed control cannot be resumed.

The executable is also usable without the paper flag. Product mode keeps project instructions, interactive command descriptions, optional local trims and the `{"items":[...]}` file. The paper profile omits these additions, submits the raw task, and writes a provider-native **array** in `$FREEHAND_SESSION/transcript.json`. Its one action is `bash(command,timeout_s?)`, 120 s by default, integer 1–86,400. Calls run in order, and a completed non-tool reply terminates the loop. Tool previews are capped at 40,000 characters; the full log is retained. The renderer, snapshots, console history, and timing traces do not add tools. ChatGPT plan access may require a namespace around the Bash schema and reports plan usage rather than invented dollar prices; use metered API access for study comparisons.

| Wire | Model family | Image content part in a user message |
|---|---|---|
| `responses` (default) | OpenAI Responses, nonstreaming JSON for metered paper trials | `{"type":"input_image","image_url":"data:image/png;base64,..."}` |
| `anthropic` | Anthropic Messages, JSON | `{"type":"image","source":{"type":"base64","media_type":"image/png","data":"..."}}` |
| `chat` | Chat Completions including compatible Gemini gateways, JSON | `{"type":"image_url","image_url":{"url":"data:image/png;base64,..."}}` |

For `--wire anthropic` or `--wire chat`, pass `--paper --model MODEL --api-base BASE --api-key-env ENV_NAME` explicitly on each launch. BASE must be an HTTPS provider base ending immediately **before** `/messages` or `/chat/completions`. Local loopback tests never send credentials. Select a model supporting the chosen effort; Messages uses ephemeral caching and the pinned Microsoft output cap (128,000 for modern Claude, 64,000 for older non-adaptive families). The latter omit adaptive thinking. Modern Claude uses adaptive thinking unless disabled with `--thinking none`. Native non-Responses transports do not stream deltas. They currently support the text, tool, image and thinking blocks exercised by the paper profile, not arbitrary vendor extensions. The engine converts on-disk native messages into internal Responses-like items for pairing and recovery. The private checkpoint is not the editable array.

**Transcript protocol:** The model can use Bash to add or remove a native image, prune or restructure the prior array. The engine retains the freshly generated calls and results, snapshots the prefix, appends the turn meter, and adopts the new version for the next request. Malformed files and broken pairs trigger feedback. History rejection, including an oversize edit, causes one rollback before retry without replaying the commands. After an actual context overflow, a bounded, potentially billable tool-free summary can run if the original task has enough safe older history and turn budget. This is not a proactive threshold and does not apply to the fixed-window control. User-initiated changes outside the experiment are possible, but invalidate a controlled comparison.

## What the paper requires

| Section | Implementation or input |
|---|---|
| A | Comparison harness audit, not the agent specification. Use the actual pinned comparison tools, not mock reconstructions. |
| B | `src/core/agent_loop.cpp`, `session_store.cpp`, `meter.cpp`, `src/providers/wire.cpp`, `src/win32/shell.cpp`. Run `tests/paper.mjs` with the executable path to exercise all three APIs offline. |
| C, D | `protocol.py plan` enumerates 175 main rounds, 16 ablation rounds, 30 separate lower-tier rounds and the 440-trial lockstep design. `published.py` checks the planned suites, counts, versions, arms, effort and rounds against the paper, and the published scores, costs and times against Table 2. |
| E | `--paper --control-window N -p TASK` is a Windows implementation of the fixed 90% control for the Responses API. Pass the real model window, **not** 90% of it. Disables edit adoption and model-facing meter; exposes `view_image` and charges a separate tool-free summary. Uses the last measured input and retains the original task. Both the isolated control prompt and summarizer are local reconstructions, not verbatim upstream prompts. The second control (`codex-tools`) requires a driver with the real Codex prompt, PTY, collaboration and 22-tool integration; a standalone Codex result is not this arm. |
| F | Per-turn journal plus one-round edit rates and conditional means from `analyze.py`. Qualitative case studies require examining real logs. |
| G | `analyze.py` uses tasks, not trials, as independent units. Fixed seed 20261201; 20,000 hierarchical paired bootstraps, independent within-arm rounds, 50,000 two-sided task sign flips with add-one correction. Holm by metric and family and for first-party subsets, asymptotic Wilcoxon and paired t checks, macro/micro strata, sign tests, leave-one-suite-out deltas, ratio of means, 90% intervals against ±3 pp, family and pooled difference-in-differences. Differences are FreeHand minus comparator, including controls. |
| H | `protocol.py times` computes union of request intervals, subtracts upstream 429/5xx retry waits (not all backoff), and reports wall, net, provider and execution time separately. Applies measured `T_llm/rho_api*median_api + T_exec/rho_exec` only with calibration. `runner.py` and `lockstep` enforce common blocks. |

## Timing contract

Reference: [Microsoft's benchmark adapter](https://github.com/microsoft/FreeHand/blob/200c7d95865d81901c6dc2d9a33a64de433e7803/src/freehand/integrations/harbor.py#L78-L86), [agent.py](https://github.com/microsoft/FreeHand/blob/200c7d95865d81901c6dc2d9a33a64de433e7803/src/freehand/runtime/agent.py#L1170-L1211), [tool_bash](https://github.com/microsoft/FreeHand/blob/200c7d95865d81901c6dc2d9a33a64de433e7803/src/freehand/runtime/agent.py#L1589-L1668), [status_line](https://github.com/microsoft/FreeHand/blob/200c7d95865d81901c6dc2d9a33a64de433e7803/src/freehand/runtime/agent.py#L1759-L1768) and [paper v2 Appendix H](https://arxiv.org/html/2612.02442v2#A8). Run the [offline cross-runtime check](../tests/compare-runtime.md) after changing clock boundaries.

- Use a fresh, metered `--paper -p` trial with `stream: false` and no prompt cache key. The Windows monotonic clock starts before runtime settings/provider/session initialization and stops after finalization. Exclude staging the task environment, process launch, grading and cleanup. The process, adapter and agent clocks are **not interchangeable**. Historical streaming sessions and nested control traces must be rerun for audited export.
- `.state/meta.json` mirrors the public display counters: `elapsed_s`, cumulative successful `model_latency_s` rounded per call, `model_calls`, `throttle_waits`, and **requested** `throttle_wait_s`. Never derive Appendix H numbers from rounded counters. Windows still bounds retries (four retries on selected HTTP failures, two on pre-response connection failures and 30 s maximum server advice); this differs from the upstream layered retry budget.
- `export`, study drivers and strict reports use microseconds: `wall_us = net_us + excluded_us` and `net_us = provider_us + exec_us`. Exclude **measured** HTTP 429/5xx backoff only. `provider_us` is the union of all model attempt intervals including failed attempts. Count concurrent waiting only when no request is active. Include Bash, other waits and local overhead in execution. For native logs use `paper_net_us` and `paper_exec_us`, not the product `net_us` (removes all retries). New fixed-window summary requests share the same monotonic origin. The exporter checks native intervals against the independently accumulated totals.
- For normalized records include `calibration` with positive `rho_api`, `median_api`, `rho_exec`. The runner checks `aligned_us = provider_us / rho_api * median_api + exec_us / rho_exec`. Lockstep uses measured net time, not alignment. The repo does not supply the paper's historical probe values or reference hardware. Our probe-window implementation is a reconstruction, not Microsoft's private calibration pipeline. Arithmetic checks cannot attest to the source of the measurements.

## Evaluation workflow (optional, outside the agent)

Python 3.10+ standard library suffices for planning, exporting, dispatch and checking published tables. Only statistical inference and its tests require `pip install -r research/requirements.txt` in a separate environment. This is **not** a new dependency for frank.exe.

```powershell
py -3 research/protocol.py plan --supplement
py -3 research/runner.py lockstep tb4 gpt-6-astra TASK_ID
py -3 research/protocol.py export SESSION_DIR tb4 TASK_ID 1 100
py -3 research/analyze.py trials.jsonl
py -3 research/analyze.py main-ablation-lower.jsonl --strict
py -3 research/protocol.py lockstep lockstep.jsonl --strict
py -3 research/test_study.py
curl.exe -fsSL https://arxiv.org/html/2612.02442v1 -o out/freehand-paper.html
py -3 research/published.py out/freehand-paper.html
curl.exe -fsSL https://arxiv.org/html/2612.02442v2 -o out/freehand-v2.html
py -3 research/published.py out/freehand-v2.html

# Only after collecting all 24,585 official main results:
py -3 research/analyze.py main.jsonl --strict-main | Set-Content -Encoding utf8 out/main-report.json
py -3 research/published.py out/freehand-v2.html --compare out/main-report.json
```

The runner is a dry run unless `--execute-driver ABSOLUTE_PATH` names an operator-trusted executable or Python script. It does not interpret executable strings from task records. Supply the official benchmark driver and isolated environments. For each task and model, a worker receives one UTF-8 JSON job line with `group,suite,model,agent,tasks,rounds,reasoning,pricing,task,round` and version if specified. Return the actual `reasoning`, `pricing` and pinned `version` in addition to the trial fields below. The driver prepares a disposable isolated runtime, prints `READY` and flushes, waits for `START`, then launches its assigned agent, times only the agent, runs the **official** verifier, and prints one JSON result line. Use stderr for progress. Drivers must enforce matched hardware/limits, validate exact package versions, supervise child processes and clean up their own VMs/containers. The timeout kills the driver, not a remote environment. For lockstep, the barrier releases five ready drivers together for one model and task; supply both models' blocks. Only complete ten-cell groups with status `done` enter the paired means. Use the same host and route and compare raw net time for these blocks. Use `macro` for paper comparisons: settings receive equal weight, including for within-setting ratios to Freehand. The legacy `minutes` field is task-weighted and not comparable. `lockstep --strict` requires exactly the common counts above, matching versions, effort and scores.

`export` accepts the session directory from the CLI `session` event, suite key, canonical task ID, **one-based** round and verifier result in **percentage points** (0–100). It reads the session checkpoint and action trace, not model claims. `runtime_cost_usd` is the recorded runtime estimate (null when unknown); `cost` is per trial at Appendix C rates for the three frontier IDs (not actual subscription charges); `input_tokens` includes cache hits and writes. Runtime estimates follow the pinned code: a single Astra request above 272,000 input tokens uses $20 / $2 / $75 / $25; Carbon uses $2 / $0.10 / $10 / $2 (input / cached / output / write, per million). To reproduce the flat v2 rates **inside the run** pass `--prices 10,1,50,12.5` for Astra or `--prices 4,0.2,20,4` for Carbon. Opus 5.5 matches v2. The export default is `--pricing v2` (Astra cache writes at $12.50/M). For the historical v1 assumption, use `--pricing v1` on `protocol.py plan`, `runner.py` and `protocol.py export`, and `--prices 10,1,50,10` on new Astra `--paper` runs. Repricing an export does not change model-facing feedback retroactively. This is a single-model estimate, not fallback accounting. The analyzer rejects mixed cards and treats untagged historical cost records as v1. Unknown prices remain null. To calibrate pass `--probes probes.jsonl --route ID --host ID --concurrency N`. API probes require `kind:"api",model,route,epoch_ms,duration_us,reference_us`, host probes `kind:"host",host,concurrency,duration_us,reference_us`. Supply controlled clean-stream and reference-host measurements (paper: 32-core Zen 3 at concurrency 4). The helper takes median observed/reference ratios, searches matching API buckets of 15/60/180/1440 minutes and rejects missing factors. It does not reconstruct unpublished probe curves.

Each trial record returned by an adapter must include `suite,model,task,round,agent,status,score_pp,wall_us,excluded_us,net_us,provider_us,exec_us`. Add `aligned_us,cost,input_tokens,turns,edits,partial_credit_pp` where measured. Use the exact IDs in the plan. TB4, Science and AutomationBench require binary official scores (0 or 100); ALE and OSWorld allow partial credit. A model failure is **not** missing data: include the official score even for failed trials. Do not pool lockstep, product sessions, or controls into the main family. `--strict-main` checks Table 2 alone. `--strict` requires the full main, ablation and lower-tier grids. Both enforce matching task IDs, round counts, reported versions and effort, net times, and applicable aligned times and costs. The self-hosted Flash comparison uses net time and has no list price. `published.py --compare` reports local minus published Freehand means in score points, USD and normalized minutes for each setting. It refuses a partial or wrong-revision report; it cannot authenticate a verifier, task selection, isolation or calibration. The 42-comparison and 11-comparison families exist only on the complete design. No p-values are inferred from the paper's rounded means.

**Reproduction boundary:** No benchmark datasets, private probes, provider access, historical per-trial logs, official graders, modified Codex control or external agent binaries ship here. The paper used Linux containers and Ubuntu VMs; Git for Windows is not that environment. Offline tests check conformance and synthetic workloads, not the published accuracy, speed, or cost of frank.
