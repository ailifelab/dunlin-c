#include "workspace_guest_host_launch.h"
#include "workspace_guest_log.h"
#include "workspace_guest_operation.h"
#include "workspace_guest_settlement.h"
#include "workspace_receipt.h"
#include "workspace_runner_bundle.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int cancelled(const ah_hooks *hooks) {
    return hooks && hooks->cancelled && hooks->cancelled(hooks->user);
}

static pid_t spawn_helper(const workspace_guest_host_job *job, const char *path,
    char *const argv[], int input, int diagnostics) {
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    int error = posix_spawn_file_actions_init(&actions);
    if (error) { errno = error; return -1; }
    error = posix_spawnattr_init(&attr);
    if (error) {
        posix_spawn_file_actions_destroy(&actions);
        errno = error;
        return -1;
    }
    const int sources[] = {input, input, diagnostics, job->template_dir, job->job, job->workspace,
        job->journal, job->registry};
    int copies[sizeof sources / sizeof sources[0]];
    int copied = 0;
    for (int target = 0; target <= workspace_guest_registry_fd && !error; ++target) {
        copies[target] = fcntl(sources[target], F_DUPFD_CLOEXEC, workspace_guest_registry_fd + 1);
        error = copies[target] < 0 ? errno : posix_spawn_file_actions_adddup2(&actions, copies[target], target);
        if (copies[target] >= 0) ++copied;
    }
    sigset_t empty, defaults;
    sigemptyset(&empty);
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGTERM);
    sigaddset(&defaults, SIGINT);
    if (!error) error = posix_spawnattr_setsigmask(&attr, &empty);
    if (!error) error = posix_spawnattr_setsigdefault(&attr, &defaults);
    if (!error) error = posix_spawnattr_setpgroup(&attr, 0);
    if (!error) error = posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT |
        POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETPGROUP);
    pid_t child = -1;
    char *environment[] = {"PATH=/usr/bin:/bin:/usr/sbin:/sbin", NULL};
    if (!error) error = posix_spawn(&child, path, &actions, &attr, argv, environment);
    for (int i = 0; i < copied; ++i) close(copies[i]);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&actions);
    if (error) { errno = error; return -1; }
    return child;
}

static uint64_t uptime_ms(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / UINT64_C(1000000);
}

typedef struct {
    int directory, file;
    off_t offset;
    size_t limit;
} live_output;

static int pinned_entry(int parent, const char *name, int fd, struct stat *info) {
    struct stat named;
    return !fstat(fd, info) && !fstatat(parent, name, &named, AT_SYMLINK_NOFOLLOW) &&
        info->st_dev == named.st_dev && info->st_ino == named.st_ino;
}

static int private_stream(const struct stat *info) {
    return S_ISREG(info->st_mode) && info->st_uid == geteuid() &&
        (info->st_mode & 07777) == 0600 && info->st_nlink == 1 && info->st_size >= 0;
}

