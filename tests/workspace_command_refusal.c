#include "../dunlin-compact/platform/macos/workspace_local_command.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void script(const char *path, const char *body) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0700);
    assert(fd >= 0);
    assert(write(fd, body, strlen(body)) == (ssize_t)strlen(body));
    assert(!close(fd));
}

static int run(const char *supervisor, const char *stage, int *error) {
    const char *argv[] = {"/bin/true", NULL};
    workspace_local_command command = {
        .supervisor = supervisor, .runner = "/bin/true", .argv = argv,
        .timeout_ms = 2000, .output_limit = 65536,
    };
    int code = -2;
    int rc = workspace_local_command_run_observed(&command, open(stage, O_RDONLY | O_DIRECTORY), &code, NULL);
    *error = errno;
    assert(code == -1);
    return rc;
}

static void case_dir(const char *root, const char *name, const char *body, int expected) {
    char path[512], stage[512];
    snprintf(path, sizeof path, "%s/%s.sh", root, name);
    snprintf(stage, sizeof stage, "%s/%s-stage", root, name);
    script(path, body);
    assert(!mkdir(stage, 0700));
    int error = 0;
    assert(run(path, stage, &error) == -1);
    assert(error == expected);
}

int main(void) {
    char root[] = "/tmp/dunlin-command-refusal.XXXXXX";
    assert(mkdtemp(root));
    /* Runner/supervisor 在子进程启动前拒绝：单帧和 started+refused 两帧都属未执行。 */
    case_dir(root, "one-126", "#!/bin/sh\nprintf 'DC\\001\\004~' >&6\nexit 126\n", EACCES);
    case_dir(root, "one-127", "#!/bin/sh\nprintf 'DC\\001\\004\\177' >&6\nexit 126\n", ENOENT);
    case_dir(root, "two-126", "#!/bin/sh\nprintf 'DC\\001\\001\\000' >&6\nprintf 'DC\\001\\004~' >&6\nexit 126\n", EACCES);
    case_dir(root, "two-127", "#!/bin/sh\nprintf 'DC\\001\\001\\000' >&6\nprintf 'DC\\001\\004\\177' >&6\nexit 126\n", ENOENT);
    /* 已启动但未收到 exited 的中断仍是协议/结果未知，不能当作启动前拒绝。 */
    case_dir(root, "interrupted", "#!/bin/sh\nprintf 'DC\\001\\001\\000' >&6\nprintf 'DC\\001\\003\\000' >&6\nexit 125\n", EPROTO);
    char command[256];
    snprintf(command, sizeof command, "rm -rf %s", root);
    assert(system(command) == 0);
    puts("PASS pre-start runner refusals are EACCES/ENOENT (no effect); interrupted settlement remains EPROTO");
    return 0;
}
