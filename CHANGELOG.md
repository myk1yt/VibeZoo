# Changelog

All notable changes to VibeZoo are documented here. Releases ship as GitHub
releases with one native binary and one VSIX per platform. The version stayed
**0.17.0** for the POSIX port; the tag was re-pointed to include it.

## [0.17.0]

### Native C++20 rewrite (initial 0.17.0 release)

VibeZoo is now a single native binary (`vibezoo.exe` on Windows, `vibezoo`
on Linux and macOS, C++20) that speaks MCP over stdio. There is no HTTP
server, no port, and no background daemon: Zoo Code starts the binary on
demand.

#### Added

- **6 MCP tools**:
  - `vz_code_graph`: `outline`, `references`, `call_graph`, `dependencies`, `impact`
  - `vz_refactor`: `patch`, `rename_symbol` (transactional, `dry_run` by default)
  - `vz_audit`: `file`, `diff` (complexity gate + entropy-based secret scan)
  - `vz_whiteboard`: `draw`, `read`, `capture`
  - `vz_inspect_file`: `list_uploads`, `analyze`
  - `vz_web`: `search`, `fetch` (SSRF-hardened; optional Exa key via `EXA_API_KEY`)
- **6 custom modes** installed into Zoo Code's `custom_modes.yaml`:
  Orchestrator + Crow (`orchestrator-crow`), Project Research
  (`project-research`), Architect (`architect`), Code (`code`), Debug
  (`debug`), Ask (`ask`)
- `vibezoo install --tools zoo-code`: self-copies the binary into the VibeZoo
  home `bin` directory, writes the stdio entry into Zoo Code's
  `mcp_settings.json` (least-privilege default: `vz_code_graph`
  pre-approved), merges the custom modes, and cleans stale project
  `.roo/mcp.json` entries
- `vibezoo doctor --json`, `vibezoo list-tools --json`, `vibezoo --version
  --json` diagnostics used by the extension
- Workspace starter templates bundled inside the extension (`.yoloignore`,
  `.zoo/config.json`, `.vscode/settings.json`)
- `VibeZoo: Help` is now listed in the Command Palette

#### Changed

- The "VibeZoo ready" notification only appears when the automatic native
  install succeeds. On failure an error notification offers an **Install
  Native Binary** action.
- The Help notification button now runs `VibeZoo: Help` in every display
  language (previously it only matched a Korean label).
- Workspace templates are resolved from the extension's own `templates/`
  folder, fixing template creation in packaged VSIX installs.
- Extension metadata: display name "VibeZoo", repository
  `https://github.com/myk1yt/VibeZoo`.
- NLS cleanup: obsolete command and setting titles removed from all 20
  `package.nls*` files; missing keys added to English, Korean, and the
  other 17 locales.

#### Removed

- **Guard.git** `.git` directory ACL protection, the **Session Resume** view
  (`Ctrl+Shift+R`), and the **YOLO History** view (all removed in 0.17.0;
  `.git` safety now rests on Yocto snapshots and the git-stash YOLO flow)
- Marketplace installation instructions (0.17.0 ships as a GitHub release
  VSIX only)
- The Python MCP bridge and its 22 legacy tools (removed in 0.17.0)
- Crow Memory wrapping (removed in 0.17.0; Crow Memory is now a standalone
  MCP server, VibeZoo no longer manages it)
- All port-based configuration (`vibezoo.crow.*`, `vibezoo.scout.port`,
  `vibezoo.bridge.port`, `vibezoo.network.host`, `vibezoo.advanced.pythonPath`)
- Retired commands such as `vibezoo.reconnectCrow`, `vibezoo.recallProject`,
  `vibezoo.learnPreference`, `vibezoo.pauseFixLoop`, and `vibezoo.startWatching`

### Linux and macOS support (tag re-point)

#### Added

- **Platform layer** (`native/src/platform/platform_posix.cpp`): full
  implementations behind the existing OS boundary — `flock`-based file
  locking with timeout, atomic writes with random temp names, macOS
  Keychain and Linux `0600` credential-file reading for `EXA_API_KEY`,
  freedesktop Trash (Linux) and `.Trash` (macOS) moves, `dlopen` system
  library loading, VS Code user-dir discovery on both platforms
  (including `zoo-code.customStoragePath`), and home-dir resolution with
  `getpwuid` fallback.
- **Process runner** (`process.hpp`/`process.cpp`): the API switched from
  `std::wstring` to UTF-8 `std::string`, with a `fork`/`execve` POSIX
  backend: per-run process groups with kill-tree on timeout, a strict
  environment allowlist (children never inherit secrets), per-stream
  output caps with drain-and-discard, and `/dev/null` stdin by default so
  grandchild git hooks can never read the MCP pipe.
- **HTTP transport** (`http_client_posix.cpp`): libcurl backend behind the
  shared SSRF/redirect/timeout policy layer. Peer pinning via
  `CURLOPT_RESOLVE` to the addresses the shared validator already
  deny-checked (DNS rebinding cannot reach an unvalidated address), a
  post-connect `CURLINFO_PRIMARY_IP` second line of defence, and the same
  `VIBEZOO_WEB_PROXY` grammar (`off`/`auto`/`http://user:pass@host:port`)
  as the WinHTTP backend.
