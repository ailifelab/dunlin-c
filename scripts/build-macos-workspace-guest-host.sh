#!/bin/sh
# Build the nested Virtualization host separately from the app executable.
set -eu
test "$#" -eq 1
output=$1
scripts=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
root=$(dirname "$scripts")
platform="$root/dunlin-compact/platform"
mac="$platform/macos"
identifier=com.ailifelab.dunlin.workspace-guest-job
mkdir -p "$(dirname "$output")"
temporary=$(mktemp "$output.next.XXXXXXXX")
trap 'if [ -e "$temporary" ]; then unlink "$temporary"; fi' EXIT
xcrun clang -arch arm64 -mmacosx-version-min=26.0 -O2 -fobjc-arc -Wall -Wextra -Werror \
    -Werror=deprecated-declarations -framework Foundation -framework Virtualization \
    -I"$root/include" -I"$mac" \
    "$mac/workspace_guest.m" "$mac/workspace_guest_session.m" "$mac/workspace_guest_clone.c" \
    "$mac/workspace_guest_command.c" "$mac/workspace_guest_source.m" "$platform/workspace_snapshot.c" \
    "$mac/workspace_guest_settlement.c" "$mac/workspace_guest_operation.c" \
    "$mac/workspace_guest_publication.c" "$mac/workspace_commit.c" "$mac/workspace_publish.c" \
    "$mac/workspace_receipt.c" "$platform/workspace_changes.c" \
    "$scripts/macos-workspace-guest-job.m" -o "$temporary"
chmod 755 "$temporary"
/usr/bin/codesign --force --sign - --options runtime --identifier "$identifier" \
    --entitlements "$mac/workspace_guest_job.entitlements" "$temporary"
/usr/bin/codesign --verify --strict "-R=identifier \"$identifier\"" "$temporary"
mv -f "$temporary" "$output"
