# fhwin

[![Windows CLI](https://github.com/0x4206969/freehand-windows/actions/workflows/windows.yml/badge.svg?branch=main)](https://github.com/0x4206969/freehand-windows/actions/workflows/windows.yml)

A native C++20 port of [Microsoft FreeHand](https://github.com/microsoft/FreeHand) for Windows 11 x64. This is an independent preview, not an official Microsoft release.

Work with a coding agent in your terminal or send a single task from PowerShell. The agent runs commands through Git Bash. You can edit the transcript, resume a session, and track token usage. The executable runs without Python, Node.js, or WSL.

While the agent works, **Enter** steers its next step and **Ctrl+Enter** queues a new task. See the guide for [interactive controls](docs/guide.md#interactive-controls), [context budgets](docs/guide.md#context-budgets), [editor integration (ACP)](docs/guide.md#editor-integration-acp) and [MCP tools](docs/guide.md#mcp-tools).

## Build and run

Install [Git for Windows](https://gitforwindows.org/), Visual Studio 2022 Build Tools with **Desktop development with C++** and a Windows SDK, CMake 3.25+, Ninja, and vcpkg. The test suite also requires Node.js 22+.

From the repository root in PowerShell:

```powershell
.\build.ps1
$fh = (Resolve-Path .\out\windows\fhwin.exe).Path
& $fh doctor
```

The build runs the offline tests. Use `-SkipTests` to build without Node.js or `-Package` to create a ZIP.

## Quick start

> [!IMPORTANT]
> Commands run as your Windows user, **without a sandbox**. They can change files and access the network. Your provider receives the conversation and tool output. Usage charges may apply.

In the same PowerShell window, switch to a project you trust and run `& $fh`. Type `/login` to sign in with an eligible ChatGPT account or an OpenAI API key. Use `/trust` to approve the project, `/help` to list commands, and `/quit` to exit.

After approving the project, you can also run tasks from PowerShell:

```powershell
& $fh -p 'Run the unit tests and summarize any failures.'
& $fh -c -p 'Fix the first failure and rerun that test.'
```

## Documentation

- [User guide](docs/guide.md) — installation, configuration, commands, and recovery
- [Compatibility with Microsoft FreeHand](research/fidelity.md) — shared behavior and known differences
- [Benchmarks](tests/compare-runtime.md) — paired offline tests against the upstream runtime
- [Research toolkit](research/README.md) — paper profile and evaluation methods
