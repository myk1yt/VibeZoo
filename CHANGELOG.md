# Changelog

All notable changes to VibeZoo are documented here. Releases ship as GitHub
releases with one native binary and one VSIX per platform. The version stayed
**0.17.0** for the POSIX port; the tag was re-pointed to include it.

## v0.17.0

### Linux and macOS support (new)

VibeZoo now runs on Zoo Code hosts beyond Windows. The version number is
unchanged; the release assets grew from 2 to 7 files.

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
  19-name environment allowlist (children never inherit secrets),
  per-stream output caps with drain-and-discard, and `/dev/null` stdin by
  default so grandchild git hooks can never read the MCP pipe.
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
- **Screen capture**: Windows unchanged. Linux uses `grim` (Wayland) with
  a `scrot` fallback. macOS reports not-supported in v0.17.0 —
  `CGDisplayCreateImage` was removed in macOS 15 and a ScreenCaptureKit
  backend (with its permission flow) is planned for a later release.
- **Build and CI**: `tools/build_native.sh` (Ninja, clang/g++
  autodetect, `ci` mode with `-Werror`), and a 3-OS CI matrix
  (windows/ubuntu/macos) that compiles with warnings-as-errors, runs all
  21 native test suites, the stdio gate3 compatibility check, and the
  whiteboard smoke on every push. Tag pushes package one VSIX per
  platform and upload the native binaries as artifacts.
- **Extension**: `"os"` widened to `win32`/`linux`/`darwin`, platform-aware
  binary naming in messages, `python3` on POSIX build tasks, and packaging
  scripts for `linux-x64`, `darwin-arm64`, and `darwin-x64`.

### Whiteboard v2

- One shared stroke color for every tool: a 12-swatch preset palette, a
  custom color picker, and a 6-slot recent-color row, with hover preview
  and Esc to revert.
- A shape family next to the rectangle tool: ellipse, triangle, pentagon,
  hexagon, arrow, and line, with drag-to-draw, click-to-place, and Shift
  constraints; the freehand pen and text tools share the same color.
- Always-on selection (the separate Select toggle is gone), click-to-place
  text with double-click editing, and Ctrl+Z / Ctrl+Y history (50 steps).
- The panel opens only in the VS Code window of the workspace that
  invoked it — no more whiteboard appearing in every open window.
- Dropzone and UI preview panels received the same single-window fix.
- Legacy whiteboard state files were cleaned up; the state is workspace
  scoped at `~/.vibezoo/workspaces/<key>/whiteboard.json`.

### MCP server and Zoo Code integration

- Every tool parameter now carries a human-readable description in the MCP
  schema, so the host's tool view explains each argument (previously "No
  description").
- The bundled `search-tool-discipline` skill is exposed as the read-only
  MCP resource `skill://search-tool-discipline/SKILL.md`, and the server
  `instructions` field points the model at it on every connection: the
  Exa result budget (`max_results: 10`, DuckDuckGo exempt), the
  untrusted-content guard, and the search discipline rules apply on every
  install without manual setup.
- `mcp_settings.json` writes are now idempotent: when the desired content
  already matches, nothing is written, which removes the lock-file races
  with Zoo Code's file watcher ("Lock file is already being held").
- The native installer and the extension use the same content-compare
  rule, and the installer skips PATH registration on POSIX (the MCP entry
  carries the absolute binary path).

### Security hardening (audit rounds)

Two independent review rounds (128 findings) were adjudicated and fixed
ahead of this release, including:

- Zero-click RCE surface: UNC/mixed-slash path blocking in the extension,
  strict executable allowlists for external tools, and command-path
  validation in the dropzone and preview panels.
- SSRF: proxy-bypass closure (`WINHTTP_NO_PROXY_BYPASS` semantics on both
  transports), redirect credential stripping, HTTPS-to-HTTP downgrade
  refusal, and the deterministic IPv4 alias rejection above.
- Webview: closed-quote `<script>` leakage in generated previews blocked,
  CSP tightening, and nonce-scoped untrusted content markers so fetched
  pages cannot inject tool instructions.
- Crypto: CSPRNG seeding review, nonce boundary fixes, and SHA-256 based
  workspace key derivation for state isolation.
- Memory and process safety: leak fixes across the AST cache and HTTP
  layers, handle-race fixes in the stdio server, job-object semantics for
  child cleanup, and bounded retry with rollback on installer mutations
  (probe before mutate).

### Tool behavior fixes

- `vz_refactor(action="patch")` now accepts `:start_line:N` headers and
  `-------` separators in SEARCH/REPLACE blocks (previously the header was
  treated as literal text and matching failed with similarity 0.0), and a
  failed patch no longer takes the server process down.
- `vz_whiteboard(action="read")` returns the rendered canvas as a proper
  MCP image block plus a `latest.png` file path, so vision models read
  the drawing directly instead of truncated inline base64.
- CLI: `--help`, `doctor`, and error output honor VS Code's display
  language across all 20 shipped locales (English fallback), and the
  whiteboard panel buttons follow the same locale setting.

### Known limitations in v0.17.0

- Whiteboard screen capture: Windows (and Linux with grim/scrot) only;
  macOS reports not-supported until the ScreenCaptureKit backend lands.
- No Marketplace listing: install from the GitHub release (README has a
  copy-paste prompt that lets Zoo Code install everything).
- POSIX binaries are built without LTO: ~12 MiB vs 10.5 MiB on Windows.

## Earlier releases

Releases v0.14.0 through v0.16.0 predate this changelog. Highlights from
that history: the C++20 rewrite of the server (6 tools over stdio), the
whiteboard and its vision-readable raster export, the audit and
refactor tools with backup/rollback, and the VS Code companion extension.
