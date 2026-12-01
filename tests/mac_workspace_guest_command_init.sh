#!/bin/sh
set -eu
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev
modprobe virtiofs
mkdir -m 700 /run/dunlin-private
mkdir /run/dunlin-private/transport /work
options=" $(cat /proc/cmdline) "
case "$options" in
    *" dunlin_test=worktree "*|*" dunlin_test=workspace "*|*" dunlin_test=artifacts "*|*" dunlin_test=artifact-owner "*)
        # An older guest must be unable to claim a scoped task via any
        # of its previous transport labels.
        for old in dunlin-worktree-job dunlin-source-job dunlin-job; do
            if mount -t virtiofs "$old" /run/dunlin-private/transport 2>/dev/null; then
                echo "Legacy transport $old was unexpectedly exposed" >&2
                exit 87
            fi
        done
        ;;
esac
case "$options" in
    *" dunlin_test=worktree "*)
        mount -t virtiofs dunlin-sealed-worktree-job /run/dunlin-private/transport
        mkdir -p /Volumes/DunlinWorkspace
        mount -t virtiofs dunlin-workspace /Volumes/DunlinWorkspace
        ;;
    *" dunlin_test=workspace "*|*" dunlin_test=artifacts "*|*" dunlin_test=artifact-owner "*)
        mount -t virtiofs dunlin-sealed-source-job /run/dunlin-private/transport
        mkdir -p /Volumes/DunlinWorkspace
        mount -t virtiofs dunlin-workspace /Volumes/DunlinWorkspace
        if touch /Volumes/DunlinWorkspace/host-write-probe; then
            echo 'Guest root could write into the workspace share' >&2
            exit 87
        fi
        ;;
    *) mount -t virtiofs dunlin-job /run/dunlin-private/transport ;;
esac
channels=/run/dunlin-private/transport
chmod 700 /work
chown 65534:65534 /work
run_job() {
    case "$options" in
        *" dunlin_test=worktree "*) set -- --worktree ;;
        *" dunlin_test=workspace "*|*" dunlin_test=artifacts "*) set -- --artifacts ;;
        *" dunlin_test=artifact-owner "*)
            set -- --artifacts
            (
                until [ -d /work/artifacts ]; do sleep .01; done
                printf 'root-owned\n' > /work/artifacts/foreign
            ) &
            ;;
    esac
    /dunlin-guest-bootstrap /run/dunlin-private /work 65534 65534 "$@"
}
status=0
case "$options" in
    *" dunlin_test=bad-work "*)
        # Exercise the worker's pre-exec failure below the new directory admission.
        touch /work/not-a-directory
        /usr/local/libexec/dunlin-workspace-guest-worker 65534 65534 \
            3<"$channels/input/command" 4>"$channels/output/result" 5</work/not-a-directory \
            > "$channels/output/stdout" 2> "$channels/output/stderr" || status=$?
        ;;
    *) run_job || status=$? ;;
esac
printf '%s\n' "$status" > "$channels/output/worker-status"
case "$options" in
    *" dunlin_test=replay "*)
        second=0
        run_job || second=$?
        printf '%s\n' "$second" > "$channels/output/second-status"
        ;;
esac
case "$options" in
    *" dunlin_detached_writer=1 "*)
        if kill -0 "$(cat /work/detached-pid)" 2>/dev/null; then
            printf 'running\n' > "$channels/output/detached-writer"
        else
            printf 'stopped\n' > "$channels/output/detached-writer"
        fi
        ;;
esac
sync
exec poweroff -f
