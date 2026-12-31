#!/bin/sh
# 只为独立的扩展隔离组件封存资源。
set -eu
scripts=$(CDPATH='' cd -P -- "$(dirname -- "$0")" && pwd -P)
platform="$scripts/../dunlin-compact/platform/macos"

scratch=$(mktemp -d "${TMPDIR:-/tmp}/dunlin-workspace-seal.XXXXXXXX")
trap 'rm -f "$scratch/check" "$scratch/entitlements.plist" "$scratch/signature"; rmdir "$scratch"' EXIT
xcrun clang -std=c11 -D_DARWIN_C_SOURCE -O2 -Wall -Wextra -Werror -framework CoreFoundation \
    "$scripts/macos-workspace-helper-seal.c" -o "$scratch/check"

# 旧的 Python 封存入口也使用同一个 C 安装器。这里只写临时资源，不生成签名清单。
if [ "$1" = --install-ramdisk ]; then
    test "$#" -eq 3
    "$scratch/check" install-worker-ramdisk "$2" "$3"
    exit 0
fi
test "$1" = --worker
shift
test "$#" -eq 3
# 即使调用方通过别名访问构建目录，仍保留实际路径。
app=$(CDPATH='' cd -P -- "$1" && printf '%s.' "$PWD")
app=${app%.}
contents="${app%/}/Contents"
resources="$contents/Resources"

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

name=dunlin-worker-guest-helper
helper="$contents/Helpers/$name"
verify_helper "$helper" com.ailifelab.dunlin.worker-guest-helper workspace_guest_job.entitlements
prepare_resources "$name"
kernel="$resources/worker-guest-kernel"
base="$resources/worker-guest-base.gz"
"$scratch/check" install-worker-image "$2" "$kernel"
"$scratch/check" install-worker-ramdisk "$3" "$base"
# 只在两份资源都已就位、助手再次验签通过后，封存最终落盘字节。
verify_helper "$helper" com.ailifelab.dunlin.worker-guest-helper workspace_guest_job.entitlements
prepare_resources "$name"
/bin/sh "$scripts/macos-helper-digest.sh" seal "$resources/worker-guest.sha256" "$helper" "$kernel" "$base"
