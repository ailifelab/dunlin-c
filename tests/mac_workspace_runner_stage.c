#include "workspace_runner_stage.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc != 4 || strlen(argv[3]) != 2 * workspace_runner_digest_size) return 64;
    unsigned char digest[workspace_runner_digest_size];
    for (size_t i = 0; i < sizeof digest; ++i) {
        if (sscanf(argv[3] + 2 * i, "%2hhx", digest + i) != 1) return 64;
    }
    int source = open(argv[1], O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    int parent = open(argv[2], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (source < 0 || parent < 0) return 65;
    char path[PATH_MAX] = "sentinel";
    int status = workspace_runner_stage(source, parent, digest, path);
    int error = errno;
    close(source);
    close(parent);
    if (status) {
        if (path[0]) return 66;
        fprintf(stderr, "staging denied: %s\n", strerror(error));
        return 1;
    }
    puts(path);
    return 0;
}
