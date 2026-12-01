#!/bin/sh
set -eu
if [ "$#" != 1 ]; then
    printf '%s\n' 'usage: build-macos-workspace-guest-service.sh NEW_OUTPUT_DIRECTORY' >&2
    exit 64
fi
source_root=$(CDPATH='' cd -- "$(dirname -- "$0")/../dunlin-compact/platform/macos" && pwd)
python_sources="$source_root/../../../hosts/python"
output=$1
mkdir -- "$output"
libexec="$output/usr/local/libexec"
daemons="$output/Library/LaunchDaemons"
mkdir -p -- "$libexec" "$daemons"
xcrun clang -arch arm64 -mmacosx-version-min=26.0 -std=c11 -D_DARWIN_C_SOURCE -Wall -Wextra -Werror \
    -Werror=deprecated-declarations "$source_root/workspace_guest_bootstrap.c" \
    "$source_root/workspace_guest_command.c" "$source_root/../workspace_snapshot.c" \
    -o "$libexec/dunlin-workspace-guest-bootstrap"
xcrun clang -arch arm64 -mmacosx-version-min=26.0 -std=c11 -Wall -Wextra -Werror \
    -Werror=deprecated-declarations "$source_root/workspace_guest_command.c" \
    "$source_root/workspace_guest_worker.c" -o "$libexec/dunlin-workspace-guest-worker"
/bin/sh -n "$source_root/workspace_guest_service.sh"
/usr/bin/plutil -lint "$source_root/org.dunlin.workspace-guest.plist"
install -m 755 "$source_root/workspace_guest_service.sh" "$libexec/dunlin-workspace-guest-service"
install -m 644 "$python_sources/recovery_trial.py" "$libexec/dunlin-python-recovery-trial.py"
install -m 644 "$python_sources/worker.py" "$libexec/dunlin-python-worker.py"
install -m 644 "$python_sources/runtime_identity.py" "$libexec/runtime_identity.py"
install -m 644 "$source_root/org.dunlin.workspace-guest.plist" "$daemons/org.dunlin.workspace-guest.plist"
