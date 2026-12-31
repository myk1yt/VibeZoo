cmake_minimum_required(VERSION 3.24)
project(vibezoo VERSION 0.17.0 LANGUAGES C CXX)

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
  string(TOLOWER "${actual}" actual)
  if(NOT "${actual}" STREQUAL "${expected_sha256}")
    message(FATAL_ERROR "SHA-256 mismatch for ${path}\n  expected: ${expected_sha256}\n  actual:   ${actual}\n  source:   ${upstream}")
  endif()
endfunction()

set(_TP "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
set(_UP "https://github.com/tree-sitter/tree-sitter/archive/refs/tags/v0.25.3.tar.gz")

# nlohmann/json 3.12.0 (byte-identical to Crow Memory vendored copy)
vibezoo_verify_vendored_file("${_TP}/nlohmann/json.hpp"
  "aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63"
  "https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp")

# stb (nothings/stb commit 21866938dc8288aec83f31bb02e655a0d3847cd7)
vibezoo_verify_vendored_file("${_TP}/stb/stb_image.h"
  "dfc2aadda6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020"
  "https://github.com/nothings/stb")
vibezoo_verify_vendored_file("${_TP}/stb/stb_image_resize2.h"
  "771c1eb7193fe0682f7cadd6040e906ce625d32cba311e2274c6b09a2875179e"
  "https://github.com/nothings/stb (deprecated/stb_image_resize2.h)")
vibezoo_verify_vendored_file("${_TP}/stb/stb_image_write.h"
  "5d89edc8bffd848f3e138b2a1dbec67aadbed591894bde16ade7c83dc233af9b"
  "https://github.com/nothings/stb")

# miniz 3.0.2
vibezoo_verify_vendored_file("${_TP}/miniz/miniz.c"
  "d8b837863cc6536a270751893a9778c4241467d8906719ae6cb787a62fa797bc"
  "https://github.com/richgel999/miniz (3.0.2)")
vibezoo_verify_vendored_file("${_TP}/miniz/miniz.h"
  "8033197e77c9567de66425939ab6164405e54aa3c60acf9312905d32c8cddc03"
  "https://github.com/richgel999/miniz (3.0.2)")

# tree-sitter core v0.25.3 (complete lib/src snapshot)
vibezoo_verify_vendored_file("${_TP}/tree_sitter/core/lib/include/tree_sitter/api.h"
  "a363e2f2120178702374d8e34f8af9d3b7b2124a2c9e0cc33e57ded13db59b48" "${_UP}")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/core/lib/src/lib.c"
  "6bca070a6a70740c8e8af244af8a7311dbea09fbb60372376f5260facaf785f0" "${_UP}")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/core/lib/src/parser.c"
  "27737a8b41c0a75430d8226faabf3f72d8bf422835ca2300cbf95789e185a5ce" "${_UP}")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/core/lib/src/lexer.c"
  "56a418eb47351b85d8f73729fa756765e2d9b3c6873d6be8f240a2e7fad22431" "${_UP}")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/core/lib/src/node.c"
  "bfe9c7867881142600ad48570ef345dbb2b25319e61e1e08c7a15cc519dcb6a6" "${_UP}")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/core/lib/src/language.c"
  "52bc642d7a5e944c30daa9e4e5a78150105ebde5bde90167adb64b8928bbe37d" "${_UP}")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/core/lib/src/query.c"
  "3e191a7c686144dd802af0feeecc0a69f96a921b18d55a545d72892d0d5fb6c1" "${_UP}")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/core/lib/src/stack.c"
  "6c82df33cdf4bd197e9ec83334ae64d5c40a6692806fa01331a5dda4913979c6" "${_UP}")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/core/lib/src/subtree.c"
  "ff23ad91856c1e7d00e4eaff31233d22cb7a0e29fb722e07b7dff0c0d7d160d8" "${_UP}")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/core/lib/src/tree.c"
  "ef55fd2d34daad7e43605ba0469f6c67a9afb31963077e9c73f2fb0478e254bb" "${_UP}")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/core/lib/src/tree_cursor.c"
  "91ab60b448c2bffefe224321c7d31fd4016218a027af55b15f2aacafe8d722b9" "${_UP}")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/core/lib/src/wasm_store.c"
  "1e737648689763de0294acc753ba22166365a8786a900d846856887aabd7772c" "${_UP}")

