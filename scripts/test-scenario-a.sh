#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
count() { find "$1" -type f \( -name '*.c' -o -name '*.h' \) | wc -l | tr -d ' '; }
printf 'Agent C/H files: %s\nCompact C/H files: %s\n' "$(count dunlin-compact/plugins/agent)" "$(count dunlin-compact)"
printf '%s\n' 'Use an isolated workspace containing 52 Compact sources. Ask the model to read each and report lines and function counts. Verify actual tool receipts and compaction evidence.'
