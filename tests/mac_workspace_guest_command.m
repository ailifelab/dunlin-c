#import "workspace_guest.h"
#import "workspace_guest_session.h"
#import "workspace_guest_source.h"
#include "workspace_guest_command.h"
#include "workspace_guest_settlement.h"
#include "workspace_guest_publication.h"
#include "workspace_guest_operation.h"
#include "workspace_guest_scope.h"

#include <assert.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

static int file(NSURL *folder, NSString *name, int flags) {
    return open([folder URLByAppendingPathComponent:name].fileSystemRepresentation,
                flags | O_NOFOLLOW | O_CLOEXEC, 0600);
}

static int private_directory(int parent, const char *name) {
    assert(!mkdirat(parent, name, 0700));
    int result = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    assert(result >= 0);
    return result;
}

static int register_fixture_peer(int gate, int peer) {
    struct stat info;
    char key[96], path[PATH_MAX];
    assert(!fstat(peer, &info) && !workspace_fd_path(peer, path));
    snprintf(key, sizeof key, "r-%jx-%jx", (uintmax_t)info.st_dev, (uintmax_t)info.st_ino);
    int record = openat(gate, key, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
    assert(record >= 0 && !flock(record, LOCK_SH | LOCK_NB));
    assert(write(record, path, strlen(path)) == (ssize_t)strlen(path));
    return record;
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        assert(argc == 6);
        NSURL *input = [NSURL fileURLWithPath:@(argv[3]) isDirectory:YES];
        NSURL *output = [NSURL fileURLWithPath:@(argv[4]) isDirectory:YES];
        BOOL signalExit = !strcmp(argv[5], "signal");
        BOOL missing = !strcmp(argv[5], "missing");
        BOOL badWork = !strcmp(argv[5], "bad-work");
        BOOL stale = !strcmp(argv[5], "stale-result");
        BOOL linkResult = !strcmp(argv[5], "link-result");
        BOOL linkRequest = !strcmp(argv[5], "link-request");
        BOOL replay = !strcmp(argv[5], "replay");
        BOOL flood = !strcmp(argv[5], "flood");
        BOOL merged = !strcmp(argv[5], "merged");
        BOOL artifacts = !strncmp(argv[5], "artifacts-", 10);
        BOOL logFailure = !strcmp(argv[5], "xcode-log-failure");
        BOOL worktree = !strncmp(argv[5], "worktree", 8);
        BOOL detachedWriter = !strcmp(argv[5], "worktree-detached");
        BOOL hardlinks = !strcmp(argv[5], "worktree-hardlink");
        BOOL unsafeLink = !strcmp(argv[5], "worktree-link");
        BOOL workspace = !strcmp(argv[5], "workspace") || artifacts || worktree || logFailure;
        BOOL complete = !strcmp(argv[5], "artifacts-complete");
        BOOL scoped = complete || worktree;
        BOOL artifactFailure = artifacts && !complete;
        unsigned char job[workspace_guest_job_id_size];
        arc4random_buf(job, sizeof job);
        const char operation[] = "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd";
        workspace_guest_scope scope;
        int publishedWorkspace = -1, recovery = -1, registration = -1;
        char approvedPath[PATH_MAX];
        int request = file(input, @"command", O_RDWR | O_CREAT | O_EXCL);
        assert(request >= 0);
        const char *shell[] = {"/bin/sh", "-c",
            "set -eu; test \"$#\" = 3; test \"$1\" = 'spaces; literal'; "
            "test -z \"$2\"; test \"$(id -u)\" = 65534; test \"$(id -g)\" = 65534; "
            "case \"$3\" in worktree*) test \"$(pwd)\" = /work/worktree ;; *) test \"$(pwd)\" = /work ;; esac; "
            "grep -Eq '^NoNewPrivs:[[:space:]]+1$' /proc/self/status; "
            "test ! -e /proc/self/fd/3; test ! -e /proc/self/fd/4; "
            "test \"$(readlink /proc/self/fd/0)\" = /dev/null; "
            "if (echo forged > /run/dunlin-private/transport/output/result) 2>/dev/null; then exit 52; fi; "
            "if [ \"$3\" = workspace ]; then "
                "source=/Volumes/DunlinWorkspace; "
                "test \"$(cat \"$source/.swiftpm/xcode/project\")\" = baseline; "
                "test \"$(cat \"$source/relative-link\")\" = baseline; "
                "test ! -e \"$source/peer/secret\"; "
                "test ! -r /run/dunlin-private/transport/input/command; "
                "if (echo changed > \"$source/.swiftpm/xcode/project\") 2>/dev/null; then exit 53; fi; "
                "printf build > guest-scratch; "
            "fi; "
            "printf 'guest checks complete\n'; "
            "case \"$3\" in "
                "worktree*) "
                    "test \"$(cat .swiftpm/xcode/project)\" = baseline; "
                    "test \"$(stat -c %a .swiftpm/xcode/project)\" = 600; "
                    "test ! -e peer; test ! -e external; "
                    "test \"$(readlink inherited)\" = /inherited; "
                    "if (printf bad > /Volumes/DunlinWorkspace/outside) 2>/dev/null; then exit 54; fi; "
                    "rm delete-me; printf edited > .swiftpm/xcode/project; "
                    "printf product > 'new output'; chmod 700 'new output'; "
                    "if [ \"$3\" = worktree-detached ]; then "
                        "setsid /bin/sh -c 'echo $$ > ../detached-pid; exec sleep 40' "
                            "</dev/null >/dev/null 2>&1 & "
                        "while [ ! -s ../detached-pid ]; do sleep .01; done; "
                    "fi; "
                    "case \"$3\" in worktree-hardlink) ln 'new output' hardlink ;; "
                    "worktree-link) ln -s inherited unsafe ;; *) ln -s 'new output' shortcut ;; esac ;; "
                "artifacts-complete) "
                    "mkdir -p artifacts/Sample.framework/Versions/A; "
                    "printf product > artifacts/Sample.framework/Versions/A/Sample; "
                    "chmod 755 artifacts/Sample.framework/Versions/A/Sample; "
                    "ln -s A artifacts/Sample.framework/Versions/Current; "
                    "ln -s Versions/Current/Sample artifacts/Sample.framework/Sample; exit 0 ;; "
                "artifacts-oversize) truncate -s 1073741825 artifacts/large; exit 0 ;; "
                "artifacts-fifo) mkfifo artifacts/pipe; exit 0 ;; "
                "artifacts-hardlink) printf content > outside; ln outside artifacts/link; exit 0 ;; "
                "artifacts-owner) until [ -f artifacts/foreign ]; do sleep .01; done; exit 0 ;; "
                "artifacts-absolute) ln -s /etc/passwd artifacts/link; exit 0 ;; "
                "artifacts-parent) ln -s nested/../file artifacts/link; exit 0 ;; "
                "artifacts-root-link) rmdir artifacts; ln -s /etc artifacts; exit 0 ;; "
            "esac; "
            "if [ \"$3\" = flood ]; then "
                "head -c 1048576 /dev/zero & first=$!; "
                "head -c 1048576 /dev/zero >&2 & second=$!; wait \"$first\"; wait \"$second\"; "
                "head -c 1048576 /dev/zero >large; test \"$(wc -c <large)\" -eq 1048576; "
            "fi; "
            "if [ \"$3\" = detached ]; then "
                "setsid /bin/sh -c 'test -p /proc/self/fd/1 && test -p /proc/self/fd/2 && "
                    "touch holding-pipes && exec sleep 40' & "
                "while [ ! -f holding-pipes ]; do sleep .05; done; "
            "fi; "
            "case \"$3\" in signal) kill -TERM \"$$\" ;; 126|127) exit \"$3\" ;; esac; exit 23",
            "guest-fixture", "spaces; literal", "", argv[5], NULL};
        const char *absent[] = {"/no-such-dunlin-executable", NULL};
        const char *failedBuild[] = {"/bin/sh", "-c",
            "set -eu; test \"$(id -u)\" = 65534; test \"$(pwd)\" = /work; "
            "printf 'guest checks complete\n'; "
            "printf 'failed build diagnostic\n' > .dunlin-xcode-build.log; exit 65",
            "dunlin-xcode", "/Volumes/DunlinWorkspace", "--dunlin-log-both", NULL};
        const char *mergedCommand[] = {"/bin/sh", "-c",
            "printf 'A\\000'; printf 'B' >&2; sleep 3; printf 'C'; printf 'D' >&2; exit 23", NULL};
        const char *const *command = missing ? absent : logFailure ? failedBuild : merged ? mergedCommand : shell;
        const char *relative[] = {"sh", NULL};
        assert(workspace_guest_request_write(request, job, relative) != 0);
        assert((merged ? workspace_guest_request_write_merged(request, job, command)
                       : workspace_guest_request_write(request, job, command)) == 0);
        workspace_guest_request decoded;
        assert(workspace_guest_request_read(request, &decoded) == 0);
        assert(decoded.merge_output == merged);
        for (size_t i = 0; command[i]; ++i) assert(!strcmp(decoded.argv[i], command[i]));
        workspace_guest_request_free(&decoded);
        assert(close(request) == 0);
        NSFileManager *files = NSFileManager.defaultManager;
        NSURL *resultURL = [output URLByAppendingPathComponent:@"result"];
        NSURL *sentinel = [output URLByAppendingPathComponent:@"sentinel"];
        if (stale || linkResult)
            assert([files createFileAtPath:(stale ? resultURL : sentinel).path
                contents:[@"prior bytes" dataUsingEncoding:NSUTF8StringEncoding] attributes:nil]);
        if (linkResult) assert(symlink("sentinel", resultURL.fileSystemRepresentation) == 0);
        if (linkRequest) {
            NSURL *record = [input URLByAppendingPathComponent:@"command"];
            NSURL *actual = [input URLByAppendingPathComponent:@"actual"];
            assert([files moveItemAtURL:record toURL:actual error:nil]);
            assert(symlink("actual", record.fileSystemRepresentation) == 0);
        }

        VZLinuxBootLoader *boot = [[VZLinuxBootLoader alloc]
            initWithKernelURL:[NSURL fileURLWithPath:@(argv[1])]];
        boot.initialRamdiskURL = [NSURL fileURLWithPath:@(argv[2])];
        boot.commandLine = badWork ? @"console=hvc0 panic=0 dunlin_test=bad-work" : @"console=hvc0 panic=0";
        if (replay) boot.commandLine = @"console=hvc0 panic=0 dunlin_test=replay";
        if (workspace) boot.commandLine = @"console=hvc0 panic=0 dunlin_test=workspace";
        if (worktree) boot.commandLine = detachedWriter
            ? @"console=hvc0 panic=0 dunlin_test=worktree dunlin_detached_writer=1"
            : @"console=hvc0 panic=0 dunlin_test=worktree";
        if (!strcmp(argv[5], "artifacts-owner")) boot.commandLine = @"console=hvc0 panic=0 dunlin_test=artifact-owner";
        VZVirtualMachineConfiguration *config = [[VZVirtualMachineConfiguration alloc] init];
        config.bootLoader = boot;
        config.CPUCount = 2;
        config.memorySize = 1024 * 1024 * UINT64_C(1024);
        NSURL *log = [output URLByAppendingPathComponent:@"serial"];
        assert([[NSFileManager defaultManager] createFileAtPath:log.path contents:nil attributes:nil]);
        NSFileHandle *serialLog = [NSFileHandle fileHandleForWritingAtPath:log.path];
        VZVirtioConsoleDeviceSerialPortConfiguration *serial =
            [[VZVirtioConsoleDeviceSerialPortConfiguration alloc] init];
        serial.attachment = [[VZFileHandleSerialPortAttachment alloc]
            initWithFileHandleForReading:nil fileHandleForWriting:serialLog];
        config.serialPorts = @[serial];
        NSError *error = nil;
        assert(DunlinConfigureWorkspaceGuestShares(config, input, output, &error));
        if (workspace) {
            NSURL *job = [input URLByDeletingLastPathComponent];
            NSURL *live = [job URLByAppendingPathComponent:@"live" isDirectory:YES];
            NSURL *peer = [live URLByAppendingPathComponent:@"peer" isDirectory:YES];
            NSURL *metadata = [live URLByAppendingPathComponent:@".swiftpm/xcode" isDirectory:YES];
            NSURL *nested = [live URLByAppendingPathComponent:@"nested" isDirectory:YES];
            NSURL *project = [metadata URLByAppendingPathComponent:@"project"];
            NSDictionary *private = @{NSFilePosixPermissions: @0700};
            for (NSURL *folder in @[metadata, peer, nested])
                assert([files createDirectoryAtURL:folder withIntermediateDirectories:YES attributes:private error:&error]);
            assert([files createFileAtPath:[peer URLByAppendingPathComponent:@"secret"].path contents:NSData.data attributes:nil]);
            NSData *baseline = [@"baseline" dataUsingEncoding:NSUTF8StringEncoding];
            assert([files createFileAtPath:project.path contents:baseline attributes:@{NSFilePosixPermissions: @0600}]);
            assert(!symlink(".swiftpm/xcode/project", [live URLByAppendingPathComponent:@"relative-link"].fileSystemRepresentation));
            int liveFD = open(live.fileSystemRepresentation, O_RDONLY | O_DIRECTORY);
            int peerFD = open(peer.fileSystemRepresentation, O_RDONLY | O_DIRECTORY);
            int nestedFD = open(nested.fileSystemRepresentation, O_RDONLY | O_DIRECTORY);
            int jobFD = open(job.fileSystemRepresentation, O_RDONLY | O_DIRECTORY);
            assert(liveFD >= 0 && peerFD >= 0 && nestedFD >= 0 && jobFD >= 0);
            const workspace_snapshot_limits limits = {.bytes = 4096, .entries = 100, .depth = 16};
            assert(workspace_guest_stage_source(liveFD, nestedFD, nested.fileSystemRepresentation, &peerFD, 1, &limits) == -1 && errno == EINVAL);
            assert(![files fileExistsAtPath:[nested URLByAppendingPathComponent:@"workspace"].path]);
            if (scoped) {
                int gate = private_directory(jobFD, "registry");
                registration = register_fixture_peer(gate, peerFD);
                if (worktree) {
                    assert([files createFileAtPath:[live URLByAppendingPathComponent:@"delete-me"].path
                        contents:baseline attributes:@{NSFilePosixPermissions: @0600}]);
                    assert(!symlinkat("/inherited", liveFD, "inherited"));
                } else {
                    int target = private_directory(liveFD, "DerivedData");
                    assert(!close(target));
                }
                recovery = private_directory(jobFD, "publish-recovery");
                assert(!workspace_fd_path(liveFD, approvedPath));
                const int dirs = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
                int conflictingGate = openat(gate, ".", dirs);
                assert(conflictingGate >= 0);
                assert(workspace_guest_scope_begin(&scope, liveFD, approvedPath, conflictingGate,
                    jobFD, recovery, "peer", 0, operation, &limits, 50) == -1 && errno == EACCES);
                assert(faccessat(jobFD, "baseline", F_OK, 0) == -1 && errno == ENOENT);
                assert(!workspace_guest_scope_begin(&scope, liveFD,
                    approvedPath, gate, jobFD, recovery, worktree ? NULL : "DerivedData", 0, operation, &limits, 50));
                publishedWorkspace = liveFD;
                assert(scope.peers.count == 2 && workspace_same_file(scope.peers.descriptors[1], peerFD));
                int competingOperation = openat(liveFD, ".", dirs);
                assert(competingOperation >= 0 && flock(competingOperation, LOCK_EX | LOCK_NB) == -1 &&
                    errno == EWOULDBLOCK && !close(competingOperation));
                int competingRegistration = openat(gate, ".", dirs);
                assert(competingRegistration >= 0 && flock(competingRegistration, LOCK_EX | LOCK_NB) == -1 &&
                    errno == EWOULDBLOCK && !close(competingRegistration));
                if (worktree) {
                    assert(!workspace_guest_stage_worktree(liveFD, jobFD,
                        scope.peers.descriptors, scope.peers.count, &limits));
                    scope.publication.baseline = openat(jobFD, "workspace", dirs | O_NOFOLLOW);
                    assert(scope.publication.baseline >= 0);
                    assert([files createFileAtPath:[live URLByAppendingPathComponent:@"external"].path
                        contents:baseline attributes:@{NSFilePosixPermissions: @0600}]);
                } else {
                    assert(!workspace_guest_stage_source(liveFD, jobFD, job.fileSystemRepresentation,
                        scope.peers.descriptors, scope.peers.count, &limits));
                }
            } else {
                assert(!workspace_guest_stage_source(liveFD, jobFD, job.fileSystemRepresentation, &peerFD, 1, &limits));
            }
            assert([[NSData dataWithContentsOfURL:project] isEqualToData:baseline]);
            struct stat info;
            assert(!stat(project.fileSystemRepresentation, &info) && (info.st_mode & 0777) == 0600);
            if (!worktree) assert([@"edited" writeToURL:project atomically:NO encoding:NSUTF8StringEncoding error:&error]);
            if (!scoped) close(liveFD);
            close(peerFD);
            close(nestedFD);
            close(jobFD);
            NSURL *snapshot = [job URLByAppendingPathComponent:@"workspace" isDirectory:YES];
            if (worktree) DunlinAttachWorkspaceGuestWorktree(config, snapshot);
            else DunlinAttachWorkspaceGuestSource(config, snapshot);
        }
        DunlinWorkspaceGuestSession *session = [[DunlinWorkspaceGuestSession alloc]
            initWithConfiguration:config error:&error];
        assert(session);
        int startLease = scoped ? workspace_guest_operation_begin(recovery, operation, job) : -1;
        if (scoped) assert(startLease >= 0);
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [session startWithTimeoutMilliseconds:20000 bootHandler:^{} stoppedHandler:^(NSError *failure) {
            assert(!failure);
            dispatch_semaphore_signal(done);
        }];
        NSURL *stdoutURL = [output URLByAppendingPathComponent:@"stdout"];
        if (merged) {
            static const char prefix[] = {'A', 0, 'B'};
            int observed = 0;
            for (NSUInteger i = 0; i < 600 && !observed; ++i) {
                @autoreleasepool {
                    NSData *partial = [NSData dataWithContentsOfURL:stdoutURL];
                    observed = partial.length == sizeof prefix &&
                        !memcmp(partial.bytes, prefix, sizeof prefix);
                }
                assert(dispatch_semaphore_wait(done, DISPATCH_TIME_NOW));
                if (!observed) [NSThread sleepForTimeInterval:0.025];
            }
            assert(observed);
            puts("PASS: partial merged binary stream visible over VirtioFS before guest shutdown");
        }
        assert(!dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 25 * NSEC_PER_SEC)));

        NSString *workerStatus = [NSString stringWithContentsOfURL:[output URLByAppendingPathComponent:@"worker-status"]
            encoding:NSUTF8StringEncoding error:&error];
        if (stale || linkResult || linkRequest) {
            BOOL refused = [workerStatus isEqualToString:@"126\n"] &&
                ![files fileExistsAtPath:[output URLByAppendingPathComponent:@"stdout"].path] &&
                ![files fileExistsAtPath:[output URLByAppendingPathComponent:@"stderr"].path];
            if (linkRequest) refused = refused && ![files fileExistsAtPath:resultURL.path];
            else {
                NSString *prior = [NSString stringWithContentsOfURL:linkResult ? sentinel : resultURL
                    encoding:NSUTF8StringEncoding error:&error];
                refused = refused && [prior isEqualToString:@"prior bytes"];
            }
            if (!refused) {
                fputs("Bootstrap accepted a prior result or followed a job channel symlink\n", stderr);
                return 1;
            }
            puts("PASS: refused job channel without starting a command or changing prior bytes");
            return 0;
        }
        int reply = file(output, @"result", O_RDWR);
        assert(reply >= 0);
        workspace_guest_result result;
        if (missing || badWork) {
            int decoded = workspace_guest_result_read(reply, job, &result);
            struct stat info;
            assert(fstat(reply, &info) == 0);
            assert(close(reply) == 0);
            if (!decoded) {
                fprintf(stderr, "Launch failure became a command receipt: signalled=%d code=%u\n",
                        result.signalled, result.code);
                return 1;
            }
            assert(info.st_size == 0);
            assert([workerStatus isEqualToString:@"126\n"]);
            NSString *stderrText = [NSString stringWithContentsOfURL:[output URLByAppendingPathComponent:@"stderr"]
                encoding:NSUTF8StringEncoding error:&error];
            assert([stderrText containsString:missing ? @"Dunlin guest command" : @"Dunlin guest working directory"]);
            puts("PASS: known launch failure has no command receipt");
            return 0;
        }
        assert([workerStatus isEqualToString:artifactFailure || hardlinks ? @"126\n" : @"0\n"]);
        if (replay) {
            NSString *second = [NSString stringWithContentsOfURL:[output URLByAppendingPathComponent:@"second-status"]
                encoding:NSUTF8StringEncoding error:&error];
            assert([second isEqualToString:@"126\n"]);
        }
        job[0] ^= 1;
        assert(workspace_guest_result_read(reply, job, &result) != 0);
        job[0] ^= 1;
        assert(workspace_guest_result_read(reply, job, &result) == 0);
        printf("Observed outcome: signalled=%d code=%u\n", result.signalled, result.code);
        unsigned expected = 23;
        if (artifacts) expected = 0;
        else if (logFailure) expected = 65;
        else if (signalExit) expected = SIGTERM;
        else if (!strcmp(argv[5], "126")) expected = 126;
        else if (!strcmp(argv[5], "127")) expected = 127;
        assert(result.signalled == signalExit && result.code == expected);
        NSURL *products = [output URLByAppendingPathComponent:@"artifacts" isDirectory:YES];
        NSURL *pending = [output URLByAppendingPathComponent:@".artifacts-pending" isDirectory:YES];
        int outputFD = open(output.fileSystemRepresentation, O_RDONLY | O_DIRECTORY);
        assert(outputFD >= 0);
        NSURL *buildLog = [output URLByAppendingPathComponent:@"xcode-build.log"];
        if (logFailure) {
            NSString *diagnostic = [NSString stringWithContentsOfURL:buildLog
                encoding:NSUTF8StringEncoding error:&error];
            assert([diagnostic isEqualToString:@"failed build diagnostic\n"]);
            struct stat info;
            assert(!lstat(buildLog.fileSystemRepresentation, &info) && S_ISREG(info.st_mode) &&
                info.st_nlink == 1 && (info.st_mode & 07777) == 0600);
            puts("PASS: failed guest build log exported after VM stop");
        } else assert(![files fileExistsAtPath:buildLog.path]);
        if (worktree) {
            if (detachedWriter) {
                NSString *writer = [NSString stringWithContentsOfURL:
                    [output URLByAppendingPathComponent:@"detached-writer"]
                    encoding:NSUTF8StringEncoding error:&error];
                if (![writer isEqualToString:@"stopped\n"]) {
                    fputs("Detached writer outlived protected worktree export\n", stderr);
                    return 1;
                }
            }
            assert(workspace_guest_settle_worktree(outputFD, job, &result) == (hardlinks ? -1 : 0));
            assert(!workspace_guest_operation_finish(startLease, !hardlinks) && !close(startLease));
            scope.publication.guest_output = outputFD;
            scope.publication.job = job;
            const workspace_snapshot_limits limits = {.bytes = 4096, .entries = 100, .depth = 16};
            workspace_batch_receipt published;
            int rc = workspace_guest_publish_worktree(&scope.publication, &limits, &published);
            if (hardlinks || unsafeLink) {
                assert(rc == -1 && errno == (hardlinks ? ECANCELED : EACCES));
                assert(!faccessat(publishedWorkspace, "delete-me", F_OK, 0));
                assert(faccessat(publishedWorkspace, "new output", F_OK, 0) == -1 && errno == ENOENT);
            } else {
                assert(!rc && published.state == WORKSPACE_BATCH_COMPLETE && published.applied == 4);
                assert(faccessat(publishedWorkspace, "delete-me", F_OK, 0) == -1 && errno == ENOENT);
                struct stat product;
                assert(!fstatat(publishedWorkspace, "new output", &product, AT_SYMLINK_NOFOLLOW) &&
                    product.st_size == 7 && (product.st_mode & 0777) == 0700);
                assert(workspace_guest_publish_worktree(&scope.publication, &limits, &published) == -1 && errno == EALREADY);
            }
            assert(!faccessat(publishedWorkspace, "external", F_OK, 0));
            assert(!faccessat(publishedWorkspace, "peer/secret", F_OK, 0));
            workspace_guest_scope_end(&scope);
            assert(!close(publishedWorkspace) && !close(registration) && !close(recovery));
            puts("PASS: real guest-local worktree, bounded return and durable host settlement");
        } else {
            assert(workspace_guest_settle(outputFD, job, workspace, &result) == (artifactFailure ? -1 : 0));
        }
        if (complete) {
            assert(!workspace_guest_operation_finish(startLease, 1) && !close(startLease));
            NSString *product = [NSString stringWithContentsOfURL:
                [products URLByAppendingPathComponent:@"Sample.framework/Sample"]
                encoding:NSUTF8StringEncoding error:&error];
            assert([product isEqualToString:@"product"]);
            struct stat info;
            assert(!stat([products URLByAppendingPathComponent:@"Sample.framework/Versions/A/Sample"].fileSystemRepresentation, &info));
            assert((info.st_mode & 0777) == 0755);
            assert(![files fileExistsAtPath:pending.path]);
            scope.publication.guest_output = outputFD;
            scope.publication.job = job;
            const workspace_snapshot_limits limits = {.bytes = 4096, .entries = 100, .depth = 16};
            workspace_batch_receipt published;
            int parent = openat(publishedWorkspace, "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            assert(parent >= 0 && !renameat(parent, "live", parent, "moved"));
            assert(!mkdirat(parent, "live", 0700));
            assert(workspace_guest_publish_artifacts(&scope.publication, &limits, &published) == -1 &&
                errno == ESTALE);
            assert(!unlinkat(parent, "live", AT_REMOVEDIR) && !renameat(parent, "moved", parent, "live"));
            assert(!close(parent));
            assert(!workspace_guest_publish_artifacts(&scope.publication, &limits, &published));
            assert(published.state == WORKSPACE_BATCH_COMPLETE && published.applied > 0);
            assert(!fstatat(scope.publication.approved_target, "Sample.framework/Sample", &info, 0));
            assert((info.st_mode & 0777) == 0755);
            assert(workspace_guest_publish_artifacts(&scope.publication, &limits, &published) == -1 && errno == EALREADY);
            workspace_guest_scope_end(&scope);
            assert(!close(publishedWorkspace) && !close(registration) && !close(recovery));
            puts("PASS: published real guest products under the scoped durable host receipt");
        } else {
            assert(![files fileExistsAtPath:products.path]);
        }
        assert(!close(outputFD));
        assert(pwrite(reply, "X", 1, 0) == 1);
        assert(workspace_guest_result_read(reply, job, &result) != 0);
        assert(close(reply) == 0);
        if (flood) {
            static const size_t limit = 512 * 1024;
            NSData *marker = [@"\n[Dunlin guest output truncated]\n" dataUsingEncoding:NSUTF8StringEncoding];
            for (NSURL *url in @[stdoutURL, [output URLByAppendingPathComponent:@"stderr"]]) {
                NSData *bytes = [NSData dataWithContentsOfURL:url];
                printf("%s captured %lu bytes\n", url.lastPathComponent.UTF8String, (unsigned long)bytes.length);
                if (bytes.length != limit ||
                    memcmp((const unsigned char *)bytes.bytes + (limit - marker.length), marker.bytes, marker.length)) {
                    fputs("Guest output exceeded the limit or lacked its truncation marker\n", stderr);
                    return 1;
                }
            }
        } else if (merged) {
            NSData *bytes = [NSData dataWithContentsOfURL:stdoutURL];
            NSData *errorBytes = [NSData dataWithContentsOfURL:[output URLByAppendingPathComponent:@"stderr"]];
            const char expected[] = {'A', 0, 'B', 'C', 'D'};
            assert(bytes.length == sizeof expected && !memcmp(bytes.bytes, expected, sizeof expected));
            assert(errorBytes && !errorBytes.length);
            puts("PASS: binary stdout and stderr share one ordered guest stream");
        } else {
            NSString *stdoutText = [NSString stringWithContentsOfURL:stdoutURL
                encoding:NSUTF8StringEncoding error:&error];
            assert([stdoutText isEqualToString:@"guest checks complete\n"]);
        }
        puts("PASS: literal argv, privilege drop, separate command output and bound result after guest shutdown");
    }
}
