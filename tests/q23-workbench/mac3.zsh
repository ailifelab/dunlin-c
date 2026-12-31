#!/bin/zsh -f
# 只在仓库根目录运行。原包、主体资源、固定发行包及 SDK 一律只读。
set -eu
set -o noclobber
umask 077
export Q="$PWD/tests/q23-workbench/.scratch"
export R="$PWD/reports/q23/workbench"
export DEBUG="$PWD/build/desktop/xcode-Debug"
export SDK="$PWD/build/q23-e/libdunlin-test.dylib"
export PATH="/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
export DEV="/Applications/Xcode.app/Contents/Developer"
export APP="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app"
export CLI="$APP/Contents/MacOS/dunlin"
export T="$PWD/tests/q23-workbench"
export ASSETS="$APP/Contents/Resources/ExtensionAssets"
function q23_workbench_env {
env -i HOME="$Q/home" TMPDIR="$Q/tmp" TMP="$Q/tmp" TEMP="$Q/tmp" CFFIXED_USER_HOME="$Q/home" XDG_CONFIG_HOME="$Q/home" XDG_DATA_HOME="$Q/home" XDG_CACHE_HOME="$Q/home" PATH="$PATH" LC_ALL=en_US.UTF-8 OPENSSL_PREFIX="$PWD/build/native-deps/macos26" JSON_C_PREFIX="$PWD/build/native-deps/macos26" DUNLIN_WORKBENCH_SDK="$SDK" DUNLIN_TEST_NODE="/opt/homebrew/bin/node" DUNLIN_TEST_DSH_ASSETS="$ASSETS" DUNLIN_TEST_PLUGIN_ASSETS="$ASSETS" HTTPS_PROXY=http://127.0.0.1:1 https_proxy=http://127.0.0.1:1 HTTP_PROXY=http://127.0.0.1:1 http_proxy=http://127.0.0.1:1 NO_PROXY=localhost,127.0.0.1 no_proxy=localhost,127.0.0.1 PYTHONDONTWRITEBYTECODE=1 DEVELOPER_DIR="$DEV" SDKROOT="$DEV/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk" CLANG_MODULE_CACHE_PATH="$Q/modules" SWIFT_MODULECACHE_PATH="$Q/modules" "$@"
}
export M="$R/mac3"
export L="$PWD/reports/q23/lead"

[[ "$(uname -s)" == Darwin && "$(uname -m)" == arm64 ]]
[[ "$PWD/tests/q23-workbench/mac3.zsh" -ef "$0" && ! -L "$T" && ! -L "$Q" ]]
for dir in "$Q" "$Q/home" "$Q/mac3home" "$Q/modules" "$Q/tmp"; do
    [[ ! -L "$dir" ]]
    mkdir -p "$dir"
done
function mac3_python {
    q23_workbench_env HOME="$Q/mac3home" CFFIXED_USER_HOME="$Q/mac3home" XDG_CONFIG_HOME="$Q/mac3home" XDG_CACHE_HOME="$Q/mac3home" XDG_DATA_HOME="$Q/mac3home" python3.12 -IBu "$@"
}
function mac3_check {
    mac3_python "$T/mac3.py" pin
}
function mac3_prepare {
    if [[ ! -e "$Q/workbench" ]]; then
        mac3_python "$T/build.py"
    fi
    if [[ ! -e "$Q/workbench-debug" ]]; then
        mac3_python "$T/mac3.py" build
    fi
}
function mac3_recovery {
    mac3_python "$T/rollback.py" "$CLI" "$SDK"
    mac3_prepare
    mac3_python "$T/mac3.py" node
    mac3_python "$T/mac3.py" native
}
function mac3_publisher {
    mac3_prepare
    if [[ ! -e "$Q/publisher-debug" ]]; then
        mac3_python "$T/mac3.py" theme-build
    fi
    mac3_python "$T/mac3.py" theme
}
function mac3_groups {
    local lib="$1"
    mac3_prepare
    mac3_python "$T/mac3.py" "$lib" policy faults recover
    mac3_python "$T/mac3.py" "$lib" commands
    mac3_python "$T/mac3.py" "$lib" web
    mac3_python "$T/mac3.py" "$lib" inventory lifecycle grants button
    mac3_python "$T/mac3.py" "$lib" catalog downloads
    mac3_python "$T/mac3.py" "$lib" community versions
    mac3_python "$T/mac3.py" "$lib" hostcontrols engine
    mac3_python "$T/mac3.py" "$lib" asset_bundle
    mac3_python "$T/mac3.py" "$lib" page storage jobs
}
mac3_check
case "$1" in
    pin) mac3_python "$T/assets.py" ;;
    h03) mac3_recovery ;;
    h05) mac3_publisher ;;
    projection)
        mac3_prepare
        if [[ ! -e "$Q/publisher-debug" ]]; then
            mac3_python "$T/mac3.py" theme-build
        fi
        mac3_python "$T/mac3_projection.py"
        ;;
    host|sdk)
        if [[ $# == 1 ]]; then
            mac3_groups "$1"
        else
            mac3_prepare
            mac3_python "$T/mac3.py" "$@"
        fi
        ;;
    baseline) q23_workbench_env zsh -f "$T/replay.zsh" baseline "$SDK" ;;
    all)
        mac3_python "$T/assets.py"
        mac3_recovery
        mac3_publisher
        mac3_groups host
        q23_workbench_env zsh -f "$T/replay.zsh" baseline "$SDK"
        mac3_groups sdk
        ;;
    *) print -u2 '可选 pin、h03、h05、projection、host、sdk、baseline 或 all'; exit 64 ;;
esac
mac3_check
