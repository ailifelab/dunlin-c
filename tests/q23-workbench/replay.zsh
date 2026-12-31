#!/bin/zsh -f
# 只在仓库根目录调用。新包与同批 SDK 由主线程准备，禁止把应用命令复制出来。
set -eu
set -o noclobber
umask 077
export Q="$PWD/tests/q23-workbench/.scratch"
export R="$PWD/reports/q23/workbench"
export DEBUG="$PWD/build/desktop/xcode-Debug"
export SDK="${2:?需要本轮测试动态库绝对路径}"
export PATH="/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
export DEV="/Applications/Xcode.app/Contents/Developer"
export APP="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app"
export CLI="$APP/Contents/MacOS/dunlin"
export T="$PWD/tests/q23-workbench"
export ASSETS="$APP/Contents/Resources/ExtensionAssets"
function q23_workbench_env {
env -i HOME="$Q/home" TMPDIR="$Q/tmp" TMP="$Q/tmp" TEMP="$Q/tmp" CFFIXED_USER_HOME="$Q/home" XDG_CONFIG_HOME="$Q/home" XDG_DATA_HOME="$Q/home" XDG_CACHE_HOME="$Q/home" PATH="$PATH" LC_ALL=en_US.UTF-8 OPENSSL_PREFIX="$PWD/build/native-deps/macos26" JSON_C_PREFIX="$PWD/build/native-deps/macos26" DUNLIN_WORKBENCH_SDK="$SDK" DUNLIN_TEST_NODE="/opt/homebrew/bin/node" DUNLIN_TEST_DSH_ASSETS="$ASSETS" DUNLIN_TEST_PLUGIN_ASSETS="$ASSETS" HTTPS_PROXY=http://127.0.0.1:1 https_proxy=http://127.0.0.1:1 HTTP_PROXY=http://127.0.0.1:1 http_proxy=http://127.0.0.1:1 NO_PROXY=localhost,127.0.0.1 no_proxy=localhost,127.0.0.1 PYTHONDONTWRITEBYTECODE=1 DEVELOPER_DIR="$DEV" SDKROOT="$DEV/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk" CLANG_MODULE_CACHE_PATH="$Q/modules" SWIFT_MODULECACHE_PATH="$Q/modules" "$@"
}

[[ "$(uname -s)" == Darwin && "$(uname -m)" == arm64 && -x "$CLI" && -f "$SDK" && "$SDK" == /* ]]
[[ "$PWD/tests/q23-workbench/replay.zsh" -ef "$0" && ! -L "$T" && ! -L "$Q" ]]
for dir in "$Q" "$Q/home" "$Q/tmp" "$Q/modules" "$Q/fix"; do
    [[ ! -L "$dir" ]]
    mkdir -p "$dir"
done
function workbench_python {
    q23_workbench_env python3.12 -IBu "$@"
}
function workbench_swift {
    workbench_python "$T/build.py"
    workbench_python "$T/exercise.py" "$CLI" "$SDK" "$@"
}
q23_workbench_env shasum -a 256 "$CLI" "$SDK" "$ASSETS/assets.json"
case "$1" in
    assets)
        workbench_python "$T/assets.py"
        ;;
    h03)
        workbench_python "$T/rollback.py" "$CLI" "$SDK"
        workbench_swift policy faults recover
        ;;
    h05-h08)
        workbench_python "$T/assets.py"
        workbench_swift page storage jobs web hostcontrols engine asset_bundle catalog downloads community versions
        ;;
    host)
        shift 2
        (( $# > 0 ))
        workbench_swift "$@"
        ;;
    baseline)
        workbench_python tests/q22-plugins/workbench.py "$CLI" "$SDK"
        workbench_python tests/cli_desktop_plugin_actions.py "$CLI" "$SDK"
        q23_workbench_env DUNLIN_TEST_PLUGIN_HTTPS=1 python3.12 -IBu tests/cli_desktop_plugins.py "$CLI" "$SDK"
        run_dir=$(mktemp -d "$Q/tmp/baseline.XXXXXX")
        q23_workbench_env HOME="$run_dir" CFFIXED_USER_HOME="$run_dir" python3.12 -IBu tests/q22-n06/check.py "$CLI" "$SDK"
        for stage in next last; do
            run_dir=$(mktemp -d "$Q/tmp/terminal.XXXXXX")
            q23_workbench_env HOME="$run_dir" CFFIXED_USER_HOME="$run_dir" TMPDIR="$run_dir" python3.12 -IBu "reports/q22/5/$stage/test.py" "$SDK" "$CLI"
        done
        ;;
    private)
        workbench_python "$T/link.py"
        workbench_python "$T/rollback.py" "$Q/fix/dunlin" "$Q/fix/owned.dylib"
        workbench_python tests/cli_desktop_plugins.py "$Q/fix/dunlin" "$Q/fix/owned.dylib" controls local python_plugins
        ;;
    *)
        print -u2 '可选 assets、h03、h05-h08、host GROUP...、baseline 或 private'
        exit 64
        ;;
esac
