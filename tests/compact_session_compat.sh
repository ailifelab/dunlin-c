#!/bin/sh
# Bionic AArch64. Use separately authenticated, unpacked SDKs and new output.
# Run from tests/ or a directory containing just these three test sources.
set -eu
test "$#" = 3
old=$(cd "$1" && pwd -P)
new=$(cd "$2" && pwd -P)
tests=$PWD
umask 077
mkdir "$3"
cd "$3"
export HOME="$PWD" TMPDIR="$PWD" XDG_CONFIG_HOME="$PWD/config" XDG_DATA_HOME="$PWD/data"
unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH LD_LIBRARY_PATH
for version in old new; do
    if test "$version" = old; then sdk=$old; else sdk=$new; fi
    for test in person_session_purge compact_session_reader; do
        cc -std=c11 -I"$sdk/include" -I"$sdk/deps/include" "$tests/$test.c" \
            "$sdk/lib/libdunlin.a" "$sdk/lib/libdunlin-kernel.a" "$sdk/lib/libjson-c.a" \
            -l:libcurl.so.4 -pthread -lm -o "$version-$test"
        sha256sum "$tests/$test.c" "$version-$test"
    done
    mkdir "$version"
    "./$version-person_session_purge" "$PWD/$version"
done
snapshot() (
    cd "$1"
    find flat -type f -print >../paths
    LC_ALL=C sort ../paths >../sorted
    xargs -r sha256sum <../sorted
)
for data in old new; do
    snapshot "$data" >"$data.before"
    test -s "$data.before"
    for reader in old new; do
        "./$reader-compact_session_reader" "$PWD/$data" >"$data.$reader.events"
        snapshot "$data" >"$data.$reader.after"
        cmp "$data.before" "$data.$reader.after"
        sha256sum "$data.$reader.events" "$data.$reader.after"
    done
    cmp "$data.old.events" "$data.new.events"
    echo "PASS $data checkpoints unchanged, identical isolated event projections with both readers"
done
cmp old.old.events new.new.events
echo 'PASS old and new writers preserve the same default event sequence and content'
