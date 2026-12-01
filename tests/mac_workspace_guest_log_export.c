/* Exercise the bootstrap's export stage with a real request, receipt and
 * private directories. The APFS seal and guest shutdown are separate checks. */
#define main workspace_guest_bootstrap_entry
#include "../dunlin-compact/platform/macos/workspace_guest_bootstrap.c"
#undef main
#include "../dunlin-compact/platform/macos/workspace_guest_xcode.h"
#include <assert.h>

int main(int argc, char **argv) {
    assert(argc == 3);
    const char *scenario = argv[2];
    const int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    int root = open(argv[1], flags);
    assert(root >= 0 && !mkdirat(root, "work", 0700) && !mkdirat(root, "output", 0700));
    int work = openat(root, "work", flags), output = openat(root, "output", flags);
    assert(work >= 0 && output >= 0 && !mkdirat(work, "artifacts", 0700));
    int request = openat(root, "request", O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    int result = openat(output, "result", O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    assert(request >= 0 && result >= 0);
    const char *build[] = {"/usr/bin/xcodebuild", "-scheme", "Fixture", NULL};
    const char *mapped[workspace_guest_xcode_capacity];
    workspace_guest_xcode_log_mode mode = !strcmp(scenario, "disabled")
        ? WORKSPACE_GUEST_XCODE_NO_LOG : WORKSPACE_GUEST_XCODE_LOG_BOTH;
    assert(!workspace_guest_xcode_command_with_log(build, DUNLIN_GUEST_XCODE_WORKSPACE, NULL, mode, mapped));
    const unsigned char job[workspace_guest_job_id_size] = {1}, wrong[workspace_guest_job_id_size] = {2};
    assert(!workspace_guest_request_write(request, job, mapped));
    workspace_guest_result receipt = {0, 65};
    if (!strcmp(scenario, "success")) receipt.code = 0;
    if (!strcmp(scenario, "signal")) { receipt.signalled = 1; receipt.code = 15; }
    assert(!workspace_guest_result_write(result, !strcmp(scenario, "mismatch") ? wrong : job, receipt));

    const char *contents = "Fixture output\n";
    if (!strcmp(scenario, "symlink")) {
        assert(!symlinkat("artifacts", work, DUNLIN_GUEST_XCODE_LOG));
    } else if (strcmp(scenario, "missing")) {
        int file = openat(work, DUNLIN_GUEST_XCODE_LOG, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        assert(file >= 0 && write(file, contents, strlen(contents)) == (ssize_t)strlen(contents));
        if (!strcmp(scenario, "limit")) assert(!ftruncate(file, 16 * 1024 * 1024 + 1));
        if (!strcmp(scenario, "mode")) assert(!fchmod(file, 0644));
        assert(!close(file));
        if (!strcmp(scenario, "hardlink")) assert(!linkat(work, DUNLIN_GUEST_XCODE_LOG, work, "alias", 0));
    }
    int occupied = !strcmp(scenario, "occupied");
    if (occupied) {
        int file = openat(output, "xcode-build.log", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        assert(file >= 0 && !close(file));
    }
    int rc = export_tree(request, result, work, work, output, geteuid(), 0);
    int publishes = !strcmp(scenario, "failure") || !strcmp(scenario, "success");
    int no_log = !strcmp(scenario, "disabled") || !strcmp(scenario, "signal");
    assert((rc == 0) == (publishes || no_log));
    struct stat info;
    assert((fstatat(output, "artifacts", &info, AT_SYMLINK_NOFOLLOW) == 0) == !strcmp(scenario, "success"));
    int exported = openat(output, "xcode-build.log", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (publishes) {
        char bytes[64];
        assert(exported >= 0 && read(exported, bytes, sizeof bytes) == (ssize_t)strlen(contents));
        assert(!memcmp(bytes, contents, strlen(contents)));
        assert(!fstat(exported, &info) && info.st_nlink == 1 && (info.st_mode & 07777) == 0600);
    } else if (occupied) {
        assert(exported >= 0 && !fstat(exported, &info) && info.st_size == 0);
    } else assert(exported < 0 && errno == ENOENT);
    if (exported >= 0) close(exported);
    assert(fstatat(output, ".xcode-build.log-pending", &info, AT_SYMLINK_NOFOLLOW) < 0 && errno == ENOENT);
    close(result);
    close(request);
    close(output);
    close(work);
    close(root);
    printf("PASS: %s\n", scenario);
    return 0;
}
