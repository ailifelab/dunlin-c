#include "../dunlin-compact/platform/macos/worker_guest_layout.h"
#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { worker_image_limit = 128 * 1024 * 1024 };

static int real_single_link_file(const char *path) {
    struct stat info;
    char resolved[PATH_MAX];
    return !lstat(path, &info) && S_ISREG(info.st_mode) && info.st_nlink == 1 &&
           realpath(path, resolved) && !strcmp(path, resolved);
}

static CFPropertyListRef read_plist(const char *path) {
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(
        kCFAllocatorDefault, (const UInt8 *)path, (CFIndex)strlen(path), false);
    if (!url) return NULL;
    CFReadStreamRef stream = CFReadStreamCreateWithFile(kCFAllocatorDefault, url);
    CFRelease(url);
    if (!stream) return NULL;

    CFPropertyListRef plist = NULL;
    if (CFReadStreamOpen(stream)) {
        plist = CFPropertyListCreateWithStream(kCFAllocatorDefault, stream, 0,
                                               kCFPropertyListImmutable, NULL, NULL);
        CFReadStreamClose(stream);
    }
    CFRelease(stream);
    return plist;
}

static int equal_entitlements(const char *expected_path, const char *signed_path) {
    CFPropertyListRef expected = read_plist(expected_path);
    CFPropertyListRef signed_plist = read_plist(signed_path);
    int equal = expected && signed_plist &&
                CFGetTypeID(expected) == CFDictionaryGetTypeID() &&
                CFGetTypeID(signed_plist) == CFDictionaryGetTypeID() &&
                CFEqual(expected, signed_plist);
    if (expected) CFRelease(expected);
    if (signed_plist) CFRelease(signed_plist);
    return equal;
}

static ssize_t read_retry(int fd, void *buffer, size_t length) {
    ssize_t count;
    do count = read(fd, buffer, length);
    while (count < 0 && errno == EINTR);
    return count;
}

static int copy_image(int input, int output, off_t remaining) {
    unsigned char buffer[32768];
    while (remaining > 0) {
        size_t length = remaining < (off_t)sizeof buffer ? (size_t)remaining : sizeof buffer;
        ssize_t count = read_retry(input, buffer, length);
        if (count <= 0) return 0;
        for (ssize_t offset = 0; offset < count;) {
            ssize_t written = write(output, buffer + offset, (size_t)(count - offset));
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) return 0;
            offset += written;
        }
        remaining -= count;
    }
    return read_retry(input, buffer, 1) == 0;
}

static int image_digest(int fd, unsigned char digest[CC_SHA256_DIGEST_LENGTH]) {
    CC_SHA256_CTX ctx;
    if (lseek(fd, 0, SEEK_SET) < 0 || !CC_SHA256_Init(&ctx)) return 0;
    unsigned char buffer[32768];
    ssize_t n;
    while ((n = read_retry(fd, buffer, sizeof buffer)) > 0)
        if (!CC_SHA256_Update(&ctx, buffer, (CC_LONG)n)) return 0;
    return n == 0 && CC_SHA256_Final(digest, &ctx);
}

/* 旧 initramfs 在第二、三个 gzip 成员间填了一个零。内核容许该填充，
 * 但通用 gzip 读取器会在这里停止。仅修改命中原始摘要的私有临时副本，
 * 不扫描未知镜像的魔数，也不改写缓存、内核或成员内部的任何字节。 */
static int contiguous_ramdisk(int fd, off_t size) {
    static const unsigned char original[CC_SHA256_DIGEST_LENGTH] = {
        0x9b,0x32,0x4f,0x41,0xff,0x60,0xd3,0x2f,0x83,0xf7,0x70,0x87,0xa0,0x3b,0x93,0xc9,
        0xb3,0x1a,0x15,0x6f,0x16,0x61,0x49,0x16,0xbe,0xe6,0x4b,0x4e,0xc5,0x12,0xd3,0x03
    };
    if (size != script_packed + 1) return 1;
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    if (!image_digest(fd, digest)) return 0;
    if (memcmp(digest, original, sizeof digest)) return 1;
    unsigned char tail[1 + script_third];
    return pread(fd, tail, sizeof tail, script_third_offset) == (ssize_t)sizeof tail &&
           tail[0] == 0 && !memcmp(tail + 1, "\x1f\x8b\x08", 3) &&
           pwrite(fd, tail + 1, script_third, script_third_offset) == script_third &&
           !ftruncate(fd, script_packed) && image_digest(fd, digest) &&
           !memcmp(digest, script_image_digest, sizeof digest);
}

static int install_worker_image(const char *source, const char *destination, int ramdisk) {
    /* 输入允许通过构建缓存的别名读取，只在目标目录内独占创建临时文件。 */
    int input = open(source, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat info;
    if (input < 0 || fstat(input, &info) || !S_ISREG(info.st_mode) ||
        info.st_size < 1 || info.st_size > worker_image_limit) {
        if (input >= 0) close(input);
        fprintf(stderr, "Missing or oversized worker guest image input: %s\n", source);
        return 0;
    }
    char temporary[PATH_MAX];
    int length = snprintf(temporary, sizeof temporary, "%s.next.XXXXXXXX", destination);
    int output = length >= 0 && (size_t)length < sizeof temporary ? mkstemp(temporary) : -1;
    int complete = 0;
    if (output >= 0) {
        complete = copy_image(input, output, info.st_size) &&
                   (!ramdisk || contiguous_ramdisk(output, info.st_size)) &&
                   fchmod(output, 0644) == 0;
        if (close(output)) complete = 0;
        complete = complete && rename(temporary, destination) == 0;
        if (!complete) unlink(temporary);
    }
    close(input);
    if (!complete) fprintf(stderr, "Cannot install worker guest image: %s\n", destination);
    return complete;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "check-helper"))
        return real_single_link_file(argv[2]) ? 0 : 1;
    if (argc == 4 && !strcmp(argv[1], "compare-entitlements"))
        return equal_entitlements(argv[2], argv[3]) ? 0 : 1;
    if (argc == 4 && !strcmp(argv[1], "install-worker-image"))
        return install_worker_image(argv[2], argv[3], 0) ? 0 : 1;
    if (argc == 4 && !strcmp(argv[1], "install-worker-ramdisk"))
        return install_worker_image(argv[2], argv[3], 1) ? 0 : 1;
    fputs("usage: macos-workspace-helper-seal check-helper helper\n"
          "       macos-workspace-helper-seal compare-entitlements expected signed\n"
          "       macos-workspace-helper-seal install-worker-image source destination\n"
          "       macos-workspace-helper-seal install-worker-ramdisk source destination\n", stderr);
    return 2;
}
