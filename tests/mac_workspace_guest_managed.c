#include "workspace_guest_host_execute.h"
#include "workspace_guest_operation.h"
#include "workspace_guest_xcode.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int open_directory(int root, const char *name) {
    int fd = openat(root, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    assert(fd >= 0);
    return fd;
}

static int directory(int root, const char *name) {
    assert(mkdirat(root, name, 0700) == 0);
    return open_directory(root, name);
}

static uint64_t clock_fixture(void *unused) {
    (void)unused;
    return 1;
}

static int stopped(void *unused) {
    (void)unused;
    return 1;
}

static void event(void *unused, const char *name, const char *data, size_t size) {
    (void)unused;
    assert(strcmp(name, "exec.result") == 0 && ah_utf8_text(data, size));
}

typedef struct {
    ah_tool_service *tools;
    workspace_guest_host_store *store;
    const char *mode;
    char id[65], *output;
    ah_hooks hooks;
    size_t cap;
    unsigned timeout;
    ah_status status;
} fixture;

static void *invoke(void *user) {
    fixture *test = user;
    char json[256];
    int shell = !strcmp(test->mode, "shell");
    if (shell) snprintf(json, sizeof json, "{\"command\":\"printf 'literal'; true\"}");
    else snprintf(json, sizeof json,
        "{\"executable\":\"/usr/bin/awk\",\"argv\":[\";literal arg\",\"%s\"]}", test->mode);
    struct json_object *args = json_tokener_parse(json);
    assert(args);
    test->status = ah_posix_approved_process(test->tools, test->id, shell ? "shell" : "exec", args,
        &test->hooks, test->cap, test->timeout, workspace_guest_host_execute,
        test->store, &test->output);
    json_object_put(args);
    assert(test->output && strlen(test->output) <= test->cap);
    return NULL;
}

