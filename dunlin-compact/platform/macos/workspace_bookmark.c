#include "workspace_bookmark.h"

#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int workspace_bookmark_create(int directory, unsigned char **bytes, size_t *size) {
    if (bytes) *bytes = NULL;
    if (size) *size = 0;
    if (!bytes || !size) {
        errno = EINVAL;
        return -1;
    }

    struct stat pinned, named;
    char path[PATH_MAX];
    if (fstat(directory, &pinned) || fcntl(directory, F_GETPATH, path) < 0 ||
        lstat(path, &named))
        return -1;
    if (!S_ISDIR(pinned.st_mode) || pinned.st_uid != geteuid() ||
        (pinned.st_mode & 0777) != 0700 || !S_ISDIR(named.st_mode) ||
        pinned.st_dev != named.st_dev || pinned.st_ino != named.st_ino) {
        errno = EINVAL;
        return -1;
    }

    CFURLRef url = CFURLCreateFromFileSystemRepresentation(
        kCFAllocatorDefault, (const UInt8 *)path, (CFIndex)strlen(path), true);
    if (!url) {
        errno = ENOMEM;
        return -1;
    }
    CFDataRef bookmark = CFURLCreateBookmarkData(kCFAllocatorDefault, url, 0, NULL, NULL, NULL);
    CFRelease(url);
    if (!bookmark) {
        errno = EIO;
        return -1;
    }

    CFIndex length = CFDataGetLength(bookmark);
    int error = 0;
    if (length <= 0 || length > workspace_runner_bookmark_max) error = EFBIG;
    else {
        unsigned char *buffer = malloc((size_t)length);
        if (!buffer) error = ENOMEM;
        else {
            CFDataGetBytes(bookmark, CFRangeMake(0, length), buffer);
            *bytes = buffer;
            *size = (size_t)length;
        }
    }
    CFRelease(bookmark);
    if (!error) return 0;
    errno = error;
    return -1;
}
