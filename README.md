<img src="assets/frank.svg" align="right" width="162" alt="Frank Reynolds wearing round sunglasses and a gold chain">

# Frank

[![Frank CLI](https://github.com/0x4206969/frank-cli/actions/workflows/windows.yml/badge.svg?branch=main)](https://github.com/0x4206969/frank-cli/actions/workflows/windows.yml)

**A native Windows coding agent for PowerShell.** Frank runs commands through Git Bash, keeps an editable session history, and lets you pick up where you left off.

Frank is an independent C++20 port built on **[Microsoft’s FreeHand research](https://arxiv.org/abs/2612.02442)** and [reference implementation](https://github.com/microsoft/FreeHand). It is not a Microsoft product. See [research credits](NOTICE.md) and the [MIT license](LICENSE).

The executable runs without Python, Node.js, or WSL.

While the agent works, **Enter** steers its next step and **Ctrl+Q** (or **Ctrl+Enter**) queues a new task. Use **Ctrl+R** to search previous prompts and **Ctrl+O** to peek at command output. See the guide for [interactive controls](docs/guide.md#interactive-controls), [context budgets](docs/guide.md#context-budgets), [editor integration (ACP)](docs/guide.md#editor-integration-acp) and [MCP tools](docs/guide.md#mcp-tools).

## Testing the Windows release candidate

This branch targets **1.0.0-rc.1**, not a stable release. See the [changelog](CHANGELOG.md) for snapshot coverage changes and the [guide](docs/guide.md#optional-per-user-zip-installation) for installation and rollback. Use a disposable project and a separate `FRANK_HOME`. The Windows build is unsigned.

## Build and run

Install [Git for Windows](https://gitforwindows.org/), Visual Studio 2022 Build Tools with **Desktop development with C++** and a Windows SDK, CMake 3.25+, Ninja, and vcpkg. The test suite also requires Node.js 22+.

From the repository root in PowerShell:

```powershell
.\build.ps1
$frank = (Resolve-Path .\out\windows\frank.exe).Path
& $frank doctor
```

The build runs the offline tests. Use `-SkipTests` to build without Node.js or `-Package` to create a ZIP.

## Quick start

> [!IMPORTANT]
> Commands run as your Windows user, **without a sandbox**. They can change files and access the network. Your provider receives the conversation and tool output. Usage charges may apply.

In the same PowerShell window, switch to a project you trust and run `& $frank`. Type `/login` to sign in with an eligible ChatGPT account or an OpenAI API key. Use `/trust` to approve the project, `/help` to list commands, and `/quit` to exit.

From the source checkout, `./start.ps1 -Project 'D:\Projects\My App'` opens another project and remembers its conversation.

After approving the project, you can also run tasks from PowerShell:

```powershell
& $frank -p 'Run the unit tests and summarize any failures.'
& $frank -c -p 'Fix the first failure and rerun that test.'
```

## Documentation

- [User guide](docs/guide.md) — installation, configuration, commands, and recovery
- [Compatibility with Microsoft FreeHand](research/fidelity.md) — shared behavior and known differences
- [Benchmarks](tests/compare-runtime.md) — paired offline tests against the upstream runtime
- [Research toolkit](research/README.md) — paper profile and evaluation methods

## Name and attribution

The project is **Frank**, the command is `frank`, and the repository is `frank-cli`. The mascot is an original illustration of Frank Reynolds from *It’s Always Sunny in Philadelphia*. This independent project is not affiliated with the show, its cast, or its rights holders.

Upgrading from `fhwin`? Frank reuses the existing Windows data directory when no new one exists. No session or credential migration is required. See the [configuration guide](docs/guide.md#configuration).
