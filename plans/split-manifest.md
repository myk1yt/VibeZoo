# VibeZoo v0.17.0 Migration — Split Manifest

Blueprint: `VIBEZOO_CPP20_MIGRATION_BLUEPRINT.md` (authoritative; version overridden to 0.17.0 per CEO).
Root: `D:\OneDrive\Projects\VibeZoo`. Build: `cmd //c "tools\build_native.bat build"` from root.

| Unit | Concern | Intent Refs | Deps | Complete Write Set | Shared Resources | Acceptance Command + Expected | Wave | Status |
|---|---|---|---|---|---|---|---|---|
| P0 | Vendor + CMake skeleton + stub build | Blueprint §2, §9 Phase 0 | none | `native/CMakeLists.txt`, `native/src/version.hpp`, `native/src/main.cpp` (stub), `native/third_party/**`, `tools/build_native.bat`, `.gitignore` | none (done by VP directly) | build exits 0; `vibezoo --version --json` prints 0.17.0 | 0 | done |
| P1 | Platform OS boundary, storage, MCP stdio wire, tool schemas/registry | §3, §3.4, §3.5, §5 para 1 | P0 | `native/src/platform/**`, `native/src/storage/**`, `native/src/mcp/**`, `native/src/tools/tool_common.*`, `native/src/main.cpp` (replace), `native/CMakeLists.txt` (append sources) | `native/CMakeLists.txt` (append-only), `native/src/main.cpp` | build 0 warnings; NDJSON smoke: init/serverInfo 0.17.0, 6 tools, NUL reject -32700, EOF<500ms exit 0 | 1 | running (agent-0) |
| P5 | VS Code extension refactor + Node tests | §6 (B3,B9,B12,B13,B14,S-SEC3), §7.1, §8 | none (codes against blueprint contracts) | `extension/src/**` (12 modify, 3 create, RETIRE.txt), `extension/package.json`, `extension/.vscodeignore` | none outside extension/ | `npm run compile`+`npm run lint`+`npm test` pass; legacy grep zero hits | 1 | running (agent-1) |
| P2 | AST engine + vz_code_graph + vz_refactor + vz_audit | §5.1 tools 1-3, §5.2, §5.3 | P1 (ToolRegistry, tool_common, platform, process) | `native/src/ast/**`, `native/src/tools/tool_code_graph.*`, `tool_refactor.*`, `tool_audit.*`, CMakeLists append | `native/CMakeLists.txt` (append-only, after P1 lands) | unit_ast/code_graph/refactor/audit pass; rename skips strings/comments; patch rollback works | 2 | pending |
| P3 | Vision/SSA + vz_whiteboard + vz_inspect_file + SSRF web + vz_web | §5.1 tools 4-6, §5.4, §5.5 | P1 | `native/src/vision/**`, `native/src/web/**`, `native/src/tools/tool_whiteboard.*`, `tool_inspect_file.*`, `tool_web.*`, CMakeLists append | `native/CMakeLists.txt` (append-only, after P1 lands) | stbi 50MP guard; 9 Fabric types round-trip; SSRF denies 127.0.0.1 | 2 | pending (parallel w/ P2) |
| P4 | Installer, doctor, CLI helpers, native_tests, Gates 1-4 | §7, §9 Phase 4, §10 Gates 1-4 | P1+P2+P3 | `native/src/install/**`, `native/src/cli/**`, `native/src/main.cpp` (extend dispatch), `native/adapters/**` (VP-authored 3 files exist), `.zoo/config.schema.json`, `native/native_tests/**` | `native/src/main.cpp` (P4 extends P1's dispatch; sequential), `native/CMakeLists.txt` (tests subdir) | full `ctest` 100% PASS; Gates 1-4 pass | 3 | pending |
| P6 | Legacy retirement (Recycle Bin), Gates 5-6, review swarm, blind QA | §8.1A, §10 Gates 5-6 | P4+P5 | RETIRE.txt execution (recycle-bin only, NEVER `.git/*-myk1yt*`), decisions.md | OS Recycle Bin | Gates 5-6 PASS | 4 | pending |

Concurrency cap: 2 workers (P1 ∥ P5), then 2 (P2 ∥ P3). Disjoint write sets verified: P1/P5 fully disjoint dirs; P2/P3 both append disjoint file sets to CMakeLists — serialized by wave order (P2 edits first, then P3 rebases on latest CMakeLists, or P2/P3 CMake appends done by VP).

## Notes

- Two workers never edit the same file concurrently: CMakeLists appends for P2/P3 will be reconciled by the VP between waves (or P3 gets P2's final CMakeLists with a one-line change summary).
- `.git/**` strictly protected (9 OneDrive conflict files inside `.git/` — human-only git fsck recovery).
- Retirements: Recycle Bin only (`SHFileOperationW` FOF_ALLOWUNDO), never `rm -rf`.
- All native code: C++20, nlohmann::ordered_json, UTF-8 everywhere above platform.hpp, zero network at build/test time.
