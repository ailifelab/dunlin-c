#!/bin/sh
# Xcode and standalone Command share the host source gate.
set -eu
cd "$(dirname "$0")/.."
scratch=$(mktemp -d "${TMPDIR:-/tmp}/dunlin-macos-api-gate.XXXXXXXX")
trap 'if [ -e "$scratch/check" ]; then unlink "$scratch/check"; fi; rmdir "$scratch"' EXIT
xcrun clang -std=c11 -D_DARWIN_C_SOURCE -O2 -Wall -Wextra -Werror \
    scripts/check-macos-deprecated-apis.c -framework CoreFoundation -o "$scratch/check"
"$scratch/check"
