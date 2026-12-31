#!/bin/bash
# 串行隔离复验，每次生成新目录，避免覆盖历史宿主及日志。
set -eu
test "$(uname -s)" = Darwin
umask 077
ulimit -c 0
m=tests/q23-settings/mac3
out=$(mktemp -d "$PWD/reports/q23/settings/mac3/repeat.XXXXXX")
echo "$out"
export Q23_SETTINGS_OUTPUT="$out"
d="$out/.work"
mkdir -p "$d/home" "$d/tmp"
export HOME="$d/home" TMPDIR="$d/tmp" CFFIXED_USER_HOME="$d/home" CLANG_MODULE_CACHE_PATH="$d/cache" SWIFT_MODULECACHE_PATH="$d/cache"
export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
export PATH="$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin:$PATH" SDKROOT="$DEVELOPER_DIR/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
export XDG_CONFIG_HOME="$d/home" XDG_DATA_HOME="$d/home" XDG_STATE_HOME="$d/home" XDG_CACHE_HOME="$d/cache"
python3.12 -B -c "import sys;sys.path.insert(0,'$m');import run" > "$out/start.log" 2>&1
rc=0
step(){
  name=$1
  shift
  if "$@" > "$out/$name.log" 2>&1; then echo "PASS $name"; else echo "FAIL $name"; rc=1; fi
}
for mode in mac3 swift; do step "jobs-$mode" bash "$m/jobs.sh" "$mode"; done
for name in assemble readback legacy projects boundary; do step "$name" python3.12 -uB "$m/$name.py"; done
step vault bash "$m/vault.sh"
for name in cross history reference search; do step "$name" python3.12 -uB "$m/$name.py"; done
step primary python3.12 -uB "$m/run.py" original
step extra python3.12 -uB -c "import sys;sys.path.insert(0,'$m');from run import launch,cli,sdk;sys.exit(launch('cli_desktop_workspace','views',[cli,sdk,'views']))"
step end python3.12 -B -c "import sys;sys.path.insert(0,'$m');import run"
exit "$rc"
