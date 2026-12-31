#!/bin/bash
# 核心验收先运行。只在允许本机回环的环境中继续，不连接线上服务。
set -euo pipefail
umask 077
ulimit -c 0
test "$(uname -s)" = Darwin
m=tests/q23-settings/mac3
summary=$(mktemp "$PWD/reports/q23/settings/mac3/full.XXXXXX")
bash "$m/recheck.sh" | tee "$summary"
export Q23_SETTINGS_OUTPUT="$(head -1 "$summary")"
out="$Q23_SETTINGS_OUTPUT"
d="$out/.work"
export HOME="$d/home" TMPDIR="$d/tmp" CFFIXED_USER_HOME="$d/home" CLANG_MODULE_CACHE_PATH="$d/cache" SWIFT_MODULECACHE_PATH="$d/cache"
export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
export PATH="$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin:$PATH" SDKROOT="$DEVELOPER_DIR/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
python3.12 -uB "$m/remaining.py" > "$out/expanded.log" 2>&1
python3.12 -uB "$m/loop.py" loop > "$out/loop.log" 2>&1
python3.12 -uB "$m/check.py" > "$out/check.log" 2>&1
tail -1 "$out/check.log"
