#!/bin/sh
# Seal the two signed Workspace helpers during the normal Xcode resource phase.
set -eu
test "$#" -eq 1
scripts=$(CDPATH='' cd -P -- "$(dirname -- "$0")" && pwd -P)
platform="$scripts/../dunlin-compact/platform/macos"
# Keep the physical app path even if the caller passed an aliased build root.
app=$(CDPATH='' cd -P -- "$1" && printf '%s.' "$PWD")
app=${app%.}
contents="${app%/}/Contents"
resources="$contents/Resources"

scratch=$(mktemp -d "${TMPDIR:-/tmp}/dunlin-workspace-seal.XXXXXXXX")
trap 'rm -f "$scratch/check" "$scratch/entitlements.plist" "$scratch/signature"; rmdir "$scratch"' EXIT
xcrun clang -std=c11 -D_DARWIN_C_SOURCE -O2 -Wall -Wextra -Werror -framework CoreFoundation \
    "$scripts/macos-workspace-helper-seal.c" -o "$scratch/check"

seal() {
    name=$1
    identifier=$2
    entitlement_file=$3
    helper="$contents/Helpers/$name"
    if [ ! -e "$helper" ] && [ ! -L "$helper" ]; then
        printf 'nested workspace helper is missing: %s\n' "$name" >&2
        return 1
    fi
    if ! "$scratch/check" check-helper "$helper"; then
        printf 'invalid nested workspace helper path: %s\n' "$name" >&2
        return 1
    fi
    /usr/bin/codesign --verify --strict "-R=identifier \"$identifier\"" "$helper" || return 1
    /usr/bin/codesign -d --xml --entitlements - --verbose=2 "$helper" \
        >"$scratch/entitlements.plist" 2>"$scratch/signature" || {
        cat "$scratch/signature" >&2
        return 1
    }
    if ! /bin/sh "$scripts/macos-helper-runtime.sh" <"$scratch/signature" ||
       ! "$scratch/check" compare-entitlements "$platform/$entitlement_file" "$scratch/entitlements.plist"; then
        printf 'wrong hardened runtime entitlements: %s\n' "$name" >&2
        return 1
    fi
    if [ -L "$resources" ]; then
        printf 'workspace helper digest path is aliased: %s\n' "$name" >&2
        return 1
    fi
    mkdir -p "$resources"
    /bin/sh "$scripts/macos-helper-digest.sh" seal "$resources/$name.sha256" "$helper"
}

seal dunlin-workspace-runner com.ailifelab.dunlin.workspace-runner workspace_runner.entitlements
seal dunlin-workspace-guest-job com.ailifelab.dunlin.workspace-guest-job workspace_guest_job.entitlements
