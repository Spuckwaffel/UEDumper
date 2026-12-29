#!/usr/bin/env bash
set -euo pipefail

usage() {
    cat <<EOF
Usage: ./build.sh [debug|release] [options]

Options:
  --windows       Cross-compile the Windows build with MinGW-w64
  --clean         Delete the build cache before configuring
  --fetch-deps    Build the pinned SDL3, FreeType and zlib instead of installed ones
  --jobs N        Parallel jobs (default: 80% of CPU cores)
  -h, --help      Show this help
EOF
}

configuration="release"
platform="linux"
clean=0
fetchDependencies=0
cores=$(nproc)
jobs=$((cores * 8 / 10))
jobs=$((jobs > 0 ? jobs : 1))

while [[ $# -gt 0 ]]; do
    case "$1" in
        debug | release) configuration="$1" ;;
        --windows) platform="windows-mingw" ;;
        --clean) clean=1 ;;
        --fetch-deps) fetchDependencies=1 ;;
        --jobs)
            [[ $# -ge 2 && "$2" =~ ^[1-9][0-9]*$ ]] || { echo "--jobs needs a positive number" >&2; exit 1; }
            jobs="$2"
            shift
            ;;
        -h | --help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 1 ;;
    esac

    shift
done

for tool in cmake ninja; do
    command -v "$tool" >/dev/null || { echo "$tool was not found. Install it and try again." >&2; exit 1; }
done

if [[ "$platform" == "windows-mingw" ]] && ! command -v x86_64-w64-mingw32-g++ >/dev/null; then
    echo "x86_64-w64-mingw32-g++ was not found. Install MinGW-w64 to cross-compile for Windows." >&2
    exit 1
fi

projectDirectory="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
preset="$platform-$configuration"
cacheDirectory="$projectDirectory/Output/Cache/$preset"

cd "$projectDirectory"

if [[ $clean -eq 1 ]]; then
    echo "Removing $cacheDirectory"
    rm -rf "$cacheDirectory"
fi

configureArguments=(--preset "$preset")

if [[ "$platform" == "linux" ]]; then
    configureArguments+=("-DUEDUMPER_FETCH_DEPENDENCIES=$([[ $fetchDependencies -eq 1 ]] && echo ON || echo OFF)")
fi

cmake "${configureArguments[@]}"
cmake --build --preset "$preset" --parallel "$jobs"

outputName="UEDumper"
[[ "$platform" == "windows-mingw" ]] && outputName="UEDumper.exe"

outputPlatform="Linux"
[[ "$platform" == "windows-mingw" ]] && outputPlatform="Windows"

outputConfiguration="Release"
[[ "$configuration" == "debug" ]] && outputConfiguration="Debug"

echo
echo "Built $projectDirectory/Output/$outputPlatform/$outputConfiguration/$outputName"
