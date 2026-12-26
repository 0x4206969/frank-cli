# Frank CLI — full release plan

**Decision: not ready to publish as stable.** The working build passes its offline tests. The next milestone is a reproducible Windows release candidate (RC) that can be installed, upgraded and rolled back by someone who does not have the source tree.

**Proposed scope:** Windows 11 x64, Windows Terminal, PowerShell 5.1 and 7, Git for Windows. Ship a portable ZIP and the optional per-user installer. No desktop app, alternate-screen workspace, automatic updater or new platform is required. Keep research modes and experimental flags clearly labeled. Choose the stable version after agreeing on which CLI, JSON and saved-data formats will remain compatible. The baseline was `0.6.1`. The first candidate is `1.0.0-rc.1`, not a stable tag.

## Evidence so far

Local assessment on 2026-12-26, based on `a087976` **plus uncommitted changes**. These results are not certification of a tagged build.

| Check | Result | Still needed |
| --- | --- | --- |
| Native and integration tests | 118/118 passed locally, including three new recovery tests. | Repeat on the exact candidate from a clean checkout. |
| Snapshot regression | A 272 MiB fixture failed safely, then passed with `captures/` in `.gitignore`. Two real project checkpoints each covered 3,005 files. | Automate size/count boundaries and test existing history across versions. |
| Local CPack dry run | 37 files. The extracted EXE matched the tested EXE by SHA-256. `doctor` returned 0. | Approve the file list and verify it on CI. |
| Per-user installation | Two installs of the **same** ZIP, rollback and launcher `--version` passed in a temporary directory with spaces. | Upgrade between distinct builds, then verify actual version selection and data compatibility after rollback. |
| Windows CI | [Workflow](../.github/workflows/windows.yml) defines history and package scans, tests, parity and speed checks, ZIP checksum, artifact upload and a manual draft. | Record a successful candidate workflow run. Remote CI status, release tags and live sign-in were not verified in this assessment. |

## Phase 1 — blockers before cutting the RC

Complete in order. The release owner records the candidate commit and evidence below; the same person can own multiple roles on a small team.

- [ ] **1. Freeze the source — maintainer.** Review the working tree selectively. The modified console needs untracked `src/cli/mouse.hpp`; the guide needs untracked `assets/frank-terminal.png`. Include the intended code, tests and docs together. Review other untracked research, benchmark and review files separately; do not stage everything. **Pass:** a fresh checkout of one commit builds without local files, runs the full suite and packages with `./build.ps1 -Package`.
- [ ] **2. Control package contents — build owner.** [CMake](../CMakeLists.txt) copies whole asset and research directories. The local ZIP picked up the screenshot and two untracked studies, `research/claude-codex-composer.md` and `research/frank-ui-study.md`. Decide whether research belongs in the user ZIP or a separate download. Use an explicit package list and fail CI on missing or unexpected entries. Check licenses, assets, local links and absence of private data. **Pass:** extracted contents match the reviewed manifest; no dependency on untracked files.
- [ ] **3. Make installation unambiguous — CLI owner.** [install.ps1](../install.ps1) installs `frank.ps1` without changing PATH. A pre-existing `frank.exe` can still win when a user types `frank`. The installer copies README but not its linked guide. Ship usable installed documentation or point to versioned online docs. Explain portable vs installed vs source builds, how to check `Get-Command frank -All`, restart open sessions, upgrade, roll back and uninstall without deleting recovery data. **Pass:** a new user can identify and run the intended binary from another directory, including when a previous binary exists.
- [ ] **4. Set release policy — release owner.** Decide on a supported version, CLI/data compatibility promises and maintenance window. Check existing remote tags and drafts first. Keep `CMakeLists.txt`, `vcpkg.json`, `--version`, ZIP name and `vX.Y.Z` aligned. Add a changelog, known limitations, support contact and private security-reporting route. **Pass:** version and support policy approved; the release notes describe user-visible changes and breaking behavior.
- [ ] **5. Resolve distribution trust and rights — release owner.** The ZIP is currently unsigned. Prefer Authenticode signing with timestamping for the EXE and distributed PowerShell scripts. If unsigned, explicitly approve that decision, document expected Windows warnings and checksum verification, and test the download experience. Do not instruct users to disable Windows protections. Review [NOTICE.md](../NOTICE.md), dependency licenses and the character-based mascot, including terminal art; obtain clearance or use original branding before public distribution. **Pass:** documented distribution decision, rights review and final artifact verification procedure. If signing is added, verify the signing identity and test the signed bytes that ship.

## Phase 2 — candidate validation

