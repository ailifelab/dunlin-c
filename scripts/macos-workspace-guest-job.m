/* Standalone host entry for an explicitly requested, disposable guest job. */
#import "workspace_guest.h"
#import "workspace_guest_session.h"
#import "workspace_guest_source.h"
#include "workspace_guest_xcode.h"
#include "workspace_guest_clone.h"
#include "workspace_guest_command.h"
#include "workspace_guest_host_launch.h"
#include "workspace_guest_operation.h"
#include "workspace_guest_log.h"
#include "workspace_guest_scope.h"
#include "workspace_guest_settlement.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static int fail(const char *stage) {
    perror(stage);
    return 125;
}

static volatile sig_atomic_t cancellation_requested;

static void note_cancellation(int signal_number) {
    (void)signal_number;
    cancellation_requested = 1;
}

static int cancelled(void *unused) {
    (void)unused;
    return cancellation_requested != 0;
}

static uint64_t number(const char *text) {
    if (*text < '0' || *text > '9') return 0;
    char *end;
    errno = 0;
    uint64_t value = strtoull(text, &end, 10);
    return errno || *end ? 0 : value;
}

static int canonical_directory(const char *name, int inherited) {
    char actual[PATH_MAX];
    if (inherited >= 0 && fcntl(inherited, F_GETFD) < 0) return -1;
    if (!realpath(name, actual)) return -1;
    if (strcmp(actual, name) || !strcmp(actual, "/")) { errno = EINVAL; return -1; }
    int fd = open(name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0 && inherited >= 0) {
        int matches = workspace_same_file(fd, inherited);
        close(inherited);
        if (!matches) {
            close(fd);
            errno = ESTALE;
            return -1;
        }
    }
    return fd;
}

static int pinned_registry(void) {
    int fd = openat(workspace_guest_registry_fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    close(workspace_guest_registry_fd);
    if (fd < 0) return -1;
    struct stat info;
    if (!fstat(fd, &info) && info.st_uid == geteuid() && (info.st_mode & 0777) == 0700)
        return fd;
    close(fd);
    errno = EACCES;
    return -1;
}

static int empty_directory(int fd) {
    int scan = openat(fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (scan < 0) return -1;
    DIR *directory = fdopendir(scan);
    if (!directory) {
        int error = errno;
        close(scan);
        errno = error;
        return -1;
    }
    int error = 0;
    errno = 0;
    struct dirent *entry;
    while ((entry = readdir(directory))) {
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) {
            error = EEXIST;
            break;
        }
    }
    if (!error) error = errno;
    closedir(directory);
    if (error) { errno = error; return -1; }
    return 0;
}

static dispatch_source_t stop_signal(int signum, DunlinWorkspaceGuestSession *session) {
    dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, signum, 0,
        dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
    if (source) {
        dispatch_source_set_event_handler(source, ^{ [session cancel]; });
        dispatch_activate(source);
    }
    return source;
}

static int open_xcode_snapshot_directory(int parent, const char *name) {
    int created = mkdirat(parent, name, 0700) == 0;
    if (!created && errno != EEXIST) return -1;
    int directory = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory >= 0 && created && fchmod(directory, 0755)) {
        int error = errno;
        close(directory);
        errno = error;
        return -1;
    }
    return directory;
}

static int prepare_xcode_snapshot(int root) {
    const int dirs = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    int workspace = openat(root, "workspace", dirs);
    if (workspace < 0) return -1;
    struct stat manifest;
    int packages = -1, metadata = -1;
    if (!fstatat(workspace, "Package.swift", &manifest, AT_SYMLINK_NOFOLLOW)) {
        if (S_ISREG(manifest.st_mode)) packages = open_xcode_snapshot_directory(workspace, ".swiftpm");
        else errno = EINVAL;
    }
    if (packages >= 0) metadata = open_xcode_snapshot_directory(packages, "xcode");
    int error = errno;
    close(workspace);
    if (packages >= 0) close(packages);
    if (metadata >= 0) return close(metadata);
    errno = error;
    return -1;
}

