#!/bin/bash
set -eu
test "$(uname)" = Darwin
umask 077
w=$(mktemp -d /private/tmp/n06.XXXXXXXX)
trap 'rm -rf "$w"' EXIT
export HOME="$w" TMPDIR="$w" XDG_CONFIG_HOME="$w" XDG_DATA_HOME="$w" XDG_STATE_HOME="$w" CLANG_MODULE_CACHE_PATH="$w"
developer=/Applications/Xcode.app/Contents/Developer
export SDKROOT="$developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
export PATH="$developer/Toolchains/XcodeDefault.xctoolchain/usr/bin:/opt/homebrew/bin:/usr/bin:/bin"
s=dunlin-command/src
b=build/desktop/xcode-Debug
n=build/native-deps/macos26
t=tests/q22-n06
flags=(-std=c11 -D_DARWIN_C_SOURCE -DDUNLIN_CLI_DESKTOP_SDK -Iinclude -I$n/include -Ibuild/native-deps/media-current/include -Wall -Wextra -mmacosx-version-min=26.0)
libs=($b/libdunlin{,-kernel,-desktop}.a $n/lib/libjson-c.a build/native-deps/media-current/lib/libcurl.a $n/lib/lib{ssl,crypto}.a -ledit -lsqlite3 -lxml2 -liconv -lz -lm)
for f in LocalAuthentication Foundation SystemConfiguration Security CoreFoundation CoreServices ImageIO CoreGraphics; do libs+=(-framework "$f"); done
clang "${flags[@]}" -c "$s/desktop_owner.c" -o "$w/owner.o"
clang "${flags[@]}" "$s"/{main,desktop_providers,input,view,policy}.c desktop/model_helpers.c tests/q22-secrets/vault.c "$w/owner.o" "$b/modules/terminal_display/display.o" "${libs[@]}" -o "$w/cli"
clang -dynamiclib -Wl,-u,_dc_catalog_call -Wl,-u,_dc_open -Wl,-u,_dc_native_service_open_modes -Wl,-u,_dc_identity_open "${libs[@]}" -o "$w/sdk.dylib"
# 可选对照使用本轮改动前三个文件的快照，其他依赖相同。
if test "$#" = 1; then
    mkdir "$w/before"
    cp "$1"/{main.c,desktop_plugins.inc,desktop_tools.inc} "$s"/{desktop_providers.c,desktop_features.inc} "$w/before/"
    clang "${flags[@]}" -iquote "$s" "$w/before"/{main,desktop_providers}.c "$s"/{input,view,policy}.c desktop/model_helpers.c tests/q22-secrets/vault.c "$w/owner.o" "$b/modules/terminal_display/display.o" "${libs[@]}" -o "$w/baseline"
    shasum -a 256 "$w/baseline"
    set -- "$w/baseline"
fi
shasum -a 256 "$w/cli" "$w/sdk.dylib"
python3.12 -IB "$t/check.py" "$w/cli" "$w/sdk.dylib" "$@"
