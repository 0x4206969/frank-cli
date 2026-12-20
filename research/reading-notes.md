# What to test in fhwin, and why

This review informs the Windows comparison tools. It does **not** make a claim about fhwin's performance with a live model. Keep the upstream and paper references separate; see the [fidelity audit](fidelity.md).

## FreeHand: check the revision first

Zeng et al., *Freehand: The Bitter Lesson Comes to Agent Harnesses*, [v1, Dec 1](https://arxiv.org/html/2612.02442v1) and [v2, Dec 9](https://arxiv.org/html/2612.02442v2). Appendix B retains the single Bash action, selectable timeout, editable transcript, turn meter and termination by replying without a tool. No new system instructions are warranted by the revision.

| From the authors' rounded main tables | v1 | v2 |
|---|---:|---:|
| Main and per-round tables | 2 and 5 | 2 and 6 |
| First-party comparisons | 11 | 11 |
| Mean score difference | +5.11 pp | +5.11 pp |
| Reduction in mean cost per task | 49.18% | 45.43% |
| GPT-6-astra cache writes, USD per million | 10 (our v1 accounting assumption) | 12.50 (explicit) |

`published.py` checks 175 rounds and 42 comparisons for each revision. Across 11 settings the cost calculation is **one minus the ratio of mean costs**, not the mean of percentage savings. These are checks on published aggregates, not new trials or a replication of the authors' confidence intervals. V2 Appendix G.2 reports +5.1 pp [3.3, 7.0] and 45.4% [36.1%, 52.0%]. Some baseline usage records are incomplete. V2 Appendix C also discusses early terminations and model-specific accounting; changing one token price does not reconstruct the revisions to every row. Do not mix rate cards, estimate mixed-model billing from a single model's totals, or treat a list-price estimate as a subscription charge.

- **Appendices C and G:** Keep early terminations and grade partial work. A driver or verifier failing to deliver a trustworthy grade is a different event: stop and reconcile. Repetitions are nested within tasks. A 40-trial run on ten tasks is not 40 independent tasks.
- **Appendix H:** Keep wall, provider and execution measurements separate. Overlapping calls require interval unions. Nothing in the local scripted benchmark calibrates real inference time.
- **Sections 5 and Appendix I (new in v2):** Other minimalist interfaces differ in shell state, timeouts, transcript editing and feedback. Do not conclude that fewer tools alone cause better outcomes. Test these factors separately, at fixed model and effort. The paper's results vary by model tier.

## Additional papers reviewed

| Source and specific evidence | Decision for this repository |
|---|---|
| [SWE-bench](https://arxiv.org/abs/2310.06770v3), *Robust evaluation* and patch analysis: test the reported problem and existing behavior separately. | Classify initial failures and existing passes in `coding-tasks.mjs`. A patch that repairs all failures but breaks a previous pass is not successful. |
| [SWE-agent](https://arxiv.org/abs/2405.15793v3), §5 and Table 3: feedback and editing interfaces affect results on SWE-bench Lite with GPT-4. | This is a useful counterpoint to FreeHand, not a head-to-head result. Next experiment: vary only error feedback on the duration task and similar held-out failures. Do not add a default instruction. |
| [AI Agents That Matter](https://arxiv.org/abs/2407.01502v1), §2 and Table 1: control inference cost and use holdouts appropriate to the claim. | Preflight worst-case spend and include failures in cost per success. Public regression cases are not a holdout. Freeze a separate set before tuning. |
| [τ-bench](https://arxiv.org/abs/2406.12045v1), *Pass^k metric*: the probability of at least one success differs from the probability of consistently succeeding. | At k equal to all scheduled rounds, show the observed share of tasks solved in any round and in every round. Scripted repetitions do not estimate stochastic model reliability. |
| [SWE-Bench+](https://arxiv.org/abs/2410.06992v2), analysis of answer leakage and weak tests. | Keep solutions and graders out of staged workspaces, and test the graders on plausible wrong fixes, not just syntax errors. These checks do not prevent training contamination. |
| [Terminal-Bench](https://arxiv.org/abs/2601.11868v1), pre-merge validation and post-merge audit: an oracle must work and a no-op must fail. | CTest runs both untouched controls and successful scripted patches. Our synthetic suite is not Terminal-Bench and is not a substitute for isolated repository tasks. |

**Next controlled comparison:** choose one frozen model snapshot, two pinned clients, equal wall/turn/cost caps and fresh isolated workspaces. Use held-out tasks, alternate arm order, and record the verifier even on timeout. Compare paired task success, consistency, cost per verified success and timing. Run separately for each model and only then consider a behavioral change. Never pool scripted and autonomous runs.
