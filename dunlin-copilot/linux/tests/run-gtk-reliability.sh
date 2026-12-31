#!/bin/bash
# 只在指定的临时目录编译受测文件，运行时使用独立 X11、会话总线和数据目录。
set -euo pipefail
umask 077
ulimit -c 0
here=$(cd "$(dirname "$0")" && pwd)
linux=$(dirname "$here")
root=${1:?需指定只读仓库路径}
build=${2:?需指定只读 Linux 构建路径}
work=$(mktemp -d "${TMPDIR:?}/gtk-check.XXXXXXXX")
export HOME="$work/home" TMPDIR="$work/tmp" XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config"
export XDG_RUNTIME_DIR="$work/run" XDG_CACHE_HOME="$work/cache" GSETTINGS_BACKEND=memory GIO_USE_VFS=local
export NO_AT_BRIDGE=1 GDK_BACKEND=x11 GTK_USE_PORTAL=0 LC_ALL=C.UTF-8
unset DBUS_SESSION_BUS_ADDRESS DISPLAY WAYLAND_DISPLAY
mkdir "$HOME" "$TMPDIR" "$XDG_RUNTIME_DIR" "$XDG_CACHE_HOME" "$XDG_CONFIG_HOME" "$XDG_DATA_HOME"
trap 'rm -rf -- "$work"' EXIT
cd "$work"
webkit=webkit2gtk-4.1
pkg-config --exists "$webkit" || webkit=webkit2gtk-4.0
pkgs=(gtk+-3.0 libsecret-1 libxml-2.0 "$webkit")
objects=()
for file in "$build"/gui/*.o; do
    case "${file##*/}" in main.o|chat.o|settings.o|provider_models.o) continue ;; esac
    objects+=("$file")
done
ccflags=(-D_GNU_SOURCE -DDUNLIN_WITH_DSH -DDUNLIN_WITH_WEBKIT=1 -std=c11 -O1 -g -Wall -Wextra
    -I"$linux" -I"$root/dunlin-copilot/linux" -I"$build/deps/include" -I"$root/include" -I"$root/vendor/libyaml/include"
    -include "$root/modules/config_yaml/build_config.h" $(pkg-config --cflags "${pkgs[@]}"))
ldflags=(-L"$build/lib" -l:libdunlin-desktop.so.1 -Wl,-rpath,"$build/lib" $(pkg-config --libs "${pkgs[@]}"))
uname -m
pkg-config --modversion gtk+-3.0
sha256sum "$here/gtk_reliability.c" "$here/run-gtk-reliability.sh" "$linux"/{chat,main,settings,provider_models}.c "$linux"/{settings,chat,provider_models}.h "$build/lib/libdunlin-desktop.so.1"
for unit in chat settings provider_models; do
    cc "${ccflags[@]}" -c "$linux/$unit.c" -o "$unit.o"
done
cc "${ccflags[@]}" "$here/gtk_reliability.c" chat.o settings.o provider_models.o "${objects[@]}" \
    -Wl,--wrap=dc_workspace_request,--wrap=copilot_run_message,--wrap=dc_list_models \
    -Wl,--wrap=dc_extensions_call,--wrap=dc_identity_request,--wrap=copilot_native_start \
    "${ldflags[@]}" -o check
# 会话总线不提供任何服务激活目录，X11 只使用本机抽象套接字。
cat > bus.conf <<EOF
<busconfig><type>session</type><listen>unix:tmpdir=$TMPDIR</listen>
<policy context="default"><allow send_destination="*"/><allow receive_sender="*"/><allow own="*"/></policy></busconfig>
EOF
run_display() {
    xvfb-run -a -s '-screen 0 1280x800x24 -nolock -nolisten tcp -nolisten unix' \
        dbus-run-session --config-file="$work/bus.conf" -- "$@"
}
rc=0
run_display bash -eu -c '
    failed=0
    for mode in editor-lock group-busy group-read same-model permission-read close identity permission-busy settings-reopen provider-busy model-busy provider-error model-error; do
        timeout 14 ./check "$mode" || { echo "FAILED $mode status=$?"; failed=1; }
    done
    exit "$failed"
' || rc=$?
if [[ "${3:-}" == full ]]; then
    # 与本轮同一套 GTK 对象联测既有回归，不改动旧脚本或原有断言。
    cc "${ccflags[@]}" "$here/chat_recovery.c" settings.o provider_models.o "${objects[@]}" "${ldflags[@]}" -o recovery
    cc "${ccflags[@]}" "$here/permission_default.c" settings.o provider_models.o "${objects[@]}" "${ldflags[@]}" -o permissions
    # 旧的对话框夹具自行实现了聊天宿主，保持其原本的链接范围和未使用段回收。
    cc -D_GNU_SOURCE -std=c11 -O1 -g -ffunction-sections -Wall -Wextra -Wno-unused-function \
        -I"$linux" -I"$root/dunlin-copilot/linux" -I"$build/deps/include" -I"$root/include" \
        $(pkg-config --cflags gtk+-3.0 libsecret-1) \
        "$here/dialog_owner.c" "$linux/settings.c" "$linux/provider_models.c" \
        "$root/dunlin-copilot/linux/"{ui,appearance,deepseek,native_vault,mcp,web_search_settings}.c \
        -L"$build/lib" -l:libdunlin-desktop.so.1 -Wl,--gc-sections -Wl,-rpath,"$build/lib" \
        $(pkg-config --libs gtk+-3.0 libsecret-1) -o dialogs
    run_display bash -eu -c '
        timeout 30 ./permissions
        timeout 60 ./dialogs
        for mode in dispatch-chats dispatch-projects dispatch-missing dispatch-model dispatch-ok \
            dispatch-draft dispatch-metadata finish-chats finish-projects finish-messages finish-uncommitted \
            finish-metadata finish-clear finish-newer metadata messages malformed outcomes switch-metadata switch-messages \
            draft-switch draft-refresh draft-send draft-timer; do
            timeout 15 ./recovery "$mode"
        done
    '
fi
exit "$rc"
