#!/bin/bash
set -eu
umask 077
ulimit -c 0
d=$(mktemp -d /private/tmp/q23-probe.XXXXXXXX)
trap 'rm -rf "$d"' EXIT
mkdir "$d/state"
export HOME="$d" TMPDIR="$d/" CFFIXED_USER_HOME="$d"
b=build/desktop/xcode-Debug
n=build/native-deps/macos26
m=build/native-deps/media-current
cc=(/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang -std=c11 -mmacosx-version-min=26.0 -D_DARWIN_C_SOURCE -Iinclude -I$n/include -Wall -Wextra -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer)
shasum -a 256 desktop/secret_transport.c modules/providers/connection_test.c tests/q23-lead/plan_probe.* "$b"/libdunlin*.a
"${cc[@]}" -Ddunlin_curl_post_observed_v2=q23_capture -c desktop/secret_transport.c -o "$d/http.o"
"${cc[@]}" tests/q23-lead/plan_probe.c modules/providers/connection_test.c "$d/http.o" "$b"/libdunlin{,-kernel,-desktop}.a "$n"/lib/libjson-c.a "$m"/lib/libcurl.a "$n"/lib/lib{ssl,crypto}.a -framework LocalAuthentication -framework Foundation -framework SystemConfiguration -framework Security -framework CoreFoundation -framework CoreServices -framework ImageIO -framework CoreGraphics -ledit -lsqlite3 -lxml2 -liconv -lz -lm -o "$d/fixture"
ASAN_OPTIONS=halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 "$d/fixture" "$d/state"