Run against the **same candidate** in disposable projects and isolated `FRANK_HOME` directories. Never publish account data, transcripts or raw private project contents as test evidence. Record failures with a reproduction, severity and owner. Any fix creates a new candidate and invalidates affected results.

| Gate / owner | Required evidence to pass |
| --- | --- |
| **Clean build and CI — build owner** | Green Windows workflow on the candidate SHA: all offline tests, prompt checksum and exact-request tests, history/ZIP scans, pinned upstream comparisons and speed checks. Investigate PR performance warnings, which are not automatic blockers in the workflow. Preserve reports. Verify the EXE under test is the one in the ZIP and verify the final ZIP sidecar. |
| **Install and update — QA** | On a fresh Windows 11 standard-user VM, test PowerShell 5.1 and 7 in Windows Terminal without developer tools. Check missing Git guidance, then install Git for Windows. Test portable and per-user launch, spaces and Unicode in paths, existing PATH conflicts, actual downloaded ZIP, `doctor`, `--help`, `--version`, upgrade from a previous build and rollback. Confirm which EXE runs after each step. |
| **First task and sessions — QA** | With authorized test accounts and a small approved spend, exercise ChatGPT and API-key login independently, cancellation, sign-out, failed sign-in, provider interruption and retry. Confirm a fresh project cannot execute before trust, then run one harmless task, resume it, interrupt a command and verify cleanup. Check legacy `fhwin`/`FreeHandCpp` discovery using synthetic data, not a real user profile. |
| **Terminal and integrations — CLI owner** | Test narrow/wide and resized terminals, native scrollback, keyboard-only use, mouse on/off, multiline paste, steering, queueing and Ctrl+C. Confirm no `/ui` option or stale layout activation. Check piped input, one-shot output, JSON, exit codes and supported ACP/MCP paths. Run opt-in integrations only with local test fixtures. |
| **Recovery and privacy — core owner** | Automate below/at/above 16 MiB per file, 256 MiB total, 50,000 files and 50,000 exclusions. Include many small files, locked files, changing ignores, nested same-name directories, older checkpoints, cancellation and failed restores. Verify no tool runs on failed before-capture, omissions never become deletions, unrelated edits survive and an older build can safely read data after rollback or refuses clearly. Verify credentials and private fixture contents do not enter shipped logs or recovery objects. |
| **Documentation — maintainer** | Have a tester follow only the packaged instructions from download to first task, recovery and uninstall. Update preview wording for stable features and the workflow name to **Frank CLI**. Explain unsandboxed command execution, provider data and cost, plaintext local history, retention/cleanup, and snapshot limits. Explain that only a subset of root `.gitignore` rules is recognized, even for tracked files, and `.frankignore` is needed for reliable private exclusions. |

## Phase 3 — ship or hold

1. **Pilot privately.** Have at least two people outside the development checkout try the candidate on separate machines. Require a first task, session resume and a successful recovery from each. Record the version, OS, terminal and any failures. Suggested soak: 48 hours after the last blocking fix.
2. **Make the decision.** Hold for any unresolved data loss, unintended host execution, private-data exposure, broken install/login/core recovery, missing required CI evidence, unexplained package mismatch or unresolved distribution rights. Document lesser issues with workarounds and owners. Do not waive the base-prompt or recovery checks.
3. **Stage, don't auto-publish.** On the reviewed `main` commit, run **Frank CLI → Run workflow → draft**. The workflow derives the tag from the ZIP and creates an unpublished draft. Versions ending in `-rc.N` are also marked as prereleases. For pilots use CI artifacts. Check the draft target and download its ZIP and `.sha256`; compare with the approved candidate. If the draft job rebuilt different bytes, validate those final bytes before approval. Add curated notes, verification, install, upgrade and rollback instructions.
4. **Publish manually after sign-off.** Test the public download and checksum from a clean machine. Monitor install, authentication and recovery reports for 72 hours. Keep the prior verified build and checksums available. If a serious regression appears, stop recommending the affected version, post an advisory, provide tested rollback steps and issue a new patch version. Never replace a published tag in place. Binary rollback does not revert user files or sessions.

### Sign-off record

| Field | Fill before publication |
| --- | --- |
| Release owner / independent tester | Pending |
| Version / commit / CI run | Pending |
| Approved manifest / ZIP SHA-256 / signature status | Pending |
| VM matrix / pilot results / recovery evidence | Pending |
| Known issues / support route / prior verified build | Pending |
| Decision, approver, date | **HOLD** |

**After stable, not blockers:** package-manager distribution, more platforms, broader Git pattern support and new interfaces. Keep the first release focused on reliable installation, execution and recovery.
