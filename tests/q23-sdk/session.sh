#!/bin/bash
set -eu
test "$(uname)" = Darwin
umask 077
ulimit -c 0
[[ "$1" =~ ^session[0-9]+$ ]]
out=$PWD/reports/q23/sdk/$1
mkdir "$out"
work=$(mktemp -d /private/tmp/q23session.XXXXXXXX)
trap 'rm -rf "$work"' EXIT
export HOME=$work CFFIXED_USER_HOME=$work TMPDIR=$work XDG_CONFIG_HOME=$work XDG_DATA_HOME=$work XDG_STATE_HOME=$work XDG_CACHE_HOME=$work CLANG_MODULE_CACHE_PATH=$work/modules
dev=/Applications/Xcode.app/Contents/Developer
export SDKROOT="$dev/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
export PATH="$dev/Toolchains/XcodeDefault.xctoolchain/usr/bin:/opt/homebrew/bin:/usr/bin:/bin"
export NO_PROXY=127.0.0.1 no_proxy=127.0.0.1
sdk=$PWD/dist/dunlin-agent-20261220.1/sdk
src=$sdk/examples/reusable_agent_host
lib=build/q23-e/libdunlin-test.dylib
exec >"$out/run.log" 2>&1
set -x
date -u
shasum -a 256 "$0" "$src.cpp" "$src.py" "$lib" >"$out/inputs.sha256"
clang++ -std=c++17 -UNDEBUG -I"$sdk/include" -Ibuild/native-deps/macos26/include "$src.cpp" "$lib" -o "$work/host"
shasum -a 256 "$work/host"
(cd "$work" && python3.12 -IB "$src.py" "$work/host")
shasum -c "$out/inputs.sha256"
