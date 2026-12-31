#!/bin/bash
# 测试宿主只读使用已核对的本地签名镜像，不安装或重签。
set -euo pipefail
umask 077
cd "$(dirname "$0")/.."
[[ $(uname -sm) == "Darwin arm64" && $# == 1 && $1 =~ ^build/[A-Za-z0-9_/-]+$ ]]
out="$PWD/$1"
mkdir "$out"
export HOME="$out/home" TMPDIR="$out/tmp" XDG_CONFIG_HOME="$out/config" XDG_DATA_HOME="$out/data"
export CLANG_MODULE_CACHE_PATH="$out/cache" NO_PROXY=127.0.0.1,localhost DUNLIN_TEST_SQL_PROCESS=1
unset PYTHONOPTIMIZE
mkdir "$HOME" "$TMPDIR" "$XDG_CONFIG_HOME" "$XDG_DATA_HOME" "$out/mount"
file=$(python3 -B scripts/worker-guest/restore.py --verified-image)
hdiutil attach -readonly -nobrowse -mountpoint "$out/mount" "$file"
trap 'hdiutil detach "$out/mount" || exit 1' EXIT
mount | grep -F " on $out/mount " | grep -F 'read-only'
app="$out/mount/Dunlin Copilot.app"
helper="$app/Contents/Helpers/dunlin-worker-guest-helper"
codesign --verify --deep --strict "$app"
codesign --verify --strict "$helper"
digest=$(codesign -dv --verbose=4 "$helper" 2>&1 | sed -n 's/^CDHash=//p')
[[ $digest =~ ^[0-9a-f]{40}$ ]]
shasum -a 256 "$helper" "$app"/Contents/Resources/worker-guest-*
MAKEFLAGS=-j4 python3 -B scripts/build-desktop-test-macos.py "$1" --worker-guest-fixture
lib="$out/libdunlin-test.dylib"
otool -L "$lib"
shasum -a 256 "$lib" "$out/inputs.json"
rc=0
for role in 0 3; do
    python3 -B -u tests/mac_worker_guest_roles.py "$lib" "$app/Contents" "$digest" "$role" || rc=1
done
for test in extension_clients extension_sandbox; do
    status=0
    python3 -B -u "tests/desktop_$test.py" "$lib" "$app/Contents/Resources/ExtensionAssets" || status=$?
    echo "$test exit=$status"
    if (( status != 0 )); then rc=1; fi
done
# 真实 VM 负责执行脚本，系统 Node 只用于接入兼容环境。记录两个验收入口各自状态。
node=$(command -v node)
for test in desktop_workflow_agents macos_workflow_parallel; do
    status=0
    python3 -B -u "tests/$test.py" "$lib" "$app/Contents/Resources/ExtensionAssets" "$node" || status=$?
    echo "$test exit=$status"
    if (( status != 0 )); then rc=1; fi
done
exit "$rc"
