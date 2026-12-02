#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    /* The sandbox may read this toolchain script. Enter it through the
     * installed Node binary, which keeps the existing command sandbox. */
    char **command = calloc((size_t)argc + 2, sizeof *command);
    if (!command) return 126;
    command[0] = "/opt/homebrew/bin/node";
    command[1] = "/opt/homebrew/bin/npm";
    for (int i = 1; i < argc; ++i) command[i + 1] = argv[i];
    execv(command[0], command);
    int error = errno;
    fprintf(stderr, "Dunlin npm shim: Node could not be started: %s\n", strerror(error));
    free(command);
    return error == ENOENT ? 127 : 126;
}
