#!/bin/zsh -f
# 仅重跑 Kimi 续期专项。编号必须唯一，不覆盖原报告或构建主应用。
set -eu
umask 077
cd "$(dirname "$0")/../.."
[[ "$(uname -s)" = Darwin ]]
tag="$1"
[[ -n "$tag" && "$tag" != *[^a-zA-Z0-9_-]* && "$tag" != -* ]]
base="$PWD/reports/q23/vault"
work="$base/.work"
[[ ! -L "$work" && -f build/desktop/xcode-Debug/libdunlin-desktop.a ]]
mkdir -p "$base"
mkdir "$base/$tag"
mkdir "$base/.renew-lock"
trap 'rmdir "$base/.renew-lock"' EXIT
mkdir -p "$work/home" "$work/tmp" "$work/bin"
dev=/Applications/Xcode.app/Contents/Developer
tool="$dev/Toolchains/XcodeDefault.xctoolchain/usr/bin"
sdk="$dev/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
app="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app"
report="$base/$tag"
# 只读包指纹，独立 Swift 宿主使用当前生产源码和已存在的 Debug 静态库。
shasum -a 256 "$app"/Contents/MacOS/* "$app/Contents/Helpers/Dunlin Command.app/Contents/MacOS/dunlin" \
    build/desktop/xcode-Debug/libdunlin*.a tests/q23-vault/* \
    modules/account_credentials/adapter.c modules/plan_account/account.c \
    dunlin-copilot/macos/Sources/DunlinApp/{Providers/PlanAccountView,Platform/CredentialAndCallbacks,Settings/ConfigRegistryStore}.swift \
    > "$report/inputs.sha256"
function run_renewal_case() {
    local label="$1"
    shift
    local rc=0
    env -i PATH="$tool:/opt/homebrew/bin:/usr/bin:/bin" VBASE="$base" VWORK="$work" \
        HOME="$work/home" CFFIXED_USER_HOME="$work/home" TMPDIR="$work/tmp/" \
        XDG_CONFIG_HOME="$work/home" XDG_DATA_HOME="$work/home" XDG_STATE_HOME="$work/home" \
        XDG_CACHE_HOME="$work/home" DEVELOPER_DIR="$dev" SDKROOT="$sdk" \
        CLANG_MODULE_CACHE_PATH="$work/clang" SWIFT_MODULECACHE_PATH="$work/swift" \
        python3.12 -Bu tests/q23-vault/renew.py "$@" > "$report/$label.log" 2>&1 || rc=$?
    printf 'exit=%s\n' "$rc" > "$report/$label.exit"
    grep -E '^(RUN|FAIL|OBSERVED|PASS (Kimi|first click|second click))' "$report/$label.log" || true
    return "$rc"
}
result=0
run_renewal_case methods build current expired network rejected write unlock switch stale unsaved rotated || result=1
run_renewal_case panel build-panel panel || result=1
shasum -a 256 "$report"/*.log "$report"/*.exit > "$report/evidence.sha256"
printf 'Logs %s\n' "$report"
exit "$result"
