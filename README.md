<h1 align="center">Frank CLI</h1>

<p align="center">A native Windows coding agent for PowerShell.</p>

<p align="center">
  <a href="#quick-start">Quick start</a> ·
  <a href="docs/guide.md">User guide</a> ·
  <a href="CHANGELOG.md">Changelog</a> ·
  <a href="LICENSE">MIT license</a>
</p>

![Frank CLI welcome screen with the pixel portrait, sign-in hint, and an empty prompt above the model, project, and Git branch](assets/frank-terminal.png)

Ask Frank to trace a bug, edit files, or run tests. You can inspect command output as it runs, steer the next step, and resume a session later with its editable history intact.

Frank runs commands through Git Bash. The native C++20 executable runs without Python, Node.js, or WSL.

## Quick start

**Windows 11 x64 · 1.0.0-rc.1** — This unsigned release candidate is for testing. Use a disposable project and a separate `FRANK_HOME`.

### 1. Get the executable

Install [Git for Windows](https://gitforwindows.org/). If you already have the ZIP, [verify and extract it](docs/guide.md#optional-per-user-zip-installation), then set `$frank` to the full path of `frank.exe` in PowerShell.

To **build from source**, install the tools listed below, then run these commands from the repository root in PowerShell:

```powershell
.\build.ps1
$frank = (Resolve-Path .\out\windows\frank.exe).Path
```

<details>
<summary>Build requirements and options</summary>

- Visual Studio 2022 Build Tools with **Desktop development with C++** and a Windows SDK
- CMake 3.25+, Ninja, and vcpkg
- Node.js 22+ for the offline tests, which run by default

Use `-SkipTests` to build without Node.js or `-Package` to create a ZIP.

[Build instructions](docs/guide.md#build-from-source) · [Windows CI](https://github.com/0x4206969/frank-cli/actions/workflows/windows.yml)

</details>

### 2. Open a project

> [!IMPORTANT]
> Commands run as your Windows user **without a sandbox**. They can change files and access the network. Your provider receives the conversation and tool output. Usage charges may apply.

In the same PowerShell window, switch to your test project. `doctor` checks your setup offline.

```powershell
$env:FRANK_HOME = "$env:LOCALAPPDATA\FrankCLI-Preview"
Set-Location 'D:\Projects\My Test App'  # Replace with your project path
& $frank doctor
& $frank
```

### 3. Start a task

At the `›` prompt, type `/login` to sign in with an eligible ChatGPT account or an OpenAI API key. Use `/trust` to approve the current project, then try:

```text
How do I run the tests in this project? Show me the command without running it.
```

Type `/help` to explore commands or `/quit` to return to PowerShell.

## Working with Frank

| Action | Shortcut or command |
| :--- | :--- |
| Steer the next step while Frank works | `Enter` |
| Queue a separate task | `Ctrl+Q` or `Ctrl+Enter` |
| Search prompts in this session | `Ctrl+R` |
| Peek at command output | `Ctrl+O` |
| Review file changes | `/diff` |
| Start fresh without deleting history | `/new` |

You can also run a task directly from PowerShell. Use `-c` to continue the latest session in the current project.

```powershell
& $frank -p 'Run the unit tests and summarize any failures.'
& $frank -c -p 'Fix the first failure and rerun that test.'
```

From a source checkout, `.\start.ps1 -Project 'D:\Projects\My Test App'` opens a project and remembers its conversation between launches.

## Documentation

- **Using Frank** — [Interactive controls](docs/guide.md#interactive-controls) · [Configuration](docs/guide.md#configuration) · [Context budgets](docs/guide.md#context-budgets) · [Sessions and recovery](docs/guide.md#sessions-and-recovery)
- **Integrations** — [Editor integration (ACP)](docs/guide.md#editor-integration-acp) · [MCP tools](docs/guide.md#mcp-tools)
- **Research** — [FreeHand compatibility](research/fidelity.md) · [Benchmarks](tests/compare-runtime.md) · [Evaluation toolkit](research/README.md)

Upgrading from `fhwin`? Frank reuses the existing Windows data directory when no new one exists and no override is set. See [configuration](docs/guide.md#configuration).

---

Frank is an independent port of [Microsoft FreeHand](https://github.com/microsoft/FreeHand), not a Microsoft product. [Research paper](https://arxiv.org/abs/2612.02442) · [Credits and mascot attribution](NOTICE.md)
