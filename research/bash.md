# Git Bash startup experiment

**Question:** Can we remove one Windows process from each Bash call without keeping a shell alive? This experiment compares one trusted Windows x64 Release build against itself. The default control is Git's `bin\bash.exe`. The opt-in `--direct-bash` mode starts the bundled MSYS `usr\bin\bash.exe` instead. See [running the paired tests](../tests/compare-runtime.md#compare-fresh-bash-launchers).

## Why this change

A preliminary bare launch of `usr\bin\bash.exe` was faster, but changed `PATH`, `MSYSTEM`, `EXEPATH` and `PLINK_PROTOCOL`. That is not an acceptable control for real commands. The experimental launcher now supplies the standard x64 setup from the same filtered environment used for the wrapper. It checks the layout when constructing the shell, rejects a custom `etc/git-bash.config`, and resolves the home per command. Use the wrapper for other configurations. This is not a general emulation of every Git version. Process ancestry necessarily differs.

| Alternative | Decision for this experiment |
|---|---|
| Persistent shell or carrying `cd` across calls | Changes observable state, including functions, exports and options. Not measured. |
| Prewarm one unused shell per possible action | Would start work before knowing whether another call is needed, with earlier environment capture, resource lifetime and timeout questions. Not measured. |
| Cache a whole environment block | Risks stale values and must still replace the unique script path. Keep per-call filtering. |
| Replace output files with pipes | Does not address wrapper startup. Keep byte-exact full logs, UTF-8 previews and the existing progressive reads; detached descendants may keep output handles open. |
| Change background or cancellation policy | Keep per-command Windows jobs and fresh shells. Retain active detached jobs only for the host invocation, terminate the command tree on timeout or cancellation. |

## Local observations

Git for Windows 2.55.0.windows.3. Single machine, warmed filesystem, no real model calls. The measured startup includes the full host-side `:` action, not an isolated cost of `CreateProcessW`. Six paired benchmark blocks alternated which mode went first. Each mode got one unmeasured warm-up per block and nine measured samples per block. All six block medians favored direct launch. P95 uses nearest rank.

| Startup (54 calls per mode) | Wrapper | Direct |
|---|---:|---:|
| Median | 59.891 ms | 49.162 ms |
| P95 | 72.579 ms | 62.460 ms |
| Maximum | 85.333 ms | 66.395 ms |

The 10.729 ms median difference is 17.9% of the control median. The measurement does not imply a 17.9% reduction in overall task time. On workloads dominated by inference or compilation the relative wall-time change could be very small.

### Paired coding replay

Node 24.19.0, `coding-replay-v2`, one unmeasured warm-up per mode per task, then four measured pairs for each of ten tasks. Launch order alternated by round. Both arms used the same `--paper` fixture and local HTTP replies. Nothing was discarded. This is a comparison **within frank**, not a rerun against the Microsoft client.

| Measured per arm | Wrapper | Direct |
|---|---:|---:|
| Verified trials / exact prompts | 40/40 each | 40/40 each |
| Behavioral checks / regressions | 136/136, 0 | 136/136, 0 |
| Bash calls / scripted model turns | 92 / 132 | 92 / 132 |
| Sum of timed Bash actions | 10.993 s | 9.285 s |
| Total client wall time | 18.749 s | 16.971 s |

Bash action time fell 15.5% in aggregate, and wall time fell 9.5%. Direct launch was faster in 39/40 pairs on Bash time and 36/40 on wall time. The median of paired differences (wrapper minus direct, by task and round) was 42.87 ms and 39.04 ms respectively. The wall clock includes client startup, session work, the fixture and command execution, not grading. These are repeated measurements on ten scripted tasks, not 40 independent task samples or evidence of improved model accuracy. Keep this mode optional pending testing across Git versions, installation layouts, home configurations and machine loads.

Local run identifiers (not release artifacts): `frank.exe` SHA-256 `1a6d943d4efd0b6b6f27d0eb1932851bbdd7f25a7f1c507f9d77b2cd32488e06`; fixture SHA-256 `af11146d5d9f1ff68b4ca471926fd626114fe2d766a06968d8d3bd1ab6b0a644`. Raw measurements kept locally in `out/memory-study/startup.json` and `out/memory-study/paired.json`.
