#!/usr/bin/env bash
# POSIX sibling of tools/build_native.bat. Keep subcommands and flags in sync.
set -euo pipefail

cd "$(dirname "$0")/.."

usage() {
  cat <<'EOF'
usage: tools/build_native.sh [ci] [build|configure|test|deps]

  (no subcommand)  same as build
  build            configure if native/build is missing, then build
  configure        cmake -S native -B native/build -G Ninja -DCMAKE_BUILD_TYPE=Release
  test             ctest --test-dir native/build --output-on-failure
  deps             shared library dependencies of the binary
                     Linux:  ldd native/build/vibezoo
                     macOS:  otool -L native/build/vibezoo
  ci               first-arg prefix: configure with
                     -DVIBEZOO_WARNINGS_AS_ERRORS=ON (mirrors CI usage)

POSIX output binary: native/build/vibezoo (no .exe; see build_native.bat on Windows).
CC/CXX are honored when set in the environment; otherwise clang/clang++ is
preferred over gcc/g++, and the pick is printed.
EOF
}

WARNINGS=0
EXTRA_CMAKE_ARGS=""
if [ "${1:-}" = "ci" ]; then
  WARNINGS=1
  EXTRA_CMAKE_ARGS="-DVIBEZOO_WARNINGS_AS_ERRORS=ON"
  shift
fi

CMD="${1:-build}"

pick_compiler() {
  if [ -z "${CC:-}" ]; then
    if command -v clang >/dev/null 2>&1; then
      CC=clang
    elif command -v gcc >/dev/null 2>&1; then
      CC=gcc
    else
      echo "[build_native] No C compiler found (clang/gcc) and CC is not set." >&2
      exit 1
    fi
  fi
  if [ -z "${CXX:-}" ]; then
    if command -v clang++ >/dev/null 2>&1; then
      CXX=clang++
    elif command -v g++ >/dev/null 2>&1; then
      CXX=g++
    else
      echo "[build_native] No C++ compiler found (clang++/g++) and CXX is not set." >&2
      exit 1
    fi
  fi
  export CC CXX
  echo "[build_native] Using CC=$CC CXX=$CXX"
}

configure() {
  pick_compiler
  echo "[build_native] cmake -S native -B native/build -G Ninja -DCMAKE_BUILD_TYPE=Release ${EXTRA_CMAKE_ARGS}"
  # shellcheck disable=SC2086  # EXTRA_CMAKE_ARGS is a fixed, space-free flag list
  cmake -S native -B native/build -G Ninja -DCMAKE_BUILD_TYPE=Release ${EXTRA_CMAKE_ARGS}
}

case "$CMD" in
  configure)
    configure
    ;;
  build)
    if [ ! -d native/build ] || [ "$WARNINGS" = "1" ]; then
      configure
    fi
    cmake --build native/build --parallel
    ;;
  test)
    ctest --test-dir native/build --output-on-failure
    ;;
  deps)
    case "$(uname -s)" in
      Linux)
        ldd native/build/vibezoo
        ;;
      Darwin)
        otool -L native/build/vibezoo
        ;;
      *)
        echo "[build_native] deps: unsupported OS '$(uname -s)' (need Linux ldd or macOS otool)." >&2
        exit 1
        ;;
    esac
    ;;
  -h|--help|help)
    usage
    ;;
  *)
    echo "[build_native] Unknown subcommand: $CMD" >&2
    usage >&2
    exit 1
    ;;
esac