# tree-sitter grammars (pinned tags; see third_party/README.md)
set(_GH "https://github.com/tree-sitter")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/grammars/typescript/common/scanner.h"
  "da66ef2bd14a3f7ea743e25ba068c6c9aae2c3509db200ff80c4a0e6116e564c" "${_GH}/tree-sitter-typescript (v0.23.2)")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/grammars/typescript/typescript/src/parser.c"
  "74fe453edd70f4eae9af0a1050cbd7943d8971d59165b6aaebbaa0a0b716d1aa" "${_GH}/tree-sitter-typescript (v0.23.2)")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/grammars/typescript/typescript/src/scanner.c"
  "9125013b42cb888379d9be909f1d73dfb75a37626c2cdbf4122718a2b431a6d3" "${_GH}/tree-sitter-typescript (v0.23.2)")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/grammars/typescript/tsx/src/parser.c"
  "1902cb53fa7ff5179df89b2eea863165e84c8cc866226419dc26921d8c055885" "${_GH}/tree-sitter-typescript (v0.23.2)")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/grammars/typescript/tsx/src/scanner.c"
  "d563cd30b2f39718c9ae4292795c5ce03a2ad01954ba3a86ef84c2781a736673" "${_GH}/tree-sitter-typescript (v0.23.2)")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/grammars/javascript/src/parser.c"
  "1150721590eca3c7b6623c7dc3498184f3e22c5d895a08b4806ebf5804f817c3" "${_GH}/tree-sitter-javascript (v0.23.1)")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/grammars/javascript/src/scanner.c"
  "b3d3f64284d97bf80749c026862427782cf7ecc0b7dc094e6698ab311c9a42c7" "${_GH}/tree-sitter-javascript (v0.23.1)")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/grammars/python/src/parser.c"
  "5df63395433197cb65168e95f5ce705cb1dd4c12a11a85020755a5c4b8b55c21" "${_GH}/tree-sitter-python (v0.23.6)")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/grammars/python/src/scanner.c"
  "411b2357bc1286b171fd042ccb0f640109074cc341d3cd78b5628144887f7ab8" "${_GH}/tree-sitter-python (v0.23.6)")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/grammars/go/src/parser.c"
  "3e412fb341a5ccb20455b34a8e3c1068cc064bd044146255fd47442458f5d575" "${_GH}/tree-sitter-go (v0.23.4)")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/grammars/rust/src/parser.c"
  "b67707ca953cd6a3070d4b5277a5095477904877fb03f08bb177e9d0dca0dbad" "${_GH}/tree-sitter-rust (v0.23.3)")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/grammars/rust/src/scanner.c"
  "77faa4943da96dcb17d9c2a735bdbf7702287b52a1d2971117b167e47e318620" "${_GH}/tree-sitter-rust (v0.23.3)")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/grammars/cpp/src/parser.c"
  "2a35a43b4af6c9f7b69624ac00c2c50808912591450dc79c05dea03ac1bae814" "${_GH}/tree-sitter-cpp (v0.23.4)")
vibezoo_verify_vendored_file("${_TP}/tree_sitter/grammars/cpp/src/scanner.c"
  "cf60387d290271f4d2fb558d0569b2b9ef879cb72206a9df5cc73b0b1a4b20ff" "${_GH}/tree-sitter-cpp (v0.23.4)")

# ---------------------------------------------------------------------------
# Vendored static libraries (ZERO sqlite3)
# ---------------------------------------------------------------------------

