# native_tests -- Phase 4b 4-tier CTest suite (blueprint §9 Phase 4, §10 Gates 1-4).
#
# Structure: ONE static library `vibezoo_lib` holds every production source
# except main.cpp (the tool TUs carry ToolRegistry static-registration side
# effects, so test executables must link them whole). Each test executable
# links vibezoo_lib + the shared harness.

set(NT_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src")

# VIBEZOO_SOURCES is a normal parent-scope variable (add_subdirectory inherits
# it); its entries are relative to native/, so anchor them here.
set(_vz_lib_sources "")
foreach(_vz_src IN LISTS VIBEZOO_SOURCES)
  list(APPEND _vz_lib_sources "${CMAKE_CURRENT_SOURCE_DIR}/../${_vz_src}")
endforeach()
list(REMOVE_ITEM _vz_lib_sources "${CMAKE_CURRENT_SOURCE_DIR}/../src/main.cpp")
# stb_impl.cpp is compiled by the vibezoo_stb OBJECT library (parent scope);
# link its objects into vibezoo_lib, not as a /W4 source.
list(REMOVE_ITEM _vz_lib_sources "${CMAKE_CURRENT_SOURCE_DIR}/../src/vision/stb_impl.cpp")

add_library(vibezoo_lib STATIC ${_vz_lib_sources} $<TARGET_OBJECTS:vibezoo_stb>)
target_link_libraries(vibezoo_lib PUBLIC
  vibezoo_core vibezoo_tree_sitter
  vibezoo_g_typescript vibezoo_g_tsx vibezoo_g_javascript
  vibezoo_g_python vibezoo_g_go vibezoo_g_rust vibezoo_g_cpp
  vibezoo_miniz)
if(WIN32)
  target_link_libraries(vibezoo_lib PUBLIC
    winhttp ws2_32 advapi32 shell32 gdi32 user32 crypt32 bcrypt)
elseif(APPLE)
  find_library(_vz_curl_lib curl REQUIRED)
  target_link_libraries(vibezoo_lib PUBLIC ${_vz_curl_lib} iconv
    "-framework CoreGraphics" "-framework CoreFoundation" "-framework Security" "-framework ImageIO")
else()
  find_library(_vz_curl_lib curl REQUIRED)
  target_link_libraries(vibezoo_lib PUBLIC ${_vz_curl_lib} pthread dl)
endif()


# ---------------------------------------------------------------------------
# Test executables. VIBEZOO_EXE_PATH (generator expression) lets tests spawn
# the real vibezoo.exe by absolute path without PATH mutation.
# ---------------------------------------------------------------------------
function(vibezoo_add_test_exe exe source_file)
  add_executable(${exe} "${NT_SRC}/${source_file}" "${NT_SRC}/harness.cpp")
  target_link_libraries(${exe} PRIVATE vibezoo_lib)
  target_compile_definitions(${exe} PRIVATE VIBEZOO_EXE_PATH="$<TARGET_FILE:vibezoo>")
  if(WIN32)
    # Same app manifest (UTF-8 codepage, longPathAware, PerMonitorV2 DPI) as vibezoo.exe.
    target_sources(${exe} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../vibezoo.manifest")
  endif()
  if(MSVC)
    target_compile_options(${exe} PRIVATE /utf-8)
  endif()
endfunction()

vibezoo_add_test_exe(tier0_selftest selftest.cpp)
vibezoo_add_test_exe(tier1_functional tier1_functional.cpp)
vibezoo_add_test_exe(tier2_boundaries tier2_boundaries.cpp)
vibezoo_add_test_exe(tier3_cross tier3_cross.cpp)
vibezoo_add_test_exe(tier4_stress tier4_stress.cpp)
vibezoo_add_test_exe(unit_all unit_all.cpp)
vibezoo_add_test_exe(wave3a_regressions wave3a_regressions.cpp)

# Test helper: a fake "planted" tool that writes PLANTED_MARKER.txt when run.
# unit_all copies it next to a workspace as git.exe and asserts it never runs.
add_executable(planted_tool "${NT_SRC}/planted_tool.cpp")
target_compile_definitions(unit_all PRIVATE
  VIBEZOO_PLANTED_TOOL_PATH="$<TARGET_FILE:planted_tool>")

# Test helper: exits at once after spawning a grandchild that keeps stdout
# open (regression guard for ProcessRunner::run join() hangs).
add_executable(grandchild_spawner "${NT_SRC}/grandchild_spawner.cpp")
target_compile_definitions(unit_all PRIVATE
  VIBEZOO_GRANDCHILD_SPAWNER_PATH="$<TARGET_FILE:grandchild_spawner>")

# ---------------------------------------------------------------------------
# ctest registration. ENVIRONMENT gives each test an isolated VIBEZOO_HOME
# under the build tree (file TO_CMAKE_PATH so ctest gets forward slashes);
# at startup every test additionally redirects USERPROFILE/APPDATA/
# VIBEZOO_HOME into its own %TEMP% sandbox (harness isolate_user_env), so no
# test can write into the real user profile. The executable is located via
# the absolute VIBEZOO_EXE_PATH compile definition rather than PATH, because
# PATH values contain ';' which the ENVIRONMENT list syntax cannot carry.
# ---------------------------------------------------------------------------
set(_vz_test_names
  tier0_selftest tier1_functional tier2_boundaries tier3_cross tier4_stress wave3a_regressions
  unit_platform unit_error_registry unit_ast unit_code_graph unit_refactor
  unit_audit unit_whiteboard unit_ssa unit_html_markdown unit_http_ssrf
  unit_installer unit_doctor unit_doc_extractor)

set(_vz_tier_exes
  tier0_selftest tier1_functional tier2_boundaries tier3_cross tier4_stress wave3a_regressions)

foreach(_vz_t IN LISTS _vz_tier_exes)
  add_test(NAME ${_vz_t} COMMAND ${_vz_t})
endforeach()

set(_vz_unit_suites
  platform error_registry ast code_graph refactor audit whiteboard ssa
  html_markdown http_ssrf installer doctor doc_extractor)
foreach(_vz_s IN LISTS _vz_unit_suites)
  add_test(NAME unit_${_vz_s} COMMAND unit_all ${_vz_s})
endforeach()

foreach(_vz_name IN LISTS _vz_test_names)
  file(TO_CMAKE_PATH "${CMAKE_CURRENT_BINARY_DIR}/test_home/${_vz_name}" _vz_home)
  set_tests_properties(${_vz_name} PROPERTIES
    ENVIRONMENT "VIBEZOO_HOME=${_vz_home}"
    TIMEOUT 180)
endforeach()

find_program(VIBEZOO_NODE_EXE node)
if(VIBEZOO_NODE_EXE)
  add_test(NAME gate3_stdio
    COMMAND "${VIBEZOO_NODE_EXE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/gate3_stdio.js"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/..")
  add_test(NAME smoke_whiteboard_file
    COMMAND "${VIBEZOO_NODE_EXE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/smoke_whiteboard_file.js"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/..")
  foreach(_vz_nt IN ITEMS gate3_stdio smoke_whiteboard_file)
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_BINARY_DIR}/test_home/${_vz_nt}" _vz_home)
    set_tests_properties(${_vz_nt} PROPERTIES
      ENVIRONMENT "VIBEZOO_HOME=${_vz_home}"
      TIMEOUT 60)
  endforeach()
endif()
