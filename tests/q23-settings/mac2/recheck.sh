#!/bin/bash
# 串行隔离复验，每次生成新目录，避免覆盖历史宿主及日志。
set -eu
test "$(uname -s)" = Darwin
umask 077
ulimit -c 0
m=tests/q23-settings/mac2
out=$(mktemp -d "$PWD/reports/q23/settings/mac2/repeat.XXXXXX")
echo "$out"
export Q23_SETTINGS_OUTPUT="$out"
d="$out/.work"
mkdir -p "$d/home" "$d/tmp"
export HOME="$d/home" TMPDIR="$d/tmp" CFFIXED_USER_HOME="$d/home" CLANG_MODULE_CACHE_PATH="$d/cache" SWIFT_MODULECACHE_PATH="$d/cache"
export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
export PATH="$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin:$PATH" SDKROOT="$DEVELOPER_DIR/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
python3.12 -uB "$m/run.py" original > "$out/primary.log" 2>&1
python3.12 -uB -c "import sys;sys.path.insert(0,'$m');from run import launch,cli,sdk;sys.exit(launch('cli_desktop_workspace','views',[cli,sdk,'views']))" > "$out/extra.log" 2>&1
bash "$m/vault.sh" > "$out/vault.log" 2>&1
for test in assemble legacy readback cross projects history reference boundary search; do
  python3.12 -uB "$m/$test.py" > "$out/$test.log" 2>&1
done
for mode in mac2 swift; do
  bash "$m/jobs.sh" "$mode" > "$out/jobs-$mode.log" 2>&1
done
python3.12 -B -c "import sys;sys.path.insert(0,'$m');import run" > "$out/end.log"
echo PASS
