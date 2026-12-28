# VibeZoo Installation Guide

VibeZoo is a Windows-native C++20 binary (`vibezoo.exe`) plus a VS Code companion extension that gives Zoo Code AST-precise refactoring, diff security audits, an AI-shared whiteboard, and `.git` deletion protection.

See the [project README](../README.md) for the tool overview and quick start examples.

## Requirements

| Item | Notes |
|---|---|
| OS | Windows 10 or 11, x64 |
| Editor | VS Code 1.90 or newer |
| Assistant | Zoo Code extension installed in VS Code |
| git | Recommended on `PATH`; used by `vz_audit(action="diff")` and `vz_code_graph(git_diff=true)` |
| tesseract | Optional, on `PATH`; OCR for `vz_inspect_file` (skipped when missing) |
| pdftotext | Optional, on `PATH` (Poppler); PDF text extraction (skipped when missing) |
| EXA_API_KEY | Optional; Exa web search key for `vz_web` (falls back to DuckDuckGo when unset) |

macOS and Linux are not supported in v0.17: the extension declares `"os": ["win32"]`, and the binary is built for Windows x64.

## Option A: Install from the VS Code Marketplace

1. Open VS Code and switch to the Extensions view (`Ctrl+Shift+X`).
2. Search for **VibeZoo** and install it. The `win32-x64` package already contains `bin/vibezoo.exe`.
3. Restart VS Code.

