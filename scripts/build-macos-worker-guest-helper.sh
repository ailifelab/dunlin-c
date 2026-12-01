#!/bin/sh
set -eu
test "$#" -eq 1
output=$1
scripts=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
root=$(dirname "$scripts")
mac="$root/dunlin-compact/platform/macos"
identifier=com.ailifelab.dunlin.worker-guest-helper
mkdir -p "$(dirname "$output")"
temporary=$(mktemp "$output.next.XXXXXXXX")
trap 'if [ -e "$temporary" ]; then unlink "$temporary"; fi' EXIT
xcrun clang -arch arm64 -mmacosx-version-min=26.0 -O2 -fobjc-arc -Wall -Wextra -Werror     -Werror=deprecated-declarations -DDUNLIN_GUEST_HELPER_ONLY     -framework Foundation -framework Virtualization -I"$root/include" -I"$mac"     "$mac/worker_guest_transport.m" "$mac/workspace_guest_session.m"     "$scripts/macos-worker-guest-helper.c" -o "$temporary"
chmod 755 "$temporary"
/usr/bin/codesign --force --sign - --options runtime --identifier "$identifier"     --entitlements "$mac/workspace_guest_job.entitlements" "$temporary"
/usr/bin/codesign --verify --strict "-R=identifier \"$identifier\"" "$temporary"
mv -f "$temporary" "$output"
