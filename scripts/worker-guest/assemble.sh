#!/bin/sh
set -eu
umask 022
mkdir /guest /pkg
tar -xzf /inputs/alpine-minirootfs-3.24.4-aarch64.tar.gz -C /guest
chmod 755 /guest
mkdir /guest/input
# Use the signed packages and keys from the pinned release, with no indexes.
for pkg in /inputs/*.apk; do
    case "$pkg" in */linux-virt-*) continue ;; esac
    cp "$pkg" /guest/input/
    set -- "$@" "/input/${pkg##*/}"
done
: > /guest/input/repositories
chroot /guest /sbin/apk --no-network --repositories-file /input/repositories add "$@"
rm -rf /guest/input
# APK writes wall-clock timestamps into its install log.
rm -f /guest/var/log/apk.log
tar --warning=no-unknown-keyword -xzf /inputs/linux-virt-6.18.64-r0.apk -C /pkg boot/vmlinuz-virt lib/modules/6.18.64-0-virt
modules=lib/modules/6.18.64-0-virt
mkdir -p "/guest/$modules/kernel/net" "/guest/$modules/kernel/drivers/char"
cp /pkg/"$modules"/modules.* "/guest/$modules/"
cp -R "/pkg/$modules/kernel/net/vmw_vsock" "/guest/$modules/kernel/net/"
cp -R "/pkg/$modules/kernel/drivers/char/hw_random" "/guest/$modules/kernel/drivers/char/"

platform=/src/dunlin-compact/platform/macos
product=/guest/opt/dunlin
mkdir -p "$product/python" "$product/node" "$product/scripts/hosts/node-dsh" \
    "$product/scripts/compat/dsh/vendor/workflow"
gcc -static -Wall -Wextra -Werror -I/src/include "$platform/worker_guest_python_bootstrap.c" \
    -o "$product/worker-bootstrap"
install -m 755 "$platform/worker_guest_init.sh" /guest/init
install -m 644 /src/hosts/python/worker.py /src/hosts/python/sandbox_linux.py "$product/python/"
install -m 644 /src/hosts/node-dsh/*.mjs "$product/scripts/hosts/node-dsh/"
install -m 644 /src/compat/dsh/vendor/workflow/guest.mjs "$product/scripts/compat/dsh/vendor/workflow/"
tar -xJf /inputs/node-v26.13.0-linux-arm64.tar.xz --strip-components=1 -C "$product/node" \
    node-v26.13.0-linux-arm64/bin/node
# Match the verified runtime closure. If upstream introduces another dependency,
# the chroot version check below fails until the runtime lock is reviewed.
for name in libatomic.so.1 libdl.so.2 libm.so.6 libstdc++.so.6 libgcc_s.so.1 libpthread.so.0 libc.so.6; do
    install -D -m 755 "/lib/aarch64-linux-gnu/$name" "/guest/lib/aarch64-linux-gnu/$name"
done
install -m 755 /lib/ld-linux-aarch64.so.1 /guest/lib/ld-linux-aarch64.so.1
test "$(chroot /guest /opt/dunlin/node/bin/node --version)" = v26.13.0
chroot /guest /usr/bin/python3 -B --version
python3 -B /src/scripts/worker-guest/initramfs.py /guest /pkg/boot/vmlinuz-virt /out