- **Charset and IDN parity**: legacy-encoded pages (EUC-KR/CP949/UHC,
  Shift-JIS/CP932, EUC-JP, GBK/GB18030, Big5, windows-125x) are transcoded
  to UTF-8 through iconv with strict failure on invalid sequences, and
  internationalized host names go through a bundled RFC 3492 punycode
  encoder (STD3 LDH gate), so `vz_web(fetch)` behaves the same on every
  OS.
- **Deterministic IPv4 alias rejection**: hosts that look numeric but are
  not a strict dotted-quad (`0177.0.0.1`, `0x7f000001`) are rejected
  before DNS on every platform. BSD/macOS resolvers accept these aliases
  (as decimal or octal) where Windows and glibc refuse, which previously
  made the SSRF verdict OS-dependent.
- **Build and CI**: `tools/build_native.sh` (Ninja, clang/g++
  autodetect, `ci` mode with `-Werror`), and a 3-OS CI matrix
  (windows/ubuntu/macos) that compiles with warnings-as-errors, runs all
  21 native test suites, the stdio gate3 compatibility check, and the
  whiteboard smoke on every push. Tag pushes package one VSIX per
  platform and upload the native binaries as artifacts.
- **Extension**: `"os"` widened to `win32`/`linux`/`darwin`, platform-aware
  binary naming in messages, `python3` on POSIX build tasks, and packaging
  scripts for `linux-x64`, `darwin-arm64`, and `darwin-x64`.

#### Changed

- **Whiteboard v2**: one shared stroke color for every tool (12-swatch
  preset palette, custom picker, 6-slot recents, hover preview, Esc
  revert); a shape family (ellipse, triangle, pentagon, hexagon, arrow,
  line) with drag-to-draw, click-to-place, and Shift constraints;
  always-on selection; Ctrl+Z / Ctrl+Y history (50 steps). The panel
  opens only in the VS Code window of the workspace that invoked it — the
  dropzone and UI preview panels received the same single-window fix.
- **MCP schemas**: every tool parameter now carries a human-readable
  description, so the host's tool view explains each argument (previously
  "No description").
- **MCP settings**: `mcp_settings.json` writes are idempotent — when the
  desired content already matches, nothing is written, which removes the
  lock-file races with Zoo Code's file watcher ("Lock file is already
  being held"). The native installer and the extension use the same
  content-compare rule.
- **Bundled skill**: the `search-tool-discipline` skill ships inside the
  native binary as the read-only MCP resource
  `skill://search-tool-discipline/SKILL.md`, and the server `instructions`
  field points the model at it on every connection: the Exa result budget
  (`max_results: 10`, DuckDuckGo exempt), the untrusted-content guard, and
  the search discipline rules apply on every install without manual setup.
- **Installer**: skips PATH registration on POSIX (the MCP entry carries
  the absolute binary path); Windows behavior unchanged.
- **CLI and panels**: `--help`, `doctor`, error output, and the whiteboard
  panel buttons honor VS Code's display language across all 20 shipped
  locales (English fallback).

#### Fixed

- **Security hardening (audit rounds)**: two independent review rounds
  (128 findings) adjudicated and fixed, including: zero-click RCE surface
  (UNC/mixed-slash path blocking, strict executable allowlists,
  command-path validation in dropzone and preview panels), SSRF closures
  (proxy-bypass, redirect credential stripping, HTTPS-to-HTTP downgrade
  refusal, deterministic IPv4 alias rejection), webview injection closure
  (closed-quote `<script>` leakage blocked, CSP tightening,
  nonce-scoped untrusted content markers), crypto review (CSPRNG seeding,
  nonce boundaries, SHA-256 workspace key derivation), and memory/process
  safety (AST cache and HTTP leaks, stdio handle races, job-object child
  cleanup, probe-before-mutate installer rollback).
- **`vz_refactor(action="patch")`** accepts `:start_line:N` headers and
  `-------` separators in SEARCH/REPLACE blocks (previously the header was
  treated as literal text and matching failed with similarity 0.0), and a
  failed patch no longer takes the server process down.
- **`vz_whiteboard(action="read")`** returns the rendered canvas as a
  proper MCP image block plus a `latest.png` file path, so vision models
  read the drawing directly instead of truncated inline base64.
- **Extension icon**: `media/icon.png` is now tracked in git (it was only
  present in local checkouts, which broke CI-side VSIX packaging).
- **l10n contract**: `bundle.l10n*.json` files are pinned to CRLF in
  `.gitattributes` so Linux/macOS checkouts cannot corrupt the contract
  test inputs.

#### Known limitations in v0.17.0

- Whiteboard screen capture: Windows unchanged; Linux uses `grim`
  (Wayland) with a `scrot` fallback; macOS reports not-supported until
  the ScreenCaptureKit backend lands (`CGDisplayCreateImage` was removed
  in macOS 15).
- No Marketplace listing: install from the GitHub release (the README has
  a copy-paste prompt that lets Zoo Code install everything).
- POSIX binaries are built without LTO: ~12 MiB vs 10.5 MiB on Windows.

## [0.16.0] - 2026-07-25

- Tool ecosystem overhaul for the Python bridge (superseded by 0.17.0's
  native rewrite).

## [0.15.1] - 2026-06-16

- Auto-connect and lifetime fixes for the Python bridge (superseded by
  0.17.0's native rewrite).

## 0.14.x and earlier

Python-bridge era releases (v0.14.0-v0.14.5: multilingual analysis engine
upgrades, Guard.git fixes, UX overhaul). Their detailed per-release notes
were retired with the legacy `fromscratch/` documentation when the C++20
rewrite shipped.