# lib.c is the amalgamated translation unit: it #includes all other lib/src .c
# files, so ONLY lib.c may be compiled.
add_library(vibezoo_tree_sitter STATIC "${_TP}/tree_sitter/core/lib/src/lib.c")
target_include_directories(vibezoo_tree_sitter PUBLIC
  "${_TP}/tree_sitter/core/lib/include"
  "${_TP}/tree_sitter/core/lib/src")
if(MSVC)
  target_compile_options(vibezoo_tree_sitter PRIVATE /W0 /utf-8)
else()
  target_compile_options(vibezoo_tree_sitter PRIVATE -w)
endif()

# Each grammar is its OWN target: every grammar vendors its own
# tree_sitter/parser.h (+alloc.h/array.h), so mixing include dirs would let
# the first grammar's parser.h shadow all others.
function(vibezoo_add_grammar target)
  cmake_parse_arguments(G "" "" "SRCS;INCLUDES" ${ARGN})
  add_library(${target} STATIC ${G_SRCS})
  target_include_directories(${target} PUBLIC
    "${_TP}/tree_sitter/core/lib/include"
    ${G_INCLUDES})
  if(MSVC)
    target_compile_options(${target} PRIVATE /W0 /utf-8)
  else()
    target_compile_options(${target} PRIVATE -w)
  endif()
endfunction()

vibezoo_add_grammar(vibezoo_g_typescript
  SRCS "${_TP}/tree_sitter/grammars/typescript/typescript/src/parser.c"
       "${_TP}/tree_sitter/grammars/typescript/typescript/src/scanner.c"
  INCLUDES "${_TP}/tree_sitter/grammars/typescript/common"
           "${_TP}/tree_sitter/grammars/typescript/typescript/src")
vibezoo_add_grammar(vibezoo_g_tsx
  SRCS "${_TP}/tree_sitter/grammars/typescript/tsx/src/parser.c"
       "${_TP}/tree_sitter/grammars/typescript/tsx/src/scanner.c"
  INCLUDES "${_TP}/tree_sitter/grammars/typescript/common"
           "${_TP}/tree_sitter/grammars/typescript/tsx/src")
vibezoo_add_grammar(vibezoo_g_javascript
  SRCS "${_TP}/tree_sitter/grammars/javascript/src/parser.c"
       "${_TP}/tree_sitter/grammars/javascript/src/scanner.c"
  INCLUDES "${_TP}/tree_sitter/grammars/javascript/src")
vibezoo_add_grammar(vibezoo_g_python
  SRCS "${_TP}/tree_sitter/grammars/python/src/parser.c"
       "${_TP}/tree_sitter/grammars/python/src/scanner.c"
  INCLUDES "${_TP}/tree_sitter/grammars/python/src")
vibezoo_add_grammar(vibezoo_g_go
  SRCS "${_TP}/tree_sitter/grammars/go/src/parser.c"
  INCLUDES "${_TP}/tree_sitter/grammars/go/src")
vibezoo_add_grammar(vibezoo_g_rust
  SRCS "${_TP}/tree_sitter/grammars/rust/src/parser.c"
       "${_TP}/tree_sitter/grammars/rust/src/scanner.c"
  INCLUDES "${_TP}/tree_sitter/grammars/rust/src")
vibezoo_add_grammar(vibezoo_g_cpp
  SRCS "${_TP}/tree_sitter/grammars/cpp/src/parser.c"
       "${_TP}/tree_sitter/grammars/cpp/src/scanner.c"
  INCLUDES "${_TP}/tree_sitter/grammars/cpp/src")

add_library(vibezoo_miniz STATIC
  "${_TP}/miniz/miniz.c"
  "${_TP}/miniz/miniz_tdef.c"
  "${_TP}/miniz/miniz_tinfl.c"
  "${_TP}/miniz/miniz_zip.c")
