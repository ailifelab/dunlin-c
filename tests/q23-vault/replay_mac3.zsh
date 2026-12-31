#!/bin/zsh -f
# 本组脚本只写新编号日志和私有目录。重复运行前需先检查现有临时目录归属。
set -eu
set -o noclobber
setopt extendedglob
[[ "$PWD" == "${0:A:h:h:h}" && $# == 1 && "$1" == [a-zA-Z0-9][a-zA-Z0-9_-]# ]] || exit 64
umask 077
export VBASE="$PWD/reports/q23/vault" VWORK="$PWD/reports/q23/vault/.work" APP="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app"
export CLI="$APP/Contents/MacOS/dunlin" SDK="$PWD/build/q23-e/libdunlin-test.dylib" HOME="$VWORK/home" TMPDIR="$VWORK/tmp/" DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer SDKROOT=/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk
export CFFIXED_USER_HOME="$HOME" XDG_CONFIG_HOME="$HOME" XDG_DATA_HOME="$HOME" XDG_CACHE_HOME="$HOME" CLANG_MODULE_CACHE_PATH="$VWORK/clang" SWIFT_MODULECACHE_PATH="$VWORK/swift" NO_PROXY=127.0.0.1,localhost no_proxy=127.0.0.1,localhost
unset PYTHONPATH HTTP_PROXY HTTPS_PROXY ALL_PROXY http_proxy https_proxy all_proxy
[[ ! -e "$VWORK" && ! -L "$VWORK" ]] || { print -u2 "Existing vault work directory"; exit 69; }
dest="$VBASE/mac3-replay-$1"
mkdir "$dest"
mkdir "$VWORK"
mkdir "$HOME" "$TMPDIR"
function vault_case {
    local label=$1 result=0
    shift
    print -r -- "$label"
    env -i PATH="/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin:/opt/homebrew/bin:/usr/bin:/bin" VBASE="$VBASE" VWORK="$VWORK" APP="$APP" CLI="$CLI" SDK="$SDK" HOME="$HOME" TMPDIR="$TMPDIR" DEVELOPER_DIR="$DEVELOPER_DIR" SDKROOT="$SDKROOT" CFFIXED_USER_HOME="$HOME" XDG_CONFIG_HOME="$HOME" XDG_DATA_HOME="$HOME" XDG_STATE_HOME="$HOME" XDG_CACHE_HOME="$HOME" CLANG_MODULE_CACHE_PATH="$VWORK/clang" SWIFT_MODULECACHE_PATH="$VWORK/swift" NO_PROXY=127.0.0.1,localhost no_proxy=127.0.0.1,localhost "$@" > "$dest/$label.log" 2>&1 || result=$?
    print -r -- "exit=$result" > "$dest/$label.exit"
    (( result == 0 )) || return "$result"
}
suite=(current expired unsaved rotated network rejected write unlock switch stale extra-register extra-rebind extra-stale extra-foreign extra-revoke extra-remove extra-change extra-token extra-invalid)
vault_case ready python3.12 -IBu tests/q23-vault/verify_mac3.py
vault_case local python3.12 -Bu tests/q23-vault/fix.py build "${suite[@]}"
vault_case app python3.12 -IBu tests/q23-vault/verify_mac3.py artifact mac3 build "${suite[@]}"
vault_case sdk python3.12 -IBu tests/q23-vault/verify_mac3.py artifact sdk5 link "${suite[@]}"
vault_case app-bundle python3.12 -IBu tests/q23-vault/verify_mac3.py bundle mac3
vault_case sdk-bundle python3.12 -IBu tests/q23-vault/verify_mac3.py bundle sdk5
vault_case ledger python3.12 -Bu tests/cli_q21_ledger.py "$CLI" "$SDK"
vault_case hosts python3.12 -IB tests/q23-vault/hosts.py
vault_case native python3.12 -Bu tests/q23-vault/native.py
vault_case logic python3.12 -Bu tests/q23-vault/swift.py
vault_case keys python3.12 -Bu tests/q23-vault/keys.py "$CLI" "$SDK" --fixture "$VWORK/bin/dunlin-accounts-fixture"
vault_case usage python3.12 -Bu tests/q23-vault/offline_usage.py "$CLI" "$SDK" --fixture "$VWORK/bin/dunlin-accounts-fixture"
vault_case pipe python3.12 -IBu tests/q23-vault/verify_mac3.py pipe_build
vault_case terminal VAULT_TEST=terminal python3.12 -IBu tests/q23-vault/verify_mac3.py offline_accounts "$CLI" "$SDK" --fixture "$VWORK/bin/dunlin-accounts-fixture"
vault_case cross VAULT_TEST=cross python3.12 -IBu tests/q23-vault/verify_mac3.py offline_accounts "$CLI" "$SDK" --fixture "$VWORK/bin/dunlin-accounts-fixture"
vault_case loaded python3.12 -Bu tests/q23-vault/loaded_mac3.py
vault_case panel python3.12 -Bu tests/q23-vault/fix.py build-panel panel
vault_case app-panel python3.12 -IBu tests/q23-vault/verify_mac3.py artifact mac3 build panel
vault_case sdk-panel python3.12 -IBu tests/q23-vault/verify_mac3.py artifact sdk5 link panel
vault_case other-panels python3.12 -IBu tests/q23-vault/verify_mac3.py panel_variants
vault_case after python3.12 -IBu tests/q23-vault/verify_mac3.py
cmp "$dest/ready.log" "$dest/after.log"
print -r -- "$dest"
