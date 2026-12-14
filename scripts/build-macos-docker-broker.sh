#!/bin/sh
# Nested unsandboxed host capability, sealed by the outer application bundle.
set -eu
test "$#" -eq 1
output=$1
core=${DUNLIN_CORE_BUILD_DIR:-build/desktop/xcode-Debug}
native=build/native-deps/macos26
media=build/native-deps/media-current
mkdir -p "$(dirname "$output")"
temporary=$(mktemp "$output.next.XXXXXXXX")
trap 'if [ -e "$temporary" ]; then unlink "$temporary"; fi' EXIT
xcrun clang -arch arm64 -mmacosx-version-min=26.0 -std=c11 -O2 -Wall -Wextra \
  -Werror=deprecated-declarations -Iinclude -Idesktop -I"$native/include" \
  dunlin-copilot/macos/Brokers/docker_broker.c \
  "$core/libdunlin-desktop.a" "$core/libdunlin.a" "$core/libdunlin-kernel.a" \
  "$native/lib/libjson-c.a" "$media/lib/libcurl.a" "$native/lib/libssl.a" "$native/lib/libcrypto.a" \
  -framework SystemConfiguration -framework Security -framework CoreFoundation -framework CoreServices \
  -framework ImageIO -framework CoreGraphics -lsqlite3 -lxml2 -liconv -lz -lm -o "$temporary"
identity=-
if [ "${CODE_SIGNING_ALLOWED:-NO}" = YES ] && [ -n "${EXPANDED_CODE_SIGN_IDENTITY:-}" ]; then identity=$EXPANDED_CODE_SIGN_IDENTITY; fi
/usr/bin/codesign --force --sign "$identity" --options runtime --timestamp=none \
  --identifier org.dunlin.desktop.docker-broker "$temporary"
/usr/bin/codesign --verify --strict '-R=identifier "org.dunlin.desktop.docker-broker"' "$temporary"
mv -f "$temporary" "$output"
