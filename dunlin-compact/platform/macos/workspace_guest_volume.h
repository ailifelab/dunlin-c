#ifndef DUNLIN_WORKSPACE_GUEST_VOLUME_H
#define DUNLIN_WORKSPACE_GUEST_VOLUME_H

#include <string.h>
#include <sys/mount.h>

/* The trusted guest bootstrap pins the root of a volume created for this
 * task. An ordinary directory or an identically named replacement mount
 * cannot serve as an export barrier. */
static int workspace_guest_volume_matches(const struct statfs *volume, const char *path,
                                            const struct statfs *original, int read_only) {
    const unsigned required = MNT_LOCAL | MNT_NODEV | MNT_NOSUID;
    const unsigned forbidden = MNT_IGNORE_OWNERSHIP | MNT_UNION;
    return (volume->f_flags & required) == required && !(volume->f_flags & forbidden) &&
        !!(volume->f_flags & MNT_RDONLY) == read_only &&
        !strcmp(volume->f_fstypename, "apfs") && !strcmp(volume->f_mntonname, path) &&
        !strncmp(volume->f_mntfromname, "/dev/disk", sizeof "/dev/disk" - 1) &&
        (!original || (!memcmp(&volume->f_fsid, &original->f_fsid, sizeof volume->f_fsid) &&
                      !strcmp(volume->f_mntfromname, original->f_mntfromname)));
}

#endif
