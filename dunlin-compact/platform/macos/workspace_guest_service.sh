#!/bin/sh
# LaunchDaemon entry inside an offline disposable macOS task guest.
set -eu
umask 077
export PATH=/usr/bin:/bin:/usr/sbin:/sbin

if [ "$(/usr/sbin/sysctl -n kern.hv_vmm_present 2>/dev/null)" != 1 ] ||
   [ "$(/usr/bin/id -u)" != 0 ]; then
    printf '%s\n' 'Dunlin guest service requires root inside a virtual machine.' >&2
    exit 78
fi

private=$(/usr/bin/mktemp -d /private/var/tmp/dunlin-transport.XXXXXXXX)
/bin/mkdir "$private/transport"
workspace=/Volumes/DunlinWorkspace
set --
mode=
if /sbin/mount_virtiofs dunlin-sealed-worktree-job "$private/transport" 2>/dev/null; then
    mode=--worktree
elif /sbin/mount_virtiofs dunlin-sealed-source-job "$private/transport" 2>/dev/null; then
    mode=--artifacts
elif ! /sbin/mount_virtiofs dunlin-job "$private/transport"; then
    /bin/rmdir "$private/transport" "$private"
    # The installed service also sees normal setup boots without a task device.
    exit 0
fi
if [ -n "$mode" ]; then
    if ! /bin/mkdir -m 755 "$workspace" ||
       ! /sbin/mount_virtiofs dunlin-workspace "$workspace"; then
        printf '%s\n' 'Dunlin workspace source could not be mounted.' >&2
        exec /sbin/shutdown -h now
    fi
    set -- "$mode"
fi

uid=$(/usr/bin/id -u nobody)
gid=$(/usr/bin/id -g nobody)
work=$(/usr/bin/mktemp -d /private/var/tmp/dunlin-work.XXXXXXXX)
if [ -n "$mode" ]; then
    # This container belongs to the disposable guest system disk. Add a
    # task-only volume so export can seal it without touching the guest OS.
    if ! container=$(/usr/sbin/diskutil info -plist /System/Volumes/Data |
                     /usr/bin/plutil -extract APFSContainerReference raw -o - -) ||
       ! /usr/sbin/diskutil apfs addVolume "$container" APFSX DunlinTask -quota 8g -mountpoint "$work" ||
       ! info=$(/usr/sbin/diskutil info -plist "$work") ||
       ! mounted=$(printf '%s' "$info" | /usr/bin/plutil -extract MountPoint raw -o - -) ||
       [ "$mounted" != "$work" ] ||
       ! device=$(printf '%s' "$info" | /usr/bin/plutil -extract DeviceNode raw -o - -) ||
       ! /usr/sbin/diskutil enableOwnership "$device" ||
       ! /usr/sbin/diskutil unmount "$device" ||
       ! /usr/sbin/diskutil mount nobrowse -mountOptions nodev,nosuid -mountPoint "$work" "$device"; then
        printf '%s\n' 'Dunlin guest task volume could not be prepared.' >&2
        exec /sbin/shutdown -h now
    fi
fi
if ! /usr/sbin/chown "$uid:$gid" "$work" || ! /bin/chmod 700 "$work"; then
    printf '%s\n' 'Dunlin guest working directory could not be prepared.' >&2
    exec /sbin/shutdown -h now
fi
status=0
/usr/local/libexec/dunlin-workspace-guest-bootstrap "$private" "$work" "$uid" "$gid" "$@" || status=$?
/bin/sync
# A descendant may still hold the read-only source mount. Guest shutdown owns it.
if ! /sbin/umount "$private/transport"; then
    printf '%s\n' 'Dunlin guest could not unmount the task transport.' >&2
elif ! /bin/rmdir "$private/transport" "$private"; then
    printf '%s\n' 'Dunlin guest could not remove the task transport directory.' >&2
fi
if [ "$status" != 0 ]; then
    printf 'Dunlin guest bootstrap exited %s.\n' "$status" >&2
fi
# The host discards this guest disk copy, including the scratch work directory.
exec /sbin/shutdown -h now
