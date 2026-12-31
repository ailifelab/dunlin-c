#!/bin/bash
# 只在仓库根目录运行，保留已有日志，重跑时保存新的宿主输入。
set -eu
umask 077
test "$(uname -s)" = Darwin
R=reports/q23/settings
D="$PWD/$R/.work"
F="$R/fix"
T=tests/q23-settings/fix
mkdir -p "$D/home" "$D/tmp" "$D/cache"
export HOME="$D/home" CFFIXED_USER_HOME="$D/home" XDG_CONFIG_HOME="$D/home" XDG_CACHE_HOME="$D/cache"
export TMPDIR="$D/tmp" CLANG_MODULE_CACHE_PATH="$D/cache" SWIFT_MODULECACHE_PATH="$D/cache"
export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
export PATH="$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin:$PATH"
export SDKROOT="$DEVELOPER_DIR/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
run=$(mktemp -d "$F/recheck.XXXXXX")
echo "$run"
export Q23_PROJECT_RUN="$PWD/$run"
python3.12 -uB "$T/projects.py" > "$run/projects.log" 2>&1
python3.12 -uB "$T/remote.py" > "$run/remote.log" 2>&1
python3.12 -B tests/macos_project_remove.py build/q23-a/libdunlin-test.dylib "$D/$(basename "$run")" > "$run/regression.log" 2>&1
python3.12 -B "$T/typecheck.py" > "$run/type.log" 2>&1
