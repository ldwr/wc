#!/usr/bin/env sh
# Universal build script for the W compiler (wc) on Linux / macOS / POSIX shells.
set -eu

SCRIPT_DIR=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH='' cd -- "$SCRIPT_DIR/.." && pwd)

BUILD_TYPE="RelWithDebInfo"
BUILD_DIR="build"
GENERATOR=""
COMPILER=""
JOBS=""
CLEAN=0
RUN_TESTS=0
SANITIZERS=0

usage() {
    cat <<'EOF'
Usage: ./tools/build.sh [options]

Options:
  --debug               Build with Debug configuration
  --release             Build with Release configuration
  --build-type <type>   Debug, Release, RelWithDebInfo (default), MinSizeRel
  --build-dir <dir>     Build directory relative to repo root (default: build)
  -G, --generator <g>   Explicit CMake generator (auto-uses Ninja if available)
  --cc <compiler>       Explicit C compiler (otherwise uses CC env var or default)
  -j, --jobs <n>        Parallel build jobs (default: auto)
  --clean               Remove build directory before configuring
  --test                Run the CTest suite after building
  --sanitizers          Enable ASan/UBSan (-DWC_ENABLE_SANITIZERS=ON)
  -h, --help            Show this help message
EOF
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --debug)
            BUILD_TYPE="Debug"
            shift
            ;;
        --release)
            BUILD_TYPE="Release"
            shift
            ;;
        --build-type)
            BUILD_TYPE="$2"
            shift 2
            ;;
        --build-dir)
            BUILD_DIR="$2"
            shift 2
            ;;
        -G|--generator)
            GENERATOR="$2"
            shift 2
            ;;
        --cc)
            COMPILER="$2"
            shift 2
            ;;
        -j|--jobs)
            JOBS="$2"
            shift 2
            ;;
        --clean)
            CLEAN=1
            shift
            ;;
        --test)
            RUN_TESTS=1
            shift
            ;;
        --sanitizers)
            SANITIZERS=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            printf 'wc build: unknown option: %s\n\n' "$1" >&2
            usage >&2
            exit 1
            ;;
    esac
done

if ! command -v cmake >/dev/null 2>&1; then
    printf 'wc build: cmake was not found in PATH. Please install CMake 4.0+.\n' >&2
    exit 1
fi

case "$BUILD_DIR" in
    /*) BUILD_PATH="$BUILD_DIR" ;;
    *)  BUILD_PATH="$REPO_ROOT/$BUILD_DIR" ;;
esac

if [ "$CLEAN" -eq 1 ] && [ -d "$BUILD_PATH" ]; then
    printf '[wc] Cleaning %s...\n' "$BUILD_PATH"
    rm -rf "$BUILD_PATH"
fi

set -- -S "$REPO_ROOT" -B "$BUILD_PATH" "-DCMAKE_BUILD_TYPE=$BUILD_TYPE"

if [ -n "$GENERATOR" ]; then
    set -- "$@" -G "$GENERATOR"
elif [ ! -f "$BUILD_PATH/CMakeCache.txt" ] && command -v ninja >/dev/null 2>&1; then
    set -- "$@" -G Ninja
fi

if [ -n "$COMPILER" ]; then
    set -- "$@" "-DCMAKE_C_COMPILER=$COMPILER"
fi

if [ "$SANITIZERS" -eq 1 ]; then
    set -- "$@" -DWC_ENABLE_SANITIZERS=ON
else
    set -- "$@" -DWC_ENABLE_SANITIZERS=OFF
fi

printf '[wc] Configuring (%s)...\n' "$BUILD_TYPE"
cmake "$@"

printf '[wc] Building...\n'
if [ -n "$JOBS" ]; then
    cmake --build "$BUILD_PATH" --parallel "$JOBS"
else
    cmake --build "$BUILD_PATH" --parallel
fi

if [ "$RUN_TESTS" -eq 1 ]; then
    if ! command -v ctest >/dev/null 2>&1; then
        printf 'wc build: ctest was not found in PATH.\n' >&2
        exit 1
    fi
    printf '[wc] Running tests...\n'
    ctest --test-dir "$BUILD_PATH" --output-on-failure
fi

printf '[wc] Done.\n'
