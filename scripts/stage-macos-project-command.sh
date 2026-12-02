#!/bin/sh
# Build and verify the complete nested app before replacing the previous build.
set -eu
test "$#" -eq 3
product=$1
helpers=$2
identity=$3
scripts=$(CDPATH='' cd -P -- "$(dirname -- "$0")" && pwd -P)
name='Dunlin Project Command.app'
destination="$helpers/$name"
if [ -L "$destination" ] || { [ -e "$destination" ] && [ ! -d "$destination" ]; }; then
    printf '%s\n' 'Invalid project command bundle destination' >&2
    exit 2
fi
stage=$(mktemp -d "$product/.dunlin-project-command.XXXXXXXX")
cleanup() {
    if [ -d "$stage/previous" ] && [ ! -e "$destination" ]; then
        mv -h "$stage/previous" "$destination" || return
    fi
    rm -rf "$stage"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
bundle="$stage/$name"
sh "$scripts/build-macos-project-command.sh" "$bundle" "$identity" \
    "$bundle/Contents/MacOS/dunlin-project-command-supervisor"
/usr/bin/codesign --verify --strict --deep "$bundle"
if [ -d "$destination" ]; then mv -h "$destination" "$stage/previous"; fi
mv -h "$bundle" "$destination"
