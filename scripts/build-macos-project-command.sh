#!/bin/sh
# Build the standalone sandbox child in an owned, empty staging directory.
set -eu
test "$#" -eq 3
output=$1
identity=$2
supervisor=$3
scripts=$(CDPATH='' cd -P -- "$(dirname -- "$0")" && pwd -P)
config="$scripts/../dunlin-copilot/macos/Configuration"
case "$output" in *.app) ;; *) exit 2;; esac
if [ -e "$supervisor" ] || [ -L "$supervisor" ]; then
    printf '%s\n' 'Refusing to overwrite the project command supervisor' >&2
    exit 2
fi
mkdir "$output"
mkdir -p "$output/Contents/MacOS"
install -m 644 "$config/ProjectCommandRunner-Info.plist" "$output/Contents/Info.plist"
xcrun clang -std=c11 -D_DARWIN_C_SOURCE -mmacosx-version-min=26.0 -O2 \
    -Wall -Wextra -Werror -framework CoreFoundation \
    "$scripts/macos-project-command-runner.c" -o "$output/Contents/MacOS/dunlin-project-command"
xcrun clang -std=c11 -D_DARWIN_C_SOURCE -mmacosx-version-min=26.0 -O2 \
    -Wall -Wextra -Werror "$scripts/macos-project-command-supervisor.c" -o "$supervisor"
xcrun clang -std=c11 -D_DARWIN_C_SOURCE -mmacosx-version-min=26.0 -O2 \
    -Wall -Wextra -Werror "$scripts/macos-project-command-npm.c" -o "$output/Contents/MacOS/npm"
/usr/bin/codesign --force --sign "$identity" --options runtime --timestamp=none \
    --identifier org.dunlin.desktop.project-command.npm "$output/Contents/MacOS/npm"
/usr/bin/codesign --force --sign "$identity" --options runtime --timestamp=none \
    --identifier org.dunlin.desktop.project-command-supervisor "$supervisor"
/usr/bin/codesign --verify --strict '-R=identifier "org.dunlin.desktop.project-command-supervisor"' "$supervisor"
/usr/bin/codesign --force --sign "$identity" --options runtime --timestamp=none \
    --entitlements "$config/ProjectCommandRunner.entitlements" "$output"
/usr/bin/codesign --verify --strict '-R=identifier "org.dunlin.desktop.project-command"' "$output"
