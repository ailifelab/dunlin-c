#!/bin/sh
# Use the pinned local dependency for normal Xcode builds.
set -eu
app=$1
kernel=${DUNLIN_WORKER_GUEST_KERNEL:-}
ramdisk=${DUNLIN_WORKER_GUEST_RAMDISK:-}
if [ -z "$kernel" ] && [ -z "$ramdisk" ]; then
    cache=build/native-deps/worker-guest
    kernel=$cache/kernel
    ramdisk=$cache/initramfs.gz
    if [ ! -e "$kernel" ] && [ ! -e "$ramdisk" ]; then
        printf '%s\n' 'warning: Dunlin Worker guest assets are not provisioned. See scripts/worker-guest/README.md.'
        exit 0
    fi
    (cd "$cache" && shasum -a 256 -c ../../../scripts/worker-guest/default-assets.sha256)
fi
if [ ! -f "$kernel" ] || [ ! -f "$ramdisk" ]; then
    printf '%s\n' 'Worker guest requires both DUNLIN_WORKER_GUEST_KERNEL and DUNLIN_WORKER_GUEST_RAMDISK.' >&2
    exit 2
fi
sh scripts/build-macos-worker-guest-helper.sh "$app/Contents/Helpers/dunlin-worker-guest-helper"
sh scripts/macos-workspace-helper-seal.sh --worker "$app" "$kernel" "$ramdisk"
