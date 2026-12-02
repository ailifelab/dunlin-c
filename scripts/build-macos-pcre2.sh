#!/bin/sh
# Select and verify the existing PCRE2 cache before considering the cold builder.
set -eu

cache_only=false
if [ "${1:-}" = --cache-only ]; then
    cache_only=true
    shift
fi
if [ "$#" -ne 1 ]; then
    printf '%s\n' 'Usage: build-macos-pcre2.sh [--cache-only] JSON_C_PREFIX' >&2
    exit 2
fi
json_c=$1
cd "$(dirname "$0")/.."
root=$(pwd -P)

scratch=$(mktemp -d "${TMPDIR:-/tmp}/dunlin-pcre2-cache.XXXXXXXX")
trap 'if [ -e "$scratch/cache" ]; then unlink "$scratch/cache"; fi; rmdir "$scratch"' EXIT
xcrun clang -std=c11 -D_DARWIN_C_SOURCE -O2 -Wall -Wextra -Werror \
    -I"$json_c/include" scripts/macos-pcre2-cache.c "$json_c/lib/libjson-c.a" \
    -framework CoreFoundation -o "$scratch/cache" >&2

sdk=$(xcrun --show-sdk-version)
sdk_path=$(xcrun --show-sdk-path)
clang=$(xcrun --find clang)
compiler=$(xcrun clang --version)
cmake=$(cmake --version)
set -- "$root" "$sdk" "$sdk_path" "$clang" "$compiler" "$cmake"

if "$scratch/cache" "$@"; then
    exit 0
else
    status=$?
fi
if [ "$status" -ne 3 ] || "$cache_only"; then
    exit "$status"
fi

# Only the exact missing-prefix result permits the legacy builder. The verifier
# derives the path itself after the build and ignores the producer's stdout.
python3 -B scripts/build-macos-pcre2.py >/dev/null
"$scratch/cache" "$@"