target_include_directories(vibezoo_miniz PUBLIC "${_TP}/miniz")
if(MSVC)
  target_compile_options(vibezoo_miniz PRIVATE /W0)
else()
  target_compile_options(vibezoo_miniz PRIVATE -w)
endif()

# stb implementation TU: its own OBJECT library with /W0 (silences
# third-party warnings per blueprint §2.2 without a D9025 /W4->/W0 override
# warning on the command line).
add_library(vibezoo_stb OBJECT src/vision/stb_impl.cpp)
target_include_directories(vibezoo_stb PRIVATE src "${_TP}")
if(MSVC)
  target_compile_options(vibezoo_stb PRIVATE /W0 /utf-8)
else()
  target_compile_options(vibezoo_stb PRIVATE -w)
endif()

# ---------------------------------------------------------------------------
# First-party C++20 targets
# ---------------------------------------------------------------------------

# Phase-1 sources. Append later-phase tool files (ast/, vision/, web/,
# install/, cli/) to this list; vendored libraries above stay untouched.
set(VIBEZOO_SOURCES
  src/main.cpp
  src/settings.cpp
  src/platform/platform_doctor.cpp
  src/platform/debug_log.cpp
  src/platform/crypto_hash.cpp
  src/platform/process.cpp
  src/platform/i18n.cpp
  src/storage/error_registry.cpp
  src/storage/ipc_state.cpp
  src/mcp/mcp_stdio.cpp
  src/mcp/tool_schemas.cpp
  src/tools/tool_common.cpp
  src/vision/ssa_engine.cpp
  src/vision/ocr_engine.cpp
  src/vision/doc_extractor.cpp
  src/web/http_client.cpp
  src/web/http_client_win32.cpp
  src/web/http_client_posix.cpp
  src/web/charset.cpp
  src/web/html_markdown.cpp
  src/ast/ast_engine.cpp
  src/ast/import_resolver.cpp
  src/ast/workspace_walker.cpp
  src/tools/tool_code_graph.cpp
  src/tools/tool_refactor.cpp
  src/tools/tool_audit.cpp
  src/tools/tool_whiteboard.cpp
  src/tools/tool_inspect_file.cpp
  src/tools/tool_web.cpp
  src/install/installer.cpp
  src/install/path_ops.cpp
  src/install/path_env.cpp
  src/install/modes_yaml.cpp
  src/cli/config.cpp
  src/cli/doctor.cpp
  src/cli/cli_helpers.cpp
)

# ---------------------------------------------------------------------------
# Phase 4: vibezoo_mode.yaml custom-modes template verification (B11, §7.4)
# Single source of truth: native/adapters/vibezoo_mode.yaml, embedded verbatim
# into src/install/templates_embedded.hpp. Configure aborts on dead legacy
# references, non-schema fields, or invalid/duplicate slugs.
# ---------------------------------------------------------------------------
set(_vz_modes_yaml "${CMAKE_CURRENT_SOURCE_DIR}/adapters/vibezoo_mode.yaml")
if(NOT EXISTS "${_vz_modes_yaml}")
  message(FATAL_ERROR "Custom modes template missing: ${_vz_modes_yaml}")
endif()
file(READ "${_vz_modes_yaml}" _vz_modes_text)
foreach(_vz_forbidden "find_bugs" "shortDescription:" "- browser")
  string(FIND "${_vz_modes_text}" "${_vz_forbidden}" _vz_pos)
  if(NOT _vz_pos EQUAL -1)
    message(FATAL_ERROR "vibezoo_mode.yaml contains forbidden legacy pattern '${_vz_forbidden}' (B11)")
  endif()
endforeach()
string(REGEX MATCHALL "slug: [A-Za-z0-9_-]+" _vz_slug_lines "${_vz_modes_text}")
list(LENGTH _vz_slug_lines _vz_slug_count)
if(NOT _vz_slug_count EQUAL 6)
  message(FATAL_ERROR "vibezoo_mode.yaml must define exactly 6 unquoted `slug: <name>` lines, found ${_vz_slug_count}")
