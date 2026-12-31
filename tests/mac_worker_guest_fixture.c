/* Test host only. The runner verifies and pins the release DMG read-only.
 * Python is not a signed Copilot application. Exercise the same staging and
 * VM lifecycle against the independently authenticated release bundle.
 * No product target, runtime path override or unsigned fallback. */
#include "../dunlin-compact/platform/macos/worker_guest_bundle.c"
#include <pthread.h>
#include <sys/mount.h>

/* 独立测试宿主和产品一样，在同一应用的生命期内持有签名引用。
 * 只有固定只读卷可复用，挂载点或目录变化时必须失败。逐次检查签名，
 * 资源清单、文件摘要和运行中助手身份仍由产品代码核验。 */
static pthread_mutex_t fixture_lock = PTHREAD_MUTEX_INITIALIZER;
static SecStaticCodeRef fixture_code;
static int fixture_root = -1;

__attribute__((destructor)) static void fixture_release(void)
{
    if (fixture_code) CFRelease(fixture_code);
    if (fixture_root >= 0) close(fixture_root);
}

static int fixture_matches(int fd, const char *path)
{
    struct stat pinned, current;
    struct statfs volume;
    return !fstatfs(fd, &volume) && (volume.f_flags & MNT_RDONLY) &&
        !fstat(fd, &pinned) && !lstat(path, &current) && same_inode(&pinned, &current);
}

static int stage_release_fixture(int task, dunlin_worker_guest_files *files, int script)
{
    const UInt8 path[] = DUNLIN_TEST_RELEASE_APP;
    const char *name = (const char *)path;
    int rc = -1, error = EACCES;
    pthread_mutex_lock(&fixture_lock);
    if (fixture_root < 0) {
        int fd = open(name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_DIRECTORY);
        if (fd >= 0) {
            CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, path, sizeof path - 1, true);
            if (url && fixture_matches(fd, name) &&
                SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &fixture_code) == errSecSuccess)
                fixture_root = fd;
            else close(fd);
            if (url) CFRelease(url);
        }
    }
    script_prepare pending = {0};
    if (script && fixture_root >= 0 && fixture_matches(fixture_root, name))
        start_script_prepare(&pending, name, task);
    if (fixture_root >= 0 && fixture_matches(fixture_root, name) &&
        SecStaticCodeCheckValidity(fixture_code, kSecCSStrictValidate | kSecCSCheckNestedCode, NULL) == errSecSuccess) {
        rc = stage_from_bundle(task, fixture_code, files, script ? &pending : NULL);
        error = errno;
    }
    end_script_prepare(&pending);
    pthread_mutex_unlock(&fixture_lock);
    errno = error;
    return rc;
}

#define dunlin_worker_guest_stage_from_self(t,f) stage_release_fixture((t), (f), 0)
#define dunlin_worker_guest_stage_script_from_self(t,f) stage_release_fixture((t), (f), 1)
#include "../desktop/worker_guest_macos.c"