static int run_job(VZVirtualMachineConfiguration *configuration, uint32_t timeout, int output, BOOL artifacts, BOOL worktree,
                   const unsigned char job[workspace_guest_job_id_size], workspace_guest_result *result) {
    NSError *error = nil;
    DunlinWorkspaceGuestSession *session = [[DunlinWorkspaceGuestSession alloc]
        initWithConfiguration:configuration error:&error];
    if (!session) {
        fprintf(stderr, "Dunlin guest configuration: %s\n", error.localizedDescription.UTF8String);
        return 125;
    }
    dispatch_source_t onInterrupt = stop_signal(SIGINT, session);
    dispatch_source_t onTerminate = stop_signal(SIGTERM, session);
    if (!onInterrupt || !onTerminate) { errno = ENOMEM; return fail("Dunlin guest signal handlers"); }
    if (cancelled(NULL)) { errno = ECANCELED; return fail("Dunlin guest start"); }

    dispatch_semaphore_t stopped = dispatch_semaphore_create(0);
    __block NSError *stopError = nil;
    [session startWithTimeoutMilliseconds:timeout bootHandler:^{} stoppedHandler:^(NSError *failure) {
        stopError = failure;
        dispatch_semaphore_signal(stopped);
    }];
    dispatch_semaphore_wait(stopped, DISPATCH_TIME_FOREVER);
    dispatch_source_cancel(onInterrupt);
    dispatch_source_cancel(onTerminate);
    if (stopError) {
        fprintf(stderr, "Dunlin guest session: %s\n", stopError.localizedDescription.UTF8String);
        return 125;
    }
    if (cancelled(NULL)) { errno = ECANCELED; return fail("Dunlin guest result"); }

    int settled = worktree ? workspace_guest_settle_worktree(output, job, result)
                          : workspace_guest_settle(output, job, artifacts, result);
    if (settled)
        return fail("Dunlin guest result or artifacts");
    return 0;
}

static int disjoint_directories(int left, int right) {
    return workspace_guest_source_excludes_job(left, right) ||
        workspace_guest_source_excludes_job(right, left);
}

