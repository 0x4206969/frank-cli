# Frank CLI changelog

## 1.0.0-rc.1 — Windows x64 release candidate

For testing, not a stable release. Requires Git for Windows. The candidate is unsigned. Use an isolated project and a separate `FRANK_HOME` for evaluation. Commands run as your Windows user without sandboxing and provider calls can incur charges.

### Changes since 0.6.1

- Keep native terminal scrollback and selection. Use `/mouse on` for optional clickable controls, `/mouse off` to disable capture and `/browse` to inspect work. The experimental `/ui app` layout from local development builds is no longer available.
- Skip top-level folders explicitly listed as `name/` or `/name/` in the root `.gitignore`. This is not a full Git matcher and does **not** check the Git index. Tracked files under excluded directories are not covered by snapshots. Check `/snapshot` and `/snapshot files ID` before relying on recovery. Use `.frankignore` for private data.
- Recognize UTF-8 BOMs in ignore files, keep excluded files out of undo and restore, and report the limit and largest contributor seen when a checkpoint is too large. Limits remain 16 MiB per file, 256 MiB total, 50,000 files and 50,000 excluded entries.
- Include the guide with the per-user installation. Warn when another `frank` command would still run. The installer does not change PATH.

### Evaluation and rollback

Follow the [installation instructions](docs/guide.md#optional-per-user-zip-installation). Check `--version` using the intended launcher. Keep your previous verified build and a separate backup of important files. Installer rollback changes the selected executable only, not project files, credentials, sessions or recovery data. Cross-version data compatibility is still under evaluation.
