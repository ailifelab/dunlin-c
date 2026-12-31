#!/bin/sh
# 从仓库根执行，调用者提供新的隔离目录。只直链任务服务及其原有依赖。
set -eu
umask 077
out=${1:?output directory}
mkdir "$out"
out=$(cd "$out" && pwd)
mkdir "$out/home" "$out/tmp" "$out/cache"
export HOME="$out/home" TMPDIR="$out/tmp" XDG_CACHE_HOME="$out/cache" CLANG_MODULE_CACHE_PATH="$out/cache"
export XDG_CONFIG_HOME="$HOME/config" XDG_DATA_HOME="$HOME/data"
common='-std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -g -pthread'
cc=${CC:-cc}
case $(uname -s) in
  Darwin)
    prefix=${JSON_C_PREFIX:-"$PWD/build/native-deps/macos26"}
    common="$common -D_DARWIN_C_SOURCE -isystem $prefix/include"
    libs="$prefix/lib/libjson-c.a"
    shared=-dynamiclib
    ;;
  Linux)
    if [ -n "${JSON_C_PREFIX:-}" ]; then
      common="$common -isystem $JSON_C_PREFIX/include"
      libs="$JSON_C_PREFIX/lib/libjson-c.a -lm"
    else
      common="$common $(pkg-config --cflags json-c)"
      libs="$(pkg-config --libs json-c) -lm"
    fi
    shared='-shared -fPIC'
    ;;
  *) exit 2 ;;
esac
service=modules/native_task_service/service.c
src='modules/native_command/protocol.c modules/local_transport/socket.c modules/mcp_server/server.c modules/provider_catalog/selection.c modules/content/hash.c dunlin-compact/runtime/json.c'
headers='include/dunlin/native_task_service.h include/dunlin/native_command.h include/dunlin/mcp_server.h include/dunlin/local_transport.h include/dunlin/provider_catalog.h include/dunlin/content_hash.h include/dunlin/compact/json.h'
san='-O1 -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all'
set -x
"$cc" --version
# 旧宿主脚本只用桌面库的释放入口。逐字取现有实现，不另引用户存储及凭据依赖。
printf '#include <stdlib.h>\n' > "$out/free.c"
sed -n '/^void dc_free(void \*p){$/,/^}$/p' desktop/desktop.c >> "$out/free.c"
"$cc" $common -O2 -Iinclude $shared "$service" $src desktop/mcp_local.c "$out/free.c" $libs -o "$out/current.so"
"$cc" $common -O2 -Iinclude dunlin-command/src/mcp/main.c modules/local_transport/socket.c dunlin-compact/runtime/json.c $libs -o "$out/bridge"
"$cc" $common $san -Iinclude tests/mcp_server_sanitized.c "$service" $src desktop/mcp_local.c $libs -o "$out/mcp-san"
"$cc" $common $san -Iinclude tests/native_command_catalog_stress.c "$service" $src $libs -o "$out/catalog-san"
if [ "${LEGACY:-0}" = 1 ]; then
    ref=d8e8a11dab8b6a7a9281b3894d27ae69e92affbc
    for file in "$service" $src $headers; do
        mkdir -p "$out/legacy/$(dirname "$file")"
        git show "$ref:$file" > "$out/legacy/$file"
    done
    (cd "$out/legacy" && "$cc" $common -O2 -Iinclude $shared "$service" $src $libs -o "$out/legacy.so")
fi
"$cc" $common -O2 -Iinclude tests/q21-journal/load.c "$service" $src $libs -o "$out/load"
"$cc" $common $san -Iinclude tests/q21-journal/load.c "$service" $src $libs -o "$out/load-san"
