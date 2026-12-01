#!/bin/sh
set -eu

mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev
modprobe vmw_vsock_virtio_transport
modprobe virtio-rng

status=0
/opt/dunlin/worker-bootstrap "$@" || status=$?
printf 'Dunlin guest Worker exited %s\n' "$status"
# Keep the kernel up until the host owns and stops the virtual machine.
while :; do sleep 5; done
