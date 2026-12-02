#!/bin/sh
# Compile in private scratch so concurrent signing checks share no output.
set -eu
source_dir=$(dirname "$0")
scratch=$(mktemp -d "${TMPDIR:-/tmp}/dunlin-helper-runtime.XXXXXXXX") || exit 2
trap 'if [ -e "$scratch/runtime" ]; then unlink "$scratch/runtime"; fi; rmdir "$scratch"' EXIT
xcrun clang -std=c11 -D_DARWIN_C_SOURCE -O2 -Wall -Wextra -Werror \
    "$source_dir/macos-helper-runtime.c" -o "$scratch/runtime" </dev/null || exit 2
"$scratch/runtime"
