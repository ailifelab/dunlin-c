#!/bin/sh
# Seal signed Workspace or Worker helpers during the normal Xcode resource phase.
set -eu
if [ "${1:-}" = --worker ]; then
    shift
    test "$#" -eq 3
else
    test "$#" -eq 1
fi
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

verify_helper() {
    helper=$1
    identifier=$2
    entitlement_file=$3
    if [ ! -e "$helper" ] && [ ! -L "$helper" ]; then
        printf 'nested workspace helper is missing: %s\n' "${helper##*/}" >&2
        return 1
    fi
    if ! "$scratch/check" check-helper "$helper"; then
        printf 'invalid nested workspace helper path: %s\n' "${helper##*/}" >&2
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
        printf 'wrong hardened runtime entitlements: %s\n' "${helper##*/}" >&2
        return 1
    fi
}

prepare_resources() {
    if [ -L "$resources" ]; then
        printf 'workspace helper digest path is aliased: %s\n' "$1" >&2
        return 1
    fi
    mkdir -p "$resources"
}

seal_workspace() {
    name=$1
    helper="$contents/Helpers/$name"
    verify_helper "$helper" "$2" "$3"
    prepare_resources "$name"
    /bin/sh "$scripts/macos-helper-digest.sh" seal "$resources/$name.sha256" "$helper"
}

if [ "$#" -eq 3 ]; then
    name=dunlin-worker-guest-helper
    helper="$contents/Helpers/$name"
    verify_helper "$helper" com.ailifelab.dunlin.worker-guest-helper workspace_guest_job.entitlements
    prepare_resources "$name"
    kernel="$resources/worker-guest-kernel"
    base="$resources/worker-guest-base.gz"
    "$scratch/check" install-worker-image "$2" "$kernel"
    "$scratch/check" install-worker-image "$3" "$base"
    # Reverify the signed helper after both independent image replacements.
    verify_helper "$helper" com.ailifelab.dunlin.worker-guest-helper workspace_guest_job.entitlements
    prepare_resources "$name"
    /bin/sh "$scripts/macos-helper-digest.sh" seal "$resources/worker-guest.sha256" "$helper" "$kernel" "$base"
else
    seal_workspace dunlin-workspace-runner com.ailifelab.dunlin.workspace-runner workspace_runner.entitlements
    seal_workspace dunlin-workspace-guest-job com.ailifelab.dunlin.workspace-guest-job workspace_guest_job.entitlements
fi