int main(int argc, const char **argv) {
    BOOL withWorkspace = argc > 8 && !strcmp(argv[7], "--workspace");
    int commandIndex = withWorkspace ? 10 : 8;
    BOOL xcode = withWorkspace && argc > 9 && !strcmp(argv[9], "--xcode");
    if (xcode) ++commandIndex;
    BOOL runProduct = xcode && argc >= commandIndex && !strcmp(argv[commandIndex - 1], "--product");
    int productIndex = commandIndex;
    if (runProduct) commandIndex += 2;
    workspace_guest_xcode_log_mode logMode = WORKSPACE_GUEST_XCODE_NO_LOG;
    if (xcode && argc >= commandIndex) {
        if (!strcmp(argv[commandIndex - 1], "--log-stdout")) logMode = WORKSPACE_GUEST_XCODE_LOG_STDOUT;
        else if (!strcmp(argv[commandIndex - 1], "--log-both")) logMode = WORKSPACE_GUEST_XCODE_LOG_BOTH;
    }
    int logIndex = commandIndex;
    if (logMode) commandIndex += 2;
    BOOL reserved = argc >= commandIndex && !strcmp(argv[commandIndex - 1], "--operation");
    int operationIndex = commandIndex;
    if (reserved) commandIndex += 3;
    BOOL publish = argc >= commandIndex && !strcmp(argv[commandIndex - 1], "--publish");
    BOOL worktree = argc >= commandIndex && !strcmp(argv[commandIndex - 1], "--worktree");
    int publishIndex = commandIndex;
    if (publish) commandIndex += 2;
    if (worktree) ++commandIndex;
    BOOL pinned = argc >= commandIndex && !strcmp(argv[commandIndex - 1], "--pinned");
    if (pinned) ++commandIndex;
    BOOL mergeOutput = argc >= commandIndex && !strcmp(argv[commandIndex - 1], "--merge-output");
    if (mergeOutput) ++commandIndex;
    BOOL pinnedReadOnly = pinned && !worktree && !xcode;
    BOOL scoped = publish || worktree || pinned;
    if (argc <= commandIndex || (strcmp(argv[1], "--check") && strcmp(argv[1], "--run")) ||
        argv[2][0] != '/' || argv[3][0] != '/' || (withWorkspace && argv[8][0] != '/') ||
        (reserved && (strcmp(argv[1], "--run") || argv[operationIndex][0] != '/')) ||
        (scoped && (!withWorkspace || !reserved)) || (worktree && xcode) ||
        (pinnedReadOnly && (publish || mergeOutput)) || (mergeOutput && !pinned) ||
        (runProduct && (!pinned || !publish)) || (logMode && !pinned) ||
        strcmp(argv[commandIndex - 1], "--") || argv[commandIndex][0] != '/') {
        fputs("usage: macos-workspace-guest-job --check|--run TEMPLATE JOB CPUS MEMORY_BYTES TIMEOUT_MS [--workspace SOURCE [--xcode [--product RELATIVE_PRODUCT] [--log-stdout|--log-both RELATIVE_LOG]]] [--operation JOURNAL ID [--publish RELATIVE_TARGET|--worktree] [--pinned]] -- COMMAND [ARG ...]\n", stderr);
        return 64;
    }
    @autoreleasepool {
        struct sigaction action = {.sa_handler = note_cancellation};
        if (sigemptyset(&action.sa_mask) || sigaction(SIGINT, &action, NULL) ||
            sigaction(SIGTERM, &action, NULL)) return fail("Dunlin job signal handlers");
        const char *mapped[workspace_guest_xcode_capacity];
        const char *const *arguments = &argv[commandIndex];
        const char *logName = logMode ? workspace_guest_log_name(argv[logIndex]) : NULL;
        if (xcode) {
            const char *product = runProduct ? argv[productIndex] : NULL;
            const char *target = publish ? argv[publishIndex] : NULL;
            if (pinned && !workspace_guest_xcode_publication(arguments, argv[8],
                    target, product)) {
                fputs("Invalid approved Xcode publication target.\n", stderr);
                return 64;
            }
            if (logMode && (!logName || (target && !strcasecmp(target, logName)))) {
                fputs("Invalid approved Xcode log destination.\n", stderr);
                return 64;
            }
            const char *issue = workspace_guest_xcode_command_with_log(arguments, DUNLIN_GUEST_XCODE_WORKSPACE,
                product ? workspace_guest_xcode_product(target, product) : NULL, logMode, mapped);
            if (issue) { fprintf(stderr, "%s\n", issue); return 64; }
            arguments = mapped;
        }
        uint64_t cpus = number(argv[4]), memory = number(argv[5]), timeout = number(argv[6]);
        if (!cpus || cpus > NSUIntegerMax || !memory || !timeout || timeout > UINT32_MAX) return 64;
        if (pinned) {
            for (int fd = workspace_guest_template_fd; fd <= workspace_guest_registry_fd; ++fd) {
                struct stat info;
                if (fstat(fd, &info)) return fail("Dunlin inherited workspace descriptor");
                if (!S_ISDIR(info.st_mode)) {
                    errno = ENOTDIR;
                    return fail("Dunlin inherited workspace descriptor");
                }
            }
        }
        int gate = pinned ? pinned_registry() : -1;
        if (pinned && gate < 0) return fail("Dunlin pinned workspace registry");
        int journal = reserved ? canonical_directory(argv[operationIndex],
            pinned ? workspace_guest_journal_fd : -1) : -1;
        if (reserved && journal < 0) return fail("Dunlin guest operation journal");
        int workspace = withWorkspace ? canonical_directory(argv[8],
            pinned ? workspace_guest_source_fd : -1) : -1;
        if (withWorkspace && workspace < 0) return fail("Dunlin guest workspace roots");
        int root = canonical_directory(argv[3], pinned ? workspace_guest_job_fd : -1);
        if (root < 0) return fail("Dunlin private empty job directory");
        int source = canonical_directory(argv[2], pinned ? workspace_guest_template_fd : -1);
        if (source < 0) return fail("Dunlin guest template");
        if (flock(root, LOCK_EX | LOCK_NB) || empty_directory(root))
            return fail("Dunlin private empty job directory");
        if (withWorkspace && (workspace_guest_source_excludes_job(workspace, root) ||
            workspace_guest_source_excludes_job(source, workspace)))
            return fail("Dunlin guest workspace roots");
        if (reserved && (disjoint_directories(journal, source) ||
            disjoint_directories(journal, root) ||
            (withWorkspace && disjoint_directories(journal, workspace))))
            return fail("Dunlin guest operation journal");
        if (pinned && (disjoint_directories(gate, source) || disjoint_directories(gate, root) ||
            disjoint_directories(gate, workspace) || disjoint_directories(gate, journal)))
                return fail("Dunlin pinned workspace registry");
        const workspace_snapshot_limits limits = {
            .bytes = UINT64_C(1073741824), .entries = 100000, .depth = 64,
            .cancelled = cancelled,
        };
        if (scoped && disjoint_directories(workspace, source))
            return fail("Dunlin guest template overlaps registered workspace");
        int templateLease = workspace_guest_clone(source, root, "guest");
        if (templateLease < 0) return fail("Dunlin guest clone");
        workspace_guest_scope scope;
        if (scoped && workspace_guest_scope_begin(&scope, workspace, argv[8],
            pinned ? gate : workspace_registry_dir(), root, journal,
            publish ? argv[publishIndex] : NULL, pinned && xcode && publish, argv[operationIndex + 1],
            &limits, (unsigned)timeout))
            return fail("Dunlin guest publication baseline");
        workspace_guest_log log;
        if (logMode && workspace_guest_log_prepare(workspace, scope.peers.gate, logName, &log))
            return fail("Dunlin approved Xcode log destination");
        if (withWorkspace) {
            const int *peers = scoped ? scope.peers.descriptors : &source;
            size_t peerCount = scoped ? scope.peers.count : 1;
            int copied = worktree ? workspace_guest_stage_worktree(workspace, root, peers, peerCount, &limits)
                : workspace_guest_stage_source(workspace, root, argv[3], peers, peerCount, &limits);
            if (copied)
                return fail("Dunlin guest workspace snapshot");
            if (worktree) {
                scope.publication.baseline = openat(root, "workspace", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
                if (scope.publication.baseline < 0) return fail("Dunlin guest worktree baseline");
            }
            if (!scoped) close(workspace);
            if (xcode && prepare_xcode_snapshot(root)) return fail("Dunlin Xcode source metadata");
        }
        if (mkdirat(root, "input", 0700) || mkdirat(root, "output", 0700))
            return fail("Dunlin job transport");
        int dirs = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
        int input = openat(root, "input", dirs);
        int output = openat(root, "output", dirs);
        if (input < 0 || output < 0) return fail("Dunlin job transport");
        int command = openat(input, "command", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (command < 0) return fail("Dunlin job request");
        unsigned char job[workspace_guest_job_id_size];
        arc4random_buf(job, sizeof job);
        int written = mergeOutput ? workspace_guest_request_write_merged(command, job, arguments)
                                  : workspace_guest_request_write(command, job, arguments);
        if (written || close(command))
            return fail("Dunlin job request");

        NSURL *jobRoot = [NSURL fileURLWithFileSystemRepresentation:argv[3] isDirectory:YES relativeToURL:nil];
        NSURL *state = [jobRoot URLByAppendingPathComponent:@"guest" isDirectory:YES];
        NSData *hardware = [NSData dataWithContentsOfURL:[state URLByAppendingPathComponent:@"hardware-model"]];
        NSData *identifier = [NSData dataWithContentsOfURL:[state URLByAppendingPathComponent:@"machine-identifier"]];
        if (!hardware || !identifier) { errno = EINVAL; return fail("Dunlin guest identity"); }
        VZMacHardwareModel *model = [[VZMacHardwareModel alloc] initWithDataRepresentation:hardware];
        VZMacMachineIdentifier *machine = [[VZMacMachineIdentifier alloc] initWithDataRepresentation:identifier];
        if (!model.supported || !machine) { errno = EINVAL; return fail("Dunlin guest identity"); }
        NSError *error = nil;
        VZVirtualMachineConfiguration *config = DunlinCreateWorkspaceGuest(state,
            [jobRoot URLByAppendingPathComponent:@"input" isDirectory:YES],
            [jobRoot URLByAppendingPathComponent:@"output" isDirectory:YES],
            model, machine, (NSUInteger)cpus, memory, &error);
        if (config && withWorkspace) {
            NSURL *snapshot = [jobRoot URLByAppendingPathComponent:@"workspace" isDirectory:YES];
            if (worktree) DunlinAttachWorkspaceGuestWorktree(config, snapshot);
            else DunlinAttachWorkspaceGuestSource(config, snapshot);
            if (![config validateWithError:&error]) config = nil;
        }
        if (!config) {
            fprintf(stderr, "Dunlin guest configuration: %s\n", error.localizedDescription.UTF8String);
            return 125;
        }
        int rc = 0;
        if (!strcmp(argv[1], "--run")) {
            int operation = -1;
            if (reserved) {
                if (cancelled(NULL)) { errno = ECANCELED; return fail("Dunlin guest start"); }
                if ((publish && workspace_guest_publication_validate(&scope.publication)) ||
                    ((worktree || pinnedReadOnly) && workspace_guest_worktree_validate(&scope.publication)))
                    return fail("Dunlin guest scoped path changed before startup");
                operation = workspace_guest_operation_begin(journal, argv[operationIndex + 1], job);
                if (operation < 0) return fail("Dunlin guest operation reservation");
            }
            workspace_guest_result result;
            rc = run_job(config, (uint32_t)timeout, output, withWorkspace, worktree, job, &result);
            if (reserved) {
                if (workspace_guest_operation_finish(operation, !rc) || close(operation))
                    return fail("Dunlin guest durable settlement");
                if (!scoped) close(journal);
            }
            if (!rc && scoped) {
                scope.publication.guest_output = output;
                scope.publication.job = job;
            }
            if (!rc && logMode && !result.signalled &&
                workspace_guest_publish_xcode_log(&scope.publication, scope.peers.gate, &log, &limits)
                    != WORKSPACE_PUBLISH_SYNCED)
                return fail("Dunlin Xcode log publication");
            if (!rc && (worktree || (publish && !result.signalled && !result.code))) {
                workspace_batch_receipt receipt;
                int published = worktree
                    ? workspace_guest_publish_worktree(&scope.publication, &limits, &receipt)
                    : workspace_guest_publish_artifacts(&scope.publication, &limits, &receipt);
                if (published) return fail("Dunlin guest publication");
                if (receipt.state != WORKSPACE_BATCH_COMPLETE) {
                    errno = EIO;
                    return fail("Dunlin guest publication did not complete");
                }
            }
            if (!rc) printf("{\"status\":\"%s\",\"code\":%u}\n",
                result.signalled ? "signalled" : "exited", result.code);
        } else puts("Prepared offline job configuration.");
        if (scoped) {
            workspace_guest_scope_end(&scope);
            close(workspace);
            close(journal);
        }
        close(templateLease);
        return rc;
    }
}
