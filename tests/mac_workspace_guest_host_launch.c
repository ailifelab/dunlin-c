#include "workspace_guest_host_launch.h"
#include "workspace_guest_operation.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static const char operation[] =
    "0123456789abcdef0123456789abcdef"
    "fedcba9876543210fedcba9876543210";
_Static_assert(sizeof operation == 65, "operation ID length");

static int directory(int parent, const char *name) {
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    assert(fd >= 0);
    return fd;
}

static int create_directory(int parent, const char *name) {
    assert(mkdirat(parent, name, 0700) == 0);
    return directory(parent, name);
}

static int immediately(void *unused) {
    (void)unused;
    return 1;
}

static int cloned(void *context) {
    struct stat info;
    return fstatat(*(int *)context, "guest/disk.img", &info, AT_SYMLINK_NOFOLLOW) == 0;
}

static void launch(const workspace_guest_host_job *job, const ah_hooks *hooks,
    unsigned timeout, ah_status want, workspace_guest_start_state state, const char *name) {
    const char *argv[] = {"/bin/printf", "%s", ";literal arg", NULL};
    workspace_guest_host_output output;
    ah_status status = workspace_guest_host_launch(job, operation, argv, hooks, timeout, 64, &output);
    workspace_guest_start_receipt receipt;
    assert(workspace_guest_operation_inspect(job->journal, operation, &receipt) == 0);
    fprintf(stderr, "%s: status=%d receipt=%d\n", name, status, receipt.state);
    assert(status == want && receipt.state == state);
    assert(!output.out && !output.err && !output.out_size && !output.err_size);
    workspace_guest_host_output_dispose(&output);
}

static void new_attempt(int root, workspace_guest_host_job *job, const char *stage, const char *work) {
    close(job->staging_parent);
    close(job->job);
    job->staging_parent = create_directory(root, stage);
    job->job = create_directory(root, work);
}

int main(int argc, char **argv) {
    assert(argc == 3 || (argc == 4 && !strcmp(argv[3], "--contract-fixture")));
    int root = directory(AT_FDCWD, argv[1]);
    workspace_guest_host_job job = {
        .staging_parent = -1, .job = -1,
        .template_dir = directory(AT_FDCWD, argv[2]),
        .workspace = create_directory(root, "workspace"),
        .journal = create_directory(root, "journal"),
        .registry = create_directory(root, "registry"),
        .cpus = 2, .memory = UINT64_C(4) << 30
    };
    int fixture = openat(job.workspace, "fixture", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    assert(fixture >= 0 && write(fixture, "untouched", 9) == 9 && close(fixture) == 0);

    if (argc == 4) {
        const char *const cases[] = {"success", "nonzero", "wrong-job", "no-batch", "unsafe-output"};
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            char id[sizeof operation], stage[64], work[64];
            memcpy(id, operation, sizeof id);
            id[0] = (char)('0' + i);
            snprintf(stage, sizeof stage, "stage-%s", cases[i]);
            snprintf(work, sizeof work, "job-%s", cases[i]);
            new_attempt(root, &job, stage, work);
            const char *args[] = {"/bin/printf", "%s", ";literal arg", cases[i], NULL};
            workspace_guest_host_output result;
            ah_status got = workspace_guest_host_launch(&job, id, args, NULL, 10000, 6, &result);
            fprintf(stderr, "%s: status=%d\n", cases[i], got);
            if (i < 2) {
                assert(got == AH_DONE && !result.command.signalled && result.command.code == (i ? 23 : 0));
                assert(result.out_size == 4 && !memcmp(result.out, "A\0BC", 4));
                assert(result.err_size == 2 && !memcmp(result.err, "DE", 2) && result.truncated);
            } else {
                assert(got == AH_UNKNOWN && !result.out && !result.err);
            }
            workspace_guest_host_output_dispose(&result);
        }
    } else {
        new_attempt(root, &job, "stage-cancel", "job-cancel");
        ah_hooks hooks = {.cancelled = immediately};
        launch(&job, &hooks, 20000, AH_CANCELLED, WORKSPACE_GUEST_START_MISSING, "cancel before spawn");
        assert(faccessat(job.staging_parent, "guest-host.stderr", F_OK, 0) < 0);

        new_attempt(root, &job, "stage-lock", "job-lock");
        assert(flock(job.workspace, LOCK_EX | LOCK_NB) == 0);
        hooks = (ah_hooks){.user = &job.job, .cancelled = cloned};
        launch(&job, &hooks, 20000, AH_CANCELLED, WORKSPACE_GUEST_START_MISSING, "cancel during lock");
        assert(flock(job.workspace, LOCK_UN) == 0);
        assert(faccessat(job.job, "workspace", F_OK, 0) < 0);

        new_attempt(root, &job, "stage-timeout", "job-timeout");
        launch(&job, NULL, 4000, AH_UNKNOWN, WORKSPACE_GUEST_START_INCOMPLETE, "timeout after reservation");
        assert(faccessat(job.job, "output/result", F_OK, 0) < 0);
        assert(faccessat(job.workspace, "fixture", F_OK, 0) == 0);

        new_attempt(root, &job, "stage-replay", "job-replay");
        launch(&job, NULL, 4000, AH_UNKNOWN, WORKSPACE_GUEST_START_INCOMPLETE, "reject replay");
        assert(faccessat(job.staging_parent, "guest-host.stderr", F_OK, 0) < 0);
    }

    close(job.staging_parent);
    close(job.job);
    close(job.template_dir);
    close(job.workspace);
    close(job.journal);
    close(job.registry);
    close(root);
    return 0;
}
