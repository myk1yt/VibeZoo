# VibeZoo

**The capability layer for Zoo Code: AST-precise refactoring, diff security audits, an AI-shared whiteboard that vision models can actually read, and multimodal file inspection. One native binary, 6 MCP tools, zero daemons.**

VibeZoo gives Zoo Code six focused MCP tools backed by a single native `vibezoo.exe`, and adds snapshot rewind, error reporting, and a shared whiteboard to VS Code. Nothing runs as a background daemon: Zoo Code launches the binary over stdio on demand.

## Features

- **6 MCP tools over stdio**
  - `vz_code_graph`: outline, references, call graph, dependencies, and refactor blast radius
  - `vz_refactor`: transactional multi-file patches and AST-safe symbol rename (`dry_run` by default)
  - `vz_audit`: complexity and entropy-based secret scan for a file or a git diff
  - `vz_whiteboard`: draw, read, and capture on a shared canvas
  - `vz_inspect_file`: image statistics, OCR, PDF/DOCX/text analysis
  - `vz_web`: SSRF-hardened web search and page fetch
- **Yocto snapshot rewind**: `Ctrl+Shift+Z` restores changed files from the latest save snapshot
- **6 custom modes** for Zoo Code: Orchestrator + Crow, Project Research, Architect, Code, Debug, Ask
- **Error Dashboard**: collects MCP tool failures and shows them in a webview panel
- **Whiteboard and UI Preview panels**, plus the Active Subagents sidebar view

## Install

There is no Marketplace listing. Install from the GitHub release:

1. Download the VSIX and native binary for your platform from the [latest release](https://github.com/myk1yt/VibeZoo/releases/latest): `vibezoo-win32-x64-0.17.0.vsix` + `vibezoo.exe` on Windows, `vibezoo-linux-x64-0.17.0.vsix` + `vibezoo-linux-x64` on Linux, `vibezoo-darwin-arm64-0.17.0.vsix` (Apple Silicon) or `vibezoo-darwin-x64-0.17.0.vsix` (Intel) + the matching `vibezoo-darwin` binary on macOS.
2. Install the extension:
   ```powershell
   code --install-extension vibezoo-<platform>-0.17.0.vsix
   ```
3. Restart VS Code with the **Zoo Code** extension installed.
4. Wait for the "VibeZoo ready" notification. VibeZoo registers its MCP server and custom modes with Zoo Code automatically.
5. Paste this into a Zoo Code chat:

   ```text
   Use vz_code_graph with action="impact" for the symbol getUserConfig in src/config.ts.
   List every caller and every file that would break if I rename it.
   ```

If the binary cannot be found, run **VibeZoo: Install Native Binary** from the Command Palette.

## Requirements

- Windows 10 or 11 (x64), Linux (x64), or macOS (Apple Silicon and Intel). Whiteboard screen capture is available on Windows only; on Linux and macOS, `vz_whiteboard(action="capture")` reports that screen capture is not supported.
- VS Code 1.90 or newer with the Zoo Code extension
- `git` on `PATH` (recommended, for diff audits)
- Optional: `tesseract` and `pdftotext` on `PATH` for OCR and PDF extraction
- Optional: `EXA_API_KEY` for Exa web search (`vz_web` falls back to DuckDuckGo without it)

## Uninstall

```powershell
vibezoo.exe uninstall --tools zoo-code
```

Then uninstall the VibeZoo extension from VS Code.

## Documentation

- [Full README and tool reference](https://github.com/myk1yt/VibeZoo#readme)
- [Changelog](CHANGELOG.md)
- [License](https://github.com/myk1yt/VibeZoo/blob/main/LICENSE)
