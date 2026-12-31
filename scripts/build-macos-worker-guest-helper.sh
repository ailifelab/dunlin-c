#!/bin/sh
set -eu
test "$#" -eq 1
output=$1
scripts=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
root=$(dirname "$scripts")
mac="$root/dunlin-compact/platform/macos"
identifier=com.ailifelab.dunlin.worker-guest-helper
# 资源摘要包含签名后的助手。Xcode 已选定证书时须先按同一身份签名，再交给封存步骤。
# 独立测试及正式分发签名前的中间产物仍允许使用显式临时签名。
identity=-
requirement="identifier \"$identifier\""
if [ "${CODE_SIGNING_ALLOWED:-NO}" = YES ]; then
    identity=${EXPANDED_CODE_SIGN_IDENTITY:?Xcode 未提供签名身份}
    if [ "$identity" != - ]; then
        case "$identity" in *[!0-9A-Fa-f]*) printf '%s\n' 'Xcode 签名证书摘要格式错误' >&2; exit 2;; esac
        test "${#identity}" -eq 40
        requirement="$requirement and anchor apple generic and certificate leaf = H\"$identity\""
    fi
fi
mkdir -p "$(dirname "$output")"
temporary=$(mktemp "$output.next.XXXXXXXX")
trap 'if [ -e "$temporary" ]; then unlink "$temporary"; fi' EXIT
xcrun clang -arch arm64 -mmacosx-version-min=26.0 -O2 -fobjc-arc -Wall -Wextra -Werror     -Werror=deprecated-declarations -DDUNLIN_GUEST_HELPER_ONLY     -framework Foundation -framework Virtualization -I"$root/include" -I"$mac"     "$mac/worker_guest_transport.m" "$mac/workspace_guest_session.m"     "$scripts/macos-worker-guest-helper.c" -o "$temporary"
chmod 755 "$temporary"
/usr/bin/codesign --force --sign "$identity" --options runtime --timestamp=none \
    --identifier "$identifier" --entitlements "$mac/workspace_guest_job.entitlements" "$temporary"
/usr/bin/codesign --verify --strict "-R=$requirement" "$temporary"
mv -f "$temporary" "$output"