static void scratch(const fixture *test, int reserved, int retained) {
    int attempt = openat(test->store->tasks, test->id, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (!reserved) {
        assert(attempt < 0 && errno == ENOENT);
        return;
    }
    assert(attempt >= 0);
    struct stat info;
    assert((fstatat(attempt, "job", &info, AT_SYMLINK_NOFOLLOW) == 0) == retained);
    assert((fstatat(attempt, "host", &info, AT_SYMLINK_NOFOLLOW) == 0) == retained);
    close(attempt);
}

static void expect(fixture *test, ah_status status, const char *text, int reserved, int retained) {
    invoke(test);
    fprintf(stderr, "%s: status=%d output=%s\n", test->mode, test->status, test->output);
    assert(test->status == status);
    if (text) assert(!strcmp(test->output, text));
    free(test->output);
    test->output = NULL;
    scratch(test, reserved, retained);
}

static void xcode_admission(fixture *test, int workspace, const char *const args[],
    const char *target, ah_status expected) {
    ah_status status = workspace_guest_host_execute_job(test->store, workspace, test->id, args, 0, 1,
        target, NULL, NULL, 0, &test->hooks, test->cap, test->timeout, &test->output);
    fprintf(stderr, "Xcode target %s: %s\n", target ? target : "(none)", ah_status_name(status));
    assert(status == expected);
    free(test->output);
    test->output = NULL;
    scratch(test, 0, 0);
}

enum capture_action { capture_continue, capture_reject, capture_replace, capture_truncate, capture_cancel };

typedef struct {
    char bytes[16];
    size_t used;
    const fixture *job;
    int saw_active;
    enum capture_action action;
} capture;

static int capture_output(void *user, const void *data, size_t size) {
    capture *seen = user;
    assert(size <= sizeof seen->bytes - seen->used);
    memcpy(seen->bytes + seen->used, data, size);
    seen->used += size;
    if (seen->job && !seen->saw_active) {
        const fixture *test = seen->job;
        workspace_guest_start_receipt receipt;
        assert(!workspace_guest_operation_inspect(test->store->journal, test->id, &receipt));
        if (receipt.state == WORKSPACE_GUEST_START_ACTIVE) {
            seen->saw_active = 1;
            int attempt = open_directory(test->store->tasks, test->id);
            int job = open_directory(attempt, "job");
            if (seen->action == capture_continue) {
                int ack = openat(job, "live-observed", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
                assert(ack >= 0 && !close(ack));
            } else if (seen->action == capture_replace || seen->action == capture_truncate) {
                int output = open_directory(job, "output");
                if (seen->action == capture_replace)
                    assert(!renameat(output, "stdout", output, "stdout.old"));
                int stream = openat(output, "stdout", O_WRONLY | O_NOFOLLOW | O_CLOEXEC |
                    (seen->action == capture_replace ? O_CREAT | O_EXCL : O_TRUNC), 0600);
                assert(stream >= 0 && !close(stream));
                close(output);
            }
            close(job);
            close(attempt);
        }
    }
    return seen->action != capture_reject;
}

static int cancel_after_output(void *user) {
    return ((const capture *)user)->saw_active;
}

static ah_status merged_background(fixture *test, capture *seen) {
    const ah_process_output_v1 output = {seen, capture_output};
    struct json_object *args = json_tokener_parse(
        "{\"executable\":\"/usr/bin/awk\",\"argv\":[\";literal arg\",\"merged\"]}");
    assert(args);
    ah_status status = workspace_guest_host_dispatch_output(test->store, ah_posix_approved_process,
        test->tools, test->id, "exec", args, &test->hooks, test->cap, test->timeout, &output,
        &test->output);
    json_object_put(args);
    return status;
}

int main(int argc, char **argv) {
    assert(argc == 4);
    const int root = open_directory(AT_FDCWD, argv[1]);
    workspace_guest_host_store store = {
        .tasks = directory(root, "tasks"), .template_dir = open_directory(AT_FDCWD, argv[2]),
        .journal = directory(root, "journal"), .registry = directory(root, "registry"),
        .cpus = 2, .memory = UINT64_C(4) << 30
    };
    int workspace = directory(root, "workspace");
    int kept = directory(workspace, "kept");
    int note = openat(kept, "note", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    assert(note >= 0 && write(note, "keep", 4) == 4 && close(note) == 0);
    close(kept);
    char path[4096];
    assert(snprintf(path, sizeof path, "%s/workspace", argv[1]) < (int)sizeof path);
    ah_tool_service tools;
    assert(ah_linux_tools(&tools, path) == 0);
    assert(ah_linux_tool_enable(&tools, "shell", 1) == 0);
    fixture test = {.tools = &tools, .store = &store, .mode = "ordinary",
        .id = "0123456789abcdef0123456789abcdeffedcba9876543210fedcba9876543210",
        .hooks = {.now_ms = clock_fixture, .event = event}, .cap = 128, .timeout = 4000};
    test.hooks.cancelled = stopped;
    expect(&test, AH_CANCELLED, NULL, 0, 0);
    test.hooks.cancelled = NULL;
    int tasks = store.tasks;
    store.tasks = workspace;
    expect(&test, AH_DENIED, NULL, 0, 0);
    store.tasks = tasks;
    const char *query[] = {"/usr/bin/xcodebuild", "-scheme", "Fixture", "-showdestinations", NULL};
    xcode_admission(&test, workspace, query, "output", AH_DENIED);
    const char *build[] = {"/usr/bin/xcodebuild", "-scheme", "Fixture", "-derivedDataPath", "./approved", NULL};
    xcode_admission(&test, workspace, build, "different", AH_DENIED);
    test.hooks.cancelled = stopped;
    xcode_admission(&test, workspace, build, "approved", AH_CANCELLED);
    xcode_admission(&test, workspace, query, NULL, AH_CANCELLED);
    const char *default_build[] = {"/usr/bin/xcodebuild", "-scheme", "Fixture", NULL};
    xcode_admission(&test, workspace, default_build, ".dunlin-xcode/DerivedData", AH_CANCELLED);
    xcode_admission(&test, workspace, default_build, "different", AH_DENIED);
    xcode_admission(&test, workspace, default_build, NULL, AH_DENIED);
    char absolute[4096];
    char pinned[PATH_MAX];
    assert(fcntl(workspace, F_GETPATH, pinned) == 0);
    assert(snprintf(absolute, sizeof absolute, "%s/approved", pinned) < (int)sizeof absolute);
    build[4] = absolute;
    xcode_admission(&test, workspace, build, "approved", AH_CANCELLED);
    build[4] = "/outside/approved";
    xcode_admission(&test, workspace, build, "approved", AH_DENIED);
    build[4] = "sOuRcEs";
    xcode_admission(&test, workspace, build, "sOuRcEs", AH_DENIED);
    build[4] = "../parent";
    xcode_admission(&test, workspace, build, "../parent", AH_DENIED);
    const char *query_output[] = {"/usr/bin/xcodebuild", "-scheme", "Fixture",
        "-showdestinations", "-derivedDataPath", "approved", NULL};
    xcode_admission(&test, workspace, query_output, NULL, AH_CANCELLED);
    xcode_admission(&test, workspace, query_output, "approved", AH_DENIED);
    test.hooks.cancelled = NULL;
    if (!strcmp(argv[3], "admission")) goto cleanup;

    if (!strcmp(argv[3], "contract-merged")) {
        capture seen = {.job = &test};
        assert(merged_background(&test, &seen) == AH_EXEC_FAILED);
        assert(test.output && !strcmp(test.output, "exit_code=23\n"));
        assert(seen.used == 5 && !memcmp(seen.bytes, "A\0BCD", 5));
        assert(seen.saw_active);
        free(test.output);
        test.output = NULL;
        scratch(&test, 1, 0);
        assert(merged_background(&test, &seen) == AH_UNKNOWN && seen.used == 5);
        free(test.output);
        test.output = NULL;
        puts("PASS: live merged binary bytes, separate nonzero exit and no replay");
        static const char *const failures[] = {"sink rejection", "replacement", "truncation", "cancellation"};
        for (size_t i = 0; i < sizeof failures / sizeof failures[0]; ++i) {
            test.id[0] = (char)('a' + i);
            seen = (capture){.job = &test, .action = (enum capture_action)(capture_reject + i)};
            if (seen.action == capture_cancel) {
                test.hooks.cancelled = cancel_after_output;
                test.hooks.user = &seen;
            }
            assert(merged_background(&test, &seen) == AH_UNKNOWN);
            assert(seen.saw_active && seen.used == 3 && !memcmp(seen.bytes, "A\0B", 3));
            workspace_guest_start_receipt receipt;
            assert(!workspace_guest_operation_inspect(store.journal, test.id, &receipt));
            /* The fixture has no termination handler. Its durable start
             * record survives without a terminal state. */
            assert(receipt.state == WORKSPACE_GUEST_START_UNKNOWN);
            free(test.output);
            test.output = NULL;
            scratch(&test, 1, 1);
            test.hooks.cancelled = NULL;
            test.hooks.user = NULL;
            assert(merged_background(&test, &seen) == AH_UNKNOWN && seen.used == 3);
            free(test.output);
            test.output = NULL;
            printf("PASS: %s stopped the helper and retained the unknown attempt\n", failures[i]);
        }
        goto cleanup;
    }
    if (!strcmp(argv[3], "blank")) {
        expect(&test, AH_UNKNOWN, NULL, 1, 1);
        workspace_guest_start_receipt state;
        assert(workspace_guest_operation_inspect(store.journal, test.id, &state) == 0);
        assert(state.state == WORKSPACE_GUEST_START_INCOMPLETE);
        expect(&test, AH_UNKNOWN, "guest operation already reserved", 1, 1);
        int manifest = openat(workspace, "Package.swift", O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
        static const char swift[] = "// swift-tools-version: 5.9\n";
        assert(manifest >= 0 && write(manifest, swift, sizeof swift - 1) == sizeof swift - 1 &&
            close(manifest) == 0);
        test.id[0] = 'a';
        const char *xcode[] = {"/usr/bin/xcodebuild", "-scheme", "Fixture",
            "-derivedDataPath", "./GuestBuild", NULL};
        assert(workspace_guest_host_execute_job(&store, workspace, test.id, xcode, 0, 1,
            "GuestBuild", "./GuestBuild/Build/Products/Debug/Fixture", "./fixture.log", 1,
            &test.hooks, test.cap, test.timeout, &test.output) == AH_UNKNOWN);
        free(test.output);
        test.output = NULL;
        scratch(&test, 1, 1);
        assert(workspace_guest_operation_inspect(store.journal, test.id, &state) == 0);
        assert(state.state == WORKSPACE_GUEST_START_INCOMPLETE);
        close(open_directory(workspace, "GuestBuild"));
        int attempt = open_directory(store.tasks, test.id);
        int input = open_directory(attempt, "job/input");
        int command = openat(input, "command", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        workspace_guest_request request;
        assert(command >= 0 && workspace_guest_request_read(command, &request) == 0);
        assert(!memcmp(request.job, state.job, sizeof request.job));
        assert(!strcmp(request.argv[4], DUNLIN_GUEST_XCODE_WORKSPACE));
        assert(!strcmp(request.argv[5], "--dunlin-log-both"));
        assert(!strcmp(request.argv[6], "--dunlin-product"));
        assert(!strcmp(request.argv[7], "Build/Products/Debug/Fixture"));
        workspace_guest_request_free(&request);
        close(command);
        close(input);
        close(attempt);
        assert(faccessat(workspace, "fixture.log", F_OK, 0) < 0 && errno == ENOENT);
        assert(faccessat(workspace, ".swiftpm", F_OK, 0) < 0 && errno == ENOENT);
        puts("PASS: signed managed Xcode build mapped merged log and product without publishing");
        test.id[0] = 'b';
        assert(workspace_guest_host_execute_job(&store, workspace, test.id, query, 0, 1,
            NULL, NULL, "./query.log", 0, &test.hooks, test.cap, test.timeout, &test.output) == AH_UNKNOWN);
        free(test.output);
        test.output = NULL;
        scratch(&test, 1, 1);
        assert(workspace_guest_operation_inspect(store.journal, test.id, &state) == 0);
        assert(state.state == WORKSPACE_GUEST_START_INCOMPLETE);
        attempt = open_directory(store.tasks, test.id);
        input = open_directory(attempt, "job/input");
        command = openat(input, "command", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        assert(command >= 0 && workspace_guest_request_read(command, &request) == 0);
        assert(!memcmp(request.job, state.job, sizeof request.job));
        assert(!strcmp(request.argv[5], "--dunlin-log-stdout"));
        assert(!strcmp(request.argv[6], "-scheme"));
        assert(!strcmp(request.argv[8], "-showdestinations"));
        workspace_guest_request_free(&request);
        close(command);
        close(input);
        close(attempt);
        assert(faccessat(workspace, "query.log", F_OK, 0) < 0 && errno == ENOENT);
        puts("PASS: signed managed Xcode query mapped stdout log without publishing");
        test.id[0] = 'c';
        capture seen = {0};
        assert(merged_background(&test, &seen) == AH_UNKNOWN && !seen.used);
        free(test.output);
        test.output = NULL;
        assert(workspace_guest_operation_inspect(store.journal, test.id, &state) == 0);
        assert(state.state == WORKSPACE_GUEST_START_INCOMPLETE);
        attempt = open_directory(store.tasks, test.id);
        input = open_directory(attempt, "job/input");
        command = openat(input, "command", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        assert(command >= 0 && workspace_guest_request_read(command, &request) == 0);
        assert(request.merge_output && !memcmp(request.job, state.job, sizeof request.job));
        assert(!strcmp(request.argv[0], "/usr/bin/awk") &&
               !strcmp(request.argv[1], ";literal arg") && !strcmp(request.argv[2], "merged"));
        workspace_guest_request_free(&request);
        close(command);
        close(input);
        close(attempt);
        assert(merged_background(&test, &seen) == AH_UNKNOWN && !seen.used);
        free(test.output);
        test.output = NULL;
        scratch(&test, 1, 1);
        puts("PASS: signed background dispatch wrote the merged request and refused replay");
    } else {
        expect(&test, AH_DONE, "one\ntwo\n", 1, 0);
        expect(&test, AH_UNKNOWN, "guest operation already reserved", 1, 0);
        test.id[0] = '1'; test.mode = "nonzero";
        expect(&test, AH_EXEC_FAILED, "exit_code=23\none\ntwo\n", 1, 0);
        test.id[0] = '2'; test.mode = "wrong-job";
        expect(&test, AH_UNKNOWN, NULL, 1, 1);
        test.id[0] = '3'; test.mode = "truncated"; test.cap = 21;
        expect(&test, AH_DONE, "\n[output truncated]\n", 1, 0);
        test.id[0] = '4'; test.mode = "binary"; test.cap = 128;
        expect(&test, AH_DONE, "[non-UTF-8 output omitted]\n", 1, 0);
        test.id[0] = '5'; test.mode = "no-start";
        expect(&test, AH_FAILED, "could not prepare or launch guest command", 1, 0);
        expect(&test, AH_UNKNOWN, "guest operation already reserved", 1, 0);
        test.id[0] = '6'; test.mode = "ordinary";
        fixture duplicate = test;
        pthread_t first, second;
        assert(pthread_create(&first, NULL, invoke, &test) == 0);
        assert(pthread_create(&second, NULL, invoke, &duplicate) == 0);
        assert(pthread_join(first, NULL) == 0 && pthread_join(second, NULL) == 0);
        assert((test.status == AH_DONE && duplicate.status == AH_UNKNOWN) ||
               (test.status == AH_UNKNOWN && duplicate.status == AH_DONE));
        free(test.output);
        free(duplicate.output);
        scratch(&test, 1, 0);
        test.id[0] = '7'; test.mode = "shell";
        expect(&test, AH_DONE, "exit_code=0\none\ntwo\n", 1, 0);
        test.id[0] = '8'; test.mode = "signalled";
        expect(&test, AH_EXEC_FAILED, "signal=15\none\ntwo\n", 1, 0);
    }
    char saved[5] = {0};
    note = openat(workspace, "kept/note", O_RDONLY | O_CLOEXEC);
    assert(note >= 0 && read(note, saved, 4) == 4 && !strcmp(saved, "keep") && close(note) == 0);
cleanup:
    ah_linux_tools_close(&tools);
    close(workspace);
    close(store.registry);
    close(store.journal);
    close(store.template_dir);
    close(store.tasks);
    close(root);
    puts("PASS: managed approved guest command");
    return 0;
}
