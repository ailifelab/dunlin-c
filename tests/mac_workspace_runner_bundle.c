#include "workspace_runner_bundle.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc != 2 && (argc != 3 || strcmp(argv[2], "--guest"))) return 64;
    int parent = open(argv[1], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (parent < 0) return 65;
    char staged[PATH_MAX] = "sentinel";
    int rc = argc == 3 ? workspace_guest_host_stage_from_self(parent, staged)
                       : workspace_runner_stage_from_self(parent, staged);
    if (rc) perror("signed workspace runner");
    close(parent);
    if (rc) return staged[0] ? 66 : 1;
    puts(staged);
    return 0;
}
