#include "../dunlin-compact/platform/macos/workspace_guest_log.h"
#include <assert.h>

static int directory(int parent, const char *name) {
    assert(!mkdirat(parent, name, 0700));
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    assert(fd >= 0);
    return fd;
}

static int file(int parent, const char *name, const char *text) {
    int fd = openat(parent, name, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    assert(fd >= 0);
    assert(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
    return fd;
}

static void expect_text(int parent, const char *name, const char *text) {
    int fd = openat(parent, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    char bytes[128];
    assert(fd >= 0 && read(fd, bytes, sizeof bytes) == (ssize_t)strlen(text));
    assert(!memcmp(bytes, text, strlen(text)) && !close(fd));
}

static int cancel(void *unused) {
    (void)unused;
    return 1;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    int root = open(argv[1], O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    assert(root >= 0);
    int live = directory(root, "workspace");
    int registry = directory(root, "registry");
    int recovery = directory(root, "recovery");
    int output = directory(root, "output");
    char path[PATH_MAX];
    assert(!workspace_fd_path(live, path));
    char operation[65];
    memset(operation, 'a', 64);
    operation[64] = 0;
    unsigned char job[workspace_guest_job_id_size] = {3};
    workspace_guest_publication p = {.workspace = live, .workspace_path = path,
        .guest_output = output, .recovery = recovery, .job = job, .operation = operation};
    workspace_snapshot_limits limits = {.bytes = 1024, .entries = 8, .depth = 1};
    workspace_guest_log first, next;
    assert(workspace_guest_log_prepare(live, registry, "../escape.log", &next) < 0);
    assert(workspace_guest_log_prepare(live, registry, "nested/test.log", &next) < 0);
    assert(workspace_guest_log_prepare(live, registry, ".dunlin-tmp-123.log", &next) < 0);
    assert(workspace_guest_log_prepare(live, registry, "source.swift", &next) < 0);
    assert(!close(file(live, "user.log", "untouched")));
    assert(workspace_guest_log_prepare(live, registry, "user.log", &next) < 0);
    assert(!symlinkat("user.log", live, "alias.log"));
    assert(workspace_guest_log_prepare(live, registry, "alias.log", &next) < 0);
    assert(!workspace_guest_log_prepare(live, registry, "./build.log", &first) && !first.existed);
    assert(faccessat(live, "build.log", F_OK, 0) && errno == ENOENT);

    int receipt = file(output, "result", "");
    assert(!workspace_guest_result_write(receipt, job, (workspace_guest_result){0, 65}));
    assert(!close(receipt));
    assert(!close(file(output, "xcode-build.log", "build failed")));
    assert(workspace_guest_publish_xcode_log(&p, registry, &first, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    int start = workspace_guest_operation_begin(recovery, operation, job);
    assert(start >= 0);
    assert(workspace_guest_publish_xcode_log(&p, registry, &first, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(!workspace_guest_operation_finish(start, 1) && !close(start));
    limits.cancelled = cancel;
    assert(workspace_guest_publish_xcode_log(&p, registry, &first, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(faccessat(live, "build.log", F_OK, 0) && errno == ENOENT);
    limits.cancelled = NULL;
    limits.bytes = 3;
    assert(workspace_guest_publish_xcode_log(&p, registry, &first, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    limits.bytes = 1024;
    assert(workspace_guest_publish_xcode_log(&p, registry, &first, &limits) == WORKSPACE_PUBLISH_SYNCED);
    expect_text(live, "build.log", "build failed");
    assert(!workspace_guest_log_prepare(live, registry, "build.log", &next) && next.existed);
    assert(workspace_guest_publish_xcode_log(&p, registry, &next, &limits) == WORKSPACE_PUBLISH_UNCHANGED &&
        errno == EALREADY);

    operation[0] = 'b';
    start = workspace_guest_operation_begin(recovery, operation, job);
    assert(start >= 0 && !workspace_guest_operation_finish(start, 1) && !close(start));
    assert(!unlinkat(output, "xcode-build.log", 0));
    assert(!close(file(output, "xcode-build.log", "another run")));
    assert(workspace_guest_publish_xcode_log(&p, registry, &next, &limits) == WORKSPACE_PUBLISH_SYNCED);
    expect_text(live, "build.log", "another run");
    int journal = openat(recovery, "xcode-logs", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    char slot[96];
    assert(journal >= 0 && !workspace_effect_backup_name(operation, 0, slot, sizeof slot));
    expect_text(journal, slot, "build failed");
    workspace_receipt settled;
    assert(!workspace_effect_inspect(journal, operation, 0, &settled) && settled.state == WORKSPACE_RECEIPT_APPLIED);

    operation[0] = 'c';
    assert(!workspace_guest_log_prepare(live, registry, "build.log", &next) && next.existed);
    assert(!renameat(live, "build.log", live, "moved"));
    assert(!close(file(live, "build.log", "external edit")));
    start = workspace_guest_operation_begin(recovery, operation, job);
    assert(start >= 0 && !workspace_guest_operation_finish(start, 1) && !close(start));
    assert(workspace_guest_publish_xcode_log(&p, registry, &next, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    expect_text(live, "build.log", "external edit");
    expect_text(live, "user.log", "untouched");
    assert(!workspace_guest_log_prepare(live, registry, "new.log", &next));
    assert(!unlinkat(output, "xcode-build.log", 0));
    assert(!symlinkat("result", output, "xcode-build.log"));
    assert(workspace_guest_publish_xcode_log(&p, registry, &next, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(!unlinkat(output, "xcode-build.log", 0) && !close(file(output, "xcode-build.log", "bytes")));
    assert(!unlinkat(output, "result", 0));
    receipt = file(output, "result", "");
    assert(!workspace_guest_result_write(receipt, job, (workspace_guest_result){1, 15}) && !close(receipt));
    assert(workspace_guest_publish_xcode_log(&p, registry, &next, &limits) == WORKSPACE_PUBLISH_UNCHANGED &&
        errno == ECANCELED);
    assert(faccessat(live, "new.log", F_OK, 0) && errno == ENOENT);

    operation[0] = 'd';
    start = workspace_guest_operation_begin(recovery, operation, job);
    assert(start >= 0 && !workspace_guest_operation_finish(start, 0) && !close(start));
    assert(!unlinkat(output, "result", 0));
    receipt = file(output, "result", "");
    assert(!workspace_guest_result_write(receipt, job, (workspace_guest_result){0, 0}) && !close(receipt));
    assert(workspace_guest_publish_xcode_log(&p, registry, &next, &limits) == WORKSPACE_PUBLISH_UNCHANGED &&
        errno == ECANCELED);

    operation[0] = 'e';
    start = workspace_guest_operation_begin(recovery, operation, job);
    assert(start >= 0 && !workspace_guest_operation_finish(start, 1) && !close(start));
    const unsigned char other[workspace_guest_job_id_size] = {7};
    assert(!unlinkat(output, "result", 0));
    receipt = file(output, "result", "");
    assert(!workspace_guest_result_write(receipt, other, (workspace_guest_result){0, 0}) && !close(receipt));
    assert(workspace_guest_publish_xcode_log(&p, registry, &next, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    assert(faccessat(live, "new.log", F_OK, 0) && errno == ENOENT);

    assert(!unlinkat(output, "result", 0));
    receipt = file(output, "result", "");
    assert(!workspace_guest_result_write(receipt, job, (workspace_guest_result){0, 0}) && !close(receipt));
    assert(!symlinkat("user.log", live, "new.log"));
    assert(workspace_guest_publish_xcode_log(&p, registry, &next, &limits) == WORKSPACE_PUBLISH_UNCHANGED);
    expect_text(live, "user.log", "untouched");
    close(journal);
    close(output);
    close(recovery);
    close(registry);
    close(live);
    close(root);
    puts("PASS: Xcode log binding, receipt and safe replacement");
    return 0;
}
