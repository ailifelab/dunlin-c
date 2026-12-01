#include "workspace_guest_operation.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static const char completed[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static const char incomplete[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
static const char interrupted[] = "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";
static const char tampered[] = "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd";
static const unsigned char job[workspace_guest_job_id_size] = {1, 2, 3};

static void expect(int journal, const char *id, workspace_guest_start_state state, int bound) {
    workspace_guest_start_receipt receipt;
    assert(!workspace_guest_operation_inspect(journal, id, &receipt));
    assert(receipt.state == state);
    if (bound) assert(!memcmp(receipt.job, job, sizeof job));
}

int main(int argc, char **argv) {
    assert(argc == 2);
    int journal = open(argv[1], O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    assert(journal >= 0);
    assert(workspace_guest_operation_begin(journal, "../invalid", job) < 0 && errno == EINVAL);
    expect(journal, completed, WORKSPACE_GUEST_START_MISSING, 0);
    assert(!fchmod(journal, 0755));
    assert(workspace_guest_operation_begin(journal, completed, job) < 0 && errno == EACCES);
    assert(!fchmod(journal, 0700));

    int lease = workspace_guest_operation_begin(journal, completed, job);
    assert(lease >= 0);
    expect(journal, completed, WORKSPACE_GUEST_START_ACTIVE, 0);
    assert(workspace_guest_operation_begin(journal, completed, job) < 0 && errno == EALREADY);
    assert(!workspace_guest_operation_finish(lease, 1));
    assert(workspace_guest_operation_finish(lease, 0) < 0 && errno == EALREADY);
    assert(!close(lease));
    expect(journal, completed, WORKSPACE_GUEST_START_SETTLED, 1);
    assert(workspace_guest_operation_begin(journal, completed, job) < 0 && errno == EALREADY);

    lease = workspace_guest_operation_begin(journal, incomplete, job);
    assert(lease >= 0 && !workspace_guest_operation_finish(lease, 0) && !close(lease));
    expect(journal, incomplete, WORKSPACE_GUEST_START_INCOMPLETE, 1);

    int ready[2];
    assert(!pipe(ready));
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        close(ready[0]);
        int active = workspace_guest_operation_begin(journal, interrupted, job);
        if (active < 0 || write(ready[1], "y", 1) != 1) _exit(1);
        for (;;) pause();
    }
    assert(!close(ready[1]));
    char byte;
    assert(read(ready[0], &byte, 1) == 1 && byte == 'y' && !close(ready[0]));
    expect(journal, interrupted, WORKSPACE_GUEST_START_ACTIVE, 0);
    assert(workspace_guest_operation_begin(journal, interrupted, job) < 0 && errno == EALREADY);
    assert(!kill(child, SIGKILL));
    int status;
    assert(waitpid(child, &status, 0) == child && WIFSIGNALED(status));
    expect(journal, interrupted, WORKSPACE_GUEST_START_UNKNOWN, 1);
    assert(workspace_guest_operation_begin(journal, interrupted, job) < 0 && errno == EALREADY);

    char name[71];
    assert(snprintf(name, sizeof name, "start-%s", tampered) == 70);
    assert(!symlinkat("unrelated", journal, name));
    workspace_guest_start_receipt receipt;
    assert(workspace_guest_operation_inspect(journal, tampered, &receipt) < 0);
    assert(receipt.state == WORKSPACE_GUEST_START_UNKNOWN);
    assert(workspace_guest_operation_begin(journal, tampered, job) < 0 && errno == EALREADY);
    assert(!close(journal));
    puts("PASS: durable start reservation, correlated settlement, killed owner and no replay");
    return 0;
}
