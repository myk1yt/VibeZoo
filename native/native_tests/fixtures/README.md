# native_tests fixtures

No binaries are checked in here. Every fixture (multi-language synthetic
workspace, audit/patch/rename targets, solid-color PNGs, git repos, MCP
settings) is generated at runtime inside each test's `%TEMP%`
sandbox (`%TEMP%\vibezoo_native_tests\<test_name>`), so the suite never
writes outside its TempDir and never depends on stale checked-in files.

PNG fixtures are produced procedurally by `vztest::solid_png()` in
`src/harness.cpp` (miniz zlib + crc32), which is byte-compatible with the
stb_image decoder used by production code.
