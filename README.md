# VibeZoo

**VibeZoo — the capability layer for Zoo Code: AST-precise refactoring, diff security audits, an AI-shared whiteboard that vision models can actually read, and multimodal file inspection. One native binary, 6 MCP tools, zero daemons.**

## What it is

VibeZoo is a single native C++20 binary (`vibezoo.exe` on Windows, `vibezoo` on Linux and macOS) plus a VS Code companion extension.

- The binary is an MCP server over **stdio**. Zoo Code launches it on demand, and every tool call runs in-process. No HTTP server, no port, no background process.
- The extension renders the whiteboard canvas, shows tool status in the sidebar, and keeps the binary, MCP entry, and custom modes current on first run.
- Zoo Code itself is not modified.

## What Zoo Code gets

### 6 MCP tools

| Tool | Actions | Use it when |
|---|---|---|
| `vz_code_graph` | `outline`, `references`, `call_graph`, `dependencies`, `impact` | Before touching a symbol: find where it is defined, who calls it, and the full blast radius of a refactor |
| `vz_refactor` | `patch`, `rename_symbol` | Apply SEARCH/REPLACE edits across files in one transaction, or rename a symbol with AST precision. `dry_run` defaults to true; every write is backed up and rolled back on failure |
| `vz_audit` | `file`, `diff` | Before a commit: scan changed lines (or a whole file) for secrets by entropy and flag high-complexity functions |
| `vz_whiteboard` | `draw`, `read`, `capture` | Sketch architecture or flows with the AI, read the canvas back as an image, or capture the screen into the whiteboard |
| `vz_inspect_file` | `list_uploads`, `analyze` | Inspect an image, PDF, DOCX, or text file: image statistics, OCR, document text, encoding detection |
| `vz_web` | `search`, `fetch` | Look up documentation or fetch a page as stripped Markdown. SSRF-hardened, localhost blocked |

### VS Code companion features

- **Bundled skill resource**: the `search-tool-discipline` skill ships inside the native binary and is exposed as the read-only MCP resource `skill://search-tool-discipline/SKILL.md`. The server `instructions` field tells the model to read it before using any `vz_*` tool, so every install gets the Exa result budget (`max_results: 10`), the untrusted-content guard, and the search discipline rules automatically.
- **Whiteboard panel**: pen, shapes, text, and image paste on a Fabric.js canvas. The canvas is rasterized to a lossless PNG and `vz_whiteboard(action="read")` saves it to `~/.vibezoo/workspaces/<key>/whiteboard/latest.png` and returns the path, so vision models open the image directly and read your handwriting.
- **Tools & Status sidebar**: one view listing the native engine, the 6 `vz_*` tools, and their live state.
- **Yocto snapshot rewind**: saves a snapshot of changed files under `~/.zoo-code/yocto` on save. `VibeZoo: Instant Rewind` (`Ctrl+Shift+Z`) restores them.
- **Error Dashboard**: collects MCP tool failures into `~/.vibezoo/.vibezoo-errors/registry.json` and shows them in a webview panel (`VibeZoo: Open Error Dashboard`).
- **6 custom modes**: Orchestrator + Crow, Project Research, Architect, Code, Debug, and Ask. `vibezoo install --tools zoo-code` merges them into Zoo Code's `custom_modes.yaml` with VibeZoo tool priority enabled.

## Example: whiteboard sketch to finished asset

Draw on the VibeZoo whiteboard with your mouse or pen. `vz_whiteboard(action="read")` hands the canvas to the model as a real image file, and Zoo Code can turn the sketch into polished assets. Below, a hand-drawn horse and house became a cute illustration delivered as editable SVG + PNG with a reproducible render script:

![Hand-drawn whiteboard sketch turned into a finished illustration by Zoo Code](assets/example-whiteboard-to-asset.jpg)

The whiteboard itself has a single shared stroke color (preset palette + custom picker + recents) and a shape family — rectangle, ellipse, triangle, pentagon, hexagon, arrow, line — with drag-to-draw, freehand pen, and text, all read by the AI as one raster image:

![Whiteboard tools: shared stroke color palette and the shape family in action](assets/example-whiteboard-tools.jpg)

## Requirements

