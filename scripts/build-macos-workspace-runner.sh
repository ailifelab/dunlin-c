#!/bin/sh
# Build nested code separately so the parent bundle can seal its signature.
set -eu
test "$#" -eq 1
output=$1
platform="$(dirname "$0")/../dunlin-compact/platform/macos"
mkdir -p "$(dirname "$output")"
temporary=$(mktemp "$output.next.XXXXXXXX")
trap 'if [ -e "$temporary" ]; then unlink "$temporary"; fi' EXIT
xcrun clang -arch arm64 -mmacosx-version-min=26.0 -Wall -Wextra -Werror \
    -Werror=deprecated-declarations -O2 -fobjc-arc -framework Foundation \
    -Xlinker -sectcreate -Xlinker __TEXT -Xlinker __info_plist \
    -Xlinker "$platform/workspace_runner-info.plist" \
    "$platform/workspace_runner.m" -o "$temporary"
chmod 755 "$temporary"
/usr/bin/codesign --force --sign - --options runtime \
    --entitlements "$platform/workspace_runner.entitlements" "$temporary"
/usr/bin/codesign --verify --strict "$temporary"
mv -f "$temporary" "$output"
