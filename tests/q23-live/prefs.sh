set -eu
umask 077
out=reports/q23/live/${1:?}
mkdir "$out"
d=$(mktemp -d /private/tmp/q23P.XXXXXX)
echo "$d" > "$out/tmp"
export HOME="$d" CFFIXED_USER_HOME="$d" TMPDIR="$d" CLANG_MODULE_CACHE_PATH="$d/cache"
export SDKROOT=/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk
cc=/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang
deps=build/native-deps/macos26
lib=build/desktop/xcode-Debug/libdunlin-desktop.a
inputs=(desktop/permissions.c dunlin-compact/runtime/json.c tests/q23-live/Preferences.c)
shasum -a 256 "${inputs[@]}" "$lib" "$deps/lib/libjson-c.a" include/dunlin/desktop.h desktop/permissions.h tests/q23-live/prefs.sh > "$out/inputs.sha256"
"$cc" -std=c11 -D_DARWIN_C_SOURCE -O1 -Wall -Wextra -mmacosx-version-min=26.0 -Iinclude -Idesktop -I"$deps/include" "${inputs[@]}" -Wl,-dead_strip "$lib" "$deps/lib/libjson-c.a" -o "$d/preferences"
shasum -a 256 "$d/preferences" > "$out/binary.sha256"
(cd "$d" && ./preferences)
shasum -a 256 -c "$out/inputs.sha256"
