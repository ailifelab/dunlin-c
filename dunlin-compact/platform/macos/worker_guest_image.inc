/* 仅限 macOS 脚本 Guest 的固定发布镜像。引导器也接受未压缩的 cpio；
 * 在宿主上并行展开三个独立 gzip 成员，避免在虚拟机内串行解压整个运行时。
 * 其他签名版本、需要追加插件包的镜像仍走逐字节复制。 */
#include "worker_guest_layout.h"
#include <dispatch/dispatch.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/clonefile.h>
#include <zlib.h>

enum { script_expanded = 268858316 };

typedef struct {
    const unsigned char *bytes;
    unsigned char *output;
    unsigned offset, packed, position, size;
    int valid;
} script_member;

typedef struct {
    dispatch_group_t group;
    unsigned char *image;
    int fd, task, staging;
} script_prepare;

/* 同一进程至多一份只用于本次启动的暂存区。无空闲份额时沿用签名原件。 */
static atomic_flag preparing_script = ATOMIC_FLAG_INIT;

static void expand_script_member(void *raw, size_t index)
{
    script_member *member = (script_member *)raw + index;
    z_stream z = {0};
    z.next_in = (Bytef *)(member->bytes + member->offset);
    z.avail_in = member->packed;
    z.next_out = member->output + member->position;
    z.avail_out = member->size;
    /* 校验 gzip 的每个 CRC 和原长。输入已先核对整个固定归档的摘要。 */
    if (inflateInit2(&z, MAX_WBITS + 16) != Z_OK) return;
    int complete = inflate(&z, Z_FINISH) == Z_STREAM_END && !z.avail_in && !z.avail_out;
    member->valid = inflateEnd(&z) == Z_OK && complete;
}

static int read_script_image(int fd, unsigned char *bytes)
{
    size_t have = 0;
    while (have < script_packed) {
        ssize_t n = pread(fd, bytes + have, script_packed - have, (off_t)have);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        have += (size_t)n;
    }
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    return CC_SHA256(bytes, script_packed, digest) && !memcmp(digest, script_image_digest, sizeof digest);
}

static int write_script_image(int fd, const unsigned char *image)
{
    size_t done = 0;
    while (done < script_expanded) {
        ssize_t n = write(fd, image + done, script_expanded - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n ? errno : EIO;
        done += (size_t)n;
    }
    return 0;
}

/* 只在本次私有目录独占创建空文件，移除名字并确认没有链接后才写入。
 * 归档必须已命中固定摘要且全部成员校验成功。失败时不依赖临时文件。 */
static int anonymous_script_image(int task, const unsigned char *image)
{
    char folder[PATH_MAX], name[48];
    struct stat info;
    if (task_path(task, folder, &info)) return -1;
    snprintf(name, sizeof name, ".guest-%08x%08x", arc4random(), arc4random());
    int fd = openat(task, name, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0000);
    if (fd < 0) return -1;
    if (unlinkat(task, name, 0) || fstat(fd, &info) || info.st_nlink || !S_ISREG(info.st_mode) ||
        fchmod(fd, 0600) || write_script_image(fd, image)) {
        close(fd);
        return -1;
    }
    return fd;
}

static void prepare_script_bytes(void *raw)
{
    script_prepare *pending = raw;
    unsigned char *bytes = malloc(script_packed);
    if (bytes && read_script_image(pending->fd, bytes)) {
        unsigned char *out = malloc(script_expanded);
        if (out) {
            /* 封存后成员紧邻，展开后的三个 cpio 区间保持不变。 */
            script_member parts[] = {
                {bytes, out, 0, script_first, 0, 212195372, 0},
                {bytes, out, script_first, script_second, 212195372, 56639240, 0},
                {bytes, out, script_third_offset, script_third, 268834612, 23704, 0},
            };
            const size_t count = sizeof parts / sizeof parts[0];
            dispatch_apply_f(count, DISPATCH_APPLY_AUTO, parts, expand_script_member);
            size_t n = 0;
            while (n < count && parts[n].valid) ++n;
            if (n == count) pending->image = out;
            else free(out);
        }
    }
    free(bytes);
    if (pending->image && pending->group)
        pending->staging = anonymous_script_image(pending->task, pending->image);
}

/* 任务目录描述符借用至 end_script_prepare。与整包校验并行处理固定摘要的
 * 公开归档，认证结束前不发布引导文件、不执行候选代码。 */
static void start_script_prepare(script_prepare *pending, const char *path, int task)
{
    if (!pending || pending->group || atomic_flag_test_and_set(&preparing_script)) return;
    const int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    int root = open(path, flags);
    int contents = root < 0 ? -1 : openat(root, "Contents", flags);
    int assets = contents < 0 ? -1 : openat(contents, "Resources", flags);
    struct stat info;
    int fd = assets < 0 ? -1 : regular_file(assets, DUNLIN_WORKER_RAMDISK_NAME, &info);
    if (assets >= 0) close(assets);
    if (contents >= 0) close(contents);
    if (root >= 0) close(root);
    if (fd >= 0 && info.st_size == script_packed && (pending->group = dispatch_group_create())) {
        pending->fd = fd;
        pending->task = task;
        pending->staging = -1;
        dispatch_group_async_f(pending->group, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
                               pending, prepare_script_bytes);
    } else {
        if (fd >= 0) close(fd);
        atomic_flag_clear(&preparing_script);
    }
}

static void end_script_prepare(script_prepare *pending)
{
    if (!pending || !pending->group) return;
    dispatch_group_wait(pending->group, DISPATCH_TIME_FOREVER);
    dispatch_release(pending->group);
    close(pending->fd);
    if (pending->staging >= 0) close(pending->staging);
    free(pending->image);
    *pending = (script_prepare){0};
    atomic_flag_clear(&preparing_script);
}

/* 整包验签结束后重开并重新校验来源，不能以预读的路径、元数据或摘要取代。
 * 克隆会独占创建新文件。文件系统不支持时由调用者从同一已核验内存独占写入。 */
static int publish_prepared_script(int source, int task, off_t size, script_prepare *pending, int *created)
{
    if (size != script_packed) return EACCES;
    int error = verify_asset_bytes(source, -1, size, script_image_digest);
    if (error) return error;
    dispatch_group_wait(pending->group, DISPATCH_TIME_FOREVER);
    if (!pending->image) return EACCES;
    if (pending->staging >= 0) {
        if (!fclonefileat(pending->staging, task, DUNLIN_WORKER_RAMDISK_NAME, 0)) *created = 1;
        else if (errno != ENOTSUP && errno != EXDEV && errno != EINVAL && errno != ENOSYS) return errno;
    }
    return 0;
}

static int stage_script_image(int source, int dest, off_t size, script_prepare *pending)
{
    if (size != script_packed) return EACCES;
    if (pending->group) return write_script_image(dest, pending->image);
    /* 主应用没有外层嵌套验签，直接按已验签来源准备。 */
    if (atomic_flag_test_and_set(&preparing_script))
        return verify_asset_bytes(source, dest, size, script_image_digest);
    script_prepare local = {.fd = source};
    prepare_script_bytes(&local);
    int error = local.image ? write_script_image(dest, local.image) : EACCES;
    free(local.image);
    atomic_flag_clear(&preparing_script);
    return error;
}
