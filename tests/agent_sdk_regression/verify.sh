#!/bin/sh
# Run inside an isolated ARM64 test environment after verifying the offline
# bundle. Inputs: trusted SDK directory, new output path in a private parent.
set -eu
umask 077
test "$#" = 2 || { echo "usage: sh verify.sh VERIFIED_SDK NEW_OUTPUT" >&2; exit 2; }
unset CDPATH LD_PRELOAD LD_LIBRARY_PATH CPATH C_INCLUDE_PATH LIBRARY_PATH
unset PYTHONHOME PYTHONPATH PYTHONOPTIMIZE http_proxy https_proxy all_proxy HTTP_PROXY HTTPS_PROXY ALL_PROXY
export PATH=/usr/bin:/bin LC_ALL=C
src=$(cd "$(dirname "$0")" && pwd -P)
sdk=$(cd "$1" && pwd -P)
test "$(uname -m)" = aarch64
mkdir -- "$2"
cd "$2"
mkdir home tmp
export HOME="$PWD/home" TMPDIR="$PWD/tmp" XDG_CONFIG_HOME="$PWD/home" XDG_DATA_HOME="$PWD/home"
ulimit -c 0
for test_name in long eight stream provider; do
    cc -O2 -std=c11 -D_POSIX_C_SOURCE=200809L -UNDEBUG -I"$sdk/include" \
        "$src/$test_name.c" "$sdk/lib/libdunlin.a" "$sdk/lib/libdunlin-kernel.a" \
        "$sdk/lib/libjson-c.a" -l:libcurl.so.4 -pthread -lm -Wl,-Map,"$test_name.map" -o "$test_name"
    sha256sum "$src/$test_name.c" "$test_name"
    if [ "$test_name" = long ]; then
        ./long
    else
        sha256sum "$src/$test_name.py"
        python3 -BS "$src/$test_name.py" "./$test_name"
    fi
done