| Item | Notes |
|---|---|
| OS | Windows 10 or 11 (x64), Linux (x64), macOS (Apple Silicon; Intel via `package:darwin-x64`) |
| Editor | VS Code 1.90 or newer with the Zoo Code extension |
| git | Recommended on `PATH`. `vz_audit(action="diff")` and `vz_code_graph(git_diff=true)` use it |
| tesseract | Optional, on `PATH`. OCR for `vz_inspect_file`; skipped when missing |
| pdftotext | Optional, on `PATH` (Poppler). PDF text extraction; skipped when missing |
| EXA_API_KEY | Optional. Exa web search key for `vz_web`. Storage by OS: an environment variable; a Windows Credential Manager entry named `VibeZoo:EXA_API_KEY`; a macOS Keychain generic-password entry (service `VibeZoo`, account `EXA_API_KEY`); or `~/.vibezoo/credentials/EXA_API_KEY` on Linux (must be mode 0600). Without it, `vz_web` falls back to DuckDuckGo |

v0.17.0 supports Windows, Linux, and macOS. Windows is fully supported. Linux (x64) and macOS (Apple Silicon) are supported in v0.17.0; whiteboard screen capture is available on Windows only (Linux can use grim/scrot when present), and where capture is unavailable `vz_whiteboard(action="capture")` reports that screen capture is not supported. The extension declares `"os": ["win32", "linux", "darwin"]`, and each release ships one VSIX per platform: `vibezoo-win32-x64-0.17.0.vsix`, `vibezoo-linux-x64-0.17.0.vsix`, and `vibezoo-darwin-arm64-0.17.0.vsix` (a `darwin-x64` VSIX can be built from source with `npm run package:darwin-x64`).

After `vibezoo install` on Windows, `vibezoo` is available in new terminals: the installer adds `%USERPROFILE%\.vibezoo\bin` to your user `PATH` (restart your terminal to pick it up). On Linux and macOS the installer does not modify shell profiles; the MCP entry uses the absolute binary path, so nothing else is needed to run under Zoo Code. When the user profile path is unsafe for cmd.exe, the installer tries the current user's 8.3 short-path alias; if neither is usable it fails closed (no shared-machine fallback directories) and asks you to set `VIBEZOO_HOME` to a user-owned space-free directory.

## Install

There is no Marketplace listing. Install from the GitHub release in one of two ways.

### Option A: let Zoo Code install it (recommended)

Paste this into a Zoo Code chat (Windows example; on Linux/macOS replace `vibezoo.exe` with `vibezoo` and the VSIX name with the one for your platform):

```text
Install VibeZoo for me:
1. Download the latest vibezoo.exe from https://github.com/myk1yt/VibeZoo/releases/latest
2. Run it once with: vibezoo.exe install --tools zoo-code
3. Download the latest vibezoo-win32-x64-0.17.0.vsix from the same release
4. Run: code --install-extension vibezoo-win32-x64-0.17.0.vsix
5. When both succeed, tell me to reload the VS Code window.
```

### Option B: manual

