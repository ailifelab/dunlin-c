/* 仅在 macOS 检查宿主解码结果和拒绝路径。实际验签、挂载和 VM 握手另由原生入口核验。 */
#include "../dunlin-compact/platform/macos/worker_guest_bundle.c"
#include <assert.h>
#include <sys/mman.h>

static void expect_digest(int dir, const char *digest, off_t length)
{
    struct stat info;
    int fd = regular_file(dir, DUNLIN_WORKER_RAMDISK_NAME, &info);
    assert(fd >= 0 && info.st_size == length && (info.st_mode & 0777) == 0600);
    unsigned char *bytes = mmap(NULL, length, PROT_READ, MAP_PRIVATE, fd, 0);
    assert(bytes != MAP_FAILED);
    unsigned char result[CC_SHA256_DIGEST_LENGTH];
    char hex[65];
    assert(CC_SHA256(bytes, (CC_LONG)length, result));
    for (size_t i = 0; i < sizeof result; ++i) snprintf(hex + i * 2, 3, "%02x", result[i]);
    assert(!strcmp(hex, digest));
    assert(!munmap(bytes, length) && !close(fd));
    assert(!unlinkat(dir, DUNLIN_WORKER_RAMDISK_NAME, 0));
}

int main(int argc, char **argv)
{
    assert(argc == 4);
    const char *raw = "bf7d8fcaec8e5c1f7eff93049cae4abaf79d5206e5859ec3eba7274a5dea9d70";
    const char *packed = "a3a9c2b014e4467c883329baae2be4e221c6ef799889fa23110fd57484f36835";
    int dir = open(argv[1], O_DIRECTORY | O_NOFOLLOW | O_RDONLY);
    int src = open(argv[2], O_DIRECTORY | O_NOFOLLOW | O_RDONLY);
    assert(dir >= 0 && src >= 0);
    char path[PATH_MAX];
    script_prepare own = {0}, pending = {0}, other = {0};
    assert(!stage(src, dir, 2, script_image_digest, argv[1], path, NULL));
    expect_digest(dir, packed, script_packed);
    assert(!stage(src, dir, 2, script_image_digest, argv[1], path, &own));
    expect_digest(dir, raw, script_expanded);
    puts("PASS unchanged package copy, independent script expansion and all three members");
    start_script_prepare(&pending, argv[3], dir);
    assert(pending.group);
    start_script_prepare(&other, argv[3], dir);
    assert(!other.group);
    assert(!stage(src, dir, 2, script_image_digest, argv[1], path, &other));
    expect_digest(dir, packed, script_packed);
    assert(!stage(src, dir, 2, script_image_digest, argv[1], path, &pending));
    struct stat staged, cloned;
    assert(pending.staging >= 0 && !fstat(pending.staging, &staged) && !staged.st_nlink);
    assert(!fstatat(dir, DUNLIN_WORKER_RAMDISK_NAME, &cloned, AT_SYMLINK_NOFOLLOW));
    assert(cloned.st_nlink == 1 && (cloned.st_mode & 07777) == 0600 && !same_inode(&staged, &cloned));
    expect_digest(dir, raw, script_expanded);
    puts("PASS concurrent prepare, one budget, byte identical cpio and original fallback");
    unsigned char wrong[32] = {0};
    assert(stage(src, dir, 2, wrong, argv[1], path, &pending) == EACCES);
    /* 第二次打开后的真实文件不再匹配，严禁发布已提前算好的内容。 */
    assert(!mkdirat(dir, "invalid", 0700));
    int bad = openat(dir, "invalid", O_DIRECTORY | O_NOFOLLOW | O_RDONLY);
    assert(bad >= 0);
    int fd = openat(bad, DUNLIN_WORKER_RAMDISK_NAME, O_RDWR | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0 && !ftruncate(fd, script_packed));
    assert(stage(bad, dir, 2, script_image_digest, argv[1], path, &pending) == EACCES);
    assert(!ftruncate(fd, 3) && pwrite(fd, "abc", 3, 0) == 3);
    assert(stage(bad, dir, 2, script_image_digest, argv[1], path, &pending) == EACCES);
    assert(faccessat(dir, DUNLIN_WORKER_RAMDISK_NAME, F_OK, 0) && errno == ENOENT);
    unsigned char alternate[32];
    assert(CC_SHA256("abc", 3, alternate));
    assert(!stage(bad, dir, 2, alternate, argv[1], path, &pending));
    expect_digest(dir, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", 3);
    assert(!symlinkat("invalid", dir, DUNLIN_WORKER_RAMDISK_NAME));
    assert(stage(src, dir, 2, script_image_digest, argv[1], path, &pending) == EEXIST);
    assert(!unlinkat(dir, DUNLIN_WORKER_RAMDISK_NAME, 0));
    assert(!close(fd) && !unlinkat(bad, DUNLIN_WORKER_RAMDISK_NAME, 0) && !close(bad));
    assert(!unlinkat(dir, "invalid", AT_REMOVEDIR));
    end_script_prepare(&pending);
    assert(!pending.image && !pending.group);
    start_script_prepare(&other, argv[3], dir);
    assert(other.group);
    end_script_prepare(&other);
    assert(!close(src) && !close(dir));
    puts("PASS changed source, wrong digest, truncated archive, other signed digest, exclusive target and cleanup");
}
