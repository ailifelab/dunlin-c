/* Exercise the private collector with real settlement and publication receipts. */
#include "../dunlin-compact/platform/macos/workspace_guest_host_launch.c"

#include <assert.h>

static int directory(int parent, const char *name) {
    assert(mkdirat(parent, name, 0700) == 0);
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    assert(fd >= 0);
    return fd;
}

static int file(int parent, const char *name) {
    int fd = openat(parent, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    assert(fd >= 0);
    return fd;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    int root = open(argv[1], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    assert(root >= 0);
    int workspace = directory(root, "workspace");
    int other = directory(root, "other");
    int journal = directory(root, "journal");
    int logs = directory(journal, "xcode-logs");
    const char *const cases[] = {"match", "missing", "wrong-root", "wrong-name", "damaged", "signal"};
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        char operation[65];
        memset(operation, 'a' + (int)i, 64);
        operation[64] = 0;
        unsigned char id[workspace_guest_job_id_size] = {42};
        int lease = workspace_guest_operation_begin(journal, operation, id);
        assert(lease >= 0);
        int job = directory(root, cases[i]);
        int output = directory(job, "output");
        assert(close(directory(output, "artifacts")) == 0);
        int fd = file(output, "result");
        workspace_guest_result outcome = {.code = i == 5 ? SIGTERM : 23, .signalled = i == 5};
        assert(workspace_guest_result_write(fd, id, outcome) == 0 && close(fd) == 0);
        assert(close(file(output, "stdout")) == 0 && close(file(output, "stderr")) == 0);
        fd = file(output, "xcode-build.log");
        assert(write(fd, "build output\n", 13) == 13 && close(fd) == 0);
        assert(workspace_guest_operation_finish(lease, 1) == 0 && close(lease) == 0);
        if (i != 1 && i != 5) {
            struct stat source;
            assert(fstatat(output, "xcode-build.log", &source, AT_SYMLINK_NOFOLLOW) == 0);
            const workspace_effect effect = {
                .kind = WORKSPACE_EFFECT_PUT, .parent = i == 2 ? other : workspace,
                .target = i == 3 ? "other.log" : i == 4 ? "damaged.log" : "result.log",
                .stage = output, .source_name = "xcode-build.log", .source = &source
            };
            const workspace_snapshot_limits limits = {.entries = 16, .bytes = 1024};
            assert(workspace_effect_apply(logs, operation, 0, &effect, &limits) == WORKSPACE_PUBLISH_SYNCED);
        }
        if (i == 4) {
            char receipt[96];
            assert(snprintf(receipt, sizeof receipt, "step-%s-00000000", operation) > 0);
            fd = openat(logs, receipt, O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC);
            assert(fd >= 0 && close(fd) == 0);
        }
        const workspace_guest_host_job request = {
            .job = job, .workspace = workspace, .journal = journal, .xcode = 1,
            .log = i == 4 ? "damaged.log" : "result.log"
        };
        workspace_guest_host_output result = {0};
        ah_status status = collect(&request, operation, 0, AH_DONE, 256, &result);
        fprintf(stderr, "%s: %d\n", cases[i], status);
        if (i == 0 || i == 5) {
            assert(status == AH_DONE && result.command.code == outcome.code &&
                result.command.signalled == outcome.signalled && result.out && result.err);
        } else {
            assert(status == AH_UNKNOWN && !result.out && !result.err);
        }
        workspace_guest_host_output_dispose(&result);
        close(output);
        close(job);
    }
    close(logs);
    close(journal);
    close(other);
    close(workspace);
    close(root);
    return 0;
}
