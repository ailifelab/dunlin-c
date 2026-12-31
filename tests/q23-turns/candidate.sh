set -eu
d=${TMPDIR:?}
r=reports/q23/turns
export SDKROOT=$(xcrun --sdk macosx --show-sdk-path)
b=build/desktop/xcode-Debug
c=$b/dunlin-command/src
src=dunlin-command/src
flags=(-O0 -mmacosx-version-min=26.0 -std=c11 -D_DARWIN_C_SOURCE -DDUNLIN_WITH_DSH -Iinclude -Ibuild/native-deps/macos26/include -Ibuild/native-deps/media-current/include -Ivendor/libyaml/include -Wall -Wextra -include modules/config_yaml/build_config.h)
if grep -q 'dc_turn_original(hash)' "$src/main.c"; then
  cp "$src/main.c" "$d/main.c"
else
  patch -s -o "$d/patched.c" "$src/main.c" <"$r/main.patch"
  cp "$d/patched.c" "$d/main.c"
fi
for file in "$d/main.c" "$src/desktop_providers.c"; do
  clang "${flags[@]}" -iquote "$src" -DDUNLIN_CLI_DESKTOP_SDK -c "$file" -o "$d/$(basename "$file" .c).o"
done
for file in desktop/desktop.c modules/native_task_service/service.c; do
  clang "${flags[@]}" -c "$file" -o "$d/$(basename "$file" .c).o"
done
deps=("$d/desktop.o" "$d/service.o" "$b/libdunlin.a" "$b/libdunlin-kernel.a" "$b/libdunlin-desktop.a" build/native-deps/macos26/lib/libjson-c.a build/native-deps/media-current/lib/libcurl.a build/native-deps/macos26/lib/libssl.a build/native-deps/macos26/lib/libcrypto.a -framework LocalAuthentication -framework Foundation -framework SystemConfiguration -framework Security -framework CoreFoundation -framework CoreServices -framework ImageIO -framework CoreGraphics -ledit -lsqlite3 -lxml2 -liconv -lz -lm)
clang -mmacosx-version-min=26.0 "$d/main.o" "$d/desktop_providers.o" "$c"/{view,policy,input,desktop_owner,desktop_owner_macos}.o "$b/modules/terminal_display/display.o" "${deps[@]}" -o "$d/dunlin"
nm -gu "$d/Turns2" | awk '$NF ~ /^_d[cl]_/ {print $NF}' >"$d/symbols"
symbols=()
while read -r symbol; do symbols+=("-Wl,-u,$symbol"); done < "$d/symbols"
clang -mmacosx-version-min=26.0 -dynamiclib "${symbols[@]}" -Wl,-u,_dc_transcript_restore -Wl,-u,_dc_read_view -Wl,-u,_dc_identity_request "${deps[@]}" -o "$d/turn.dylib"
