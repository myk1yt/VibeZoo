# Changelog

## [0.17.0] - 2026-12-29

### Native C++20 rewrite

VibeZoo is now a single native binary (`vibezoo.exe`, C++20) that speaks MCP over stdio. There is no HTTP server, no port, and no background daemon: Zoo Code starts the binary on demand.

#### Added

- **6 MCP tools**:
  - `vz_code_graph`: `outline`, `references`, `call_graph`, `dependencies`, `impact`
  - `vz_refactor`: `patch`, `rename_symbol` (transactional, `dry_run` by default)
  - `vz_audit`: `file`, `diff` (complexity gate + entropy-based secret scan)
  - `vz_whiteboard`: `draw`, `read`, `capture`
  - `vz_inspect_file`: `list_uploads`, `analyze`
  - `vz_web`: `search`, `fetch` (SSRF-hardened; optional Exa key via `EXA_API_KEY`)
- **6 custom modes** installed into Zoo Code's `custom_modes.yaml`:
  Orchestrator + Crow (`orchestrator-crow`), Project Research (`project-research`), Architect (`architect`), Code (`code`), Debug (`debug`), Ask (`ask`)
- `vibezoo install --tools zoo-code`: self-copies the binary to `%USERPROFILE%\.vibezoo\bin`, writes the stdio entry into Zoo Code's `mcp_settings.json` (least-privilege default: vz_code_graph pre-approved), merges the custom modes, and cleans stale project `.roo/mcp.json` entries
- `vibezoo doctor --json`, `vibezoo list-tools --json`, `vibezoo --version --json` diagnostics used by the extension
- Workspace starter templates bundled inside the extension (`.yoloignore`, `.zoo/config.json`, `.vscode/settings.json`)
- `VibeZoo: Help` is now listed in the Command Palette

#### Kept

- **Yocto snapshot rewind**: `VibeZoo: Instant Rewind` (`Ctrl+Shift+Z`)
- **Error Dashboard** and its settings, **Whiteboard** and **UI Preview** panels, **Active Subagents** sidebar view

#### Changed

- The "VibeZoo ready" notification only appears when the automatic native install succeeds. On failure an error notification offers an **Install Native Binary** action.
- The Help notification button now runs `VibeZoo: Help` in every display language (previously it only matched a Korean label).
- Workspace templates are resolved from the extension's own `templates/` folder, fixing template creation in packaged VSIX installs.
- Extension metadata: display name is now "VibeZoo", the repository points to `https://github.com/myk1yt/VibeZoo`, and `"os": ["win32"]` blocks installs on unsupported platforms.
- NLS cleanup: obsolete command and setting titles are removed from all 20 `package.nls*` files; missing keys were added to English, Korean, and the other 17 locales.

#### Removed

- **Guard.git** `.git` directory ACL protection, the **Session Resume** view (`Ctrl+Shift+R`), and the **YOLO History** view (all removed in 0.17.0; `.git` safety now rests on Yocto snapshots and the git-stash YOLO flow)
- Marketplace installation instructions (0.17.0 ships as a GitHub release VSIX only)
- The Python MCP bridge and its 22 legacy tools (removed in 0.17.0)
- Crow Memory wrapping (removed in 0.17.0; Crow Memory is now a standalone MCP server, VibeZoo no longer manages it)
- All port-based configuration (`vibezoo.crow.*`, `vibezoo.scout.port`, `vibezoo.bridge.port`, `vibezoo.network.host`, `vibezoo.advanced.pythonPath`) (removed in 0.17.0)
- Retired commands such as `vibezoo.reconnectCrow`, `vibezoo.recallProject`, `vibezoo.learnPreference`, `vibezoo.pauseFixLoop`, and `vibezoo.startWatching` (removed in 0.17.0)

## [0.16.0] - 2026-07-25

- Tool ecosystem overhaul for the Python bridge (superseded by 0.17.0's native rewrite).

## [0.15.1] - 2026-06-16

- Auto-connect and lifetime fixes for the Python bridge (superseded by 0.17.0's native rewrite).