static int drain_live(const workspace_guest_host_job *job, live_output *live, int final) {
    if (live->directory < 0) {
        live->directory = openat(job->job, "output", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (live->directory < 0) return !final && errno == ENOENT ? 0 : -1;
    }
    struct stat info;
    if (!pinned_entry(job->job, "output", live->directory, &info) ||
        info.st_uid != geteuid() || (info.st_mode & 07777) != 0700) return -1;
    if (live->file < 0) {
        live->file = openat(live->directory, "stdout", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (live->file < 0) return !final && errno == ENOENT ? 0 : -1;
    }
    if (!pinned_entry(live->directory, "stdout", live->file, &info) || !private_stream(&info) ||
        info.st_size < live->offset || (uintmax_t)info.st_size > live->limit) return -1;
    char bytes[8192];
    while (live->offset < info.st_size) {
        off_t pending = info.st_size - live->offset;
        size_t request = pending < (off_t)sizeof bytes ? (size_t)pending : sizeof bytes;
        ssize_t count = pread(live->file, bytes, request, live->offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0 || !job->sink->output(job->sink->user, bytes, (size_t)count)) return -1;
        live->offset += count;
    }
    if (final && (!pinned_entry(live->directory, "stdout", live->file, &info) ||
        !private_stream(&info) || info.st_size != live->offset)) return -1;
    return 0;
}

static int await_helper(pid_t child, const ah_hooks *hooks, uint64_t deadline, ah_status *interrupted,
    int *exit_code, const workspace_guest_host_job *job, live_output *live) {
    uint64_t stop = 0;
    const struct timespec pause = {0, 10000000};
    for (;;) {
        int status;
        pid_t waited = waitpid(child, &status, stop == UINT64_MAX ? 0 : WNOHANG);
        if (waited == child) {
            *exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            return 0;
        }
        if (waited < 0 && errno != EINTR) return -1;
        uint64_t now = uptime_ms();
        if (job->sink && *interrupted != AH_UNKNOWN && stop != UINT64_MAX &&
            drain_live(job, live, 0)) *interrupted = AH_UNKNOWN;
        if (!stop) {
            if (*interrupted == AH_DONE) {
                if (cancelled(hooks)) *interrupted = AH_CANCELLED;
                else if (now >= deadline) *interrupted = AH_TIMEOUT;
            }
            if (*interrupted != AH_DONE) {
                (void)kill(child, SIGTERM);
                stop = now + 5000;
            }
        } else if (now >= stop) {
            (void)kill(child, SIGKILL);
            stop = UINT64_MAX;
        }
        nanosleep(&pause, NULL);
    }
}

static int read_stream(int output, const char *name, size_t limit, char **bytes,
    size_t *size, int *truncated) {
    int fd = openat(output, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat info;
    if (fstat(fd, &info) || !private_stream(&info)) {
        close(fd);
        return -1;
    }
    size_t keep = (uintmax_t)info.st_size > limit ? limit : (size_t)info.st_size;
    char *data = malloc(keep + 1);
    if (!data) { close(fd); return -1; }
    size_t offset = 0;
    while (offset < keep) {
        ssize_t count = read(fd, data + offset, keep - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        offset += (size_t)count;
    }
    int closed = close(fd);
    if (closed || offset != keep) { free(data); return -1; }
    data[keep] = '\0';
    *bytes = data;
    *size = keep;
    *truncated |= (uintmax_t)info.st_size > keep;
    return 0;
}

void workspace_guest_host_output_dispose(workspace_guest_host_output *result) {
    if (!result) return;
    free(result->out);
    free(result->err);
    *result = (workspace_guest_host_output){0};
}

static int log_applied(const workspace_guest_host_job *job, const char *operation) {
    int journal = openat(job->journal, "xcode-logs", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (journal < 0) return 0;
    struct stat workspace, logs;
    workspace_receipt receipt;
    int applied = !fstat(journal, &logs) && logs.st_uid == geteuid() &&
        (logs.st_mode & 07777) == 0700 && !fstat(job->workspace, &workspace) &&
        !workspace_effect_inspect(journal, operation, 0, &receipt) &&
        receipt.state == WORKSPACE_RECEIPT_APPLIED && receipt.kind == WORKSPACE_EFFECT_PUT &&
        receipt.parent_device == (uint64_t)workspace.st_dev &&
        receipt.parent_inode == (uint64_t)workspace.st_ino && !strcmp(receipt.target, job->log);
    close(journal);
    return applied;
}

static ah_status collect(const workspace_guest_host_job *job, const char *operation, int exit_code,
    ah_status interrupted, size_t cap, live_output *live, workspace_guest_host_output *result) {
    if (interrupted == AH_UNKNOWN) return AH_UNKNOWN;
    workspace_guest_start_receipt receipt;
    if (workspace_guest_operation_inspect(job->journal, operation, &receipt)) return AH_UNKNOWN;
    if (exit_code != 0) {
        if (receipt.state != WORKSPACE_GUEST_START_MISSING) return AH_UNKNOWN;
        return interrupted != AH_DONE ? interrupted : AH_FAILED;
    }
    if (receipt.state != WORKSPACE_GUEST_START_SETTLED) return AH_UNKNOWN;
    int output = openat(job->job, "output", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (output < 0) return AH_UNKNOWN;
    int worktree = !job->xcode && !job->read_only;
    int error = worktree ? workspace_guest_settle_worktree(output, receipt.job, &result->command)
                         : workspace_guest_settle(output, receipt.job, 1, &result->command);
    if (!error && (worktree || (job->publish && !result->command.signalled && !result->command.code))) {
        workspace_batch_receipt batch;
        if (workspace_batch_inspect(job->journal, operation, 100000, &batch) ||
            batch.state != WORKSPACE_BATCH_COMPLETE) error = -1;
    }
    if (!error && job->log && !result->command.signalled && !log_applied(job, operation)) error = -1;
    if (!error && !job->sink)
        error = read_stream(output, "stdout", cap, &result->out, &result->out_size, &result->truncated);
    if (!error) error = read_stream(output, "stderr", job->sink ? 0 : cap - result->out_size,
        &result->err, &result->err_size, &result->truncated);
    if (!error && job->sink) {
        struct stat checked;
        if (result->truncated || drain_live(job, live, 1) ||
            !pinned_entry(job->job, "output", output, &checked)) error = -1;
    }
    close(output);
    if (!error && (!job->read_only || interrupted == AH_DONE)) return AH_DONE;
    workspace_guest_host_output_dispose(result);
    return error ? AH_UNKNOWN : interrupted;
}

ah_status workspace_guest_host_launch(const workspace_guest_host_job *job, const char *operation,
    const char *const argv[], const ah_hooks *hooks, unsigned timeout_ms, size_t cap,
    workspace_guest_host_output *result) {
    if (!result) return AH_FAILED;
    *result = (workspace_guest_host_output){0};
    uint64_t deadline = uptime_ms() + timeout_ms;
    if (!job || !argv || !argv[0] || argv[0][0] != '/' || !timeout_ms || !cap || cap == SIZE_MAX ||
        !job->cpus || !job->memory ||
        (job->read_only && (job->xcode || job->publish || job->product || job->log || job->merge_log || job->sink)) ||
        (job->publish && !job->xcode) || (job->product && !job->publish) ||
        (job->log && (!job->xcode || workspace_guest_log_name(job->log) != job->log)) ||
        (job->merge_log && !job->log) || (job->sink && !job->sink->output)) return AH_FAILED;
    if (cancelled(hooks)) return AH_CANCELLED;
    workspace_guest_start_receipt existing;
    if (workspace_guest_operation_inspect(job->journal, operation, &existing)) return AH_FAILED;
    if (existing.state != WORKSPACE_GUEST_START_MISSING) return AH_UNKNOWN;
    size_t count = 0;
    while (count < workspace_guest_arg_limit && argv[count]) ++count;
    if (count == workspace_guest_arg_limit && argv[count]) return AH_FAILED;
    char path[PATH_MAX], template[PATH_MAX], work[PATH_MAX], source[PATH_MAX], journal[PATH_MAX];
    if (fcntl(job->template_dir, F_GETPATH, template) < 0 || fcntl(job->job, F_GETPATH, work) < 0 ||
        fcntl(job->workspace, F_GETPATH, source) < 0 || fcntl(job->journal, F_GETPATH, journal) < 0 ||
        workspace_guest_host_stage_from_self(job->staging_parent, path)) return AH_FAILED;
    int input = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (input < 0) return AH_FAILED;
    int diagnostics = openat(job->staging_parent, "guest-host.stderr",
        O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (diagnostics < 0) { close(input); return AH_FAILED; }
    char cpus[16], memory[24], timeout[16];
    snprintf(cpus, sizeof cpus, "%u", job->cpus);
    snprintf(memory, sizeof memory, "%" PRIu64, job->memory);
    uint64_t now = uptime_ms();
    snprintf(timeout, sizeof timeout, "%" PRIu64, now < deadline ? deadline - now : 0);
    char *arguments[workspace_guest_arg_limit + 24] = {
        path, "--run", template, work, cpus, memory, timeout, "--workspace", source
    };
    size_t index = 9;
    if (job->xcode) arguments[index++] = "--xcode";
    if (job->product) {
        arguments[index++] = "--product";
        arguments[index++] = (char *)job->product;
    }
    if (job->log) {
        arguments[index++] = job->merge_log ? "--log-both" : "--log-stdout";
        arguments[index++] = (char *)job->log;
    }
    arguments[index++] = "--operation";
    arguments[index++] = journal;
    arguments[index++] = (char *)operation;
    if (!job->xcode && !job->read_only) arguments[index++] = "--worktree";
    else if (job->publish) {
        arguments[index++] = "--publish";
        arguments[index++] = (char *)job->publish;
    }
    arguments[index++] = "--pinned";
    if (job->sink) arguments[index++] = "--merge-output";
    arguments[index++] = "--";
    for (size_t i = 0; i < count; ++i) arguments[index++] = (char *)argv[i];
    arguments[index] = NULL;
    ah_status interrupted = cancelled(hooks) ? AH_CANCELLED : now >= deadline ? AH_TIMEOUT : AH_DONE;
    pid_t child = interrupted == AH_DONE ? spawn_helper(job, path, arguments, input, diagnostics) : -1;
    close(diagnostics);
    close(input);
    if (child < 0) return interrupted != AH_DONE ? interrupted : AH_FAILED;
    int exit_code;
    live_output live = {.directory = -1, .file = -1, .limit = cap};
    ah_status status = AH_UNKNOWN;
    if (!await_helper(child, hooks, deadline, &interrupted, &exit_code, job, &live))
        status = collect(job, operation, exit_code, interrupted, cap, &live, result);
    if (live.file >= 0) close(live.file);
    if (live.directory >= 0) close(live.directory);
    return status;
}
