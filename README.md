# VibeZoo

**VibeZoo — the capability layer for Zoo Code: AST-precise refactoring, diff security audits, an AI-shared whiteboard, and .git deletion protection. One native binary, 6 MCP tools, zero daemons.**

VibeZoo는 Zoo Code를 위한 기능 확장 레이어입니다. AST 정밀 리팩토링, diff 보안 감사, AI와 함께 그리는 화이트보드, `.git` 삭제 보호를 네이티브 바이너리 하나(`vibezoo.exe`)와 MCP 도구 6개로 제공하며, 백그라운드 데몬이나 포트를 열지 않습니다.

## What it is

VibeZoo is a single Windows-native C++20 binary (`vibezoo.exe`) plus a VS Code companion extension.

- The binary is an MCP server over **stdio**. Zoo Code launches it on demand, and every tool call runs in-process. No HTTP server, no port, no background process.
- The extension wires the binary into Zoo Code on first run, and adds Guard.git, Yocto snapshots, the Error Dashboard, and the Whiteboard panel to VS Code.
- Zoo Code itself is not modified.

## What Zoo Code gets

### 6 MCP tools

| Tool | Actions | Use it when |
|---|---|---|
| `vz_code_graph` | `outline`, `references`, `call_graph`, `dependencies`, `impact` | Before touching a symbol: find where it is defined, who calls it, and the full blast radius of a refactor |
| `vz_refactor` | `patch`, `rename_symbol` | Apply SEARCH/REPLACE edits across files in one transaction, or rename a symbol with AST precision. `dry_run` defaults to true; every write is backed up and rolled back on failure |
| `vz_audit` | `file`, `diff` | Before a commit: scan changed lines (or a whole file) for secrets by entropy and flag high-complexity functions |
| `vz_whiteboard` | `draw`, `read`, `capture` | Ask the AI to sketch an architecture or flow, read the canvas back, or capture the screen into the whiteboard |
| `vz_inspect_file` | `list_uploads`, `analyze` | Inspect an image, PDF, DOCX, or text file: image SSA statistics, OCR, document text, encoding detection |
| `vz_web` | `search`, `fetch` | Look up documentation or fetch a page as stripped Markdown. SSRF-hardened, localhost blocked |

### VS Code companion features

- **Guard.git**: watches the `.git` directory and blocks deletion or tampering while the AI works. Integrity checks run on a schedule; see the `vibezoo.guard.*` settings.
- **Yocto snapshot rewind**: saves a snapshot of changed files under `~/.zoo-code/yocto` on save. `VibeZoo: Instant Rewind` (`Ctrl+Shift+Z`) restores them.
- **6 custom modes**: Orchestrator + Crow, Project Research, Architect, Code, Debug, and Ask. `vibezoo install --tools zoo-code` merges them into Zoo Code's `custom_modes.yaml` with VibeZoo tool priority enabled.
- **Error Dashboard**: collects MCP tool failures into `~/.vibezoo-errors/registry.json` and shows them in a webview panel (`VibeZoo: Open Error Dashboard`).
- **Whiteboard and UI Preview panels**: the canvas that `vz_whiteboard` draws on, plus a live UI preview panel.
- **Sidebar views**: Active Subagents, YOLO History, and Session Resume.

## Requirements

| Item | Notes |
|---|---|
| OS | Windows 10 or 11, x64 |
| Editor | VS Code 1.90 or newer with the Zoo Code extension |
| git | Recommended on `PATH`. `vz_audit(action="diff")` and `vz_code_graph(git_diff=true)` use it |
| tesseract | Optional, on `PATH`. OCR for `vz_inspect_file`; skipped when missing |
| pdftotext | Optional, on `PATH` (Poppler). PDF text extraction; skipped when missing |
| EXA_API_KEY | Optional. Exa web search key for `vz_web`; without it `vz_web` falls back to DuckDuckGo |

macOS and Linux are not supported in v0.17. The extension declares `"os": ["win32"]` so it will not install on other platforms.

## Install

### Option A: VS Code Marketplace

Install **VibeZoo** from the Extensions view (`Ctrl+Shift+X`). The `win32-x64` package bundles `bin/vibezoo.exe`, so nothing else needs to be downloaded. Restart VS Code when the install finishes.

### Option B: Manual

1. Download `vibezoo.exe` from the GitHub releases page, or copy `native/build/vibezoo.exe` from a local build.
2. Register the binary with Zoo Code:
   ```powershell
   .\vibezoo.exe install --tools zoo-code
   ```
   This copies the binary to `%USERPROFILE%\.vibezoo\bin\vibezoo.exe`, adds the `vibezoo` MCP server to Zoo Code's global `mcp_settings.json` (stdio, `serve-stdio`, the 6 tools in `alwaysAllow`), merges the 6 custom modes into `custom_modes.yaml`, and removes stale VibeZoo entries from project `.roo/mcp.json` files.
3. Restart VS Code.
4. Install the extension from the Marketplace, or from a local VSIX:
   ```powershell
   code --install-extension vibezoo-0.17.0-win32-x64.vsix
   ```

### First run

On activation the extension waits about 1.5 seconds, then runs `vibezoo.exe install --tools zoo-code --json` so the binary, MCP entry, and modes stay current. The "VibeZoo ready" notification appears only when that succeeds.

