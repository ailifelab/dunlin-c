#!/bin/bash
# 只读已有 Linux GUI 对象和桌面库，测试控制器与数据全部放在独立临时目录。
set -euo pipefail
build=$(cd "${1:?请指定 Linux 构建目录}" && pwd)
linux=$(cd "${4:-$(dirname "$0")/..}" && pwd)
root=$(cd "$linux/../.." && pwd)
test_source=${2:-"$linux/tests/chat_recovery.c"}
chat_source=${3:-"$linux/chat.c"}
ulimit -c 0
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
export HOME="$work/home" XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
export TMPDIR="$work/temp" XDG_RUNTIME_DIR="$work/runtime" GDK_BACKEND=x11 GSETTINGS_BACKEND=memory NO_AT_BRIDGE=1
mkdir -m700 "$HOME" "$TMPDIR" "$XDG_RUNTIME_DIR"
webkit=webkit2gtk-4.1
pkg-config --exists "$webkit" || webkit=webkit2gtk-4.0
pkgs=(gtk+-3.0 libsecret-1 libxml-2.0 "$webkit")
objects=()
for object in "$build"/gui/*.o; do
    case "${object##*/}" in chat.o|main.o) continue ;; esac
    objects+=("$object")
done
sha256sum "$test_source" "$chat_source" "$build/lib/libdunlin-desktop.so.1"
cc -D_GNU_SOURCE -DDUNLIN_WITH_DSH -DDUNLIN_WITH_WEBKIT=1 -std=c11 -g -O1 -Wall -Wextra \
   -I"$build/deps/include" -I"$root/include" -I"$root/vendor/libyaml/include" -I"$linux" \
   -include "$root/modules/config_yaml/build_config.h" "-DCHAT_SOURCE=\"$chat_source\"" \
   $(pkg-config --cflags "${pkgs[@]}") "$test_source" "${objects[@]}" \
   -L"$build/lib" -l:libdunlin-desktop.so.1 -Wl,-rpath,"$build/lib" \
   $(pkg-config --libs "${pkgs[@]}") -o "$work/check"
cd "$work"
if [[ "${5:-}" == permissions ]]; then
    xvfb-run -a -s '-screen 0 1400x960x24' dbus-run-session -- timeout 45 ./check
    exit
fi
xvfb-run -a -s '-screen 0 1400x960x24' dbus-run-session -- bash -eu -c '
    rc=0
    for mode in dispatch-chats dispatch-projects dispatch-missing dispatch-model dispatch-ok \
        dispatch-draft dispatch-metadata finish-chats finish-projects finish-messages finish-uncommitted \
        finish-metadata finish-clear finish-newer metadata messages malformed outcomes switch-metadata switch-messages \
        draft-switch draft-refresh draft-send draft-timer; do
        timeout 15 ./check "$mode" || { echo "FAILED $mode"; rc=1; }
    done
    exit "$rc"
'
