#!/bin/sh
set -eu
umask 077
dir=$(mktemp -d "${TMPDIR:-/tmp}/dunlin-q22.XXXXXXXX")
trap 'rm -rf "$dir"' EXIT
export HOME="$dir" TMPDIR="$dir/" ASAN_OPTIONS=halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1
src=dunlin-compact/kernel/kernel.c
flags="-Wall -Wextra -Werror -Iinclude -std=c11 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer"
cc $flags -c "$src" -o "$dir/kernel.o"
cc $flags "$dir/kernel.o" tests/kernel.c -o "$dir/kernel"
"$dir/kernel"
"$dir/kernel" --trace > "$dir/trace"
diff -u tests/cordis/expected.trace "$dir/trace"
echo 'PASS Cordis fixed trace'
for name in teardown lifecycle; do
    c++ $flags -std=c++11 "tests/q22-memory/$name.cpp" "$dir/kernel.o" -o "$dir/$name"
    "$dir/$name"
done
