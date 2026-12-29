#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 2 ]]; then
    echo "Usage: ./UpdateDump.sh <UEDumper folder> <game executable> [more UEDumperCLI dump options]" >&2
    exit 1
fi

commandLine="$1/UEDumperCLI"
process="$2"
shift 2

outputFolder="Dumps/${process%.exe}-$(date +%Y-%m-%d)"

"$commandLine" dump --process "$process" --save-config --all --output "$outputFolder" "$@"

echo "Wrote $outputFolder"
