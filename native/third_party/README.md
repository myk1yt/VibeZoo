# VibeZoo Native Third-Party Vendored Libraries

All libraries are vendored **offline**: configure, build, and test never access the network.
Every file below is verified by `vibezoo_verify_vendored_file()` in `native/CMakeLists.txt`
(SHA-256, abort on mismatch). **ZERO `sqlite3`** is vendored or linked.

| Library | Pinned Tag / Commit | License | Files | SHA-256 |
|---|---|---|---|---|
| nlohmann/json | v3.12.0 (`json.hpp` single header) | MIT (`nlohmann/LICENSE`) | `nlohmann/json.hpp` | `aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63` |
| stb | `nothings/stb` commit `21866938dc8288aec83f31bb02e655a0d3847cd7` | Public Domain / MIT dual (`stb/LICENSE`) | `stb/stb_image.h` | `dfc2aadda6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020` |
| stb | same commit (`deprecated/stb_image_resize2.h` upstream path; upstream moved resize2 to `nothings/stb_image_resize`) | Public Domain / MIT dual (`stb/LICENSE`) | `stb/stb_image_resize2.h` | `771c1eb7193fe0682f7cadd6040e906ce625d32cba311e2274c6b09a2875179e` |
| stb | same commit | Public Domain / MIT dual (`stb/LICENSE`) | `stb/stb_image_write.h` | `5d89edc8bffd848f3e138b2a1dbec67aadbed591894bde16ade7c83dc233af9b` |
| miniz | 3.0.2 (`richgel999/miniz`) | MIT (`miniz/LICENSE`) | `miniz/miniz.c` | `d8b837863cc6536a270751893a9778c4241467d8906719ae6cb787a62fa797bc` |
| miniz | 3.0.2 | MIT (`miniz/LICENSE`) | `miniz/miniz.h` | `8033197e77c9567de66425939ab6164405e54aa3c60acf9312905d32c8cddc03` |
| tree-sitter runtime | v0.25.3 (`tree-sitter/tree-sitter`) | MIT (`tree_sitter/LICENSE`) | `tree_sitter/core/lib/include/tree_sitter/api.h` | `a363e2f2120178702374d8e34f8af9d3b7b2124a2c9e0cc33e57ded13db59b48` |
| tree-sitter runtime | v0.25.3 | MIT (`tree_sitter/LICENSE`) | `tree_sitter/core/lib/src/lib.c` | `6bca070a6a70740c8e8af244af8a7311dbea09fbb60372376f5260facaf785f0` |
| tree-sitter runtime | v0.25.3 | MIT (`tree_sitter/LICENSE`) | all other `tree_sitter/core/lib/src/*` files (complete `lib/src` snapshot incl. `unicode/`) | see CMakeLists.txt `vibezoo_verify_vendored_file()` table |
| tree-sitter-typescript | v0.23.2 | MIT (`tree_sitter/grammars/typescript/LICENSE`) | `tree_sitter/grammars/typescript/{common/scanner.h,typescript/src/{parser.c,scanner.c,tree_sitter/parser.h},tsx/src/{parser.c,scanner.c,tree_sitter/parser.h}}` | `74fe453e…`, `9125013b…`, `1902cb53…`, `d563cd30…`, `da66ef2b…` (full values in CMakeLists.txt) |
| tree-sitter-javascript | v0.23.1 | MIT (`tree_sitter/grammars/javascript/LICENSE`) | `tree_sitter/grammars/javascript/src/{parser.c,scanner.c,tree_sitter/parser.h}` | full values in CMakeLists.txt |
| tree-sitter-python | v0.23.6 | MIT (`tree_sitter/grammars/python/LICENSE`) | `tree_sitter/grammars/python/src/{parser.c,scanner.c,tree_sitter/parser.h}` | full values in CMakeLists.txt |
| tree-sitter-go | v0.23.4 | MIT (`tree_sitter/grammars/go/LICENSE`) | `tree_sitter/grammars/go/src/{parser.c,tree_sitter/parser.h}` (no external scanner) | full values in CMakeLists.txt |
| tree-sitter-rust | v0.23.3 | MIT (`tree_sitter/grammars/rust/LICENSE`) | `tree_sitter/grammars/rust/src/{parser.c,scanner.c,tree_sitter/parser.h}` | full values in CMakeLists.txt |
| tree-sitter-cpp | v0.23.4 | MIT (`tree_sitter/grammars/cpp/LICENSE`) | `tree_sitter/grammars/cpp/src/{parser.c,scanner.c,tree_sitter/parser.h}` | full values in CMakeLists.txt |

## License Files

Each vendored library ships its upstream license text next to its sources. The
license files are documentation only; they are not compiled and are not part of the
SHA-256 verification table.

| LICENSE file | License | Copyright |
|---|---|---|
| `nlohmann/LICENSE` | MIT | 2013-2025 Niels Lohmann |
| `stb/LICENSE` | Public Domain (Unlicense) / MIT dual, ALT A = MIT, ALT B = Public Domain | 2017 Sean Barrett |
| `miniz/LICENSE` | MIT | 2013-2014 RAD Game Tools and Valve Software; 2010-2014 Rich Geldreich and Tenacious Software LLC |
| `tree_sitter/LICENSE` | MIT | 2018-2024 Max Brunsfeld (tree-sitter v0.25.3) |
| `tree_sitter/grammars/typescript/LICENSE` | MIT | 2017 Max Brunsfeld |
| `tree_sitter/grammars/javascript/LICENSE` | MIT | 2014 Max Brunsfeld |
| `tree_sitter/grammars/python/LICENSE` | MIT | 2016 Max Brunsfeld |
| `tree_sitter/grammars/go/LICENSE` | MIT | 2014 Max Brunsfeld |
| `tree_sitter/grammars/rust/LICENSE` | MIT | 2017 Maxim Sokolov |
| `tree_sitter/grammars/cpp/LICENSE` | MIT | 2014 Max Brunsfeld |

## Upstream Origins

- nlohmann/json: https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp (MIT, see `nlohmann/LICENSE`)
- stb: https://github.com/nothings/stb (pinned commit above; `stb_image_resize2.h` fetched from `deprecated/` at that commit; dual Public Domain / MIT, see `stb/LICENSE`)
- miniz: https://github.com/richgel999/miniz (tag 3.0.2; MIT, see `miniz/LICENSE`)
- tree-sitter: https://github.com/tree-sitter/tree-sitter (tag v0.25.3, ABI 14–15; MIT, see `tree_sitter/LICENSE`)
- grammars: `tree-sitter/tree-sitter-{typescript,javascript,python,go,rust,cpp}` at the pinned tags above (MIT, see each grammar's `LICENSE`)

## Guardrails

- `TREE_SITTER_LANGUAGE_VERSION` (15) / `TREE_SITTER_MIN_COMPATIBLE_LANGUAGE_VERSION` (13) must cover every
  grammar's `LANGUAGE_VERSION`; asserted at startup via `ts_language_version()`.
- **CRITICAL**: both `typescript/src/scanner.c` and `tsx/src/scanner.c` do `#include "../../common/scanner.h"`.
  Include dirs MUST contain both `third_party/tree_sitter/core/lib/include` AND `third_party/tree_sitter/core/lib/src`
  (required by `lib.c`), plus each grammar's `src/` and `typescript/common/`.
- stb implementations compile ONLY in `native/src/vision/stb_impl.cpp` with `STBI_NO_STDIO` and `/W0` / `-w`.
- Grammars compile with `/W0` / `-w` and `/utf-8`.
