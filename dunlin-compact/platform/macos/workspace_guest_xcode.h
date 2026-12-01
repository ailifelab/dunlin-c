#ifndef DUNLIN_WORKSPACE_GUEST_XCODE_H
#define DUNLIN_WORKSPACE_GUEST_XCODE_H

#include "../xcode_arguments.h"
#include <limits.h>
#include <strings.h>

#define DUNLIN_GUEST_XCODE_WORKSPACE "/Volumes/DunlinWorkspace"
#define DUNLIN_GUEST_XCODE_LOG ".dunlin-xcode-build.log"
enum { workspace_guest_xcode_capacity = xcode_normalized_capacity + 9 };

typedef enum {
    WORKSPACE_GUEST_XCODE_NO_LOG,
    WORKSPACE_GUEST_XCODE_LOG_STDOUT,
    WORKSPACE_GUEST_XCODE_LOG_BOTH,
} workspace_guest_xcode_log_mode;

/* Borrow an approved output name from parsed arguments or static storage.
 * A valid destination query has no publication target. Filesystem identity
 * and ownership are checked separately by the pinned helper. */
static inline int workspace_guest_xcode_target(const xcode_arguments *parsed,
    const char *workspace, const char **target) {
    *target = NULL;
    const char *output = parsed->output;
    if (!output) {
        if (!parsed->show_destinations) *target = ".dunlin-xcode/DerivedData";
        return 1;
    }
    if (*output == '/') {
        size_t length = strlen(workspace);
        if (length <= 1 || strncmp(output, workspace, length) || output[length] != '/') return 0;
        output += length + 1;
    }
    if (!strncmp(output, "./", 2)) output += 2;
    if (!*output || *output == '.' || strchr(output, '/') || strlen(output) > NAME_MAX ||
        !strcasecmp(output, "Sources") || !strcasecmp(output, "Tests") || !strcasecmp(output, "Plugins"))
        return 0;
    if (!parsed->show_destinations) *target = output;
    return 1;
}

/* Accept only a product under the approved output tree. The returned suffix
 * is relative to the fresh guest artifacts directory and borrows product. */
static inline const char *workspace_guest_xcode_product(const char *target, const char *product) {
    static const char prefix[] = "/Build/Products/";
    if (!target || !product || !xcode_relative_file(product)) return NULL;
    if (!strncmp(product, "./", 2)) product += 2;
    size_t length = strlen(target);
    if (strncmp(product, target, length) ||
        strncmp(product + length, prefix, sizeof prefix - 1) ||
        !product[length + sizeof prefix - 1]) return NULL;
    return product + length + 1;
}

/* Verify the target independently at each privileged dispatch boundary. */
static inline int workspace_guest_xcode_publication(const char *const args[],
    const char *workspace, const char *publish, const char *product) {
    xcode_arguments parsed;
    int unsupported;
    const char *target;
    if (strcmp(args[0], "/usr/bin/xcodebuild") ||
        xcode_arguments_parse(args, &parsed, &unsupported) ||
        !workspace_guest_xcode_target(&parsed, workspace, &target)) return 0;
    if (product && !workspace_guest_xcode_product(target, product)) return 0;
    if (!target || !publish) return target == publish;
    return !strcmp(target, publish);
}

/* Produce literal argv borrowed from args and workspace. The real host uses
 * DUNLIN_GUEST_XCODE_WORKSPACE. The trusted caller supplies a fresh guest work
 * directory with artifacts/ and an optional validated product suffix.
 * The log mode captures only the build in a fixed, new private guest file.
 * This mapping neither selects nor authorizes a host log destination. */
static inline const char *workspace_guest_xcode_command_with_log(const char *const args[],
    const char *workspace, const char *product, workspace_guest_xcode_log_mode log,
    const char *command[workspace_guest_xcode_capacity]) {
    if (log != WORKSPACE_GUEST_XCODE_NO_LOG && log != WORKSPACE_GUEST_XCODE_LOG_STDOUT &&
        log != WORKSPACE_GUEST_XCODE_LOG_BOTH) return "Invalid Xcode log mode.";
    if (strcmp(args[0], "/usr/bin/xcodebuild")) return "Expected /usr/bin/xcodebuild.";
    xcode_arguments parsed;
    int unsupported;
    const char *issue = xcode_arguments_parse(args, &parsed, &unsupported);
    if (issue) return issue;

    static const char script[] =
        "set -eu\n"
        "work=$(pwd -P)\n"
        "umask 077\n"
        "/bin/mkdir -m 700 \"$work/home\" \"$work/tmp\"\n"
        "export HOME=\"$work/home\" CFFIXED_USER_HOME=\"$work/home\" TMPDIR=\"$work/tmp\"\n"
        "CDPATH= cd -P \"$1\"\n"
        "test \"$(pwd -P)\" = \"$1\"\n"
        "shift\n"
        "log=none\n"
        "case \"${1-}\" in\n"
        "  --dunlin-log-stdout) log=stdout; shift ;;\n"
        "  --dunlin-log-both) log=both; shift ;;\n"
        "esac\n"
        "product=\n"
        "if [ \"${1-}\" = --dunlin-product ]; then product=$2; shift 2; fi\n"
        "set -- /usr/bin/xcodebuild -IDEPackageSupportDisableManifestSandbox=YES "
        "-disableAutomaticPackageResolution -onlyUsePackageVersionsFromResolvedFile "
        "-derivedDataPath \"$work/artifacts\" \"$@\"\n"
        "if [ \"$log\" = none ] && [ -z \"$product\" ]; then exec \"$@\"; fi\n"
        "if [ \"$log\" != none ]; then\n"
        "  set -C\n"
        "  exec 3>\"$work/" DUNLIN_GUEST_XCODE_LOG "\"\n"
        "  set +C\n"
        "fi\n"
        "case $log in\n"
        "  stdout) \"$@\" >&3 3>&- ;;\n"
        "  both) \"$@\" >&3 2>&1 3>&- ;;\n"
        "  none) \"$@\" ;;\n"
        "esac || exit $?\n"
        "if [ \"$log\" != none ]; then exec 3>&-; fi\n"
        "if [ -n \"$product\" ]; then exec \"$work/artifacts/$product\"; fi";
    size_t count = 0;
    command[count++] = "/bin/sh";
    command[count++] = "-c";
    command[count++] = script;
    command[count++] = "dunlin-xcode";
    command[count++] = workspace;
    if (log != WORKSPACE_GUEST_XCODE_NO_LOG)
        command[count++] = log == WORKSPACE_GUEST_XCODE_LOG_STDOUT ? "--dunlin-log-stdout" : "--dunlin-log-both";
    if (product) {
        command[count++] = "--dunlin-product";
        command[count++] = product;
    }
    for (size_t i = 0; i < parsed.count; ++i) command[count++] = parsed.values[i];
    command[count] = NULL;
    return NULL;
}

static inline const char *workspace_guest_xcode_command(const char *const args[],
    const char *workspace, const char *product, const char *command[workspace_guest_xcode_capacity]) {
    return workspace_guest_xcode_command_with_log(args, workspace, product, WORKSPACE_GUEST_XCODE_NO_LOG, command);
}

#endif