endif()
set(_vz_slugs "")
foreach(_vz_line IN LISTS _vz_slug_lines)
  string(REGEX REPLACE "^slug: " "" _vz_slug "${_vz_line}")
  string(STRIP "${_vz_slug}" _vz_slug)
  if(NOT _vz_slug MATCHES "^[a-zA-Z0-9-]+$")
    message(FATAL_ERROR "vibezoo_mode.yaml has invalid slug '${_vz_slug}' (must match ^[a-zA-Z0-9-]+$)")
  endif()
  list(APPEND _vz_slugs "${_vz_slug}")
endforeach()
foreach(_vz_required "orchestrator-crow" "project-research" "architect" "code" "debug" "ask")
  list(FIND _vz_slugs "${_vz_required}" _vz_idx)
  if(_vz_idx EQUAL -1)
    message(FATAL_ERROR "vibezoo_mode.yaml is missing required VibeZoo mode slug '${_vz_required}'")
  endif()
endforeach()

# Embedded template must stay byte-identical to the adapter YAML (adjacent
# raw-string literals are concatenated: MSVC caps one literal at 16380 bytes).
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/install/templates_embedded.hpp" _vz_embedded)
set(_vz_embedded_body "")
set(_vz_embedded_rest "${_vz_embedded}")
while(TRUE)
  string(FIND "${_vz_embedded_rest}" "R\"VZYAML(" _vz_open)
  if(_vz_open EQUAL -1)
    break()
  endif()
  string(FIND "${_vz_embedded_rest}" ")VZYAML\"" _vz_close)
  if(_vz_close EQUAL -1)
    message(FATAL_ERROR "templates_embedded.hpp has an unterminated R\"VZYAML(...)VZYAML\" block")
  endif()
  math(EXPR _vz_body_start "${_vz_open} + 9")  # skip R"VZYAML( (9 chars)
  math(EXPR _vz_body_len "${_vz_close} - ${_vz_body_start}")
  string(SUBSTRING "${_vz_embedded_rest}" ${_vz_body_start} ${_vz_body_len} _vz_chunk)
  string(APPEND _vz_embedded_body "${_vz_chunk}")
  math(EXPR _vz_next "${_vz_close} + 8")  # skip )VZYAML" (8 chars)
  string(SUBSTRING "${_vz_embedded_rest}" ${_vz_next} -1 _vz_embedded_rest)
endwhile()
if(NOT _vz_embedded_body STREQUAL _vz_modes_text)
  message(FATAL_ERROR "templates_embedded.hpp drifted from native/adapters/vibezoo_mode.yaml; regenerate the raw strings")
endif()

# ---------------------------------------------------------------------------
# Embedded search-tool-discipline skill (MCP resource). Single source of truth:
# native/resources/skills/search-tool-discipline/SKILL.md, embedded verbatim
# into src/mcp/skill_embedded.hpp and exposed read-only as
# skill://search-tool-discipline/SKILL.md. Configure aborts on content drift
# or if the source file's SHA-256 leaves the pinned spec value.
# ---------------------------------------------------------------------------
set(_vz_skill_md "${CMAKE_CURRENT_SOURCE_DIR}/resources/skills/search-tool-discipline/SKILL.md")
if(NOT EXISTS "${_vz_skill_md}")
  message(FATAL_ERROR "search-tool-discipline skill missing: ${_vz_skill_md}")
endif()
file(READ "${_vz_skill_md}" _vz_skill_text)
file(SHA256 "${_vz_skill_md}" _vz_skill_hash)
if(NOT _vz_skill_hash STREQUAL "45bbf78653c666ea00d68df448fa444fd851379d53b1065c80b8c048d13c6061")
  message(FATAL_ERROR "search-tool-discipline SKILL.md SHA-256 drifted (${_vz_skill_hash}); update the pinned hash and re-verify")