1. Download the VSIX and native binary for your platform from the [latest release](https://github.com/myk1yt/VibeZoo/releases/latest): `vibezoo-win32-x64-0.17.0.vsix` + `vibezoo.exe` on Windows, `vibezoo-linux-x64-0.17.0.vsix` + `vibezoo-linux-x64` on Linux, `vibezoo-darwin-arm64-0.17.0.vsix` + `vibezoo-darwin-arm64` on macOS. On Linux/macOS, `chmod +x` the binary after downloading.
2. Install the extension:
   ```powershell
   code --install-extension vibezoo-<platform>-0.17.0.vsix
   ```
3. Restart VS Code. On activation the extension runs the native installer (`vibezoo install --tools zoo-code --json`), which copies the bundled binary to `%USERPROFILE%\.vibezoo\bin\vibezoo.exe` on Windows or `~/.vibezoo/bin/vibezoo` on Linux/macOS, registers the `vibezoo` MCP server in Zoo Code's global `mcp_settings.json` (stdio, `serve-stdio`; only the read-only `vz_code_graph` tool is auto-approved in `alwaysAllow`, you can add more tools yourself), and merges the 6 custom modes into `custom_modes.yaml`.

If you prefer to install without the extension, download the binary alone and run:

```powershell
.\vibezoo.exe install --tools zoo-code        # Windows
./vibezoo install --tools zoo-code            # Linux / macOS
```

`vibezoo install` registers `%USERPROFILE%\.vibezoo\bin` on your user `PATH` on Windows (no admin required); restart your terminal to use `vibezoo`. On Linux and macOS the binary is not added to `PATH`; the MCP entry carries its absolute path.

### First run

The "VibeZoo ready" notification appears only when the first-run install succeeds. If no binary can be found, VibeZoo shows an error notification with an **Install Native Binary** button (same as `VibeZoo: Install Native Binary` in the Command Palette). You can also point at a specific binary with the `vibezoo.binary.path` setting.

`vibezoo install` creates the user settings file `%USERPROFILE%\.vibezoo\config.json` on Windows (or `~/.vibezoo/config.json` on Linux/macOS) on first install — the user settings file for the 6 tools (web search engines, audit patterns, refactor tuning). It is never overwritten by later installs; edit it freely and validate with `vibezoo config validate`. See [User configuration](#user-configuration) below.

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
Run vz_audit with action="diff" (base_ref="" or omitted audits all uncommitted work: staged, unstaged, and untracked files; base_ref="HEAD" compares the working tree to HEAD; base_ref="HEAD~1" audits a commit range).
Show me any secret findings and functions over the complexity threshold in my uncommitted changes.
```

**3. Sketch on the whiteboard and iterate visually**

```text
Open the whiteboard (vz_whiteboard action="capture" source="dropzone" or the VibeZoo panel),
draw a three-box flow with action="draw": Browser -> API -> Database, then call action="read"
and open the Image file it returns. Tell me what the diagram says and what to fix.
```

**4. Read my handwriting**

```text
I drew on the VibeZoo whiteboard. Call vz_whiteboard with action="read",
open the Image file path in the response, and transcribe what I wrote.
```

## User configuration

Everything the tools do can be tuned in `%USERPROFILE%\.vibezoo\config.json` on Windows (`~/.vibezoo/config.json` on Linux/macOS), created by `vibezoo install` on first install with the built-in defaults. The binary only reads this file — delete it to reset everything to defaults.

- `web` — search engines: add your own (`html_scrape` or `json_api` type), override the built-in exa/ddg by reusing their names (a partial override such as `{"name":"ddg","url":"..."}` merges over the built-in engine), and set `search_order` for fallback chains. `web.accept_language` (default `en-US,en;q=0.9`) sets the `Accept-Language` header for page fetches. Engine `method` accepts `GET` or `POST`; `json_api` engines require `results_path`, `title_path`, and `link_path` (`snippet_path` is optional). Placeholders: `{query}`, `{max_results}`, `{env:NAME}` for credentials. Every engine URL still passes the SSRF deny-list.
- `audit` — `secret_patterns` (your own key formats), `entropy_threshold`, `oversized_function_lines`, `god_class_methods`, `complexity_warn` (10), `complexity_high` (15), `max_nesting_depth` (4), `complexity_spike_delta` (2), and `allow_linter` (default `false`: `vz_audit(run_linter=true)` is opt-in for security).
- `code_graph` — additional `exclude` globs and `max_file_bytes` for parsing.
- `inspect` — default OCR language and explicit `tesseract_path` / `pdftotext_path`.
- `refactor` — `fuzzy_threshold` and `backup_keep_days` for old-backup cleanup.

Commands: `vibezoo --help` shows every command, `vibezoo config default` prints the defaults, `vibezoo config validate` checks your file (unknown keys are rejected by name; a missing file validates as defaults), and `vibezoo doctor` surfaces config problems as warnings. Edits to `config.json` are picked up by a running `serve-stdio` session without a restart; a file that fails to parse keeps the last valid settings. A commented starting point lives at `native/adapters/config.example.json`.

Use `--lang <tag>` on any command (`vibezoo --help --lang ko`, `vibezoo doctor --lang ko`) to force a CLI locale, or set `VIBEZOO_LANG`. The CLI ships 20 locale catalogs with English fallback.

## Uninstall

1. Remove the Zoo Code integration and the installed binary:
   ```powershell
   .\vibezoo.exe uninstall --tools zoo-code
   ```
   `--tools` accepts `all`, `zoo-code`, `antigravity`, `claude-code`, `cursor`, and `cline`, mirroring `install`. This removes the `vibezoo` entry from Zoo Code's `mcp_settings.json`, the six VibeZoo custom modes from `custom_modes.yaml` (backups are kept next to each file), and `%USERPROFILE%\.vibezoo\bin` from your user `PATH`. The `vibezoo.exe` copy in `%USERPROFILE%\.vibezoo\bin` is left in place; delete that folder if you no longer need it.
2. Uninstall the **VibeZoo** extension from the Extensions view in VS Code.
3. Optional cleanup: delete `%USERPROFILE%\.zoo-code\yocto` (snapshots), `%USERPROFILE%\.vibezoo-errors` (error registry), and `%USERPROFILE%\.vibezoo`, and remove the `.yoloignore` and `.zoo` starter files from your projects.

## Troubleshooting

**The extension says the native binary is missing.**
Run `VibeZoo: Install Native Binary` from the Command Palette, or set `vibezoo.binary.path` to the full path of `vibezoo.exe`. The binary is searched in this order: the setting, the development build folder, `%USERPROFILE%\.vibezoo\bin`, `bin/vibezoo.exe` inside the extension, then `PATH`.

**Full diagnostic report**

```powershell
vibezoo.exe doctor --json
```

The report covers the binary, install location, MCP settings, custom modes, workspace `.zoo/config.json`, user `config.json`, active-workspace IPC files, and optional tools, plus the network probe. The `optional_tools` check reports availability of `git`, `tesseract`, `pdftotext`, and whether `EXA_API_KEY` is set (boolean only, never the value); missing optional tools are reported at info level and never degrade the health status. Use `--workspace <dir>` to inspect a specific workspace and `--zoo-settings <path>` to point at a specific Zoo Code `mcp_settings.json` (default: the first existing VS Code or VS Code Insiders globalStorage directory). `VibeZoo: Self Check` in VS Code shows the same picture from inside the editor.

**`vz_web` fails behind a corporate proxy**
Set the proxy before starting VS Code:

```powershell
setx VIBEZOO_WEB_PROXY "http://proxy.example.com:8080"
```

The variable accepts `http://host:port` and `http://user:pass@host:port`. Without it, `vz_web` connects directly, and the error message tells you when a proxy looks required.

**OCR or PDF text extraction returns nothing**
Install `tesseract` and/or `pdftotext` (Poppler) and put them on `PATH`. Both are optional; everything else in `vz_inspect_file` works without them.

**The model says the whiteboard is empty or unreadable**
The whiteboard state is scoped per workspace at `%USERPROFILE%\.vibezoo\workspaces\<key>\whiteboard.json` on Windows (`~/.vibezoo/workspaces/<key>/whiteboard.json` on Linux/macOS; legacy fallback: `~/.vibezoo-whiteboard.json`), written by the extension panel (raster) or by `vz_whiteboard` itself. Open the VibeZoo whiteboard panel in the same VS Code window, draw something, then call `vz_whiteboard(action="read")` again. The response's `Image file:` line points to a PNG that vision models can open directly. Only the window of the workspace that invoked the tool opens the panel.

**A stale `vibezoo` entry in a project `.roo/mcp.json` shadows the global config**
Both `vibezoo.exe install --tools zoo-code` and the extension remove VibeZoo entries from project `.roo/mcp.json`. If you manage that file by hand, delete the `vibezoo` server object.

## For contributors

```powershell
# Native binary (CMake, C++20)
tools\build_native.bat build   # Windows: build
tools\build_native.bat test    # ctest (build first; this only runs tests)

# Linux / macOS
tools/build_native.sh build    # Ninja + clang++/g++ autodetect
tools/build_native.sh test
tools/build_native.sh ci       # configure with -Werror (mirrors CI)

# Extension
cd extension
npm install
npm run compile
npm test
npm run package:win32-x64    # copies native/build/vibezoo.exe into bin/ and builds the VSIX
npm run package:linux-x64    # same for native/build/vibezoo
npm run package:darwin-arm64
```

CI builds all three platforms on every push (`.github/workflows/ci.yml`): Windows MSVC, Ubuntu (clang, glibc iconv), and macOS arm64 (clang, libiconv). Tag pushes additionally package one VSIX per platform and upload the native binaries as artifacts.

Vendored third-party licenses are listed in [native/third_party/README.md](native/third_party/README.md).

## License

MIT. See [LICENSE](LICENSE). Third-party attributions are in [native/third_party/README.md](native/third_party/README.md).
