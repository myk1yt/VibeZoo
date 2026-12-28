# VibeZoo v2.0.0 — Lean Native C++20 Single-Binary Migration Blueprint (6 Core Tools)

> **Document Purpose**: Self-contained, authoritative execution manual for an AI coding agent to rewrite VibeZoo (`D:\OneDrive\Projects\VibeZoo`) from a bloated 33-tool Python FastMCP SSE daemon (`:9027`) into a razor-sharp, stateless, zero-daemon **native C++20 single binary** (`vibezoo.exe` / `vibezoo`, ~4.5–6.0 MiB, `/MT`, zero SQLite, zero Python) exposing **exactly 6 high-leverage `vz_*` MCP tools**, refactor the VS Code companion extension, and guarantee seamless integration alongside **Zoo Code** (`ZooCodeOrganization.zoo-code`, 25 built-in tools) and standalone **Crow Memory v1.5.2** (`crow serve-stdio`).
>
> **Self-Containment Guarantee**: Every version, path, schema, SHA-256 hash, compiler flag, pruning rationale, bug/security fix, IPC contract, and executable acceptance gate is defined verbatim inside this document. Zero external report references are required.

---

## Table of Contents

1. [Executive Mission, Strategic Pivot & Non-Negotiable Invariants](#1-executive-mission-strategic-pivot--non-negotiable-invariants)
2. [Target Repository & Lean CMake Build Architecture](#2-target-repository--lean-cmake-build-architecture)
3. [MCP Stdio Wire Engine & Zoo Code Compatibility Contract](#3-mcp-stdio-wire-engine--zoo-code-compatibility-contract)
4. [Standalone Crow Memory v1.5.2 Coexistence Contract (Zero Duplication)](#4-standalone-crow-memory-v152-coexistence-contract-zero-duplication)
5. [The 6 Supercharged `vz_*` Core MCP Tools & Algorithms](#5-the-6-supercharged-vz_-core-mcp-tools--algorithms)
6. [Complete Bug & Security Remediation Ledger](#6-complete-bug--security-remediation-ledger)
7. [Built-In Self-Installer (`vibezoo install`), `vibezoo doctor --json` & CLI Surface](#7-built-in-self-installer-vibezoo-install-vibezoo-doctor---json--cli-surface)
8. [Lean VS Code Extension Refactoring & 7-File Atomic IPC Contract](#8-lean-vs-code-extension-refactoring--7-file-atomic-ipc-contract)
9. [Phased SRP Implementation Roadmap (Phases 0–5)](#9-phased-srp-implementation-roadmap-phases-05)
10. [End-to-End Verification & Acceptance Gates (Gates 1–6)](#10-end-to-end-verification--acceptance-gates-gates-16)

---

## 1. Executive Mission, Strategic Pivot & Non-Negotiable Invariants

### 1.1 Why This Rewrite & Strategic Pruning Exists

VibeZoo (`v0.16.0`) was built to fill gaps in **Zoo Code** (`Zoo-Code-Org/Zoo-Code`, VS Code Marketplace ID `ZooCodeOrganization.zoo-code`, `@modelcontextprotocol/sdk@1.32.2`). However, the legacy Python bridge failed on two fronts:
1. **Operational Friction**: Multi-second synchronous startup (`PythonResolver.ts` + `SubagentManager.ts`), 4-way process tug-of-war on TCP port `9027` (`WinError 10048`, `pythonw` zombies, watchdogs), broken HTTP `:9020` calls to Crow Memory (retired in Crow v1.5+), and 22-file dual-tree Python drift.
2. **LLM Tool Bloat & Cognitive Distraction**: Exposing 33–36 overlapping MCP tools alongside Zoo Code's 25 built-in tools and Crow Memory's MCP tools bloats every prompt's tool-definition context by thousands of tokens and confuses model tool selection (`search_codebase` vs Zoo Code `search_files`/`codebase_search`, `apply_patch` name collision with Zoo Code's built-in `apply_patch`, `recall_project` vs standalone `crow_recall`).

**The v2.0.0 Solution**:
- **Zero-Daemon Native C++20 Single Binary** modeled directly on Crow Memory v1.5.2 (`<15 ms` cold start, static `/MT`, zero external DLLs, zero TCP ports, zero SQLite, ~4.5–6.0 MiB).
- **6 High-Leverage Faceted `vz_*` MCP Tools** (`<1,200` total schema tokens across all 6 tools!) — keeping ONLY capabilities that Zoo Code and Crow Memory **cannot** do natively, and supercharging every surviving tool with native C++20 Tree-sitter AST precision, blast-radius impact analysis, AST-safe symbol renaming, diff-scoped security/complexity auditing, bidirectional visual canvas/screen capture, multimodal file/SSA inspection, and SSRF-hardened web research.

### 1.2 Non-Negotiable Locked Decisions (Single Source of Truth)

| Invariant | Locked Value / Rule |
|---|---|
| **Unified Version** | **`2.0.0`** EVERYWHERE: `native/CMakeLists.txt`, `native/src/version.hpp`, `vibezoo --version`, `vibezoo --version --json`, `vibezoo doctor --json`, MCP `InitializeResult.serverInfo.version`, and `extension/package.json`. CMake aborts configure on mismatch. |
| **Canonical `VIBEZOO_HOME`** | `%VIBEZOO_HOME%` else `%USERPROFILE%\.vibezoo` (Windows); `${VIBEZOO_HOME:-$HOME/.vibezoo}` (macOS/Linux). |
| **Canonical Binary Install Path** | **`%USERPROFILE%\.vibezoo\bin\vibezoo.exe`** (Windows) / **`~/.vibezoo/bin/vibezoo`** (macOS/Linux). **NEVER** install into legacy `%USERPROFILE%\mcp-servers\vibezoo\`. |
| **Windows `cmd.exe /c` Path Guard** | If `%USERPROFILE%` contains ASCII spaces or `cmd.exe` metacharacters (`& \| ^ % ( ) < > ! ; , = "`), create dir and call `GetShortPathNameW()` 8.3 alias first; if 8.3 is disabled, fall back to `%ProgramData%\VibeZoo\bin\vibezoo.exe` (else `%SystemDrive%\vibezoo\bin\vibezoo.exe`). |
| **Canonical Native Source & Build Paths** | Native C++20 tree lives at **`native/`** (sibling to `extension/`). Build directory is **`native/build`**. **NEVER** use `cpp/` or root `build/`. |
| **Custom Modes Single Source of Truth** | **`native/adapters/vibezoo_mode.yaml`** is the SOLE source of truth, embedded into `native/src/install/templates_embedded.hpp` and SHA-256 verified at CMake configure time. Remove duplicate `global_install_templates/vibezoo_mode.yaml` in Phase 5. |
| **Zero Database / Pure Stateless Engine** | **ZERO `sqlite3`**, **ZERO `CrowBridge`**, **ZERO Ollama/embedding index**, **ZERO daemon/ports**. All AST state lives in a session-local in-memory cache keyed by `(path, mtime, size)`. |
| **Total MCP Tool Count** | Exactly **6 `vz_*` tools** (`vz_code_graph`, `vz_refactor`, `vz_audit`, `vz_whiteboard`, `vz_inspect_file`, `vz_web`). Every name is `<= 15` chars (`mcp--vibezoo--vz_inspect_file` = 29 chars << Zoo Code's 64-char cap), `[a-z0-9_]` only, zero `"--"`, enforced via `static_assert`. |

### 1.3 Critical Safety Guardrails (DO NOT VIOLATE)

> **CRITICAL VCS METADATA PROTECTION**: The repository currently contains 9 OneDrive conflict files **inside `.git/`**:
> - `.git/COMMIT_EDITMSG-myk1yt`, `.git/config-myk1yt`, `.git/FETCH_HEAD-myk1yt`, `.git/index-myk1yt`
> - `.git/logs/HEAD-myk1yt`, `.git/logs/refs/heads/main-myk1yt`, `.git/logs/refs/remotes/origin/main-myk1yt`
> - `.git/refs/heads/main-myk1yt`, `.git/refs/remotes/origin/main-myk1yt`
>
> **NEVER touch, move, modify, or delete ANY file inside `.git/`!** `.git/` is strictly protected VCS metadata reserved for human-only `git fsck` recovery outside OneDrive sync.

- **Recycle Bin Only (No Permanent Deletion)**: Never run `rm -rf`, `Remove-Item -Recurse -Force`, or `del /s /q` during Phase 5 legacy cleanup. Always move retired files to the OS Recycle Bin (`Microsoft.VisualBasic.FileIO.FileSystem::DeleteFile(..., 'OnlyErrorDialogs', 'SendToRecycleBin')` / `SHFileOperationW(FOF_ALLOWUNDO)`).
- **Zero Direct Writes to Crow Memory's `crow.db`**: VibeZoo NEVER opens `~/.crow-memory/crow.db` for reading or writing SQLite; `vibezoo doctor` only checks binary/file existence via `stat()`.
- **No Unsanitized Shell Execution**: Never spawn `cmd.exe /c` or `sh -c` with untrusted strings. All external CLIs (`git`, `eslint`, `go`, `tesseract`, `pdftotext`) run shell-free via `CreateProcessW` (`CREATE_SUSPENDED` + Job Object) / `posix_spawn`.

### 1.4 Ruthless Pruning & Rationale Table (Why 22 Legacy Tools & Subsystems Are Deleted)

Do **NOT** port any item in the **Deleted** rows below to C++20. Remove all corresponding legacy Python/TS files cleanly in Phase 5.

| Disposition | Legacy Tools / Subsystems | Count | Strategic Rationale |
|---|---|---|---|
| **DELETED — Redundant with Standalone Crow Memory v1.5.2 MCP** | `recall_project`, `learn_preference`, `get_preferences`, `CrowBridge`, `crow_memory_server.py`, `CrowServerManager.ts`, `~/.vibezoo-preferences.json`, `sqlite3` DB | 3 tools + DB/Bridge | Crow Memory v1.5.2 already runs natively as its own zero-daemon `crow serve-stdio` MCP server inside Zoo Code (`crow_recall`/`crow_ingest`). Wrapping it inside VibeZoo duplicated schemas, added latency, and pulled ~1.4 MiB of unnecessary SQLite bloat. |
| **DELETED — Redundant with Zoo Code v3.98.0 Built-Ins (`search_files`, `codebase_search`, `read_file`, `execute_command`)** | `search_codebase`, `embedding_health_check`, `rebuild_code_index`, `index_cache`, `embedding_client` (`:8089`), `explain_code`, `analyze_changes`, `review_pr`, `extract_patterns`, `reverse_engineer`, `generate_tests`, `review_project`, `analyze_coverage` | 11 tools (+ 2 unmerged) | Zoo Code already ships ripgrep (`search_files`), Semble semantic search (`codebase_search`), and git/terminal access; modern LLMs handle prose explanation, test authoring, and PR prose far better when given compact AST structure (`vz_code_graph`) and fast diff audit (`vz_audit`) rather than bloated regex templates. Eliminates Ollama `:8089` and `.vzidx` index maintenance completely. |
| **DELETED — Meta-Router / Setup / Telemetry Bloat** | `ux_coordinator`, `suggest_scenario`, `vibezoo_setup`, `vibezoo_feedback`, `MentionRouter.ts` | 4 tools | With only 6 orthogonal `vz_*` tools, the LLM needs zero meta-routing middleware; setup is handled cleanly by native `vibezoo install` CLI; JSONL feedback telemetry was unused dead weight. |
| **DELETED — Redundant Fix-Loop State Machine** | `auto_fix_status`, `retry_build`, `check_intervention`, `~/.vibezoo-fix-request.json`, `~/.vibezoo-chat-pending.json`, `FixLoopManager.ts`, `AutoBuildFix.ts`, `BuildFeedback.ts` | 3 tools + TS engine | Zoo Code already executes build commands and reads live VS Code diagnostics natively. Deleting `retry_build` also **permanently eliminates** the CWE-78 arbitrary build-command execution attack surface. |
| **CONSOLIDATED — Folded Into 6 Faceted `vz_*` Core Tools** | `find_references`, `summarize_architecture`, `analyze_call_graph`, `map_dependencies` → **`vz_code_graph`**;<br>`apply_patch`, `refactor_across_files` → **`vz_refactor`**;<br>`review_code` → **`vz_audit`**;<br>`draw_on_whiteboard`, `get_whiteboard_state`, `capture_screen` → **`vz_whiteboard`**;<br>`analyze_uploaded_file`, `aggregate_spatial_pixels`, `check_uploaded_files` → **`vz_inspect_file`**;<br>`web_search`, `fetch_page` → **`vz_web`** | 14 legacy tools → **6 supercharged `vz_*` tools** | Cuts MCP schema footprint by **>80%** (`<1,200` tokens total), eliminates tool-name collisions (`apply_patch`), and upgrades each surviving tool with genuine native C++20 superpowers (`impact`, AST `rename_symbol`, `diff` secret/complexity gate, pure C++ SSA v3, SSRF-pinned web fetch). |

### 1.5 Cross-Domain Architecture Overview

```mermaid
graph LR
  subgraph Host["Zoo Code / VS Code Host"]
    ZC["Zoo Code McpHub\n(@modelcontextprotocol/sdk 1.32.2)"]
    EXT["VibeZoo VS Code Extension v2.0.0\n(Guard.git, Yocto, VisualVibePanels,\nErrorDashboard, Sidebar)"]
    CROW["Standalone Crow Memory v1.5.2\n(crow serve-stdio — Sibling MCP)"]
  end

  subgraph Native["vibezoo.exe v2.0.0 (~5 MiB Static /MT C++20, Zero SQLite)"]
    WIRE["MCP Stdio Wire Engine\n(FrameReader + StdioServer + SEC-4)"]
    DISP["6-Tool Router & ErrorRegistry\n(vz_code_graph, vz_refactor, vz_audit,\nvz_whiteboard, vz_inspect_file, vz_web)"]
    AST["Native Tree-Sitter Engine\n(7 Grammars + In-Memory mtime Cache)"]
    VIS["Native Vision & Docs\n(stb_image SSA v3, BitBlt, miniz DOCX)"]
    WEB["SSRF-Hardened Web Client\n(WinHTTP / libcurl + IP Pinning)"]
    CLI["Built-In Installer & CLI\n(install, doctor, list-tools, error)"]
    PLAT["platform/ OS Boundary\n(UTF-8, _O_BINARY, Atomic Write,\nJob Object, Restart Manager)"]
  end

  subgraph External["Local OS & Network"]
    IPC["7 Atomic JSON IPC Files\n(~/.vibezoo-whiteboard*.json,\n~/.vibezoo-ui/dropzone-action.json,\n~/.vibezoo-uploads/{dz_session,latest}.json,\n~/.vibezoo-errors/registry.json)"]
    TOOLS["Optional Child CLIs (Job Object)\n(git, eslint, go, tesseract, pdftotext)"]
    NET["Outbound HTTPS\n(Exa API, DuckDuckGo, Public Web,\nOptional VIBEZOO_VISION_URL)"]
  end

  ZC <-->|"NDJSON UTF-8 LF\n6 vz_* tools"| WIRE
  ZC <-->|"Sibling MCP\n(independent)"| CROW
  WIRE --> DISP
  DISP --> AST & VIS & WEB
  CLI --> PLAT
  AST & VIS & WEB --> PLAT
  DISP <-->|"Atomic Rename / .lock"| IPC
  EXT <-->|"fs.watchFile + AtomicFs"| IPC
  EXT -->|"execFile (<20ms)\ndoctor / list-tools"| CLI
  PLAT -->|"CREATE_SUSPENDED +\nKILL_ON_JOB_CLOSE"| TOOLS
  WEB --> NET
```

---

## 2. Target Repository & Lean CMake Build Architecture

### 2.1 Complete Repository Layout (`native/` + `extension/`)

```text
D:\OneDrive\Projects\VibeZoo\
├── .gitignore                               # Add `extension/bin/` and `native/build/`
├── .zoo/
│   ├── config.json                          # Workspace VibeZoo config (Schema v2)
│   └── config.schema.json                   # Unified Schema v2
├── .roo/
│   └── mcp.json                             # Clean `{"mcpServers": {}}` (no shadowing vibezoo entry)
├── native/
│   ├── CMakeLists.txt                       # CMake >=3.24, C++20, static /MT, SHA-256 vendor checks
│   ├── third_party/
│   │   ├── README.md                        # Upstream URLs, pinned tags, licenses, SHA-256 table
│   │   ├── nlohmann/json.hpp                # 3.12.0 (copied verbatim from Crow Memory)
│   │   ├── stb/
│   │   │   ├── stb_image.h                  # Pinned commit (single TU stb_impl.cpp, STBI_NO_STDIO)
│   │   │   ├── stb_image_resize2.h
│   │   │   └── stb_image_write.h
│   │   ├── miniz/
│   │   │   ├── miniz.c                      # 3.0.2 (ZIP inflate for .docx)
│   │   │   └── miniz.h
│   │   └── tree_sitter/
│   │       ├── core/                        # tree-sitter v0.25.x (lib/include/tree_sitter/api.h + lib/src/lib.c + lib/src/*.h)
│   │       └── grammars/
│   │           ├── typescript/              # MUST include common/scanner.h + typescript/src/{parser.c,scanner.c} + tsx/src/{parser.c,scanner.c}
│   │           ├── javascript/              # src/{parser.c,scanner.c}
│   │           ├── python/                  # src/{parser.c,scanner.c}
│   │           ├── go/                      # src/parser.c
│   │           ├── rust/                    # src/{parser.c,scanner.c}
│   │           └── cpp/                     # src/{parser.c,scanner.c} (covers .c/.h/.cpp/.hpp/.cc/.cxx)
│   ├── adapters/
│   │   ├── vibezoo_mode.yaml                # SINGLE SOURCE OF TRUTH for 6 Zoo Code custom modes (references 6 vz_* tools)
│   │   ├── zoo_code_mcp.json.tmpl           # Reference Zoo Code stdio MCP entry template
│   │   └── zoo_config.json.tmpl             # Canonical .zoo/config.json v2 template
│   ├── src/
│   │   ├── version.hpp                      # #define VIBEZOO_VERSION "2.0.0"
│   │   ├── main.cpp                         # wmain/main, prepare_standard_streams(), CLI subcommand dispatch
│   │   ├── platform/
│   │   │   ├── platform.hpp                 # SOLE OS boundary API (100% UTF-8 above this header)
│   │   │   ├── platform_win32.cpp           # Win32 UTF-16, non-TTY _O_BINARY, atomic_write + backoff,
│   │   │   │                                #   rename-aside exe upgrade, LoadLibraryExW(rstrtmgr.dll),
│   │   │   │                                #   LockFileEx sibling lock, CredReadW, BitBlt, Recycle Bin
│   │   │   ├── platform_posix.cpp           # POSIX posix_spawn, atomic rename, fsync, flock, Keychain, screen
│   │   │   ├── platform_doctor.cpp          # Isolated Winsock/POSIX 100ms non-blocking loopback probe (:9027)
│   │   │   ├── crypto_hash.hpp / .cpp       # Zero-dep SHA-256, Base64, UUIDv4
│   │   │   ├── process.hpp / .cpp           # Shell-free CreateProcessW (CommandLineToArgvW-inverse quoting,
│   │   │   │                                #   CREATE_SUSPENDED -> AssignProcessToJobObject -> ResumeThread)
│   │   │   └── i18n.hpp / .cpp              # 20-locale catalog (compiled-in EN/KO + runtime JSON override)
│   │   ├── storage/
│   │   │   ├── error_registry.hpp / .cpp    # ~/.vibezoo-errors/registry.json (sibling .lock, epoch-ms, auto-fix mark)
│   │   │   └── ipc_state.hpp / .cpp         # Typed atomic readers/writers for the 7 IPC JSON files
│   │   ├── mcp/
│   │   │   ├── mcp_stdio.hpp / .cpp         # FrameReader, StdioServer, SEC-4 guards, Zoo Code negotiation
│   │   │   └── tool_schemas.hpp / .cpp      # Frozen JSON Schema 2020-12 definitions + static_asserts (6 vz_* tools)
│   │   ├── ast/
│   │   │   ├── ast_engine.hpp / .cpp        # thread_local TSParser pool (7 grammars), ABI check, mtime/size RAM cache
│   │   │   └── workspace_walker.hpp / .cpp  # Fast parallel file walker (.gitignore/.rooignore/.yoloignore aware)
│   │   ├── vision/
│   │   │   ├── stb_impl.cpp                 # Single TU compiling stb_image/resize2/write with /W0 + STBI_NO_STDIO
│   │   │   ├── ssa_engine.hpp / .cpp        # Pure C++ SSA v3 over stb_image + 50 MiB / 50 MP pre-decode guard
│   │   │   ├── ocr_engine.hpp / .cpp        # tesseract CLI subprocess (10s timeout, silent fallback)
│   │   │   └── doc_extractor.hpp / .cpp     # miniz .docx XML/table parser, pdftotext CLI, multi-encoding text
│   │   ├── web/
│   │   │   ├── http_client.hpp / .cpp       # Shared URL/IP SSRF validator + manual redirect loop + IP pinning
│   │   │   ├── http_client_win32.cpp        # WinHTTP (AUTOMATIC_PROXY, DECOMPRESSION_FLAG_ALL, FLAG_SECURE, CONNECTION_INFO)
│   │   │   ├── http_client_posix.cpp        # libcurl (CURLOPT_RESOLVE IP pinning, CURLOPT_FOLLOWLOCATION=0)
│   │   │   └── html_markdown.hpp / .cpp     # Noise-stripping streaming HTML -> Markdown (<script>/<style>/<nav>/<footer>)
│   │   ├── tools/
│   │   │   ├── tool_common.hpp / .cpp       # Workspace confinement, Markdown helpers, token truncation
│   │   │   ├── tool_code_graph.hpp / .cpp   # Tool #1: vz_code_graph (outline, references, call_graph, dependencies, impact)
│   │   │   ├── tool_refactor.hpp / .cpp     # Tool #2: vz_refactor (patch, rename_symbol)
│   │   │   ├── tool_audit.hpp / .cpp        # Tool #3: vz_audit (file, diff + Shannon entropy secrets + optional linter)
│   │   │   ├── tool_whiteboard.hpp / .cpp   # Tool #4: vz_whiteboard (draw, read, capture)
│   │   │   ├── tool_inspect_file.hpp / .cpp # Tool #5: vz_inspect_file (list_uploads, analyze)
│   │   │   └── tool_web.hpp / .cpp          # Tool #6: vz_web (search, fetch)
│   │   ├── install/
│   │   │   ├── installer.hpp / .cpp         # Atomic self-copy, multi-IDE MCP merger, block-scalar YAML merger
│   │   │   └── templates_embedded.hpp       # Generated/checked from native/adapters/vibezoo_mode.yaml
│   │   └── cli/
│   │       ├── doctor.hpp / .cpp            # Strict read-only `vibezoo doctor --json` (8 checks)
│   │       └── cli_helpers.hpp / .cpp       # `list-tools --json`, `error mark-auto-fix`
│   └── native_tests/
│       ├── CMakeLists.txt
│       ├── src/
│       │   ├── harness.hpp / .cpp           # ChildSession piped stdio harness + isolated VIBEZOO_HOME sandbox
│       │   ├── selftest.cpp                 # Tier 0: --version, doctor, list-tools (exact 6 vz_* tools)
│       │   ├── tier1_functional.cpp         # Tier 1: all 6 vz_* tools & every action end-to-end over piped serve-stdio
│       │   ├── tier2_boundaries.cpp         # Tier 2: SEC-4 hostile frames, SSRF + redirect, CWE-427, 8 Zoo Code quirks
│       │   ├── tier3_cross.cpp              # Tier 3: 4x concurrent serve-stdio clients, Korean paths, live rename-aside
│       │   ├── tier4_stress.cpp             # Tier 4: cold start <15ms, diff audit <50ms, EOF teardown <100ms, 0 zombies
│       │   └── unit_*.cpp                   # White-box suites (platform, error_registry, ast, code_graph, refactor,
│       │                                    #   audit, whiteboard, ssa, doc_extractor, html_markdown, http_ssrf, installer, doctor)
│       ├── fixtures/                        # Synthetic multi-lang repos, test PNGs, DOCX, malformed JSON/YAML
│       └── scripts/
│           └── verify_zoocode_e2e.mjs       # Real @modelcontextprotocol/sdk@1.32.2 Node.js E2E smoke script
└── extension/                               # Lean VS Code Companion Extension v2.0.0 (Phase 5)
```

### 2.2 CMake Configuration (`native/CMakeLists.txt`)

```cmake
cmake_minimum_required(VERSION 3.24)
project(vibezoo VERSION 2.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

get_property(_is_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(_is_multi_config)
  message(WARNING "Multi-config generator detected; prefer Ninja inside VsDevCmd.bat -arch=amd64, or pass -C Release to ctest.")
endif()

option(VIBEZOO_STATIC_RUNTIME "Link MSVC static runtime (/MT)" ON)
option(VIBEZOO_WARNINGS_AS_ERRORS "Treat warnings as errors" OFF)
option(VIBEZOO_BUILD_TESTS "Build native_tests CTest suite" ON)

if(MSVC AND VIBEZOO_STATIC_RUNTIME)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Single Source of Truth version check against native/src/version.hpp
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/version.hpp" _ver_hdr)
string(REGEX MATCH "#define VIBEZOO_VERSION \"([0-9]+\\.[0-9]+\\.[0-9]+)\"" _ver_match "${_ver_hdr}")
if(NOT CMAKE_MATCH_1 STREQUAL "${PROJECT_VERSION}")
  message(FATAL_ERROR "Version mismatch: CMakeLists.txt=${PROJECT_VERSION}, src/version.hpp=${CMAKE_MATCH_1}")
endif()

# Offline vendor SHA-256 verification helper (never downloads during configure/build)
function(vibezoo_verify_vendored_file path expected_sha256 upstream)
  if(NOT EXISTS "${path}")
    message(FATAL_ERROR "Vendored file missing: ${path}\n  Restore from: ${upstream}")
  endif()
  file(SHA256 "${path}" actual)
  if(NOT "${actual}" STREQUAL "${expected_sha256}")
    message(FATAL_ERROR "SHA-256 mismatch for ${path}\n  expected: ${expected_sha256}\n  actual:   ${actual}\n  source:   ${upstream}")
  endif()
endfunction()
```

**Compiler Flags & Target Rules**:
- **First-party C++20 targets (`vibezoo_core`, `vibezoo`)**:
  - **MSVC**: `/W4 /permissive- /utf-8 /fp:precise /Zc:__cplusplus /Zc:preprocessor /EHsc` (+ `/WX` when `VIBEZOO_WARNINGS_AS_ERRORS=ON`).
  - **GCC/Clang**: `-Wall -Wextra -Wpedantic -ffp-contract=off -fno-fast-math` (+ `-Werror` when enabled).
  - **Windows Preprocessor Definitions**: `NOMINMAX`, `WIN32_LEAN_AND_MEAN`, `UNICODE`, `_UNICODE`, `_CRT_SECURE_NO_WARNINGS`.
- **Vendored Static Libraries (ZERO `sqlite3`!)**:
  - `vibezoo_tree_sitter`: compiles `core/lib/src/lib.c` + all 7 grammar `parser.c` / `scanner.c` files with `/W0 /utf-8` (MSVC; add `/bigobj` if any scanner is `.cc`) or `-w` (GCC/Clang). **Include directories MUST include BOTH `third_party/tree_sitter/core/lib/include` AND `third_party/tree_sitter/core/lib/src`** (required by `lib.c`), plus each grammar's `src/` and `typescript/common/` (for `common/scanner.h`).
  - `vibezoo_miniz`: `third_party/miniz/miniz.c` with `/W0` / `-w`.
  - `src/vision/stb_impl.cpp`: source-file property `COMPILE_OPTIONS` set to `/W0` (MSVC) or `-w` (GCC/Clang).
- **OS System Libraries**:
  - **Windows**: `winhttp`, `ws2_32`, `advapi32`, `shell32`, `gdi32`, `user32`, `crypt32` (`rstrtmgr.dll` dynamically loaded via `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32)` only on upgrade lock failure).
  - **macOS**: `curl`, `-framework CoreGraphics`, `-framework CoreFoundation`, `-framework Security`, `-framework ImageIO`.
  - **Linux**: `curl`, `pthread`, `dl`.
- **Embedded `vibezoo_mode.yaml` Verification**:
  - At CMake configure time, read `native/adapters/vibezoo_mode.yaml`, verify 0 occurrences of `find_bugs`, 0 occurrences of `shortDescription:`, 0 occurrences of `- browser`, valid slugs matching `^[a-zA-Z0-9-]+$`, and SHA-256 parity with embedded `native/src/install/templates_embedded.hpp`.

### 2.3 Offline Vendored Dependency Matrix & SHA-256 Pinning (4 Libraries Only — ~4.5–6.0 MiB Target)

Configure, build, and test **NEVER access the network**.

1. **Copy verbatim from `D:\OneDrive\Projects\Crow Memory\third_party\`** (verified ground-truth SHA-256 reused directly):

| Source Path in `Crow Memory\third_party\` | Target Path in `native/third_party/` | Version | Exact Verified SHA-256 | Upstream Origin |
|---|---|---|---|---|
| `nlohmann\json.hpp` | `nlohmann/json.hpp` | `3.12.0` | `aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63` | `https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp` |

*(No `sqlite3` is copied or vendored!)*

2. **Pin exact release tags for the remaining 3 offline vendored libraries** (record exact SHA-256 of every committed file in `native/third_party/README.md` and register every file with `vibezoo_verify_vendored_file()` in `native/CMakeLists.txt` during Phase 0):

| Library | Pinned Release Tag / Commit | Exact Files to Vendor | MSVC / ABI Guardrails |
|---|---|---|---|
| `tree-sitter` runtime | `v0.25.3` (or latest `v0.25.x` tag supporting ABI 14–15) | `lib/include/tree_sitter/api.h`, `lib/src/lib.c` + all internal `lib/src/*.c`/`*.h` included by `lib.c` | `TREE_SITTER_LANGUAGE_VERSION` (15) and `TREE_SITTER_MIN_COMPATIBLE_LANGUAGE_VERSION` (13) MUST cover every grammar's `LANGUAGE_VERSION`. Assert via `ts_language_version(lang)` at startup / `unit_ast`. |
| `tree-sitter-typescript` | `v0.23.2` | **`common/scanner.h`**, `typescript/src/{parser.c,scanner.c,tree_sitter/parser.h}`, `tsx/src/{parser.c,scanner.c,tree_sitter/parser.h}` | **CRITICAL**: Both `typescript/src/scanner.c` and `tsx/src/scanner.c` `#include "../../common/scanner.h"`. Omitting `common/scanner.h` breaks MSVC compile! |
| `tree-sitter-javascript` | `v0.23.1` | `src/{parser.c,scanner.c,tree_sitter/parser.h}` | C11 pure C scanner. |
| `tree-sitter-python` | `v0.23.6` | `src/{parser.c,scanner.c,tree_sitter/parser.h}` | C11 pure C scanner. |
| `tree-sitter-go` | `v0.23.4` | `src/{parser.c,tree_sitter/parser.h}` | No external scanner. |
| `tree-sitter-rust` | `v0.23.3` | `src/{parser.c,scanner.c,tree_sitter/parser.h}` | C11 pure C scanner. |
| `tree-sitter-cpp` | `v0.23.4` | `src/{parser.c,scanner.c,tree_sitter/parser.h}` | C11 pure C scanner; covers `.c`/`.h`/`.cpp`/`.hpp`/`.cc`/`.cxx`. |
| `stb` | Pinned commit from `nothings/stb` | `stb_image.h`, `stb_image_resize2.h`, `stb_image_write.h` | Compile implementations ONLY in `native/src/vision/stb_impl.cpp` with `#define STBI_NO_STDIO` and `/W0`. |
| `miniz` | `3.0.2` (`richgel999/miniz`) | Amalgamated `miniz.c`, `miniz.h` | ZIP inflate for `.docx` (`word/document.xml`). |

### 2.4 Verified Windows Build Commands (PowerShell 5.1 + `VsDevCmd` + Ninja)

Verified local toolchain: CMake `4.4.3`, Visual Studio 2022 Build Tools `17.14.37614.0`, MSVC `cl.exe 14.44.35207`, bundled `ninja.exe`.

```powershell
$vsDevCmd = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat"
cmd.exe /c "`"$vsDevCmd`" -arch=amd64 -host_arch=amd64 && cmake -S native -B native/build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build native/build --parallel && ctest --test-dir native/build --output-on-failure"

# Verify zero VCRUNTIME/MSVCP dynamic DLL dependencies (pure /MT) and ~4.5-6.0 MiB size
cmd.exe /c "`"$vsDevCmd`" -arch=amd64 -host_arch=amd64 && dumpbin /dependents native\build\vibezoo.exe"
(Get-Item native\build\vibezoo.exe).Length
```

---

## 3. MCP Stdio Wire Engine & Zoo Code Compatibility Contract

### 3.1 `wmain`, Binary Stdio & Stream Synchronization Rules

1. **Windows UTF-8 Entrypoint (`native/src/main.cpp`)**:
   - On `_WIN32`, implement `int wmain(int argc, wchar_t** argv)` and convert `argv` to UTF-8 via `WideCharToMultiByte(CP_UTF8, ...)`.
   - Call `platform::prepare_standard_streams()` as the **VERY FIRST STATEMENT** of `wmain` / `main`:
     ```cpp
     void prepare_standard_streams() {
     #ifdef _WIN32
         ::SetConsoleOutputCP(CP_UTF8);
         ::SetConsoleCP(CP_UTF8);
         if (::_isatty(::_fileno(stdin)) == 0)  ::_setmode(::_fileno(stdin), _O_BINARY);
         if (::_isatty(::_fileno(stdout)) == 0) ::_setmode(::_fileno(stdout), _O_BINARY);
         if (::_isatty(::_fileno(stderr)) == 0) ::_setmode(::_fileno(stderr), _O_BINARY);
     #endif
     }
     ```
   - `_setmode(..., _O_BINARY)` MUST run **ONLY when `_isatty(fd) == 0`** (LF-only UTF-8 over pipes without `\r\n` or `0x1A` Ctrl-Z premature EOF; normal CRLF on interactive TTYs).
2. **FORBIDDEN: `std::ios::sync_with_stdio(false)`**:
   - **NEVER call `std::ios::sync_with_stdio(false)`** anywhere in `main.cpp` or `mcp_stdio.cpp`. `FrameReader` reads `std::cin` (`std::cin.getline`) while `write_frame` writes via C `std::fwrite(..., stdout)` + `std::fflush(stdout)`. Keeping C/C++ streams synchronized guarantees deterministic buffering across MSVC CRT and POSIX.

### 3.2 NDJSON Framing & SEC-4 Wire Hardening (`native/src/mcp/mcp_stdio.{hpp,cpp}`)

```cpp
namespace vibezoo::mcp {

using json = nlohmann::ordered_json;

inline constexpr std::size_t kMaxInputFrameBytes = 8 * 1024 * 1024;  // 8 MiB (Crow SEC-4)
inline constexpr std::size_t kMaxResponseBytes   = 4 * 1024 * 1024;  // 4 MiB (< Zoo Code 10 MiB ReadBuffer cap)
inline constexpr std::size_t kMaxFrameDepth      = 1000;             // Pre-DOM nesting cap
inline constexpr std::size_t kReadChunkBytes     = 65536;            // 64 KiB getline chunk
inline constexpr std::size_t kMaxToolNameLen     = 50;               // 64 - strlen("mcp--vibezoo--")

inline constexpr std::string_view kDefaultProtocolVersion = "2025-06-18";
inline constexpr std::string_view kSupportedProtocols[] = {
    "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05", "2024-10-07"
};

struct RpcError : std::runtime_error {
    int code;  // -32700, -32600, -32601, -32602, -32603
    RpcError(int c, std::string msg) : std::runtime_error(std::move(msg)), code(c) {}
};

struct ToolError : std::runtime_error {
    explicit ToolError(std::string msg) : std::runtime_error(std::move(msg)) {}
};

struct ToolResult {
    std::string text;                             // Always emitted as content[0] = {type:"text", text:...}
    std::optional<std::string> image_base64;      // Optional content[1] = {type:"image", data:..., mimeType:...}
    std::string image_mime = "image/jpeg";
    bool is_error = false;
};

class FrameReader {
public:
    enum class Status { Frame, Oversized, Eof };
    struct ReadOutcome { Status status; std::string payload; };
    explicit FrameReader(std::istream& in, std::size_t max_bytes = kMaxInputFrameBytes);
    ReadOutcome next();  // std::istream::getline(chunk_, 65536) + gcount(); strips single trailing \r
};

class StdioServer {
public:
    explicit StdioServer(ServerContext& ctx);                    // Fail-open constructor
    std::optional<json> handle_frame(std::string_view raw_frame); // Pure, unit-testable without pipes
    std::optional<json> handle_message(const json& msg);
    int run(std::istream& in, std::FILE* out);                   // Returns 0 on stdin EOF or broken stdout pipe
};

}  // namespace vibezoo::mcp
```

**Mandatory SEC-4 Wire Defenses**:
1. **Interactive `getline` + `gcount` Pump**: Never blocking `fread`; returns immediately on `\n`, preserves exact byte count so embedded `\0` bytes survive to be rejected; strips single trailing `\r`.
2. **Oversized Draining Without OOM**: Lines `> 8 MiB` drain until `\n` or EOF, emit `-32700`, and **keep serving subsequent frames**.
3. **NUL-Byte Smuggling Check**: Reject any frame containing `'\0'` (`raw_frame.find('\0') != npos` → `-32700`) BEFORE `json::parse()`.
4. **Pre-DOM Nesting Depth Scanner**: Byte-level string-aware bracket depth scan (`json_nesting_within(raw_frame, 1000)`) BEFORE `json::parse()` → `-32700`.
5. **Batch Rejection (MCP `2025-06-18`)**: Top-level JSON arrays / primitives return `-32600 Invalid Request: batches are not supported`.
6. **Crash-Free UTF-8 Output**: Always serialize with `value.dump(-1, ' ', false, json::error_handler_t::replace)` + `'\n'` + `std::fwrite(..., out)` + `std::fflush(out)`.
7. **Strict Error Separation**: Protocol errors return JSON-RPC `error`; tool errors return `result: {"content":[{"type":"text","text":"..."}],"isError":true}`; blank lines and `notifications/initialized` / `notifications/cancelled` return `std::nullopt`.

### 3.3 All 8 Zoo Code MCP Quirks & Exact Defenses

| # | Zoo Code Quirk (`v3.98.0` / `@modelcontextprotocol/sdk@1.32.2`) | Mandatory Defense in VibeZoo C++20 |
|---|---|---|
| **ZC-1** | **Windows `cmd.exe /c` wrapping + 2000 ms EOF teardown** (`McpHub.ts#L774-L789`, `stdio.js#L152-L185`) | (a) Space/metachar-free install path `%USERPROFILE%\.vibezoo\bin\vibezoo.exe` (or 8.3/`%ProgramData%` fallback). (b) Exit `StdioServer::run()` in `<100 ms` on `stdin` EOF or broken `stdout` pipe. (c) Spawn ALL optional child CLIs inside a Win32 Job Object (`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`). |
| **ZC-2** | **Non-`/INFO/i` `stderr` recorded as UI error** (`McpHub.ts#L814-L837`) | Keep `stderr` **0 bytes** during normal operation. If `VIBEZOO_DEBUG=1`, prefix every non-error diagnostic line with `[INFO] `. |
| **ZC-3** | **`protocolVersion` handshake (`2025-11-25` sent; accepts `2024-10-07..2025-11-25`)** | Echo client's `params.protocolVersion` if in `kSupportedProtocols`; else `"2025-06-18"`. Populate `serverInfo: {"name":"vibezoo","version":"2.0.0"}` and concise `instructions`. |
| **ZC-4** | **Post-connect discovery burst** (`McpHub.ts#L1002-L1009`) | Handle `tools/list`, `resources/list` → `{"resources":[]}`, `resources/templates/list` → `{"resourceTemplates":[]}`, `prompts/list` → `{"prompts":[]}`, and `ping` → `{}`. |
| **ZC-5** | **64-character tool name cap** (`mcp--{server}--{tool}`, `mcp-name.ts#L86-L135`) | `static_assert` over all 6 `vz_*` tool names asserting `len <= 50`, `[a-z0-9_]` only, no `"--"`. Longest is `vz_inspect_file` (15 chars → 29 total). |
| **ZC-6** | **JSON Schema 2020-12 normalization** (`json-schema.ts#L118-L200`) | Every tool's `inputSchema` is clean `{"type":"object","properties":{...},"required":[...],"additionalProperties":false}`. Zero `$ref`, zero `type:["string","null"]`, zero exotic `format`. |
| **ZC-7** | **`content`-only response parsing** (`UseMcpToolTool.ts#L315-L348`) | Zoo Code ignores `structuredContent`. Always return `content: [{"type":"text","text":...}]` (plus optional `{"type":"image","data":...,"mimeType":"image/jpeg"}` in `vz_inspect_file`). |
| **ZC-8** | **10 MiB `ReadBuffer` limit & LF-only NDJSON** (`shared/stdio.js#L7-L37`) | Truncate every tool output cleanly at UTF-8 code-point boundary to `kMaxResponseBytes = 4 MiB` BEFORE JSON wrapping. Non-TTY `_O_BINARY` ensures zero `\r`. |

### 3.4 Win32 Child Process Execution & Job Object Pattern (`native/src/platform/process.{hpp,cpp}`)

Every optional child CLI (`git`, `eslint`, `go`, `tesseract`, `pdftotext`) MUST execute through `platform::ProcessRunner::run(ProcessSpec)`:
1. **Exact Microsoft CRT `CommandLineToArgvW`-Inverse Quoting**: Double backslashes before `"` (`2*N + 1` before literal `"`, `2*N` before closing `"`); reject `\0`, `\r`, `\n` fail-closed.
2. **Race-Free `CREATE_SUSPENDED` Job Object Attachment**:
   - Create a process-wide Win32 Job Object once at startup with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`.
   - Launch child with `CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT` → `AssignProcessToJobObject(g_job, pi.hProcess)` → `ResumeThread(pi.hThread)`.
   - Drain stdout/stderr asynchronously with `4 MiB` cap and wall-clock timeout; terminate handle cleanly on timeout. Zero child processes ever survive `stdin` EOF or `SIGKILL`.

### 3.5 Multi-Root & Empty-Window Workspace Confinement (`native/src/tools/tool_common.cpp`)

1. **`resolve_workspace_root(optional<string> target_path)`**:
   - Priority: (a) explicit `target_path` (if regular file, use `parent_path()`), (b) `VIBEZOO_WORKSPACE_ROOT` env var, (c) `std::filesystem::current_path()` (Zoo Code sets `cwd` to `workspaceFolders[0]`).
   - **Forbidden Root Guard**: Reject roots inside `%ProgramFiles%`, `%ProgramFiles(x86)%`, `%SystemRoot%`, drive root (`C:\`), `/usr`, `/System`, `/Applications`, `<VIBEZOO_HOME>`, legacy `%USERPROFILE%\mcp-servers`, or `executable_dir()`.
2. **`confine_to_directory(root, candidate)`**:
   - For non-existent target paths, canonicalize `candidate.parent_path()` + `candidate.filename()` (rejecting `..` or `.`).
   - On Windows, perform **case-insensitive** normalized prefix comparison with trailing separator boundary check (so `D:\OneDrive\Projects\VibeZoo2` cannot escape `D:\OneDrive\Projects\VibeZoo`). On POSIX, exact case-sensitive canonical prefix check.

---

## 4. Standalone Crow Memory v1.5.2 Coexistence Contract (Zero Duplication)

VibeZoo v2.0.0 and Crow Memory v1.5.2 are **independent sibling MCP servers** managed side-by-side by Zoo Code (`McpHub`):

```json
{
  "mcpServers": {
    "crow-memory": {
      "command": "C:\\Users\\<user>\\.crow-memory\\bin\\crow.exe",
      "args": ["serve-stdio"],
      "env": { "CROW_HOME": "C:\\Users\\<user>\\.crow-memory" }
    },
    "vibezoo": {
      "command": "C:\\Users\\<user>\\.vibezoo\\bin\\vibezoo.exe",
      "args": ["serve-stdio"],
      "env": { "VIBEZOO_HOME": "C:\\Users\\<user>\\.vibezoo", "VIBEZOO_LANG": "en" },
      "timeout": 120,
      "alwaysAllow": [
        "vz_code_graph", "vz_refactor", "vz_audit",
        "vz_whiteboard", "vz_inspect_file", "vz_web"
      ]
    }
  }
}
```

**Clean Separation Rules**:
- **Crow Memory owns 100% of long-term memory** (`crow_recall`, `crow_ingest`, neural vectors, registers, preferences, session memory).
- **VibeZoo owns 0% of memory persistence**: Zero `sqlite3`, zero `CrowBridge`, zero `crow` CLI spawning during MCP tool calls, zero `crow-ingest`/`recall-sessions` CLI helpers, zero HTTP `:9020` calls.
- **Informational Hint Only in `vibezoo doctor --json`**: `vibezoo doctor` performs a lightweight read-only check (`stat()` on `%CROW_HOME%\bin\crow.exe` / `~/.crow-memory/bin/crow.exe` and `crow.db`, plus `mcp_settings.json` presence of `"crow-memory"`), reporting `"status": "pass"` or `"info"` (`"detected": true|false`) — NEVER failing VibeZoo health if Crow Memory is not installed.
- **Custom Modes Alignment (`native/adapters/vibezoo_mode.yaml`)**: Mode instructions reference VibeZoo's 6 `vz_*` tools for code/visual/web work and reference `crow_recall`/`crow_ingest` explicitly as **optional standalone Crow Memory MCP tools** (gracefully skipped when Crow Memory is not connected).

---

## 5. The 6 Supercharged `vz_*` Core MCP Tools & Algorithms

One single `constexpr` registry `kToolDefinitions[6]` in `native/src/mcp/tool_schemas.cpp` drives MCP `tools/list`, `vibezoo list-tools --json`, `vibezoo install` `alwaysAllow`, and compile-time `static_assert` validation (`count == 6`, all `len <= 50`, `[a-z0-9_]` only, zero `"--"`). Total JSON Schema payload across all 6 tools MUST remain **`< 1,200` tokens** (`< 4.8 KiB` minified JSON).

Every tool handler is wrapped in `ErrorRegistry::guard(tool_name, args, fn)` — zero overhead on success; on exception records atomically under sibling `.lock` to `~/.vibezoo-errors/registry.json` (epoch-ms `int64_t`) and returns MCP `isError: true`.

### 5.1 Master 6-Tool Specification Table

| # | Tool Name (Len) | C++ Owner File | Exact `inputSchema` Parameters (`*` = required) | Faceted Actions & Supercharged Capabilities |
|---|---|---|---|---|
| 1 | **`vz_code_graph`** (13) | `tool_code_graph.cpp` | `action*`:`"outline"\|"references"\|"call_graph"\|"dependencies"\|"impact"`, `target_path`:string="", `symbol`:string="", `depth`:int=2, `max_tokens`:int=800, `include_external`:bool=false, `git_diff`:bool=false | **Native Tree-sitter C++20 Structural Intelligence & Blast-Radius Engine** across 7 languages (`ts`, `tsx`, `js`, `py`, `go`, `rust`, `c/cpp`), backed by a session-local RAM AST cache keyed by `(path, mtime, file_size)`.<br>• `outline`: Token-budgeted AST skeleton (exported classes/structs/interfaces/functions + exact signatures & 1-based line ranges; saves 70–90% tokens vs full file reads).<br>• `references`: True AST identifier lookup separating **Definitions** vs **Call/Type Usages** (zero false positives in comments/strings).<br>• `call_graph`: Intra/cross-file caller→callee graph to `depth` + unreferenced (dead) function list.<br>• `dependencies`: Import/include adjacency graph + Tarjan/DFS circular dependency detection.<br>• **`impact` (NEW)**: Given `target_path` / `symbol` or `git_diff: true`, computes 2-hop transitive callers and reverse-importers to reveal exact refactoring blast radius before editing! |
| 2 | **`vz_refactor`** (11) | `tool_refactor.cpp` | `action*`:`"patch"\|"rename_symbol"`, `path`:string="", `diff`:string="", `edits`:array(`{path*,diff*}`), `symbol`:string="", `new_name`:string="", `target_path`:string="", `file_patterns`:string="", `dry_run`:bool=true | **Transactional Multi-File Fuzzy Patcher & AST Symbol Renamer** (§5.2).<br>• `patch`: Upgraded `apply_patch` v2 supporting **single-file (`path`+`diff`) or atomic multi-file (`edits[]`)** `SEARCH/REPLACE` blocks, 85% fuzzy match, smart ellipsis (`# ...`, `// ...`, `/* ... */` incl. trailing text), pure deletion blocks (empty REPLACE), safe newline handling (never corrupts `\\n` string literals), 1-based AST scope verification, Phase 1 full in-memory validation + Phase 2 backup (`~/.vibezoo-backup/<YYYY-MM-DD>/`) + atomic commit with full rollback on any block/file failure.<br>• **`rename_symbol` (NEW)**: True Tree-sitter AST identifier-only multi-file rename (strictly skips comments & string literals!), defaults to `dry_run: true` unified preview diff; when `dry_run: false`, backs up every affected file and commits atomically with rollback. |
| 3 | **`vz_audit`** (8) | `tool_audit.cpp` | `action*`:`"file"\|"diff"`, `file_path`:string="", `base_ref`:string="", `severity`:`"all"\|"high"\|"medium"`="all", `run_linter`:bool=false, `target_path`:string="" | **Sub-50 ms Native Static Quality, Complexity & Secret Gate** (§5.3).<br>• `file`: Tree-sitter AST cyclomatic & cognitive complexity, max nesting depth, oversized function/class warnings, TODO/FIXME markers, regex + **Shannon-entropy secret/API-key scanner**, plus optional shell-free external linter (`eslint`/`go vet` in Job Object ONLY when `run_linter: true`).<br>• **`diff` (NEW)**: Runs `git diff` (staged+unstaged, or `base_ref..HEAD` with strict branch-name validation against leading `-`) and audits **ONLY** newly added/modified lines + enclosing AST functions — flags newly introduced secrets, complexity spikes, and removed/renamed exported symbols with dangling callers in `<50 ms`! |
| 4 | **`vz_whiteboard`** (13) | `tool_whiteboard.cpp` | `action*`:`"draw"\|"read"\|"capture"`, `commands`:string="", `analyze`:bool=false, `source`:`"screen"\|"dropzone"\|"file"`="screen" | **Bidirectional Visual Canvas & Native Screen Capture (VS Code IPC)**.<br>• `draw`: Validates JSON array of all 9 Fabric.js 5.3.1 draw types (`polygon`, `rect`, `circle`, `line`, `text`, `arrow`, `freehand`, `clear`, `image`), atomically writes `~/.vibezoo-whiteboard.json` (with `_source: "mcp"`, NEVER `"canvasState"`) + `~/.vibezoo-whiteboard-action.json` (`action: "open"`).<br>• `read`: Parses `~/.vibezoo-whiteboard.json` reading `props` with top-level fallback for ALL 9 types (including `line`/`arrow` `x1/y1/x2/y2`) OR screenshot metadata (`width`, `height`); appends UX/spatial analysis when `analyze: true`.<br>• `capture`: `"screen"` captures desktop via native Win32 `BitBlt` / macOS `CGWindowListCreateImage` / Linux `grim`/`scrot` → PNG via `stb_image_write` → base64 written to `~/.vibezoo-whiteboard.json` (`type: "screenshot"`); `"dropzone"` opens Dropzone Webview (`~/.vibezoo-dropzone-action.json` + `~/.vibezoo-uploads/dz_session.json`); `"file"` sends `open_file_picker` (`~/.vibezoo-whiteboard-action.json`). |
| 5 | **`vz_inspect_file`** (15) | `tool_inspect_file.cpp` | `action*`:`"list_uploads"\|"analyze"`, `file_path`:string="", `detail`:`"auto"\|"low"\|"high"`="auto", `ocr`:bool=true, `ocr_lang`:string="auto", `include_image`:bool=true, `track_dropzone`:bool=false | **Unified Multimodal File, Document & Image Inspector** (§5.4).<br>• `list_uploads`: Reads canonical `~/.vibezoo-uploads/dz_session.json` (fallback `latest.json` + date-dir scan under `~/.vibezoo-uploads/`).<br>• `analyze`: Auto-routes by MIME/extension:<br>  — **Images (PNG/JPG/WEBP/BMP)**: `stb_image` (`STBI_NO_STDIO`, `50 MiB`/`50 MP` pre-decode guard) → pure C++ **SSA v3** spatial pixel statistics (`detail: "auto"\|"low"\|"high"`) + optional `tesseract` CLI OCR (10 s timeout, silent skip if absent) + optional local Vision HTTP (`VIBEZOO_VISION_URL`, `allow_local_network=true`) + optional inline MCP `image` content block (resized `<= 1280px` JPEG, under 4 MiB cap).<br>  — **DOCX**: `miniz` ZIP inflate + lightweight XML text & table extractor (`word/document.xml`).<br>  — **PDF**: `pdftotext` CLI accelerator (10 s timeout) with clean fallback diagnostic if absent.<br>  — **Text/Code**: Multi-encoding auto-detection (`UTF-8`/`CP949`/`EUC-KR`/`Shift-JIS`/`Latin-1`) with token-budget truncation. |
| 6 | **`vz_web`** (6) | `tool_web.cpp` | `action*`:`"search"\|"fetch"`, `query`:string="", `max_results`:int=5, `engine`:`"auto"\|"exa"\|"ddg"`="auto", `url`:string="", `max_length`:int=50000 | **SSRF-Hardened Web Search & Noise-Stripped Page Fetcher** (§5.5).<br>• `search`: Resolves `EXA_API_KEY` from env or OS credential store (`CredReadW("VibeZoo:EXA_API_KEY")` / macOS Keychain / Linux `libsecret`). `auto` uses Exa POST (`https://api.exa.ai/search`) if key present, else DuckDuckGo HTML (`https://html.duckduckgo.com/html/`). 2 retries (500 ms, 1500 ms backoff).<br>• `fetch`: WinHTTP / libcurl with **default-deny SSRF** + manual redirect re-validation + DNS-rebinding IP pinning, clean HTML-to-Markdown stripping `<script>`, `<style>`, `<nav>`, `<footer>`, `<aside>` noise, truncated to `max_length`. |

### 5.2 Deep Design: `vz_refactor` Transactional Multi-File Engine (`native/src/tools/tool_refactor.cpp`)

1. **Action `"patch"` (`apply_patch` v2)**:
   - **Safe Newline Normalization**: Normalize `\r\n` and `\r` to `\n`. **ONLY** unescape literal two-char `\\n` sequences if `diff` contains **zero** real `\n` characters (prevents corrupting `"line1\\nline2"` inside string literals).
   - **Pure Deletion Blocks**: Allow empty REPLACE blocks (`replace_text == ""`); reject only empty `search_text`.
   - **Smart Ellipsis + 1-Based AST Scope Check**: Match `^\s*(#\s*\.{2,}|//\s*\.{2,}|/\*\s*\.{2,}.*\*/)\s*$` splitting non-empty `header` and `footer`; locate both (`ratio >= 0.70`), reconstruct, and verify via `AstEngine` using **1-based line numbers** (`row + 1`) that `header_end` and `footer_start` share the same enclosing function/class/interface scope (graceful text fallback if top-level or non-AST).
   - **Multi-File Atomicity (2-Phase Commit + Rollback)**:
     - Phase 1: Confine every path (`confine_to_directory`, Windows case-insensitive), load all target files into memory, and apply all `SEARCH/REPLACE` blocks (exact match first, then anchored LCS fuzzy match `>= 0.85`). If **ANY** block in **ANY** file fails, abort immediately with zero disk writes and return per-block similarity diagnostics.
     - Phase 2: Copy originals to `~/.vibezoo-backup/<YYYY-MM-DD>/<HH-MM-SS>_<name>_<size>_<ns>.bak`, then commit all modified buffers via `atomic_write_text()`. If any write fails mid-batch, restore all previously committed files from backup before returning error.
2. **Action `"rename_symbol"` (AST Identifier-Only Multi-File Rename)**:
   - Parse every candidate file with `AstEngine` (7 supported grammars) and collect ONLY AST nodes whose node type is an identifier token (`identifier`, `property_identifier`, `shorthand_property_identifier`, `type_identifier`, `field_identifier`) matching `symbol` verbatim — **strictly skipping `comment`, `string`, `template_string`, `string_literal`, `interpreted_string_literal`, and `raw_string_literal`**.
   - Replace byte ranges in reverse offset order (preserving exact formatting/encoding).
   - Default `dry_run: true` emits a concise unified diff preview + file/occurrence count; `dry_run: false` executes the exact same 2-phase backup + atomic commit + rollback pipeline.

### 5.3 Deep Design: `vz_audit` Static Gate & Shannon-Entropy Secret Scanner (`native/src/tools/tool_audit.cpp`)

- **Tree-sitter Metrics**: Per-function cyclomatic complexity (`if`/`else if`/`for`/`while`/`case`/`catch`/`&&`/`||`/`?:`), cognitive nesting penalty (nesting depth `> 4`), oversized function (`> 80` lines), god class (`> 15` methods), TODO/FIXME/HACK/BUG comments.
- **Dual-Layer Secret Detection**:
  1. High-precision regexes (AWS `AKIA[0-9A-Z]{16}`, GitHub `gh[pousr]_[A-Za-z0-9]{36}`, OpenAI/Anthropic keys, JWTs, PEM private key headers, generic `api_key`/`secret`/`token` assignments).
  2. **Shannon Entropy Scanner**: Compute `H = -Σ p_i log2(p_i)` over quoted/assigned tokens of length `20..128` (`[A-Za-z0-9+/=_-]`); flag tokens with `H >= 4.5` (base64/hex) that are not known fixture/hash exclusions (`sha256`, `integrity`, UUIDs).
- **Action `"diff"` (`<50 ms` Target)**:
  - Validate `base_ref` strictly against git flag injection (reject leading `-`, whitespace, control chars, `..` shell tricks).
  - Run `git diff --unified=0` (or `git diff --unified=0 <base_ref>..HEAD`) via `ProcessRunner`, parse `@@ -old +new,count @@` hunk line ranges, and audit ONLY added/modified lines + their enclosing AST functions.
  - Cross-check removed/renamed exported symbols from deleted hunk lines against `vz_code_graph` callers in the workspace to flag dangling references immediately!
- **Optional External Linter (`run_linter: true`)**: Invokes `npx --no-install eslint -f json <file>` (TS/JS) or `go vet <dir>` (Go) shell-free via `ProcessRunner` (`15 s` timeout, Job Object). Off by default to guarantee `<50 ms` audit latency.

### 5.4 Deep Design: Pure C++ SSA v3 & `stb_image` Decompression Bomb Guard (`native/src/vision/`)

- **Single TU `native/src/vision/stb_impl.cpp`** (compiled `/W0` / `-w`):
  ```cpp
  #define STBI_NO_STDIO
  #define STB_IMAGE_IMPLEMENTATION
  #include "stb/stb_image.h"
  #define STB_IMAGE_RESIZE_IMPLEMENTATION
  #include "stb/stb_image_resize2.h"
  #define STB_IMAGE_WRITE_IMPLEMENTATION
  #include "stb/stb_image_write.h"
  ```
- **Mandatory Pre-Decode Guard**:
  1. Read bytes via UTF-8/Korean-path-safe `platform::read_file_bytes(path, /*max_bytes=*/50 * 1024 * 1024)` (`50 MiB` cap).
  2. Call `stbi_info_from_memory(bytes.data(), (int)bytes.size(), &w, &h, &comp)` BEFORE `stbi_load_from_memory()`.
  3. Reject if `w <= 0 || h <= 0 || static_cast<uint64_t>(w) * static_cast<uint64_t>(h) > 50'000'000ULL` (`50 MP` pixel cap).
- **SSA v3 Pipeline** (exact `### SYSTEM_VISION_REPORT_V3` Markdown without OpenCV):
  - Resize RGB to `640px` width via `stbir_resize_uint8_linear()` → 8×8 HSV/Laplacian spatial grid → outer-10% border background model + Otsu + 4-connected component foreground bbox → k-means++ (`k=4`) + Median Cut (`detail == "high"`) dominant colors → LBP (`P=8, R=1`) texture → 64×64 saliency centroid → optional `tesseract` CLI OCR (`10 s` timeout, silent skip if absent).
  - For inline MCP `image` content block (`include_image: true`), resize `<= 1280px` max edge, JPEG-encode (`quality=82`) via `stbi_write_jpg_to_func`, Base64-encode, and omit the image block if total JSON response would exceed `4 MiB`.

### 5.5 Deep Design: Native WinHTTP / libcurl Client & Default-Deny SSRF Defense (`native/src/web/`)

```cpp
struct HttpClientOptions {
    int         timeout_ms          = 15000;
    std::size_t max_bytes           = 5 * 1024 * 1024;  // 5 MiB download cap
    int         max_redirects       = 5;
    bool        allow_local_network = false;            // FALSE for vz_web (CWE-918); TRUE ONLY for VIBEZOO_VISION_URL
};
```

1. **Scheme Allowlist**: ONLY `http://` and `https://` (block `file://`, `gopher://`, `ftp://`, `data:`).
2. **Default-Deny IP Filter (`validate_url_and_resolve_ip`) — Initial Request AND Every Manual Redirect Hop**:
   - Resolve hostname via `getaddrinfo()` and check **every** `AF_INET` / `AF_INET6` result.
   - When `allow_local_network == false`, **DENY**:
     - IPv4: `0.0.0.0/8`, `10.0.0.0/8`, `100.64.0.0/10`, `127.0.0.0/8`, `169.254.0.0/16` (cloud IMDS `169.254.169.254`), `172.16.0.0/12`, `192.168.0.0/16`, `224.0.0.0/4`, `240.0.0.0/4`.
     - IPv6: `::/128`, `::1/128`, `fc00::/7`, `fe80::/10`, `ff00::/8`, and IPv4-mapped IPv6 (`::ffff:0:0/96`) matching the IPv4 deny list.
   - Disable automatic OS redirects (`WINHTTP_DISABLE_REDIRECTS` / `CURLOPT_FOLLOWLOCATION = 0`) and validate every `Location:` hop manually up to `max_redirects`.
3. **DNS-Rebinding TOCTOU Defense**:
   - **POSIX (libcurl)**: Pin the validated IP via `CURLOPT_RESOLVE` (`host:port:ip`).
   - **Windows (WinHTTP)**: After `WinHttpReceiveResponse`, query the connected peer address via `WinHttpQueryOption(hRequest, WINHTTP_OPTION_CONNECTION_INFO, ...)` and immediately abort/close if the connected remote `sockaddr` falls inside any denied CIDR!
4. **WinHTTP Mandatory Flags (`http_client_win32.cpp`)**:
   - `WinHttpOpen(L"VibeZoo/2.0.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)`
   - `DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_ALL; WinHttpSetOption(hSession, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof(decomp));`
   - Pass `WINHTTP_FLAG_SECURE` on `WinHttpOpenRequest` for HTTPS.
5. **Streaming Noise-Stripping HTML→Markdown (`html_markdown.cpp`)**: State-machine tokenizer (zero catastrophic regex backtracking) that drops `<script>`, `<style>`, `<noscript>`, `<svg>`, `<nav>`, `<footer>`, `<aside>` subtrees and converts headings, lists, links, code blocks, and tables into clean Markdown truncated at `max_length`.

---

## 6. Complete Bug & Security Remediation Ledger

Every applicable legacy defect, cross-layer bug, and security flaw is either **remediated in C++20/TS** or **structurally eliminated** by retiring the legacy subsystem:

| ID | Category | Legacy Defect / Vulnerability | Resolution in v2.0.0 | Verification |
|---|---|---|---|---|
| **B1, B2, B7** | Eliminated by Pruning | `knowledge.py` broken auto-learn (B1), `fix_loop.py` regex crash (B2), `error_handler.py` hardcoded `:9020/ingest` (B7) | **Structurally eliminated**: Crow wrapper & FixLoop retired completely; `ErrorRegistry` writes local `registry.json` with zero HTTP calls. | Gate 5 grep + `unit_error_registry` |
| **B3** | High Bug | `extension.ts` passed partial `{url, global:true}` to `writeGlobalMcp()`, dropping `alwaysAllow`. | Both `vibezoo install` and `McpConfigService.ts` emit canonical 6-tool stdio entry and merge without dropping `alwaysAllow`. | `unit_installer` + `extension/test` |
| **B4** | High Bug | `SubagentManager.ts` synced only 2 Python files, leaving `bridge/` stale. | **Structurally eliminated**: single static `vibezoo.exe` upgraded atomically via SHA-256 + Windows rename-aside. | Gate 1 live upgrade |
| **B5** | Medium Bug | `setup.py` sent macOS `custom_modes.yaml` to `~/.config/Code/...`. | `platform::vscode_user_dirs()` uses `~/Library/Application Support/Code/User` on macOS (+ Insiders & `customStoragePath`). | `unit_platform` |
| **B6** | Medium Bug | `setup.py` wrote relative `.roo/mcp.json` contradicting `extension.ts`. | `vibezoo install` writes ONLY global `mcp_settings.json` and cleans stale `vibezoo` from `.roo/mcp.json` while keeping `"mcpServers": {}`. | `unit_installer` |
| **B8** | Medium Bug | `ssa.py` embedded HTML dropzone posted to dead `http://127.0.0.1:9027/upload`. | Dead HTML deleted; `vz_whiteboard(action="capture", source="dropzone")` writes clean `~/.vibezoo-dropzone-action.json` + `dz_session.json`. | `tier1_functional` |
| **B9** | Medium Bug | `McpConfigService.ts` referenced nonexistent `start_vibezoo_bridge.sh`. | Deleted `buildAutoStartCommand()`; POSIX stdio entry points directly to `~/.vibezoo/bin/vibezoo` (`args: ["serve-stdio"]`). | `unit_installer` + Gate 5 |
| **B10** | Low Bug | `/tools/list_subagents` drifted behind `tools/list`. | Single canonical `kToolDefinitions[6]` drives `tools/list`, `alwaysAllow`, and `vibezoo list-tools --json` (zero drift possible). | `selftest` |
| **B11** | Low Bug | `vibezoo_mode.yaml` had 8 dead `find_bugs` refs, deprecated `- browser`, non-schema `shortDescription`. | Clean `native/adapters/vibezoo_mode.yaml` referencing the 6 `vz_*` tools + optional standalone Crow Memory (0 `find_bugs`, 0 `- browser`, 0 `shortDescription`, CMake-verified). | `selftest` + `unit_doctor` |
| **B12** | High Bug | `extension/src/flow/ErrorCollection.ts#L142-L148`: timestamp mismatch between numeric epoch ms and ISO string. | Standardize `registry.json` `timestamp` as `int64_t` Unix epoch ms; update `ErrorCollection.ts` to accept both `number` and legacy ISO string. | `unit_error_registry` + `extension/test` |
| **B13** | High Bug | `extension/src/visual/VisualVibePanels.ts`: Dropzone wrote `latest.json` instead of `dz_session.json`; missing `open_file_picker` handler; `wbFile` watcher did not render `type === 'screenshot'`. | Atomically write BOTH `dz_session.json` and `latest.json` from both drop handlers; handle `open_file_picker` saving to `~/.vibezoo-uploads/<YYYY-MM-DD>/dropped_image.png`; render `type === 'screenshot'` via `loadLatestScreenshot`; keep `_source !== 'canvasState'` guard; support all 9 Fabric.js 5.3.1 types. | `extension/test` + Gate 6 |
| **B14** | Medium Bug | `extension/src/extension.ts#L505-L512`: `showAgentInfo` displayed `port: undefined`. | Update command/item display to show native stdio status + tool description (`6 core tools`, zero port field). | `extension/test` |
| **B15** | Medium Bug | `.zoo/config.json` vs `.zoo/config.schema.json` vs legacy `setup.py` schema mismatch. | Unify `.zoo/config.schema.json` v2 and flag legacy `mcp_port` as warning. | `unit_doctor` |
| **S-SEC1** | CWE-427 | DLL search-order hijacking if `LoadLibraryW(L"rstrtmgr.dll")` loads from `cwd`. | MUST call `LoadLibraryExW(L"rstrtmgr.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)` in `platform_win32.cpp`. | `unit_platform` |
| **S-SEC2** | CWE-918 | SSRF & DNS-rebinding in `vz_web(action="fetch")`. | Default-deny loopback/RFC1918/link-local/IMDS IPs + manual redirect re-validation + `CURLOPT_RESOLVE` / `WINHTTP_OPTION_CONNECTION_INFO` peer-IP check. | `unit_http_ssrf` + `tier2_boundaries` |
| **S-SEC3** | CWE-78 / CWE-79 | (a) `retry_build` arbitrary command execution; (b) `VisualVibePanels.ts#L313-L314` shell `exec("powershell ...")`; (c) `ErrorDashboard.ts#L142-L145` broken `escapeHtml()` XSS. | (a) `retry_build` **permanently deleted**; (b) replace `exec` with `execFile('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command', '... $env:VIBEZOO_TMP_PNG ...'], { env: { ...process.env, VIBEZOO_TMP_PNG: tmpFile }, windowsHide: true })`; (c) full 5-entity `escapeHtml()` (`&amp;`, `&lt;`, `&gt;`, `&quot;`, `&#39;`). | `extension/test` |

---

## 7. Built-In Self-Installer (`vibezoo install`), `vibezoo doctor --json` & CLI Surface

### 7.1 Complete CLI Subcommand Surface (`native/src/main.cpp` & `native/src/cli/cli_helpers.{hpp,cpp}`)

Exit codes: `0` = success (or `doctor` healthy/degraded), `1` = runtime error or `doctor` critical findings (consumers MUST parse stdout JSON on exit `0` or `1`), `2` = invalid CLI arguments (message on stderr).

| Subcommand | Exact Flags | Stdout Output Contract |
|---|---|---|
| `vibezoo --version` | `[--json]` | Plain: `vibezoo 2.0.0\n`. With `--json`: `{"name":"vibezoo","version":"2.0.0","protocolVersion":"2025-06-18","toolCount":6}\n` |
| `vibezoo serve-stdio` | *(none)* | NDJSON UTF-8 LF MCP JSON-RPC 2.0 server on stdin/stdout (0 bytes on stderr unless `VIBEZOO_DEBUG=1` with `[INFO] ` prefix). |
| `vibezoo install` | `[--tools all\|zoo-code\|antigravity\|claude-code\|cursor\|cline]` `[--workspace <dir>]` `[--clean-project <dir>]` `[--bin-dir <dir>]` `[--zoo-settings <path>]` `[--no-modes]` `[--dry-run]` `[--force]` `[--json]` | **NO `--project` flag!** Atomic self-copy, SHA-256 verification + `--version --json` self-probe, non-destructive stdio MCP config merger + clean `custom_modes.yaml` merger + optional `.roo/mcp.json` cleanup. |
| `vibezoo doctor` | `[--json]` `[--workspace <dir>]` | Strict **read-only** diagnostics (8 checks, `<20 ms` warm). Probes loopback `127.0.0.1:9027` via 100 ms non-blocking connect inside `platform_doctor.cpp`. Informational check for standalone Crow Memory binary. |
| `vibezoo list-tools` | `--json` | Replaces legacy `list-subagents`. Emits `{"version":"2.0.0","transport":"stdio","tool_count":6,"tools":[{"name":"vz_code_graph","status":"ready","actions":["outline","references","call_graph","dependencies","impact"],"summary":"..."}, ...]}`. |
| `vibezoo error mark-auto-fix` | `--entry-id <id>` `--success <true\|false>` | Acquires sibling `.lock` on `~/.vibezoo-errors/registry.json`, updates matching entry's `auto_fix_attempted=true` and `auto_fix_success=<bool>`, commits atomically. |

*(Retired: `list-subagents`, `crow-ingest`, `recall-sessions`.)*

### 7.2 Built-In Self-Installer (`native/src/install/installer.{hpp,cpp}`)

**7-Step Atomic Self-Copy & Upgrade Sequence**:
1. **Resolve Self Path**: `GetModuleFileNameW` (up to 32,768 `wchar_t`) on Windows; `_NSGetExecutablePath` + `realpath` on macOS; `readlink("/proc/self/exe")` on Linux.
2. **Resolve `cmd.exe`-Safe Target Binary Path**:
   - Default: `<VIBEZOO_HOME>\bin\vibezoo.exe` (Win) / `<VIBEZOO_HOME>/bin/vibezoo` (POSIX).
   - On Windows, validate `is_cmd_safe_path()` (rejects space, tab, `"`, `& | ^ % ( ) < > ! ; , =`). If unsafe: create dir and call `GetShortPathNameW()` first; if 8.3 short names are disabled, fall back to `%ProgramData%\VibeZoo\bin\vibezoo.exe` (else `%SystemDrive%\vibezoo\bin\vibezoo.exe`).
3. **Sweep Displaced Binaries**: Send unlocked `vibezoo.exe.old.*` files to Recycle Bin via `SHFileOperationW(FO_DELETE, FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT)`.
4. **Idempotent SHA-256 Check**: If target exists, `!force`, and `sha256_file(self) == sha256_file(target)`, skip copy (`"unchanged"`) and jump to Step 7.
5. **Stage & Atomic Replace with Windows Rename-Aside**:
   - Copy to `<bin_dir>/vibezoo.exe.tmp.<pid>.<seq>`, `FlushFileBuffers` / `fsync` + `chmod(0755)`.
   - Attempt `MoveFileExW(tmp, target, MOVEFILE_REPLACE_EXISTING)` with 6× OneDrive backoff (`10, 20, 40, 80, 160, 320 ms`).
   - If Windows returns `ERROR_ACCESS_DENIED` or `ERROR_SHARING_VIOLATION` while Zoo Code holds `vibezoo.exe` open: rename `target` → `vibezoo.exe.old.<YYYYMMDD_HHMMSS>.<pid>`, move `tmp` → `target`, and **roll back** `old` → `target` on failure.
   - If even rename-aside fails: dynamically load `LoadLibraryExW(L"rstrtmgr.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)`, report locking PIDs/names via `RmGetList`, and **NEVER kill user processes**.
6. **Post-Copy SHA-256 Assertion**: Re-hash `target` and assert equality with `self`.
7. **Hidden Execution Self-Probe**: Spawn `<target> --version --json` via `ProcessRunner` (`5000 ms` timeout) and assert exit `0`, valid JSON with `version == "2.0.0"` and `toolCount == 6`, and 0 bytes stderr.

### 7.3 Zoo Code `mcp_settings.json` Canonical Entry & Non-Destructive Merger

**Target Path Discovery** (Stable, Insiders, macOS, Linux + `zoo-code.customStoragePath`):
- Windows: `%APPDATA%\Code\User` and `%APPDATA%\Code - Insiders\User`
- macOS: `$HOME/Library/Application Support/Code/User` and `$HOME/Library/Application Support/Code - Insiders/User`
- Linux: `${XDG_CONFIG_HOME:-$HOME/.config}/Code/User` and `${XDG_CONFIG_HOME:-$HOME/.config}/Code - Insiders/User`
- Read `<UserDir>/settings.json` (JSONC-tolerant) for `"zoo-code.customStoragePath"` → `<customStoragePath>/settings/` else `<UserDir>/globalStorage/zoocodeorganization.zoo-code/settings/`.

**Exact Canonical `mcp_settings.json` Entry**:

```json
{
  "mcpServers": {
    "vibezoo": {
      "command": "C:\\Users\\<user>\\.vibezoo\\bin\\vibezoo.exe",
      "args": [
        "serve-stdio"
      ],
      "env": {
        "VIBEZOO_HOME": "C:\\Users\\<user>\\.vibezoo",
        "VIBEZOO_LANG": "en"
      },
      "timeout": 120,
      "alwaysAllow": [
        "vz_code_graph",
        "vz_refactor",
        "vz_audit",
        "vz_whiteboard",
        "vz_inspect_file",
        "vz_web"
      ]
    }
  }
}
```

**Strict Merger Rules**:
1. **JSON-escape `command` ONLY — NEVER wrap in shell quotes**.
2. **Omit `"cwd"`** (Zoo Code injects `workspaceFolders[0]`) and **omit `"type"`** (Zoo Code infers `"stdio"` from `"command"`).
3. **Explicitly pass `"env"`** (`VIBEZOO_HOME`, `VIBEZOO_LANG`) because `@modelcontextprotocol/sdk`'s `getDefaultEnvironment()` strips custom env vars.
4. **BEFORE merging** an existing `vibezoo` entry, **PURGE** all legacy keys (`url`, `type`, `headers`, `oauth`, `transport`, `global`, `autoStart`, `autoStartCommand`, `autoApprove`) and purge all retired legacy tool names from `alwaysAllow`, replacing with the canonical 6 `vz_*` tools (plus any unrelated user custom entries).
5. **Preserve** all foreign servers (including `"crow-memory"`!), user's `disabled`, `disabledTools`, and custom `env` keys (`EXA_API_KEY`, `VIBEZOO_VISION_URL`, custom `VIBEZOO_LANG`).
6. **UTF-8 BOM detection**: Strip `0xEF 0xBB 0xBF` and rewrite BOM-free.
7. **Idempotency & Hot Reload**: Skip write if `json_content_equal()` matches and no BOM stripped; else back up to `.bak.<YYYYMMDD_HHMMSS>`, write via `atomic_write_text()`, and touch `mtime` to trigger Zoo Code's 500 ms watcher.
8. **Project `.roo/mcp.json` Hygiene (`--clean-project <dir>`)**: Remove ONLY `mcpServers.vibezoo` while preserving all other project servers and keeping `"mcpServers": {}` even when empty.
9. **Other IDE Targets (`--tools all|antigravity|claude-code|cursor|cline`)**: Deploy the identical stdio shape (`command`, `args: ["serve-stdio"]`, `env`) into `~/.gemini/config/plugins/vibezoo/mcp_config.json`, `~/.claude/plugins/vibezoo/.mcp.json`, `~/.cursor/mcp.json`, and `~/.cline/mcp_settings.json` (if present) with per-target non-fatal isolation.

### 7.4 `custom_modes.yaml` Block-Scalar-Safe Merger & Clean 6-Mode Template

- Global file ONLY: `<zoo_settings_dir>/custom_modes.yaml` (project override in Zoo Code is `.roomodes`).
- Every `slug` MUST match `/^[a-zA-Z0-9-]+$/` (NO underscores! One invalid/duplicate slug drops ALL custom modes in Zoo Code).
- Allowed `groups` ONLY: `read`, `edit`, `command`, `mcp` (**strip `- browser`**); strip non-schema `shortDescription`; purge all dead legacy tool names (`find_bugs`, `search_codebase`, `review_code`, `analyze_call_graph`, etc.) and instruct modes to use the **6 `vz_*` tools** (`vz_code_graph`, `vz_refactor`, `vz_audit`, `vz_whiteboard`, `vz_inspect_file`, `vz_web`) plus optional standalone Crow Memory (`crow_recall`/`crow_ingest` when connected).
- **Block-Scalar-Safe YAML Merger**:
  1. Track `in_block_scalar` + `block_scalar_parent_indent` on `|`, `>`, `|-`, `|+`, `>-`, `>+`; treat all blank lines and lines with `indent > block_scalar_parent_indent` as literal scalar body (never split items inside scalars!).
  2. Handle `customModes: []` or missing `customModes:` header cleanly.
  3. Extract `slug:` regardless of key order inside each sequence item.
  4. Preserve header comments and all non-VibeZoo user modes verbatim; replace ONLY the 6 VibeZoo slugs (`orchestrator-crow`, `project-research`, `architect`, `code`, `debug`, `ask`) in-place; normalize to LF; idempotent write + `.bak.<ts>` + `atomic_write_text()`.

### 7.5 `vibezoo doctor --json` Exact 8-Check Schema (`native/src/cli/doctor.{hpp,cpp}`)

Strictly **read-only**. Probes loopback `127.0.0.1:9027` with a 100 ms non-blocking TCP `connect()` inside isolated `native/src/platform/platform_doctor.cpp`.

```json
{
  "version": "2.0.0",
  "overall": "healthy",
  "timestamp_ms": 1798456800000,
  "binary_path": "C:\\Users\\<user>\\.vibezoo\\bin\\vibezoo.exe",
  "binary_sha256": "<64-hex>",
  "tool_count": 6,
  "checks": [
    {
      "id": "binary_integrity",
      "status": "pass",
      "message": "Installed binary matches running executable and path is cmd.exe-safe",
      "detail": {
        "running_exe": "C:\\Users\\<user>\\.vibezoo\\bin\\vibezoo.exe",
        "installed_exe": "C:\\Users\\<user>\\.vibezoo\\bin\\vibezoo.exe",
        "sha256_match": true,
        "cmd_safe_path": true,
        "displaced_old_count": 0
      },
      "remediation": null
    },
    {
      "id": "zoo_code_mcp_config",
      "status": "pass",
      "message": "Global Zoo Code mcp_settings.json is valid stdio config with 6/6 vz_* tools",
      "detail": {
        "path": "C:\\Users\\<user>\\AppData\\Roaming\\Code\\User\\globalStorage\\zoocodeorganization.zoo-code\\settings\\mcp_settings.json",
        "exists": true,
        "has_utf8_bom": false,
        "transport": "stdio",
        "command_matches_installed": true,
        "args": ["serve-stdio"],
        "legacy_keys_present": [],
        "always_allow_count": 6,
        "missing_tools": [],
        "disabled": false
      },
      "remediation": null
    },
    {
      "id": "project_mcp_hygiene",
      "status": "pass",
      "message": "No shadowing vibezoo entry in workspace .roo/mcp.json",
      "detail": {
        "workspace_root": "D:\\OneDrive\\Projects\\VibeZoo",
        "project_mcp_path": "D:\\OneDrive\\Projects\\VibeZoo\\.roo\\mcp.json",
        "exists": true,
        "has_shadowing_vibezoo": false,
        "has_mcp_servers_key": true
      },
      "remediation": null
    },
    {
      "id": "custom_modes",
      "status": "pass",
      "message": "All 6 VibeZoo custom modes installed with 0 dead tool references",
      "detail": {
        "path": "C:\\Users\\<user>\\AppData\\Roaming\\Code\\User\\globalStorage\\zoocodeorganization.zoo-code\\settings\\custom_modes.yaml",
        "installed_slugs": ["orchestrator-crow", "project-research", "architect", "code", "debug", "ask"],
        "missing_slugs": [],
        "invalid_slugs": [],
        "dead_legacy_tool_refs": 0
      },
      "remediation": null
    },
    {
      "id": "legacy_remnants",
      "status": "pass",
      "message": "No legacy port-9027 listeners, Python bridge scripts, or watchdogs detected",
      "detail": {
        "port_9027_listening": false,
        "legacy_bridge_dir_exists": false,
        "legacy_files_found": [],
        "startup_scripts_found": []
      },
      "remediation": null
    },
    {
      "id": "crow_memory_companion",
      "status": "pass",
      "message": "Optional standalone Crow Memory binary detected (managed independently by Zoo Code)",
      "detail": {
        "detected": true,
        "crow_bin": "C:\\Users\\<user>\\.crow-memory\\bin\\crow.exe",
        "crow_db_exists": true,
        "registered_in_zoo_code": true
      },
      "remediation": null
    },
    {
      "id": "workspace_config",
      "status": "pass",
      "message": ".zoo/config.json valid (schema v2)",
      "detail": {
        "path": "D:\\OneDrive\\Projects\\VibeZoo\\.zoo\\config.json",
        "exists": true,
        "schema_valid": true,
        "validation_errors": []
      },
      "remediation": null
    },
    {
      "id": "ipc_and_storage",
      "status": "pass",
      "message": "All 7 IPC JSON files and storage directories valid",
      "detail": {
        "home_dir": "C:\\Users\\<user>",
        "invalid_json_files": [],
        "yocto_dir_writable": true,
        "error_registry_count": 0
      },
      "remediation": null
    }
  ]
}
```

---

## 8. Lean VS Code Extension Refactoring & 7-File Atomic IPC Contract

### 8.1 Complete Ground-Truth Disposition Matrix (All 26 `extension/src/` Files Accounted For)

Every single file currently on disk under `D:\OneDrive\Projects\VibeZoo\extension\src\` (26 files total) is explicitly classified below:

#### A. DELETE (Move to OS Recycle Bin — NEVER `rm -rf`; NEVER touch `.git/*-myk1yt*`)

| Verified Disk Path / Pattern (7 TS Files + Legacy Sprawl) | Rationale |
|---|---|
| `extension/src/python/PythonResolver.ts` | Obsolete (6 synchronous `execSync` Python probes) |
| `extension/src/orchestra/SubagentManager.ts` | Replaced by daemon-free `extension/src/native/NativeBinaryManager.ts` |
| `extension/src/orchestra/FixLoopManager.ts` | Retired FixLoop state machine (Zoo Code runs commands/diagnostics natively) |
| `extension/src/orchestra/MentionRouter.ts` | Dead stub calling `subagentManager.spawnBridge()` |
| `extension/src/safety/AutoBuildFix.ts` | Dead stub retired alongside FixLoop |
| `extension/src/flow/BuildFeedback.ts` | Retired FixLoop diagnostic trigger |
| `extension/src/crow/CrowServerManager.ts` | Crow Memory v1.5.2 is standalone; zero Crow spawning or HTTP `:9020` |
| `extension/mcp-servers/**` & root `mcp-servers/**` | Retired Python FastMCP SSE bridge & drifted mirror |
| `global_install_templates/vibezoo_mode.yaml` | Duplicate removed; `native/adapters/vibezoo_mode.yaml` is the sole SSoT |
| `start_vibezoo_bridge.bat`, `start_vibezoo_servers.bat`, `watch_vibezoo_bridge.bat`, `init_vibezoo.bat`, `init_vibezoo.sh`, `set_exa_key.py` | Retired Windows/Unix daemon launchers, watchdog, and Python bootstrapper |
| `vibezoo_bridge.log`, `vibezoo_err.log`, `vibezoo_out.log`, `vibezoo_servers.log`, `test_results.txt`, `tools/mirror_sync.py`, `tools/sync_mirrors.py` | Stale runtime logs & dual-tree mirror scripts |
| ~90 non-`.git` `*-myk1yt*` OneDrive conflict files across `docs/`, `extension/`, root | OneDrive conflict detritus (**strictly excluding `.git/*-myk1yt*`!**) |

#### B. CREATE (3 New Files)

| Path | Exact Responsibility |
|---|---|
| `extension/src/native/NativeBinaryManager.ts` | Binary resolution (`vibezoo.binary.path` → `ExtensionMode.Development` `../native/build/vibezoo[.exe]` → `%USERPROFILE%\.vibezoo\bin\vibezoo[.exe]` → VSIX `bin/vibezoo[.exe]` → `PATH`), auto-install/upgrade via `execFile(bundled, ['install', '--tools', 'zoo-code', '--json'])`, TTL-cached `<20 ms` `runDoctor()`, `listTools()`, and `markAutoFix()`. Always shell-free `execFile` with `windowsHide: true`; parses stdout JSON on exit `0` or `1`. |
| `extension/src/platform/AtomicFs.ts` | Cross-platform `writeJsonAtomicSync` / `writeJsonAtomic` using sibling `.tmp.<pid>.<seq>` + `fs.renameSync` with 5× OneDrive backoff (`20, 40, 80, 160, 320 ms` on `EPERM`/`EBUSY`/`EACCES`), plus BOM-stripping `readJsonSafeSync`. |
| `extension/test/run-tests.js` | Zero-dependency Node.js `assert` test runner (`npm test`) testing `AtomicFs`, `McpConfigService` 6-tool stdio merge & legacy purge, `ErrorCollection` epoch-ms/ISO parsing, `ErrorDashboard` `escapeHtml()` XSS neutralization, and `VisualVibePanels` 7-file IPC contracts. |

#### C. MODIFY (12 Verified TS Files + `package.json` + `.gitignore`)

| Verified Disk Path | Required Surgical Changes |
|---|---|
| `extension/src/types/index.ts` | Replace SSE `McpServerDefinition` with `StdioMcpServerDefinition \| LegacyUrlMcpServerDefinition`; remove `PythonCommandCandidate` & FixLoop types; add `DoctorReport`, `DoctorCheckItem`, `NativeToolSummary`, `ToolListResponse`. |
| `extension/src/config/ConfigService.ts` | Remove `getHost()`, `getBridgePort()`, `getBridgeUrl()`, `getAgentUrl()`, `getAgentPorts()`, `getAdvancedPythonPath()`, `getCrowUrl()`. Add `getBinaryPath()` (`vibezoo.binary.path`). Keep all 6 `Guard.git` getters. |
| `extension/src/platform/VscodePaths.ts` | Add `getCustomStoragePath()` reading VS Code `User/settings.json` `"zoo-code.customStoragePath"` so `getGlobalMcpSettingsPath()` and `getCustomModesPath()` match Zoo Code 1:1. |
| `extension/src/mcp/McpConfigService.ts` | Emit canonical 6-tool stdio entry (`command`, `args: ["serve-stdio"]`, `env`, `timeout: 120`, `alwaysAllow: ["vz_code_graph","vz_refactor","vz_audit","vz_whiteboard","vz_inspect_file","vz_web"]`; omit `cwd` and `type`). Fix **B3**; purge all legacy keys & retired tool names; delete `buildAutoStartCommand()` (**B9**); use `AtomicFs.writeJsonAtomicSync()`. |
| `extension/src/ui/StatusBarManager.ts` | Remove `_bridgePort` and `:9027` suffix. Display `$(zap) VibeZoo` with tooltip `VibeZoo Native C++20 v2.0.0 (6 core vz_* tools · stdio)`. |
| `extension/src/ui/TreeViewProviders.ts` | Replace HTTP `/health` & `/tools/list_subagents` with `nativeBinaryManager.runDoctor()` and `nativeBinaryManager.listTools()` (30 s TTL). Display `VibeZoo Native (stdio · 6 tools)` and the 6 `vz_*` tools with their actions (zero fake legacy ports `9022`/`9023`/`9024`/`9026`). |
| `extension/src/safety/SelfCheck.ts` | Replace `checkBridgeConnectivity()` & `checkCrowHealth()` with `nativeBinaryManager.runDoctor()`. Validate 6-tool stdio `mcp_settings.json` with 0 legacy keys. Replace `setRestartBridgeFn` with `setReinstallBinaryFn`. |
| `extension/src/context/ContextIntelligence.ts` | Remove HTTP `fetch(ConfigService.getCrowUrl('/recall?...'))` from `SessionResume.refresh()` (read local `~/.zoo-code/session-history.json` + `~/.zoo-code/yocto/` only); update `ContextIndicator.tryStatCrowBin()` to read-only `stat()` `~/.crow-memory/crow.db` (fallback `~/.zoo-code/crow/crow.bin`). |
| `extension/src/flow/ErrorCollection.ts` | Fix **B12** (`#L142-L148`): accept BOTH `typeof e.timestamp === 'number'` (epoch ms) AND legacy ISO string (`Date.parse`). Use `AtomicFs.writeJsonAtomicSync()` in `resetErrorRegistry()`. |
| `extension/src/visual/ErrorDashboard.ts` | Fix **S-SEC3** (`#L142-L145`): replace broken `escapeHtml()` with full 5-entity HTML escaping (`&amp;`, `&lt;`, `&gt;`, `&quot;`, `&#39;`). |
| `extension/src/visual/VisualVibePanels.ts` | Fix **B13** & **S-SEC3**: (1) `AtomicFs.writeJsonAtomicSync()` in `handleCanvasState()`; (2) in `wbFile` watcher, render `content.type === 'screenshot' && content.image` via `loadLatestScreenshot` while keeping `_source !== 'canvasState'` echo guard; (3) support all 9 Fabric.js 5.3.1 types (`polygon`, `rect`, `circle`, `line`, `text`, `arrow`, `freehand`, `clear`, `image`); (4) unify `open_file_picker` save path to `~/.vibezoo-uploads/<YYYY-MM-DD>/dropped_image.png`; (5) write **BOTH** `dz_session.json` and `latest.json` atomically from BOTH `handleLocalFileDrop()` and `handleDropzoneUpload()`; (6) replace `exec("powershell ...")` at `#L313-L314` with shell-free `execFile('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command', '... $env:VIBEZOO_TMP_PNG ...'], { env: { ...process.env, VIBEZOO_TMP_PNG: tmpFile }, windowsHide: true })` (NEVER interpolate `${tmpFile}` into `-Command`!). |
| `extension/src/extension.ts` | Remove `SubagentManager`, `FixLoopManager`, `MentionRouter`, `AutoBuildFix`, `BuildFeedback`, `CrowServerManager` imports and retired FixLoop/Crow commands (`pauseFixLoop`, `resumeFixLoop`, `abortFixLoop`, `startWatching`, `stopWatching`, `reconnectCrow`, `recallProject`, `learnPreference`, `getPreferences`); implement `<25 ms` lazy init (§8.3); fix `#L505-L512` `showAgentInfo` to display tool status & actions (no `port: undefined`); wire `vibezoo.selfCheck` to `SelfChecker.runAll()`; read version dynamically from `context.extension.packageJSON.version`. |
| `extension/package.json` | Bump version to **`2.0.0`**; prune deprecated port/Python/FixLoop/Crow commands & settings; add `vibezoo.binary.path` and `vibezoo.installNative`; add `"test": "node test/run-tests.js"` and `"package:win32-x64": "node -e \"const fs=require('fs');fs.mkdirSync('bin',{recursive:true});fs.copyFileSync('../native/build/vibezoo.exe','bin/vibezoo.exe')\" && vsce package --target win32-x64"`; exclude `mcp-servers/` and include `bin/` in `.vscodeignore`. |
| `.gitignore` | Add `extension/bin/` and `native/build/`. |

#### D. KEEP (7 Verified TS Files + Media + 20-Locale Bundles)

`extension/src/safety/GuardGitManager.ts`, `extension/src/safety/GuardGitACL.ts`, `extension/src/safety/YoctoManager.ts`, `extension/src/safety/GitStashManager.ts`, `extension/src/flow/BuildTaskProvider.ts`, `extension/src/flow/ProjectDetector.ts`, `extension/src/flow/ProjectTreeScanner.ts`, `extension/media/fabric.min.js`, `extension/l10n/bundle.l10n.*.json`, `extension/package.nls.*.json`.

*(Verification: 7 DELETE + 12 MODIFY + 7 KEEP = **26 / 26** verified TypeScript files in `extension/src/`.)*

### 8.2 Complete 7-File Atomic IPC Contract (C++ ↔ VS Code Extension)

**Universal Rules**: Atomic temp+rename on both sides (C++ 6× backoff 10–320 ms; TS 5× backoff 20–320 ms); sibling `.lock` (`LockFileEx`/`flock`, 500 ms timeout) around multi-writer RMW on `registry.json`; `int64_t` Unix epoch milliseconds everywhere (readers tolerate legacy epoch-s `< 1e11` and ISO strings).

| # | Exact File Path | Producer(s) | Consumer(s) | Exact JSON Schema & Invariants |
|---|---|---|---|---|
| 1 | `~/.vibezoo-whiteboard.json` | C++ `vz_whiteboard(draw\|capture)`; TS `VisualVibePanels.handleCanvasState` | TS `VisualVibePanels` (`fs.watchFile` 500 ms); C++ `vz_whiteboard(read)` | **Canvas**: `{"_source":"mcp"\|"canvasState","timestamp":int64_ms,"commands":[{"type":"polygon"\|"rect"\|"circle"\|"line"\|"text"\|"arrow"\|"freehand"\|"clear"\|"image","props":{...}}]}`.<br>**Screenshot**: `{"_source":"mcp","timestamp":int64_ms,"type":"screenshot","image":"data:image/png;base64,...","width":int,"height":int}`.<br>TS ignores `_source === "canvasState"`; renders `type === "screenshot"` via `loadLatestScreenshot`. |
| 2 | `~/.vibezoo-whiteboard-action.json` | C++ `vz_whiteboard(draw\|capture)` | TS `VisualVibePanels` (`fs.watchFile` 500 ms) | `{"action":"open"\|"close"\|"open_file_picker","title":string,"message"?:string,"timestamp":int64_ms}` |
| 3 | `~/.vibezoo-ui-action.json` | C++ UI preview emitter | TS `VisualVibePanels` (`fs.watchFile` 500 ms) | `{"action":"open_ui","code":string,"framework":"react"\|"vue"\|"html"\|string,"timestamp":int64_ms}` |
| 4 | `~/.vibezoo-dropzone-action.json` | C++ `vz_whiteboard(capture, source="dropzone")` | TS `VisualVibePanels` (`fs.watchFile` 500 ms) | `{"action":"open","title":"VibeZoo Drop Zone","message"?:string,"timestamp":int64_ms}` (no dead `:9027/upload` HTML) |
| 5 | `~/.vibezoo-uploads/dz_session.json` | C++ `vz_whiteboard(dropzone)`, `vz_inspect_file(track_dropzone)`; TS `handleLocalFileDrop` & `handleDropzoneUpload` | C++ `vz_inspect_file(list_uploads)` | Canonical Dropzone state: `{"started_at":int64_ms,"action":"dropzone_open"\|"upload","last_upload"?:{"file_path":string,"file_name":string,"size"?:int,"mime_type"?:string,"timestamp":int64_ms},"history":[/* max 10 entries */]}` |
| 6 | `~/.vibezoo-uploads/latest.json` | TS `handleLocalFileDrop` & `handleDropzoneUpload`; C++ `vz_inspect_file(track_dropzone)` | Legacy Webview preview listeners | Atomic compatibility mirror of `last_upload`: `{"file_path":string,"file_name":string,"size"?:int,"mime_type"?:string,"timestamp":int64_ms}` |
| 7 | `~/.vibezoo-errors/registry.json` | C++ `ErrorRegistry`, `vibezoo error mark-auto-fix`; TS `resetErrorRegistry` | TS `ErrorCollection.ts` (5 s poll), `ErrorDashboard.ts` (`fs.watchFile` 500 ms) | Sibling `.lock` RMW. Array (max 100, newest-first): `[{"id":"<8-hex>","timestamp":int64_ms,"tool":string,"parameters":object,"exception_type":string,"exception_message":string,"traceback":string,"file_line":string,"auto_fix_attempted":bool,"auto_fix_success":bool\|null}]`. Home paths anonymized to `~`. |

*(Retired IPC files: `~/.vibezoo-preferences.json`, `~/.vibezoo-fix-request.json`, `~/.vibezoo-chat-pending.json`.)*

### 8.3 `<25 ms` Lazy Initialization & VSIX Staging

- **Eager on `activate()` (`<25 ms` synchronous budget)**:
  1. Duplicate-activation guard (`_activeExtensions`).
  2. `StatusBarManager` (`setActive(true)` immediately) + `NativeBinaryManager` (zero sync subprocesses).
  3. Register active commands + 3 TreeView providers (lazy `getChildren()`).
  4. Register `BuildTaskProvider`, `ProjectDetector`, and lazy `onWillSaveTextDocument` proxy for `YoctoManager`.
  5. Defer `1500 ms`: `nativeBinaryManager.ensureInstalledAndConfigured()`, `mcpConfigService.cleanProjectMcp(workspaceRoot, 'vibezoo')`, `GuardGitManager.activate()`, `VisualVibePanels.activate()`, `activateErrorCollection()`.
- **Binary Resolution Order (`NativeBinaryManager.resolveBinary()`)**:
  1. `vibezoo.binary.path` setting
  2. `path.resolve(context.extensionPath, '..', 'native', 'build', exeName)` when `context.extensionMode === vscode.ExtensionMode.Development`
  3. `%VIBEZOO_HOME%\bin\vibezoo.exe` (else `%USERPROFILE%\.vibezoo\bin\vibezoo.exe` / `~/.vibezoo/bin/vibezoo`)
  4. VSIX-bundled `<extensionPath>/bin/vibezoo[.exe]` (auto-invokes `install --tools zoo-code --json`)
  5. `PATH` lookup

---

## 9. Phased SRP Implementation Roadmap (Phases 0–5)

Dropping SQLite, CrowBridge, Ollama/IndexCache, and FixLoop collapses the entire native build + extension migration into **6 crisp, parallelizable phases**:

| Phase | Prerequisites | Parallelizable Tracks & Exact File Scope | Per-Phase DoD Gate |
|---|---|---|---|
| **Phase 0**: Lean Build & Offline Vendor Foundation | None | `native/CMakeLists.txt`, `native/src/version.hpp` (`2.0.0`), `native/src/main.cpp` (`--version` stub), `native/third_party/{README.md,nlohmann,stb,miniz,tree_sitter}/` (**ZERO sqlite3!**), `native/native_tests/{CMakeLists.txt,src/{harness.{hpp,cpp},selftest.cpp}}` | Ninja Release build succeeds with `/MT`; `dumpbin /dependents` shows 0 VCRUNTIME/MSVCP DLLs; SHA-256 checks active; `vibezoo.exe --version` exits `0` in `<15 ms`. |
| **Phase 1**: Platform OS Boundary, ErrorRegistry & MCP Stdio Wire Engine | Phase 0 | **1A Platform**: `native/src/platform/{platform.hpp,platform_win32.cpp,platform_posix.cpp,platform_doctor.cpp,crypto_hash.{hpp,cpp},process.{hpp,cpp},i18n.{hpp,cpp}}`<br>**1B Storage**: `native/src/storage/{error_registry,ipc_state}.{hpp,cpp}`<br>**1C MCP Wire**: `native/src/mcp/{mcp_stdio,tool_schemas}.{hpp,cpp}`, `native/src/tools/tool_common.{hpp,cpp}`<br>**Tests**: `unit_{platform,error_registry}.cpp`, `tier2_boundaries.cpp` | No `sync_with_stdio(false)`; `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32)`; `CREATE_SUSPENDED` Job Object kills child; sibling `.lock` + 6× backoff; 9 MiB / 200k-depth / NUL / batch return `-32700`/`-32600` without crash; 0 bytes stderr; `stdin` EOF exits `0` in `<100 ms`; `static_assert` proves 6 `vz_*` tools `<= 50` chars & total schema `< 1,200` tokens. |
| **Phase 2**: Native Tree-Sitter Core & 3 Code Tools (`vz_code_graph`, `vz_refactor`, `vz_audit`) | Phase 1 | **2A AST + Graph**: `native/src/ast/{ast_engine,workspace_walker}.{hpp,cpp}`, `tool_code_graph.{hpp,cpp}`<br>**2B Refactor**: `tool_refactor.{hpp,cpp}` (`patch` + AST `rename_symbol`)<br>**2C Audit**: `tool_audit.{hpp,cpp}` (`file` + `diff` + Shannon entropy secrets)<br>**Tests**: `unit_{ast,code_graph,refactor,audit}.cpp` | All 7 grammars parse + pass ABI check; `impact` traces 2-hop callers/importers; `rename_symbol` skips strings & comments; `patch` passes multi-file rollback, `\\n` literal safety, pure deletion, `/* ... */` ellipsis, 85% fuzzy, case-insensitive Win32 confinement; `vz_audit(diff)` runs `<50 ms` and flags entropy secrets. |
| **Phase 3**: Native Vision, Whiteboard, File Inspector & SSRF-Safe Web (`vz_whiteboard`, `vz_inspect_file`, `vz_web`) *(parallel w/ Phase 2)* | Phase 1 | **3A Vision/IPC**: `native/src/vision/{stb_impl.cpp,ssa_engine,ocr_engine,doc_extractor}.{hpp,cpp}`, `tool_{whiteboard,inspect_file}.{hpp,cpp}`<br>**3B Web**: `native/src/web/{http_client.{hpp,cpp},http_client_win32.cpp,http_client_posix.cpp,html_markdown.{hpp,cpp}}`, `tool_web.{hpp,cpp}`<br>**Tests**: `unit_{whiteboard,ssa,doc_extractor,html_markdown,http_ssrf}.cpp` | `stbi_info_from_memory` rejects `>50 MiB`/`>50 MP`; SSA v3 runs on Korean-path PNG/JPEG without OpenCV; `miniz` parses `.docx`; `vz_whiteboard(read)` reads `props` + top-level fallback for all 9 Fabric types; `vz_web(fetch)` blocks loopback/RFC1918/IMDS + redirect SSRF + DNS-rebinding IP pinning; WinHTTP proxy/decompression/TLS active. |
| **Phase 4**: Built-In Installer, `doctor`, CLI Helpers & Full 4-Tier CTest | Phases 2 & 3 | `native/src/install/{installer.{hpp,cpp},templates_embedded.hpp}`, `native/src/cli/{doctor,cli_helpers}.{hpp,cpp}`, `native/adapters/{vibezoo_mode.yaml,zoo_code_mcp.json.tmpl,zoo_config.json.tmpl}`, `.zoo/config.schema.json`, `native/native_tests/src/{tier1_functional,tier3_cross,tier4_stress}.cpp`, `native/native_tests/scripts/verify_zoocode_e2e.mjs` | Full `ctest --test-dir native/build --output-on-failure` 100% PASS; live Windows rename-aside self-upgrade passes; YAML block-scalar merger preserves foreign modes; `doctor --json` checks `:9027` read-only and emits informational standalone Crow status; binary `<= 6.5 MiB`. |
| **Phase 5**: Lean VS Code Extension Refactor & Legacy Retirement | Phase 4 100% PASS | Modify 12 TS files (§8.1C), create `NativeBinaryManager.ts`, `AtomicFs.ts`, `extension/test/run-tests.js`, update `package.json` & `.gitignore`, move 7 retired TS files + Python/batch/conflict sprawl (§8.1A, **NEVER `.git/*-myk1yt*`**) to Recycle Bin. | `npm run compile`, `npm run lint`, `npm test` 100% PASS; zero legacy grep hits in `extension/src/`; Gates 1–6 100% PASS; `npm run package:win32-x64` builds clean VSIX. |

---

## 10. End-to-End Verification & Acceptance Gates (Gates 1–6)

Every gate below is mandatory. Do NOT report completion until ALL 6 gates pass with zero failures.

### Gate 1: Release C++20 Build, Static `/MT`, Full 4-Tier CTest & Live Rename-Aside Upgrade

```powershell
$vsDevCmd = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat"
cmd.exe /c "`"$vsDevCmd`" -arch=amd64 -host_arch=amd64 && cmake -S native -B native/build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build native/build --parallel && ctest --test-dir native/build --output-on-failure"
if ($LASTEXITCODE -ne 0) { throw "Gate 1 build/CTest failed" }

# Assert pure /MT (zero VCRUNTIME/MSVCP DLLs)
$deps = cmd.exe /c "`"$vsDevCmd`" -arch=amd64 -host_arch=amd64 && dumpbin /dependents native\build\vibezoo.exe" | Out-String
if ($deps -match "VCRUNTIME140|MSVCP140") { throw "Gate 1 FAILED: dynamic MSVC runtime linked!" }

# Isolated sandbox install + idempotency + live rename-aside upgrade while serve-stdio holds exe locked
$testHome = Join-Path $env:TEMP "vibezoo-e2e-$(Get-Random)"
$testMcp  = Join-Path $testHome "zoo\settings\mcp_settings.json"
.\native\build\vibezoo.exe install --tools zoo-code --bin-dir "$testHome\bin" --zoo-settings $testMcp --json
if ($LASTEXITCODE -ne 0) { throw "Gate 1 fresh install failed" }
.\native\build\vibezoo.exe install --tools zoo-code --bin-dir "$testHome\bin" --zoo-settings $testMcp --json
if ($LASTEXITCODE -ne 0) { throw "Gate 1 idempotent install failed" }

$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = "$testHome\bin\vibezoo.exe"
$psi.Arguments = "serve-stdio"
$psi.UseShellExecute = $false
$psi.CreateNoWindow = $true
$psi.RedirectStandardInput = $true
$psi.RedirectStandardOutput = $true
$proc = [System.Diagnostics.Process]::Start($psi)
Start-Sleep -Milliseconds 300
if ($proc.HasExited) { throw "Gate 1 FAILED: serve-stdio exited prematurely before live upgrade test" }

.\native\build\vibezoo.exe install --force --tools zoo-code --bin-dir "$testHome\bin" --zoo-settings $testMcp --json
$rc = $LASTEXITCODE

$proc.StandardInput.Close()
$exited = $proc.WaitForExit(500)
if (-not $exited) { $proc.Kill(); throw "Gate 1 FAILED: serve-stdio did not exit within 500ms of stdin EOF" }
if ($proc.ExitCode -ne 0) { throw "Gate 1 FAILED: serve-stdio exited with code $($proc.ExitCode)" }
if ($rc -ne 0) { throw "Gate 1 live Windows rename-aside upgrade failed" }
```

### Gate 2: Real Profile Deployment & Read-Only `vibezoo doctor --json`

```powershell
.\native\build\vibezoo.exe install --tools zoo-code --clean-project "D:\OneDrive\Projects\VibeZoo" --json
if ($LASTEXITCODE -ne 0) { throw "Gate 2 install failed" }

$exe = Join-Path $env:USERPROFILE ".vibezoo\bin\vibezoo.exe"
$ver = & $exe --version --json | ConvertFrom-Json
if ($ver.version -ne "2.0.0" -or $ver.toolCount -ne 6) { throw "Gate 2 version/toolCount mismatch" }

$doc = (& $exe doctor --json) | ConvertFrom-Json
if ($doc.version -ne "2.0.0" -or $doc.tool_count -ne 6) { throw "Gate 2 doctor metadata mismatch" }
$failed = $doc.checks | Where-Object { $_.status -eq "fail" }
if ($failed.Count -gt 0) { throw "Gate 2 doctor failures: $($failed | ConvertTo-Json -Depth 5)" }
```

### Gate 3: Raw NDJSON Stdio, Windows `cmd.exe /c` Wrapper, SEC-4 & `<500 ms` EOF Teardown

```powershell
node -e '
const { spawn } = require("child_process");
const path = require("path");
const exe = path.join(process.env.USERPROFILE, ".vibezoo", "bin", "vibezoo.exe");
const child = spawn("cmd.exe", ["/c", exe, "serve-stdio"], {
  stdio: ["pipe", "pipe", "pipe"],
  windowsHide: true,
  cwd: process.cwd(),
});
let stderrBad = "";
child.stderr.on("data", (d) => { const s = d.toString("utf8"); if (!/INFO/i.test(s)) stderrBad += s; });
let buf = "";
const replies = [];
child.stdout.on("data", (d) => {
  buf += d.toString("utf8");
  let idx;
  while ((idx = buf.indexOf("\n")) >= 0) {
    const line = buf.slice(0, idx);
    buf = buf.slice(idx + 1);
    if (line.includes("\r")) throw new Error("CRLF leaked into stdout NDJSON!");
    if (line.trim()) replies.push(JSON.parse(line));
  }
});
const send = (obj) => child.stdin.write(JSON.stringify(obj) + "\n");
send({ jsonrpc: "2.0", id: 1, method: "initialize", params: { protocolVersion: "2025-11-25", clientInfo: { name: "Roo Code", version: "3.98.0" }, capabilities: {} } });
send({ jsonrpc: "2.0", method: "notifications/initialized" });
send({ jsonrpc: "2.0", id: 2, method: "tools/list", params: {} });
send({ jsonrpc: "2.0", id: 3, method: "resources/list", params: {} });
send({ jsonrpc: "2.0", id: 4, method: "resources/templates/list", params: {} });
send({ jsonrpc: "2.0", id: 5, method: "tools/call", params: { name: "vz_code_graph", arguments: { action: "outline", target_path: "extension/src/extension.ts", max_tokens: 400 } } });
child.stdin.write("{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"ping\"}\0smuggled\n");
send({ jsonrpc: "2.0", id: 7, method: "ping" });

setTimeout(() => {
  const t0 = Date.now();
  child.stdin.end();
  child.on("exit", (code) => {
    const exitMs = Date.now() - t0;
    const init = replies.find(r => r.id === 1);
    const tools = replies.find(r => r.id === 2)?.result?.tools || [];
    const call = replies.find(r => r.id === 5);
    const nulErr = replies.find(r => r.error && r.error.code === -32700);
    const ping = replies.find(r => r.id === 7);
    const expected = ["vz_code_graph","vz_refactor","vz_audit","vz_whiteboard","vz_inspect_file","vz_web"];
    if (init?.result?.serverInfo?.version !== "2.0.0") throw new Error("Bad serverInfo.version");
    if (tools.length !== 6) throw new Error(`Expected 6 tools, got ${tools.length}`);
    for (const name of expected) {
      if (!tools.some(t => t.name === name)) throw new Error(`Missing tool: ${name}`);
    }
    const schemaBytes = Buffer.byteLength(JSON.stringify(tools), "utf8");
    if (schemaBytes > 6000) throw new Error(`Tool schemas too bloated: ${schemaBytes} bytes`);
    if (!call?.result?.content?.[0]?.text || call.result.isError) throw new Error("vz_code_graph outline failed");
    if (!nulErr) throw new Error("NUL smuggling frame not rejected with -32700");
    if (!ping?.result) throw new Error("Server died after hostile frame");
    if (stderrBad.length > 0) throw new Error(`Non-INFO stderr leaked: ${stderrBad}`);
    if (code !== 0 || exitMs > 500) throw new Error(`Bad shutdown: code=${code}, exitMs=${exitMs}`);
    console.log(JSON.stringify({ pass: true, version: "2.0.0", toolCount: tools.length, schemaBytes, exitMs, stderrBadBytes: 0 }));
  });
}, 1500);
'
```

### Gate 4: Real `@modelcontextprotocol/sdk@1.32.2` Zoo Code SDK Parity (`verify_zoocode_e2e.mjs`)

Execute `node native/native_tests/scripts/verify_zoocode_e2e.mjs` importing `@modelcontextprotocol/sdk` from Zoo Code (`D:\OneDrive\Projects\ZooCode\node_modules\.pnpm\@modelcontextprotocol+sdk@1.32.2_zod@4.6.7\node_modules\@modelcontextprotocol\sdk`) and parsing `%APPDATA%\Code\User\globalStorage\zoocodeorganization.zoo-code\settings\mcp_settings.json` verbatim:
- Assert `client.connect(transport)` completes in `<500 ms` and `client.getInstructions()` is non-empty.
- Assert `client.listTools()` returns exactly the 6 `vz_*` tools, every `inputSchema.type === "object"`, `additionalProperties === false`, zero invalid OpenAI `format` fields.
- Assert `vz_code_graph(action="dependencies")` and `vz_audit(action="diff")` succeed (`isError !== true`).
- Assert `vz_web(action="fetch", url="http://127.0.0.1:9027/health")` returns SSRF rejection (`isError === true`).
- Assert `await transport.close()` exits cleanly with `(Get-Process -Name vibezoo -ErrorAction SilentlyContinue).Count -eq 0`.

### Gate 5: Lean VS Code Extension Build, Lint, Zero-Dep Tests, Legacy Grep & Latency

```powershell
Push-Location "D:\OneDrive\Projects\VibeZoo\extension"
npm run compile; if ($LASTEXITCODE -ne 0) { throw "TS compile failed" }
npm run lint;    if ($LASTEXITCODE -ne 0) { throw "ESLint failed" }
npm test;        if ($LASTEXITCODE -ne 0) { throw "Extension unit tests failed" }
Pop-Location

# Zero lingering Python / port-9027 / Crow-wrapper / FixLoop references in extension/src (PowerShell 5.1 recursive + case-sensitive)
$hits = Get-ChildItem -Path "D:\OneDrive\Projects\VibeZoo\extension\src" -Recurse -Filter "*.ts" | Select-String -CaseSensitive -Pattern "PythonResolver|vibezoo_mcp_bridge|crow_memory_server|9027|start_vibezoo_bridge|AutoBuildFix|FixLoopManager|SubagentManager|CrowServerManager|MentionRouter"
if ($hits.Count -gt 0) { throw "Legacy references remain: $($hits | Out-String)" }

# CLI probe latency (<200ms cold budget)
$exe = Join-Path $env:USERPROFILE ".vibezoo\bin\vibezoo.exe"
$sw = [System.Diagnostics.Stopwatch]::StartNew()
$tl = & $exe list-tools --json | ConvertFrom-Json
$sw.Stop()
if ($tl.tool_count -ne 6 -or $tl.tools.Count -ne 6) { throw "Expected exactly 6 vz_* tools" }
if ($sw.ElapsedMilliseconds -gt 200) { throw "list-tools too slow: $($sw.ElapsedMilliseconds)ms" }
```

### Gate 6: Live Zoo Code VS Code Hot-Reload, Side-by-Side Crow Coexistence & Zero-Zombie Verification

1. Open VS Code with Zoo Code (`ZooCodeOrganization.zoo-code`) and the refactored VibeZoo v2.0.0 extension active.
2. Run `vibezoo install --tools zoo-code` (or touch `mcp_settings.json`) and wait 1 s (>500 ms watcher debounce).
3. Verify in Zoo Code's **MCP Servers** panel:
   - `vibezoo` shows **Connected (green)**, **6 `vz_*` tools**, **0 entries** in `errorHistory`.
   - Standalone `crow-memory` (if installed) remains **Connected (green)** completely untouched alongside `vibezoo`.
   - All 6 custom modes appear cleanly in Zoo Code's mode picker.
   - Invoke `vz_whiteboard(action="draw")` and `vz_whiteboard(action="capture", source="screen")` in chat → verify VibeZoo Whiteboard Webview opens and renders both Fabric.js shapes and screenshot without echoing loops.
4. Toggle `vibezoo` OFF in Zoo Code (or close VS Code), wait 2.5 s, and run:
   ```powershell
   if ((Get-Process -Name vibezoo -ErrorAction SilentlyContinue).Count -ne 0) { throw "Zombie vibezoo.exe detected!" }
   ```
   **Pass**: `0` lingering `vibezoo.exe` processes and `0` open listeners on `:9027`.
