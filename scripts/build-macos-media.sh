#!/bin/sh
# Reuse an existing pinned private libcurl build. The original builder handles cold builds.
set -eu
cache_only=false
if [ "${1:-}" = --cache-only ]; then
    cache_only=true
    shift
fi
if [ "$#" -ne 1 ]; then
    printf '%s\n' 'Usage: build-macos-media.sh [--cache-only] VERIFIED_JSON_C_PREFIX' >&2
    exit 2
fi
json_c=$1
cd "$(dirname "$0")/.."
root=$(pwd -P)

scratch=$(mktemp -d "${TMPDIR:-/tmp}/dunlin-media-cache.XXXXXXXX")
trap 'if [ -e "$scratch/cache" ]; then unlink "$scratch/cache"; fi; rmdir "$scratch"' EXIT
xcrun clang -std=c11 -D_DARWIN_C_SOURCE -O2 -Wall -Wextra -Werror \
    -I"$json_c/include" scripts/macos-media-cache.c "$json_c/lib/libjson-c.a" \
    -framework CoreFoundation -o "$scratch/cache" >&2

if "$scratch/cache" "$root"; then
    exit 0
else
    status=$?
fi
if [ "$status" -ne 3 ] || "$cache_only"; then
    exit "$status"
fi
python3 -B scripts/build-media-curl.py >/dev/null
"$scratch/cache" "$root"
