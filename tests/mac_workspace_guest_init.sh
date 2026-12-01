#!/bin/sh
set -eu
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev
modprobe virtiofs
mkdir -p /run/dunlin
mount -t virtiofs dunlin-job /run/dunlin
cd /run/dunlin
test "$(cat input/request)" = "workspace fixture"
if touch input/forbidden; then exit 1; fi
test "$(ls /sys/class/net)" = lo
printf '%s\n' 'guest wrote only to output' > output/receipt
setsid /bin/sh -c '
    set -eu
    set -- $(awk "{print \$1, \$6}" /proc/$$/stat)
    test "$1" = "$2"
    touch output/detached-ready
    while [ ! -e output/release ]; do sleep .05; done
    printf "%s\n" "detached guest process wrote" > output/detached-output
    while :; do sleep 1; done
' &
while [ ! -e output/detached-ready ]; do sleep .05; done
sync
printf '%s\n' 'DUNLIN_GUEST_READY' >/dev/console
case " $(cat /proc/cmdline) " in
    *" dunlin_test=shutdown "*)
        touch output/release
        while [ ! -s output/detached-output ]; do sleep .05; done
        sync
        exec poweroff -f
        ;;
esac
while :; do sleep 1; done