If no binary can be found, VibeZoo shows an error notification with an **Install Native Binary** button (same as `VibeZoo: Install Native Binary` in the Command Palette). You can also point at a specific binary with the `vibezoo.binary.path` setting.

`vibezoo install` also creates `%USERPROFILE%\.vibezoo\config.json` on first install — the default settings file for the 6 tools (web search engines, audit patterns, refactor tuning). It is never overwritten by later installs; edit it freely and validate with `vibezoo config validate`. See [User configuration](#user-configuration) below.

On first activation in a workspace, three starter files are created if they do not already exist:

- `.yoloignore`
- `.zoo/config.json` (schema v2, stdio transport)
- `.vscode/settings.json`

## Quick start

Paste these prompts into a Zoo Code chat.

**1. Impact check before a refactor**

```text
Use vz_code_graph with action="impact" for the symbol getUserConfig in src/config.ts.
List every caller and every file that would break if I rename or move it.
```

**2. Security audit before a commit**

```text
Run vz_audit with action="diff" and base_ref="HEAD".
Show me any secret findings and functions over the complexity threshold in my uncommitted changes.
```

**3. Draw on the whiteboard**

```text
Use vz_whiteboard with action="draw" to draw a three-box flow: Browser -> API -> Database.
Label each arrow with its protocol, then read the canvas back and describe what you see.
```

## User configuration

Everything the tools do can be tuned in `%USERPROFILE%\.vibezoo\config.json` (created by `vibezoo install` on first install, with the built-in defaults). The binary only reads this file — delete it to reset everything to defaults.

- `web` — search engines: add your own (`html_scrape` or `json_api` type), override the built-in exa/ddg by reusing their names, and set `search_order` for fallback chains. Placeholders: `{query}`, `{max_results}`, `{env:NAME}` for credentials. Every engine URL still passes the SSRF deny-list.
- `audit` — extra `secret_patterns` (your own key formats), `entropy_threshold`, complexity thresholds.
- `code_graph` — additional `exclude` globs and `max_file_bytes` for parsing.
- `inspect` — default OCR language and explicit `tesseract_path` / `pdftotext_path`.
- `refactor` — `fuzzy_threshold` and `backup_keep_days` for old-backup cleanup.

Commands: `vibezoo config default` prints the defaults, `vibezoo config validate` checks your file, and `vibezoo doctor` surfaces config problems as warnings. A commented starting point lives at `native/adapters/config.example.json`.

## Uninstall

1. Remove the Zoo Code integration and the installed binary:
   ```powershell
   .\vibezoo.exe uninstall --tools zoo-code
   ```
   This removes the `vibezoo` entry from Zoo Code's `mcp_settings.json` and the six VibeZoo custom modes from `custom_modes.yaml` (backups are kept next to each file). The `vibezoo.exe` copy in `%USERPROFILE%\.vibezoo\bin` is left in place; delete that folder if you no longer need it.
2. Uninstall the **VibeZoo** extension from the Extensions view in VS Code.
3. Optional cleanup: delete `%USERPROFILE%\.zoo-code\yocto` (snapshots) and `%USERPROFILE%\.vibezoo-errors` (error registry), and remove the `.yoloignore` and `.zoo` starter files from your projects.

## Troubleshooting

**The extension says the native binary is missing.**
Run `VibeZoo: Install Native Binary` from the Command Palette, or set `vibezoo.binary.path` to the full path of `vibezoo.exe`. The binary is searched in this order: the setting, the development build folder, `%USERPROFILE%\.vibezoo\bin`, `bin/vibezoo.exe` inside the extension, then `PATH`.

**Full diagnostic report**

```powershell
vibezoo.exe doctor --json
```

The report covers the binary, install location, MCP settings, custom modes, workspace `.zoo/config.json`, optional tools, and network. `VibeZoo: Self Check` in VS Code shows the same picture from inside the editor.

**`vz_web` fails behind a corporate proxy**
Set the proxy before starting VS Code:

```powershell
setx VIBEZOO_WEB_PROXY "http://proxy.example.com:8080"
```

The variable accepts `http://host:port` and `http://user:pass@host:port`. Without it, `vz_web` connects directly, and the error message tells you when a proxy looks required.

**OCR or PDF text extraction returns nothing**
Install `tesseract` and/or `pdftotext` (Poppler) and put them on `PATH`. Both are optional; everything else in `vz_inspect_file` works without them.

**Do I need Semble?**
No. VibeZoo v0.17 is self-contained: one binary, six MCP tools, no external indexer or search service.

**A stale `vibezoo` entry in a project `.roo/mcp.json` shadows the global config**
Both `vibezoo.exe install --tools zoo-code` and the extension remove VibeZoo entries from project `.roo/mcp.json`. If you manage that file by hand, delete the `vibezoo` server object.

## For contributors

```powershell
cd extension
npm install
npm run compile
npm test
npm run package:win32-x64   # copies native/build/vibezoo.exe into bin/ and builds a win32-x64 VSIX
```

The native project lives in `native/` (CMake, C++20). Vendored third-party licenses are listed in [native/third_party/README.md](native/third_party/README.md).

## License

MIT. See [LICENSE](LICENSE). Third-party attributions are in [native/third_party/README.md](native/third_party/README.md).
