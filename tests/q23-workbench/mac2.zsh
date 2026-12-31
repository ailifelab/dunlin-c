#!/bin/zsh -f
# 只在仓库根目录运行。原包、主体资源、固定发行包及 SDK 一律只读。
set -eu
set -o noclobber
umask 077
export Q="$PWD/tests/q23-workbench/.scratch"
export R="$PWD/reports/q23/workbench"
export DEBUG="$PWD/build/desktop/xcode-Debug"
export SDK="$PWD/build/q23-c/libdunlin-test.dylib"
export PATH="/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
export DEV="/Applications/Xcode.app/Contents/Developer"
export APP="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app"
export CLI="$APP/Contents/MacOS/dunlin"
export T="$PWD/tests/q23-workbench"
export ASSETS="$APP/Contents/Resources/ExtensionAssets"
function q23_workbench_env {
env -i HOME="$Q/home" TMPDIR="$Q/tmp" TMP="$Q/tmp" TEMP="$Q/tmp" CFFIXED_USER_HOME="$Q/home" XDG_CONFIG_HOME="$Q/home" XDG_DATA_HOME="$Q/home" XDG_CACHE_HOME="$Q/home" PATH="$PATH" LC_ALL=en_US.UTF-8 OPENSSL_PREFIX="$PWD/build/native-deps/macos26" JSON_C_PREFIX="$PWD/build/native-deps/macos26" DUNLIN_WORKBENCH_SDK="$SDK" DUNLIN_TEST_NODE="/opt/homebrew/bin/node" DUNLIN_TEST_DSH_ASSETS="$ASSETS" DUNLIN_TEST_PLUGIN_ASSETS="$ASSETS" HTTPS_PROXY=http://127.0.0.1:1 https_proxy=http://127.0.0.1:1 HTTP_PROXY=http://127.0.0.1:1 http_proxy=http://127.0.0.1:1 NO_PROXY=localhost,127.0.0.1 no_proxy=localhost,127.0.0.1 PYTHONDONTWRITEBYTECODE=1 DEVELOPER_DIR="$DEV" SDKROOT="$DEV/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk" CLANG_MODULE_CACHE_PATH="$Q/modules" SWIFT_MODULECACHE_PATH="$Q/modules" "$@"
}
export M="$R/mac2"
export L="$PWD/reports/q23/lead"

[[ "$(uname -s)" == Darwin && "$(uname -m)" == arm64 ]]
[[ "$PWD/tests/q23-workbench/mac2.zsh" -ef "$0" && ! -L "$T" && ! -L "$Q" ]]
for dir in "$Q" "$Q/home" "$Q/mac2home" "$Q/modules" "$Q/tmp"; do
    [[ ! -L "$dir" ]]
    mkdir -p "$dir"
done
function mac2_python {
    q23_workbench_env HOME="$Q/mac2home" CFFIXED_USER_HOME="$Q/mac2home" XDG_CONFIG_HOME="$Q/mac2home" XDG_CACHE_HOME="$Q/mac2home" XDG_DATA_HOME="$Q/mac2home" python3.12 -IBu "$@"
}
function mac2_prepare {
    if [[ ! -e "$Q/workbench-debug" ]]; then
        mac2_python "$T/build.py"
        mac2_python "$T/mac2.py" build
    fi
}
function mac2_core {
    mac2_prepare
    mac2_python "$T/mac2.py" policy faults recover
    mac2_python "$T/mac2.py" catalog downloads
    mac2_python "$T/mac2.py" community versions
    mac2_python "$T/mac2.py" hostcontrols engine
    mac2_python "$T/mac2.py" asset_bundle
    mac2_python "$T/mac2.py" inventory lifecycle grants button
    mac2_python "$T/mac2.py" commands
    mac2_python "$T/mac2.py" web
    mac2_python "$T/mac2.py" page storage jobs
}
function mac2_recovery {
    mac2_prepare
    mac2_python "$T/rollback.py" "$CLI" "$SDK"
    mac2_python "$T/node_recovery.py"
    mac2_python "$T/native_supported.py"
}
function mac2_publisher {
    mac2_prepare
    if [[ ! -e "$Q/publisher-debug" ]]; then
        mac2_python "$T/theme_build.py"
    fi
    mac2_python "$T/theme_case.py"
}
mac2_python "$T/mac2.py" pin
case "$1" in
    pin) mac2_python "$T/assets.py" ;;
    baseline) q23_workbench_env zsh -f "$T/replay.zsh" baseline "$SDK" ;;
    core) mac2_core ;;
    h03) mac2_recovery ;;
    h05) mac2_publisher ;;
    all)
        mac2_python "$T/assets.py"
        q23_workbench_env zsh -f "$T/replay.zsh" baseline "$SDK"
        mac2_core
        mac2_recovery
        mac2_publisher
        ;;
    *) print -u2 '可选 pin、baseline、core、h03、h05 或 all'; exit 64 ;;
esac
