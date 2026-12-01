#define _POSIX_C_SOURCE 200809L
#include "worker_guest_package.h"
#include "package_store.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define GUEST_PACKAGE_PATH "opt/dunlin/package"

typedef struct {
    int fd;
    uint32_t inode;
    const dc_hooks *hooks;
    char previous[513];
} package_archive;

static int cancelled(const package_archive *archive)
{
    const dc_hooks *hooks = archive->hooks;
    return hooks && hooks->cancelled && hooks->cancelled(hooks->user);
}

static int write_bytes(package_archive *archive, const void *bytes, size_t length)
{
    const char *data = bytes;
    while (length) {
        if (cancelled(archive)) return 0;
        size_t chunk = length > 65536 ? 65536 : length;
        ssize_t written = write(archive->fd, data, chunk);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return 0;
        data += written;
        length -= (size_t)written;
    }
    return 1;
}

static int pad(package_archive *archive, uint64_t bytes)
{
    static const char zeroes[3] = {0};
    return write_bytes(archive, zeroes, (size_t)((4 - bytes % 4) % 4));
}

/* newc uses fixed-width hex fields, NUL-terminated names and 4-byte alignment.
 * Single-link entries never share inode identity or extract as hard links. */
static int member(package_archive *archive, const char *name, uint32_t mode,
    const void *bytes, uint32_t length)
{
    char header[111];
    uint32_t namesize = (uint32_t)strlen(name) + 1;
    int size = snprintf(header, sizeof header,
        "070701%08" PRIx32 "%08" PRIx32 "00000000000000000000000100000000"
        "%08" PRIx32 "00000000000000000000000000000000%08" PRIx32 "00000000",
        ++archive->inode, mode, length, namesize);
    return size == 110 && write_bytes(archive, header, 110) &&
        write_bytes(archive, name, namesize) && pad(archive, 110 + namesize) &&
        write_bytes(archive, bytes, length) && pad(archive, length);
}

static int package_file(void *raw, const char *path, const void *bytes, size_t length)
{
    package_archive *archive = raw;
    char name[sizeof GUEST_PACKAGE_PATH + 513];
    int size = snprintf(name, sizeof name, "%s/%s", GUEST_PACKAGE_PATH, path);
    if (size < 0 || (size_t)size >= sizeof name || length > UINT32_MAX ||
        strcmp(archive->previous, path) >= 0) return 0;

    char *relative = name + sizeof GUEST_PACKAGE_PATH;
    for (char *slash = strchr(relative, '/'); slash; slash = strchr(slash + 1, '/')) {
        size_t prefix = (size_t)(slash - relative);
        if (!strncmp(archive->previous, path, prefix) && archive->previous[prefix] == '/') continue;
        *slash = '\0';
        if (!member(archive, name, 0040555, NULL, 0)) return 0;
        *slash = '/';
    }
    if (!member(archive, name, 0100444, bytes, (uint32_t)length)) return 0;
    memcpy(archive->previous, path, strlen(path) + 1);
    return 1;
}

int dc_worker_guest_append_package(int image, const char *directory, struct json_object *files,
    const dc_hooks *hooks)
{
    struct stat info;
    if (fstat(image, &info) || !S_ISREG(info.st_mode) || info.st_size <= 0 ||
        lseek(image, 0, SEEK_END) != info.st_size) return 0;
    package_archive archive = {.fd = image, .hooks = hooks};
    return !cancelled(&archive) && pad(&archive, (uint64_t)info.st_size) &&
        member(&archive, GUEST_PACKAGE_PATH, 0040555, NULL, 0) &&
        dc_package_visit_verified(directory, files, package_file, &archive) &&
        member(&archive, "TRAILER!!!", 0, NULL, 0) && !cancelled(&archive);
}
