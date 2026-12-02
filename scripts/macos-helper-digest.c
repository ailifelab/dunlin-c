#include <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { digest_size = CC_SHA256_DIGEST_LENGTH, image_limit = 128 * 1024 * 1024 };

static int canonical_path(const char *path) {
    char resolved[PATH_MAX];
    return realpath(path, resolved) && !strcmp(path, resolved);
}

static int open_regular(const char *path, struct stat *info) {
    if (!canonical_path(path)) return -1;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0 && (fstat(fd, info) || !S_ISREG(info->st_mode) || info->st_nlink != 1)) {
        close(fd);
        return -1;
    }
    return fd;
}

static ssize_t read_retry(int fd, void *buffer, size_t size) {
    ssize_t result;
    do result = read(fd, buffer, size);
    while (result < 0 && errno == EINTR);
    return result;
}

static int file_digest(const char *path, int image, unsigned char digest[digest_size]) {
    struct stat info;
    int fd = open_regular(path, &info);
    if (fd < 0) return 0;
    if (image && (info.st_size <= 0 || info.st_size > image_limit)) {
        close(fd);
        return 0;
    }
    CC_SHA256_CTX context;
    CC_SHA256_Init(&context);
    unsigned char buffer[32768];
    off_t remaining = info.st_size;
    while (remaining > 0) {
        size_t wanted = remaining < (off_t)sizeof buffer ? (size_t)remaining : sizeof buffer;
        ssize_t count = read_retry(fd, buffer, wanted);
        if (count <= 0) break;
        CC_SHA256_Update(&context, buffer, (CC_LONG)count);
        remaining -= count;
    }
    int complete = remaining == 0 && read_retry(fd, buffer, 1) == 0;
    close(fd);
    if (complete) CC_SHA256_Final(digest, &context);
    return complete;
}

static int verify(const char *resource, const unsigned char *digests, size_t length) {
    struct stat info;
    unsigned char saved[3 * digest_size + 1];
    int fd = open_regular(resource, &info);
    if (fd < 0) return 0;
    size_t used = 0;
    if (info.st_size == (off_t)length) {
        while (used <= length) {
            ssize_t count = read_retry(fd, saved + used, length + 1 - used);
            if (count < 0) {
                close(fd);
                return 0;
            }
            if (!count) break;
            used += (size_t)count;
        }
    }
    close(fd);
    return used == length && !memcmp(saved, digests, length);
}

static int seal(const char *resource, const unsigned char *digests, size_t length) {
    char parent[PATH_MAX], temporary[PATH_MAX];
    const char *name = strrchr(resource, '/');
    if (!name || name == resource || !name[1] || (size_t)(name - resource) >= sizeof parent)
        return 0;
    size_t parent_length = (size_t)(name - resource);
    memcpy(parent, resource, parent_length);
    parent[parent_length] = '\0';
    struct stat info;
    if (!canonical_path(parent) || stat(parent, &info) || !S_ISDIR(info.st_mode)) return 0;
    if (lstat(resource, &info) == 0) {
        if (!S_ISREG(info.st_mode) || info.st_nlink != 1) return 0;
    } else if (errno != ENOENT) {
        return 0;
    }
    int written = snprintf(temporary, sizeof temporary, "%s/.helper-digest.XXXXXXXX", parent);
    if (written < 0 || (size_t)written >= sizeof temporary) return 0;
    int fd = mkstemp(temporary);
    if (fd < 0) return 0;
    size_t offset = 0;
    while (offset < length) {
        ssize_t count = write(fd, digests + offset, length - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        offset += (size_t)count;
    }
    int complete = offset == length && fchmod(fd, 0644) == 0;
    if (close(fd)) complete = 0;
    if (complete && rename(temporary, resource) == 0) return 1;
    unlink(temporary);
    return 0;
}

int main(int argc, char **argv) {
    if ((argc != 4 && argc != 6) || (strcmp(argv[1], "seal") && strcmp(argv[1], "verify"))) {
        fputs("usage: macos-helper-digest seal|verify digest helper [kernel base]\n", stderr);
        return 2;
    }
    unsigned char digests[3 * digest_size];
    for (int index = 3; index < argc; ++index) {
        if (!file_digest(argv[index], index > 3, digests + (index - 3) * digest_size)) {
            fprintf(stderr, "Invalid helper digest input: %s\n", argv[index]);
            return 1;
        }
    }
    size_t length = (size_t)(argc - 3) * digest_size;
    int success = !strcmp(argv[1], "seal") ? seal(argv[2], digests, length)
                                           : verify(argv[2], digests, length);
    if (!success) fprintf(stderr, "Invalid helper digest resource: %s\n", argv[2]);
    return success ? 0 : 1;
}
