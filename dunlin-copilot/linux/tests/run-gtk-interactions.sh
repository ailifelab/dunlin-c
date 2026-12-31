#!/bin/bash
# 独立的合成交互回归。只读构建目录，使用临时数据根和独立的 X11 显示。
set -euo pipefail
umask 077
ulimit -c 0
here=$(cd "$(dirname "$0")" && pwd)
linux=$(dirname "$here")
root=$(cd "${1:?仓库绝对路径}" && pwd)
build=$(cd "${2:?构建目录}" && pwd)
shift 2
work=$(mktemp -d "${TMPDIR:?}/gtk-choices.XXXXXXXX")
export HOME="$work/home" TMPDIR="$work/tmp" XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config"
export XDG_RUNTIME_DIR="$work/run" XDG_CACHE_HOME="$work/cache" GSETTINGS_BACKEND=memory GIO_USE_VFS=local
export NO_AT_BRIDGE=1 GDK_BACKEND=x11 GTK_USE_PORTAL=0 LC_ALL=C.UTF-8
export DBUS_SESSION_BUS_ADDRESS="unix:path=$work/no-session"
unset DISPLAY WAYLAND_DISPLAY
mkdir "$HOME" "$TMPDIR" "$XDG_RUNTIME_DIR" "$XDG_CACHE_HOME" "$XDG_CONFIG_HOME" "$XDG_DATA_HOME"
trap 'rm -rf -- "$work"' EXIT
cd "$work"
webkit=webkit2gtk-4.1
pkg-config --exists "$webkit" || webkit=webkit2gtk-4.0
pkgs=(gtk+-3.0 libsecret-1 libxml-2.0 "$webkit")
objects=()
for file in "$build"/gui/*.o; do
    case "${file##*/}" in main.o|chat.o|settings.o|provider_models.o|deepseek.o|surface.o) continue ;; esac
    objects+=("$file")
done
uname -m
pkg-config --modversion gtk+-3.0
cp -L "$build/command/dunlin" .
export LD_LIBRARY_PATH="$build/lib"
sha256sum dunlin "$build/lib/libdunlin-desktop.so.1"
cc -D_GNU_SOURCE -DDUNLIN_WITH_DSH -DDUNLIN_WITH_WEBKIT=1 -std=c11 -O1 -g -Wall -Wextra \
    -ffunction-sections -Wno-unused-function -I"$linux" -I"$root/dunlin-copilot/linux" -I"$build/deps/include" \
    -I"$root/include" -I"$root/vendor/libyaml/include" -include "$root/modules/config_yaml/build_config.h" \
    $(pkg-config --cflags "${pkgs[@]}") "$here/gtk_interactions.c" "$linux"/{chat,settings,provider_models}.c \
    "${objects[@]}" -Wl,--gc-sections,--wrap=dc_workspace_request,--wrap=copilot_run_message,--wrap=dc_list_models \
    -Wl,--wrap=dc_extensions_call,--wrap=dc_identity_request,--wrap=copilot_native_start \
    -Wl,--wrap=copilot_account_models,--wrap=copilot_provider_credential,--wrap=g_file_set_contents \
    -Wl,--wrap=dc_linux_vault_load,--wrap=dc_linux_vault_save \
    -L"$build/lib" -l:libdunlin-desktop.so.1 -Wl,-rpath,"$build/lib" $(pkg-config --libs "${pkgs[@]}") -o check
if [[ $# == 0 ]]; then
    set -- route options session draft account account-route provider-close model-close route-cancel \
        provider-retry route-retry ghost pages-close pages-edit renamed-choice command-name command-hide \
        identity-row theme-busy theme-error popdown stop-search \
        identity-buttons account-auth route-auth provider-retry-stale \
        kimi-rotate chatgpt-rotate deepseek-rotate
fi
xvfb-run -a -s '-screen 0 1280x800x24 -nolock -nolisten tcp -nolisten unix' \
    bash -c 'failed=0; for mode in "$@"; do
        G_DEBUG=fatal-criticals timeout 35 ./check "$mode" || { echo "FAILED $mode status=$?"; failed=1; }
    done; exit "$failed"' bash "$@"
