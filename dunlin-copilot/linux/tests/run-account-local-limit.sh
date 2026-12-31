#!/bin/bash
# 仅链接调用者提供的独立构建，使用私有临时数据根，访问密钥库和目录的边界均由夹具接管。
set -euo pipefail
umask 077
ulimit -c 0
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:?源码目录}" && pwd)
build=$(cd "${2:?构建目录}" && pwd)
linux="$root/dunlin-copilot/linux"
work=$(mktemp -d "${TMPDIR:?}/account-limit.XXXXXXXX")
export HOME="$work/home" TMPDIR="$work/tmp" XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config"
export XDG_RUNTIME_DIR="$work/run" XDG_CACHE_HOME="$work/cache" GSETTINGS_BACKEND=memory GIO_USE_VFS=local
export NO_AT_BRIDGE=1 GDK_BACKEND=x11 GTK_USE_PORTAL=0 LC_ALL=C.UTF-8 G_DEBUG=fatal-criticals
export DBUS_SESSION_BUS_ADDRESS="unix:path=$work/no-session"
unset DISPLAY WAYLAND_DISPLAY
mkdir "$HOME" "$TMPDIR" "$XDG_RUNTIME_DIR" "$XDG_CACHE_HOME" "$XDG_CONFIG_HOME" "$XDG_DATA_HOME"
trap 'rm -rf -- "$work"' EXIT
cd "$work"
webkit=webkit2gtk-4.1
pkg-config --exists "$webkit" || webkit=webkit2gtk-4.0
pkgs=(gtk+-3.0 libsecret-1 libxml-2.0 "$webkit")
objects=()
guard_objects=()
for file in "$build"/gui/*.o; do
    [[ ${file##*/} == main.o ]] || objects+=("$file")
    case ${file##*/} in
        main.o|chat.o|settings.o|provider_models.o|deepseek.o|surface.o) ;;
        *) guard_objects+=("$file") ;;
    esac
done
# 窗口用产品目标文件。无窗口边界需要直接驱动静态入口，沿用旧严格用例的夹具前缀。
sed '/^int main(int argc/,$d' "$linux/tests/gtk_interactions.c" > account_guard_support.inc
sha256sum "$here"/account_local_limit_{gtk,guard}.c "$linux/tests"/gtk_{reliability,interactions}.c \
    account_guard_support.inc "$build/lib/libdunlin-desktop.so.1"
build_probe() {
    local name=$1
    shift
    cc -D_GNU_SOURCE -DDUNLIN_WITH_DSH -DDUNLIN_WITH_WEBKIT=1 -std=c11 -O1 -g -Wall -Wextra \
        -Wno-unused-function -I"$work" -I"$linux/tests" -I"$linux" -I"$build/deps/include" -I"$root/include" \
        -I"$root/vendor/libyaml/include" -include "$root/modules/config_yaml/build_config.h" \
        $(pkg-config --cflags "${pkgs[@]}") "$@" \
        -Wl,--wrap=dc_workspace_request,--wrap=copilot_run_message,--wrap=dc_list_models \
        -Wl,--wrap=dc_extensions_call,--wrap=dc_identity_request,--wrap=copilot_native_start \
        -Wl,--wrap=dc_linux_vault_load,--wrap=dc_linux_vault_save,--wrap=copilot_account_models \
        -L"$build/lib" -l:libdunlin-desktop.so.1 -Wl,-rpath,"$build/lib" $(pkg-config --libs "${pkgs[@]}") -o "$name"
    sha256sum "$name"
}
build_probe probe "$here/account_local_limit_gtk.c" "${objects[@]}"
build_probe guard -ffunction-sections "$here/account_local_limit_guard.c" "$linux"/{chat,settings,provider_models}.c \
    "${guard_objects[@]}" -Wl,--gc-sections,--wrap=copilot_provider_credential,--wrap=g_file_set_contents
xvfb-run -a -s '-screen 0 1280x800x24 -nolock -nolisten tcp -nolisten unix' bash -c '
    rc=0
    for kind in kimi chatgpt; do
        timeout 35 ./guard "$kind" || { echo "FAILED guard $kind status=$?"; rc=1; }
        for rows in legacy mixed; do
            timeout 35 ./probe "$kind" "$rows" || { echo "FAILED $kind $rows status=$?"; rc=1; }
        done
    done
    exit "$rc"
'
