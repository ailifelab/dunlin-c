#!/bin/sh
# Offline selection for development hosts. Never repair a damaged native cache
# by silently switching to another ABI or invoking a download.
set -eu
cd "$(dirname "$0")/.."
if [ -e build/native-deps/macos26 ] || [ -L build/native-deps/macos26 ]; then
    exec sh scripts/build-macos-native-deps.sh --cache-only
fi
prefix=/opt/homebrew/opt/json-c
scratch=$(mktemp -d "${TMPDIR:-/tmp}/dunlin-json.XXXXXXXX")
trap 'rm -f "$scratch/check"; rmdir "$scratch"' EXIT
if xcrun clang -std=c11 -I"$prefix/include" scripts/macos-json-release.c \
        "$prefix/lib/libjson-c.a" -o "$scratch/check" >&2 && "$scratch/check"; then
    printf '%s\n' "$prefix"
else
    echo 'No usable json-c. Run sh scripts/build-macos-native-deps.sh or set JSON_C_PREFIX to a verified installation.' >&2
    exit 1
fi
