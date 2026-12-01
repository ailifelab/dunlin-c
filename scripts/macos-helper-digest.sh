#!/bin/sh
# Build a host tool in private scratch so concurrent builds do not share it.
set -eu
source_dir=$(dirname "$0")
scratch=$(mktemp -d "${TMPDIR:-/tmp}/dunlin-helper-digest.XXXXXXXX")
trap 'if [ -e "$scratch/digest" ]; then unlink "$scratch/digest"; fi; rmdir "$scratch"' EXIT
xcrun clang -std=c11 -D_DARWIN_C_SOURCE -O2 -Wall -Wextra -Werror \
    "$source_dir/macos-helper-digest.c" -o "$scratch/digest"
"$scratch/digest" "$@"
