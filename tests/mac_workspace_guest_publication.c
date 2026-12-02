#include "workspace_guest_publication.h"
#include "workspace_guest_operation.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const unsigned char job[workspace_guest_job_id_size] = {7};
static const char approved[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static const char pending[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
static const char interrupted[] = "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";
static const char failed_start[] = "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd";
static const char foreign_start[] = "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee";

static int directory(int parent, const char *name) {
    assert(!mkdirat(parent, name, 0700));
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    assert(fd >= 0);
    return fd;
}

static void put(int parent, const char *name, const char *text, mode_t mode) {
    int fd = openat(parent, name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, mode);
    assert(fd >= 0);
    assert(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
    assert(!close(fd));
}

static void expect(int parent, const char *name, const char *text, mode_t mode) {
    int fd = openat(parent, name, O_RDONLY | O_NOFOLLOW);
    assert(fd >= 0);
    struct stat info;
    assert(!fstat(fd, &info) && (info.st_mode & 0777) == mode);
    char bytes[32];
    assert(read(fd, bytes, sizeof bytes) == (ssize_t)strlen(text));
    assert(!memcmp(text, bytes, strlen(text)) && !close(fd));
}

static void result_file(int output, const unsigned char *id, unsigned code) {
    int fd = openat(output, "result", O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    assert(fd >= 0 && !workspace_guest_result_write(fd, id, (workspace_guest_result){0, code}) && !close(fd));
}

static void record_start(int recovery, const char *id, const unsigned char *guest, int success) {
    int lease = workspace_guest_operation_begin(recovery, id, guest);
    assert(lease >= 0 && !workspace_guest_operation_finish(lease, success) && !close(lease));
}

static void worktree_publication(int root, const char *root_path) {
    int live = directory(root, "worktree-live");
    int baseline = directory(root, "worktree-baseline");
    int output = directory(root, "worktree-output");
    int recovery = directory(root, "worktree-journal");
    int parent = directory(live, "parent");
    int peer = directory(parent, "peer");
    put(peer, "secret", "peer bytes", 0600);
    put(live, "change", "old", 0600);
    put(live, "remove", "delete me", 0600);
    assert(!symlinkat("/inherited/path", live, "inherited"));
    workspace_snapshot_limits limits = {.bytes = 65536, .entries = 256, .depth = 16};
    assert(!workspace_snapshot_copy(live, baseline, &peer, 1, &limits));
    char path[1024];
    assert(snprintf(path, sizeof path, "%s/worktree-live", root_path) < (int)sizeof path);
    workspace_guest_publication p = {
        .workspace = live, .workspace_path = path, .approved_target = live,
        .baseline = baseline, .guest_output = output, .recovery = recovery,
        .peers = &peer, .peer_count = 1, .job = job, .operation = approved,
    };
    workspace_batch_receipt receipt;
    record_start(recovery, approved, job, 1);
    result_file(output, job, 23);
    assert(workspace_guest_publish_worktree(&p, &limits, &receipt) == -1 && errno == ENOENT);
    assert(!symlinkat("../worktree-baseline", output, "worktree"));
    assert(workspace_guest_publish_worktree(&p, &limits, &receipt) == -1);
    assert(!unlinkat(output, "worktree", 0));
    int stage = directory(output, "worktree");
    assert(!workspace_snapshot_copy(baseline, stage, NULL, 0, &limits));
    assert(!unlinkat(stage, "remove", 0));
    put(stage, "change", "changed", 0600);
    put(stage, "new", "created", 0700);
    put(live, "external", "saved later", 0600);
    assert(!symlinkat("inherited", stage, "unsafe"));
    assert(workspace_guest_publish_worktree(&p, &limits, &receipt) == -1 && errno == EACCES);
    expect(live, "change", "old", 0600);
    assert(!unlinkat(stage, "unsafe", 0));
    assert(!symlinkat("new", stage, "shortcut"));

    assert(!unlinkat(stage, "parent", AT_REMOVEDIR));
    assert(workspace_guest_publish_worktree(&p, &limits, &receipt) == -1 && errno == ESTALE);
    int staged_parent = directory(stage, "parent");
    assert(!close(staged_parent));
    put(live, "change", "external edit", 0600);
    assert(workspace_guest_publish_worktree(&p, &limits, &receipt) == -1 && errno == ESTALE);
    expect(live, "change", "external edit", 0600);
    expect(live, "remove", "delete me", 0600);
    put(live, "change", "old", 0600);

    assert(!renameat(root, "worktree-live", root, "worktree-moved"));
    assert(!mkdirat(root, "worktree-live", 0700));
    assert(workspace_guest_publish_worktree(&p, &limits, &receipt) == -1 && errno == ESTALE);
    assert(!unlinkat(root, "worktree-live", AT_REMOVEDIR));
    assert(!renameat(root, "worktree-moved", root, "worktree-live"));
    assert(!workspace_guest_publish_worktree(&p, &limits, &receipt));
    assert(receipt.state == WORKSPACE_BATCH_COMPLETE && receipt.applied == 4);
    expect(live, "change", "changed", 0600);
    expect(live, "new", "created", 0700);
    expect(live, "external", "saved later", 0600);
    expect(peer, "secret", "peer bytes", 0600);
    assert(faccessat(live, "remove", F_OK, 0) == -1 && errno == ENOENT);
    char link[32];
    assert(readlinkat(live, "shortcut", link, sizeof link) == 3 && !memcmp(link, "new", 3));
    assert(readlinkat(live, "inherited", link, sizeof link) == 15 && !memcmp(link, "/inherited/path", 15));
    assert(workspace_guest_publish_worktree(&p, &limits, &receipt) == -1 && errno == EALREADY);
    assert(receipt.state == WORKSPACE_BATCH_COMPLETE);
    assert(!close(stage) && !close(peer) && !close(parent) && !close(recovery) &&
        !close(output) && !close(baseline) && !close(live));
    puts("PASS: whole-tree update, deletion and known failure preserve inherited links, live additions and peers");
}

static void sealed_worktree_publication(int root, const char *root_path) {
    int live = directory(root, "sealed-live");
    int baseline = directory(root, "sealed-baseline");
    int sealed = directory(root, "sealed-result");
    int recovery = directory(root, "sealed-journal");
    int nested = directory(live, "nested");
    put(live, "change", "before", 0600);
    workspace_snapshot_limits limits = {.bytes = 65536, .entries = 256, .depth = 16};
    assert(!workspace_snapshot_copy(live, baseline, NULL, 0, &limits));
    assert(!workspace_snapshot_copy(baseline, sealed, NULL, 0, &limits));
    put(sealed, "change", "from the sealed snapshot", 0600);
    char path[1024];
    assert(snprintf(path, sizeof path, "%s/sealed-live", root_path) < (int)sizeof path);
    workspace_sealed_worktree p = {
        .workspace = live, .workspace_path = path, .baseline = baseline, .sealed = sealed,
        .recovery = recovery, .operation = approved,
    };
    workspace_batch_receipt receipt;
    p.sealed = nested;
    assert(workspace_publish_sealed_worktree(&p, &limits, &receipt) == -1 && errno == EACCES);
    p.sealed = baseline;
    assert(workspace_publish_sealed_worktree(&p, &limits, &receipt) == -1 && errno == EACCES);
    p.sealed = sealed;
    put(live, "change", "external modification", 0600);
    assert(workspace_publish_sealed_worktree(&p, &limits, &receipt) == -1 && errno == ESTALE);
    expect(live, "change", "external modification", 0600);
    put(live, "change", "before", 0600);
    assert(!workspace_publish_sealed_worktree(&p, &limits, &receipt));
    assert(receipt.state == WORKSPACE_BATCH_COMPLETE && receipt.applied == 1);
    expect(live, "change", "from the sealed snapshot", 0600);
    put(sealed, "change", "later change", 0600);
    assert(workspace_publish_sealed_worktree(&p, &limits, &receipt) == -1 && errno == EALREADY);
    assert(receipt.state == WORKSPACE_BATCH_COMPLETE && receipt.applied == 1);
    expect(live, "change", "from the sealed snapshot", 0600);
    assert(!close(nested) && !close(live) && !close(baseline) && !close(sealed) && !close(recovery));
    puts("PASS: disjoint immutable worktree, live-byte conflict, original receipt and no replay");
}

typedef struct {
    int container;
    int recovery;
    int moved;
} edit_after_prepare;

static int move_target(void *context) {
    edit_after_prepare *edit = context;
    char slot[96];
    struct stat staged;
    assert(!workspace_effect_backup_name(interrupted, 0, slot, sizeof slot));
    if (!edit->moved && !fstatat(edit->recovery, slot, &staged, AT_SYMLINK_NOFOLLOW) &&
        staged.st_size > 0) {
        assert(!renameat(edit->container, "DerivedData", edit->container, "moved"));
        int substitute = directory(edit->container, "DerivedData");
        put(substitute, "tool", "external", 0600);
        assert(!close(substitute));
        edit->moved = 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    umask(077);
    int root = open(argv[1], O_RDONLY | O_DIRECTORY);
    assert(root >= 0);
    int workspace = directory(root, "workspace");
    int container = directory(workspace, ".dunlin-xcode");
    int live = directory(container, "DerivedData");
    int logs = directory(live, "Logs");
    int baseline = directory(root, "baseline");
    int output = directory(root, "guest-output");
    int artifacts = directory(output, "artifacts");
    int recovery = directory(root, "recovery");
    put(live, "tool", "original", 0600);
    put(live, "unrelated", "keep", 0600);
    put(logs, "old.log", "prior log", 0600);
    workspace_snapshot_limits limits = {.bytes = 65536, .entries = 256, .depth = 16};
    assert(!workspace_snapshot_copy(live, baseline, NULL, 0, &limits));
    put(artifacts, "tool", "new build", 0600);
    assert(!fchmodat(artifacts, "tool", 0755, 0));
    assert(!symlinkat("tool", artifacts, "shortcut"));
    int staged_logs = directory(artifacts, "Logs");
    assert(!fchmod(staged_logs, 0755));
    put(staged_logs, "new.log", "new log", 0600);

    workspace_guest_publication p = {
        .workspace = workspace, .relative_target = ".dunlin-xcode/DerivedData",
        .approved_target = live, .baseline = baseline, .guest_output = output,
        .recovery = recovery, .job = job, .operation = approved,
    };
    workspace_batch_receipt receipt;
    result_file(output, job, 0);
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == ENOENT);
    p.operation = failed_start;
    record_start(recovery, failed_start, job, 0);
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == ECANCELED);
    p.operation = foreign_start;
    record_start(recovery, foreign_start, (unsigned char[workspace_guest_job_id_size]){8}, 1);
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == ESTALE);
    p.operation = approved;
    int lease = workspace_guest_operation_begin(recovery, approved, job);
    assert(lease >= 0);
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == EBUSY);
    assert(!workspace_guest_operation_finish(lease, 1) && !close(lease));
    assert(!unlinkat(output, "result", 0));
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == ENOENT);
    result_file(output, (unsigned char[workspace_guest_job_id_size]){8}, 0);
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == EINVAL);
    result_file(output, job, 23);
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == ECANCELED);
    result_file(output, job, 0);
    assert(!renameat(output, "artifacts", output, ".artifacts-pending"));
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == ENOENT);
    assert(!renameat(output, ".artifacts-pending", output, "artifacts"));
    int other_device = open("/dev", O_RDONLY | O_DIRECTORY);
    assert(other_device >= 0);
    p.approved_target = other_device;
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == EXDEV);
    p.approved_target = live;
    assert(!close(other_device));
    p.peers = &logs;
    p.peer_count = 1;
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == EACCES);
    p.peer_count = 0;
    assert(!renameat(container, "DerivedData", container, "replaced"));
    assert(!symlinkat("replaced", container, "DerivedData"));
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1);
    assert(!unlinkat(container, "DerivedData", 0));
    int substitute = directory(container, "DerivedData");
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == ESTALE);
    assert(!close(substitute));
    assert(!unlinkat(container, "DerivedData", AT_REMOVEDIR));
    assert(!renameat(container, "replaced", container, "DerivedData"));

    assert(!symlinkat("unrelated", artifacts, "dangling"));
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == ENOENT);
    assert(!unlinkat(artifacts, "dangling", 0));
    put(live, "tool", "external change", 0600);
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == ESTALE);
    expect(live, "tool", "external change", 0600);
    assert(receipt.state == WORKSPACE_BATCH_MISSING);
    put(live, "tool", "original", 0600);
    assert(!workspace_guest_publish_artifacts(&p, &limits, &receipt));
    assert(receipt.state == WORKSPACE_BATCH_COMPLETE && receipt.applied == 3);
    expect(live, "tool", "new build", 0755);
    expect(live, "unrelated", "keep", 0600);
    expect(logs, "old.log", "prior log", 0600);
    expect(logs, "new.log", "new log", 0600);
    struct stat info;
    assert(!fstat(logs, &info) && (info.st_mode & 0777) == 0700);
    char link[16];
    assert(readlinkat(live, "shortcut", link, sizeof link) == 4 && !memcmp(link, "tool", 4));
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == EALREADY);
    assert(receipt.state == WORKSPACE_BATCH_COMPLETE);

    int next_baseline = directory(root, "next-baseline");
    assert(!workspace_snapshot_copy(live, next_baseline, NULL, 0, &limits));
    p.baseline = next_baseline;
    p.operation = pending;
    record_start(recovery, pending, job, 1);
    assert(!unlinkat(artifacts, "tool", 0));
    assert(!mkdirat(artifacts, "tool", 0700));
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == ESTALE);
    assert(!unlinkat(artifacts, "tool", AT_REMOVEDIR));
    put(artifacts, "tool", "future build", 0755);
    p.operation = interrupted;
    record_start(recovery, interrupted, job, 1);
    edit_after_prepare edit = {.container = container, .recovery = recovery};
    limits.cancelled = move_target;
    limits.context = &edit;
    assert(!workspace_guest_publish_artifacts(&p, &limits, &receipt));
    assert(edit.moved && receipt.state == WORKSPACE_BATCH_STOPPED && receipt.unchanged == 1);
    expect(live, "tool", "new build", 0755);
    expect(container, "DerivedData/tool", "external", 0600);
    assert(workspace_guest_publish_artifacts(&p, &limits, &receipt) == -1 && errno == EALREADY);
    assert(receipt.state == WORKSPACE_BATCH_STOPPED);
    puts("PASS: scoped artifact overlay, receipt binding, external conflicts, late target replacement and no replay");
    worktree_publication(root, argv[1]);
    sealed_worktree_publication(root, argv[1]);
    assert(!close(root));
    return 0;
}