endif()
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/mcp/skill_embedded.hpp" _vz_skill_embedded)
string(FIND "${_vz_skill_embedded}" "R\"VZSKILL(" _vz_sk_open)
string(FIND "${_vz_skill_embedded}" ")VZSKILL\"" _vz_sk_close)
if(_vz_sk_open EQUAL -1 OR _vz_sk_close EQUAL -1 OR _vz_sk_close LESS _vz_sk_open)
  message(FATAL_ERROR "skill_embedded.hpp has an unterminated R\"VZSKILL(...)VZSKILL\" block")
endif()
math(EXPR _vz_sk_body_start "${_vz_sk_open} + 10")  # skip R"VZSKILL( (10 chars)
math(EXPR _vz_sk_body_len "${_vz_sk_close} - ${_vz_sk_body_start}")
string(SUBSTRING "${_vz_skill_embedded}" ${_vz_sk_body_start} ${_vz_sk_body_len} _vz_sk_body)
if(NOT _vz_sk_body STREQUAL _vz_skill_text)
  message(FATAL_ERROR "skill_embedded.hpp drifted from resources/skills/search-tool-discipline/SKILL.md; regenerate the raw string")
endif()
if(WIN32)
  list(APPEND VIBEZOO_SOURCES src/platform/platform_win32.cpp)
else()
  list(APPEND VIBEZOO_SOURCES src/platform/platform_posix.cpp)
endif()

if(MSVC)
  add_compile_options(/W4 /permissive- /utf-8 /fp:precise /Zc:__cplusplus /Zc:preprocessor /EHsc)
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
  # Whole-program optimization (LTCG + OPT:REF/ICF) shrinks the static binary
  # to ~10.14 MiB with 7 Tree-sitter grammars, 20 locale catalogs, and the
  # vendored vision/HTTP stacks linked in (FIX-087 budget note).
  add_compile_options($<$<CONFIG:Release>:/GL>)
  add_link_options($<$<CONFIG:Release>:/LTCG> $<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)
else()
  add_compile_options(-Wall -Wextra -Wpedantic -ffp-contract=off -fno-fast-math)
endif()
if(VIBEZOO_WARNINGS_AS_ERRORS)
  if(MSVC)
    add_compile_options(/WX)
  else()
    add_compile_options(-Werror)
  endif()
endif()

add_library(vibezoo_core INTERFACE)
target_include_directories(vibezoo_core INTERFACE src "${_TP}")

add_executable(vibezoo ${VIBEZOO_SOURCES} $<TARGET_OBJECTS:vibezoo_stb>)
if(WIN32)
  target_sources(vibezoo PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/vibezoo.manifest")
endif()

target_link_libraries(vibezoo PRIVATE
  vibezoo_core vibezoo_tree_sitter
  vibezoo_g_typescript vibezoo_g_tsx vibezoo_g_javascript
  vibezoo_g_python vibezoo_g_go vibezoo_g_rust vibezoo_g_cpp
  vibezoo_miniz)

if(WIN32)
  target_link_libraries(vibezoo PRIVATE winhttp ws2_32 advapi32 shell32 gdi32 user32 crypt32 bcrypt)
elseif(APPLE)
  find_library(_curl_lib curl REQUIRED)
  target_link_libraries(vibezoo PRIVATE ${_curl_lib} iconv
    "-framework CoreGraphics" "-framework CoreFoundation" "-framework Security" "-framework ImageIO")
else()
  find_library(_curl_lib curl REQUIRED)
  target_link_libraries(vibezoo PRIVATE ${_curl_lib} pthread dl)
endif()

if(VIBEZOO_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/native_tests/CMakeLists.txt")
  enable_testing()
  add_subdirectory(native_tests)
endif()
