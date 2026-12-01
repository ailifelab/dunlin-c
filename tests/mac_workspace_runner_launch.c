#include "workspace_runner_launch.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char **argv) {
    assert(argc >= 3);
    int parent = open(argv[1], O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    assert(parent >= 0);
    int stage = openat(parent, "stage", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    assert(stage >= 0);
    int hidden = open("/dev/null", O_RDONLY | O_CLOEXEC);
    assert(hidden >= 0 && dup2(hidden, 9) == 9);
    assert(setenv("DUNLIN_TEST_SECRET", "test fixture", 1) == 0);
    int streams[] = {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO};
    int invalid[] = {STDIN_FILENO, -1, STDERR_FILENO};
    pid_t child = 99;
    assert(workspace_runner_launch(parent, parent, streams, argv + 2, &child) == -1);
    assert(errno == EACCES && child == -1);
    assert(workspace_runner_launch(parent, stage, invalid, argv + 2, &child) == -1);
    assert(errno == EBADF && child == -1);
    assert(workspace_runner_launch(parent, stage, streams, argv + 2, &child) == -1);
    assert(errno == ENOTSUP && child == -1);
    puts("PASS direct external Mach-O runner is explicitly unsupported; guest host is required");
    return 0;
}
