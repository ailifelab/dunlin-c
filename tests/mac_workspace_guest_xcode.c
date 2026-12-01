#include "workspace_guest_xcode.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    int run_product = argc >= 5 && !strcmp(argv[1], "--exec-product");
    int redirect = argc >= 6 && !strcmp(argv[1], "--exec-log");
    if (redirect) {
        if (strcmp(argv[3], "stdout") && strcmp(argv[3], "both")) return 64;
        if (strcmp(argv[4], "-")) run_product = 1;
    }
    if (redirect || run_product || (argc >= 4 && !strcmp(argv[1], "--exec"))) {
        const char *command[workspace_guest_xcode_capacity];
        const char *const *build = (const char *const *)(argv + (redirect ? 5 : run_product ? 4 : 3));
        const char *product = NULL;
        if (run_product) {
            xcode_arguments parsed;
            int unsupported;
            const char *target;
            if (xcode_arguments_parse(build, &parsed, &unsupported) ||
                !workspace_guest_xcode_target(&parsed, argv[2], &target) ||
                !(product = workspace_guest_xcode_product(target, argv[redirect ? 4 : 3]))) return 64;
        }
        workspace_guest_xcode_log_mode log = WORKSPACE_GUEST_XCODE_NO_LOG;
        if (redirect) log = !strcmp(argv[3], "stdout") ? WORKSPACE_GUEST_XCODE_LOG_STDOUT : WORKSPACE_GUEST_XCODE_LOG_BOTH;
        const char *problem = workspace_guest_xcode_command_with_log(build, argv[2], product, log, command);
        if (problem) { fprintf(stderr, "%s\n", problem); return 64; }
        execv(command[0], (char *const *)command);
        perror("execv");
        return 125;
    }
    assert(argc == 1);
    const char *command[workspace_guest_xcode_capacity];
    const char *literal = "a b; $(false) \" $HOME";
    const char *build[] = {"/usr/bin/xcodebuild", "-scheme", literal, "-derivedDataPath",
        "/host/derived", "-configuration", "Debug", "build", NULL};
    assert(!workspace_guest_xcode_command(build, DUNLIN_GUEST_XCODE_WORKSPACE, NULL, command));
    assert(!strcmp(command[0], "/bin/sh"));
    assert(!strcmp(command[4], DUNLIN_GUEST_XCODE_WORKSPACE));
    assert(!strcmp(command[5], "-scheme") && command[6] == literal);
    assert(!strcmp(command[7], "-configuration") && !strcmp(command[8], "Debug"));
    assert(!strcmp(command[9], "build") && !strcmp(command[10], "-destination"));
    assert(!strcmp(command[11], "platform=macOS") && !command[12]);
    assert(strstr(command[2], "-onlyUsePackageVersionsFromResolvedFile"));
    assert(strstr(command[2], "-disableAutomaticPackageResolution"));
    assert(!strstr(command[2], literal) && !strstr(command[2], "/host/derived"));

    const char *product = "./derived/Build/Products/Debug/App";
    assert(workspace_guest_xcode_publication(build, "/host", "derived", product));
    assert(!workspace_guest_xcode_publication(build, "/host", "derived", "other/Build/Products/Debug/App"));
    assert(!workspace_guest_xcode_publication(build, "/host", "derived", "derived/Build/Products/../App"));
    assert(!workspace_guest_xcode_publication(build, "/host", "derived", "derived/Build/Products/"));
    assert(!strcmp(workspace_guest_xcode_product("derived", product), "Build/Products/Debug/App"));
    const char *query[] = {"/usr/bin/xcodebuild", "-scheme", "App", "-showdestinations", NULL};
    assert(!workspace_guest_xcode_publication(query, "/host", NULL, product));
    assert(!workspace_guest_xcode_command(query, DUNLIN_GUEST_XCODE_WORKSPACE, NULL, command));
    assert(!strcmp(command[7], "-showdestinations") && !command[8]);
    const char *explicit[] = {"/usr/bin/xcodebuild", "-scheme", "App", "-sdk", "macosx", NULL};
    assert(!workspace_guest_xcode_command(explicit, DUNLIN_GUEST_XCODE_WORKSPACE, NULL, command));
    assert(!strcmp(command[7], "-sdk") && !strcmp(command[8], "macosx") && !command[9]);
    const char *bad[] = {"/usr/bin/xcodebuild", "-scheme", "App", "-project", "invalid", NULL};
    assert(workspace_guest_xcode_command(bad, DUNLIN_GUEST_XCODE_WORKSPACE, NULL, command));
    bad[1] = "-destination";
    assert(workspace_guest_xcode_command(bad, DUNLIN_GUEST_XCODE_WORKSPACE, NULL, command));
    bad[0] = "/tmp/xcodebuild";
    assert(workspace_guest_xcode_command(bad, DUNLIN_GUEST_XCODE_WORKSPACE, NULL, command));
    const char *bound[xcode_argument_limit + 3] = {"/usr/bin/xcodebuild", "-scheme", "App"};
    for (size_t i = 3; i <= xcode_argument_limit; ++i) bound[i] = "-quiet";
    assert(!workspace_guest_xcode_command(bound, DUNLIN_GUEST_XCODE_WORKSPACE, NULL, command));
    assert(!command[5 + xcode_argument_limit + 2]);
    assert(!workspace_guest_xcode_command_with_log(bound, DUNLIN_GUEST_XCODE_WORKSPACE,
        "Build/Products/Debug/App", WORKSPACE_GUEST_XCODE_LOG_BOTH, command));
    assert(!strcmp(command[5], "--dunlin-log-both") && !strcmp(command[6], "--dunlin-product"));
    assert(!command[8 + xcode_argument_limit + 2]);
    assert(workspace_guest_xcode_command_with_log(bound, DUNLIN_GUEST_XCODE_WORKSPACE,
        NULL, (workspace_guest_xcode_log_mode)5, command));
    bound[xcode_argument_limit + 1] = "-quiet";
    assert(workspace_guest_xcode_command(bound, DUNLIN_GUEST_XCODE_WORKSPACE, NULL, command));
    puts("PASS: bounded Xcode arguments, literal values, destination defaults and offline adapter");
    return 0;
}