The extension registers the MCP server and the six custom modes with Zoo Code on first activation (see [First run](#first-run)).

## Option B: Manual install

1. Get `vibezoo.exe`: download it from the GitHub releases page, or copy `native/build/vibezoo.exe` from a local build.
2. Put `vibezoo.exe` anywhere and run:

   ```powershell
   .\vibezoo.exe install --tools zoo-code
   ```

   The command:
   - copies the binary to `%USERPROFILE%\.vibezoo\bin\vibezoo.exe` and probes it with `--version --json`;
   - merges the `vibezoo` MCP server into Zoo Code's global `mcp_settings.json` (command: the installed binary, args: `serve-stdio`, the 6 tools in `alwaysAllow`, timeout 120 s);
   - merges the six VibeZoo custom modes into Zoo Code's `custom_modes.yaml` (existing modes with other slugs are kept);
   - removes stale `vibezoo` entries from project `.roo/mcp.json` files.

   Useful flags: `--no-modes` (skip `custom_modes.yaml`), `--dry-run` (report only), `--force` (replace an identical binary), `--json` (machine-readable report).

3. Restart VS Code.
4. Install the extension from the Marketplace, or install a local VSIX:

   ```powershell
   code --install-extension vibezoo-0.17.0-win32-x64.vsix
   ```

   The VSIX is built with:

   ```powershell
   cd extension
   npm install
   npm run package:win32-x64
   ```

## First run

When the extension activates it waits about 1.5 seconds, then runs `vibezoo.exe install --tools zoo-code --json` to keep the binary, MCP entry, and custom modes in sync.

- If the install succeeds, the **"VibeZoo ready"** notification appears once. Use `VibeZoo: Help` in the Command Palette for the shortcut and tool reference.
- If no binary can be found or the install fails, an error notification appears with an **Install Native Binary** button that runs `VibeZoo: Install Native Binary`. You can also set `vibezoo.binary.path` to a custom location.

On first activation in a workspace, VibeZoo creates three starter files when they are missing:

| File | Purpose |
|---|---|
| `.yoloignore` | Patterns the AI must not touch (`.env`, keys, lock files, build output) |
| `.zoo/config.json` | VibeZoo workspace config, schema v2 (stdio transport, 6 tools) |
| `.vscode/settings.json` | Watcher excludes and local history settings |

## Verify the install

```powershell
.\vibezoo.exe --version --json      # {"name":"vibezoo","version":"0.17.0",...,"toolCount":6}
.\vibezoo.exe list-tools --json     # the 6 vz_* tools and their actions
.\vibezoo.exe doctor --json         # binary, install, MCP settings, modes, workspace config, optional tools, network
```

Inside VS Code:

- `VibeZoo: Self Check` runs the extension self-check and opens the report.
- `VibeZoo: Verify Foundation` shows `vibezoo doctor` output, the 6 tools reported by the binary, the `.zoo/` directory, and current settings.
- The sidebar shows Active Subagents, YOLO History, and Session Resume views.

## Where files live

| Path | Contents |
|---|---|
| `%USERPROFILE%\.vibezoo\bin\vibezoo.exe` | Installed binary (`%VIBEZOO_HOME%\bin` if `VIBEZOO_HOME` is set) |
| `%APPDATA%\Code\User\globalStorage\zoocodeorganization.zoo-code\settings\mcp_settings.json` | Zoo Code global MCP settings (`vibezoo` entry) |
| `%APPDATA%\Code\User\globalStorage\zoocodeorganization.zoo-code\settings\custom_modes.yaml` | Zoo Code custom modes (6 VibeZoo modes) |
| `%USERPROFILE%\.zoo-code\yocto\` | Yocto snapshots for Instant Rewind |
| `%USERPROFILE%\.vibezoo-errors\registry.json` | Error Dashboard registry |

## Uninstall

1. Remove the Zoo Code integration and the installed binary:

   ```powershell
   .\vibezoo.exe uninstall --tools zoo-code
   ```

   This removes the `vibezoo` entry from Zoo Code's `mcp_settings.json` and the six VibeZoo custom modes from `custom_modes.yaml` (backups are kept next to each file). The `vibezoo.exe` copy in `%USERPROFILE%\.vibezoo\bin` is left in place; delete that folder if you no longer need it.
2. Uninstall the **VibeZoo** extension from the Extensions view in VS Code.
3. Optional cleanup: delete `%USERPROFILE%\.zoo-code\yocto` and `%USERPROFILE%\.vibezoo-errors`, and remove `.yoloignore` and `.zoo` from your projects.

## Troubleshooting

### The extension cannot find the native binary

Run `VibeZoo: Install Native Binary` from the Command Palette, or set `vibezoo.binary.path` to the full path of `vibezoo.exe`.

Search order for the binary:

1. `vibezoo.binary.path` setting
2. development build (`native/build/vibezoo.exe`, only when the extension runs in development mode)
3. `%USERPROFILE%\.vibezoo\bin\vibezoo.exe`
4. `bin/vibezoo.exe` bundled in the extension
5. `PATH`

### Diagnostics with doctor

```powershell
.\vibezoo.exe doctor --json
```

Each check has an `id`, `status`, `message`, `detail`, and `remediation`. Fix anything marked `fail` first.

### Proxy for vz_web

If your network requires an HTTP proxy, set it before starting VS Code:

```powershell
setx VIBEZOO_WEB_PROXY "http://proxy.example.com:8080"
```

`VIBEZOO_WEB_PROXY` accepts `http://host:port` and `http://user:pass@host:port`. Without it, `vz_web` connects directly, and the error message tells you when a proxy looks required.

### OCR and PDF extraction

`vz_inspect_file` calls `tesseract` for OCR and `pdftotext` (Poppler) for PDF text when both are on `PATH`. They are optional; when missing, those steps are skipped and the rest of the analysis still runs.

### Semble

Semble is not required. VibeZoo v0.17 is self-contained: one binary, six MCP tools, no external indexer or search service.

### Stale project MCP entries

A `vibezoo` entry in a project `.roo/mcp.json` shadows the global config. `vibezoo.exe install --tools zoo-code` and the extension both remove it; if you edit that file by hand, delete the `vibezoo` server object.

### OneDrive or synced folders

If `install` reports a locked file, pause sync for the folder or copy `vibezoo.exe` to a local path and run `install` from there. Retry once the lock clears.
