#!/bin/sh
# Validate the installed base toolchain before falling back to the pinned producer.
set -eu
cache_only=false
if [ "${1:-}" = --cache-only ]; then
    cache_only=true
    shift
fi
if [ "$#" -ne 0 ]; then
    printf '%s\n' 'Usage: build-macos-native-deps.sh [--cache-only]' >&2
    exit 2
fi
cd "$(dirname "$0")/.."
root=$(pwd -P)
scratch=$(mktemp -d "${TMPDIR:-/tmp}/dunlin-native-cache.XXXXXXXX")
trap 'if [ -e "$scratch/cache" ]; then unlink "$scratch/cache"; fi; rmdir "$scratch"' EXIT
xcrun clang -std=c11 -D_DARWIN_C_SOURCE -O2 -Wall -Wextra -Werror \
    scripts/macos-native-cache.c -lsqlite3 -framework CoreFoundation -o "$scratch/cache" >&2
sdk=$(xcrun --show-sdk-version)
compiler=$(xcrun clang --version)
compiler=${compiler%%'
'*}

if "$scratch/cache" "$root" "$sdk" "$compiler"; then
    exit 0
else
    status=$?
fi
if [ "$status" -ne 3 ] || "$cache_only"; then
    exit "$status"
fi
python3 -B scripts/build-macos-deps.py >/dev/null
"$scratch/cache" "$root" "$sdk" "$compiler"
