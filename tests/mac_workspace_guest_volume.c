#include "../dunlin-compact/platform/macos/workspace_guest_volume.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv) {
    assert(argc == 3);
    struct statfs ordinary, volume;
    assert(!statfs(argv[1], &ordinary));
    assert(!workspace_guest_volume_matches(&ordinary, argv[1], NULL, 0));
    assert(!workspace_guest_volume_matches(&ordinary, argv[1], NULL, 1));
    int root = open(argv[2], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    assert(root >= 0 && !fstatfs(root, &volume));
    assert(!strcmp(volume.f_mntonname, argv[2]) && !strcmp(volume.f_fstypename, "apfs"));
    assert(volume.f_flags & MNT_RDONLY);
    assert(openat(root, "denied", O_WRONLY | O_CREAT | O_EXCL, 0600) == -1 && errno == EROFS);
    assert(!close(root));

    /* Disk images mounted by this test user can ignore ownership. The
     * production policy must reject that state even on a read-only volume. */
    struct statfs mounted = volume;
    mounted.f_flags |= MNT_IGNORE_OWNERSHIP;
    assert(!workspace_guest_volume_matches(&mounted, argv[2], NULL, 1));
    volume.f_flags &= ~MNT_IGNORE_OWNERSHIP;
    struct statfs original = volume;
    original.f_flags &= ~MNT_RDONLY;
    assert(workspace_guest_volume_matches(&original, argv[2], NULL, 0));
    assert(workspace_guest_volume_matches(&volume, argv[2], &original, 1));
    assert(!workspace_guest_volume_matches(&original, argv[2], &original, 1));
    assert(!workspace_guest_volume_matches(&volume, argv[1], &original, 1));
    mounted = volume;
    mounted.f_flags &= ~MNT_NOSUID;
    assert(!workspace_guest_volume_matches(&mounted, argv[2], &original, 1));
    mounted = volume;
    mounted.f_flags &= ~MNT_NODEV;
    assert(!workspace_guest_volume_matches(&mounted, argv[2], &original, 1));
    mounted = volume;
    mounted.f_fsid.val[0] ^= 1;
    assert(!workspace_guest_volume_matches(&mounted, argv[2], &original, 1));
    mounted = volume;
    strcpy(mounted.f_mntfromname, "/dev/disk999");
    assert(!workspace_guest_volume_matches(&mounted, argv[2], &original, 1));
    puts("PASS: APFS read-only kernel write denial and export mount identity/flag checks");
    return 0;
}
