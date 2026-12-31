#!/bin/sh
# 普通 Xcode 构建同时校验原始缓存与封存后资源，显式镜像对保留自定义输入。
set -eu
app=$1
kernel=${DUNLIN_WORKER_GUEST_KERNEL:-}
ramdisk=${DUNLIN_WORKER_GUEST_RAMDISK:-}
bundled=
if [ -z "$kernel" ] && [ -z "$ramdisk" ]; then
    bundled=$PWD/scripts/worker-guest/bundled-assets.sha256
    cache=build/native-deps/worker-guest
    kernel=$cache/kernel
    ramdisk=$cache/initramfs.gz
    if [ ! -e "$kernel" ] && [ ! -e "$ramdisk" ] && [ ! -L "$kernel" ] && [ ! -L "$ramdisk" ]; then
        # 只恢复固定镜像数据，助手始终由当前源码重新构建和签名。
        python3 -B scripts/worker-guest/restore.py --local "$cache" || {
            status=$?
            [ "$status" = 3 ] || exit "$status"
            printf '%s\n' 'warning: Dunlin Worker guest assets are not provisioned. See scripts/worker-guest/README.md.'
            exit 0
        }
    fi
    python3 -B scripts/worker-guest/restore.py --check-cache "$cache"
fi
if [ ! -f "$kernel" ] || [ ! -f "$ramdisk" ]; then
    printf '%s\n' 'Worker guest requires both DUNLIN_WORKER_GUEST_KERNEL and DUNLIN_WORKER_GUEST_RAMDISK.' >&2
    exit 2
fi
sh scripts/build-macos-worker-guest-helper.sh "$app/Contents/Helpers/dunlin-worker-guest-helper"
sh scripts/macos-workspace-helper-seal.sh --worker "$app" "$kernel" "$ramdisk"
if [ -n "$bundled" ]; then
    (cd "$app/Contents/Resources" && shasum -a 256 -c "$bundled")
fi
