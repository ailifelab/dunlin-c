#!/bin/sh
# 使用已有脚本的原断言。目录和 socket 都由测试宿主创建，不接触桌面身份。
set -eu
umask 077
out=$(cd "${1:?dedicated build}" && pwd)
export HOME="$out/home" TMPDIR="$out/tmp" XDG_CONFIG_HOME="$out/home/config"
export XDG_DATA_HOME="$out/home/data" XDG_CACHE_HOME="$out/cache"
export ASAN_OPTIONS=abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1
py=${PYTHON:-python3}
set -x
"$py" -B tests/q21-journal/repro.py "$out/current.so" "$TMPDIR"
"$py" -B tests/native_command_catalog.py "$out/current.so"
"$py" -B tests/native_command_service.py "$out/current.so"
"$py" -B tests/native_task_effect_checkpoint.py "$out/current.so"
"$py" -B tests/mcp_server.py "$out/current.so" "$out/bridge"
"$py" -B tests/mcp_server_negative.py "$out/current.so" "$out/bridge"
"$out/mcp-san" "$(mktemp -d "$TMPDIR/mcp.XXXXXXXX")"
"$out/catalog-san" "$(mktemp -d "$TMPDIR/catalog.XXXXXXXX")"
