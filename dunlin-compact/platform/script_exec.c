#if defined(DUNLIN_SCRIPT_EXEC_MAIN) && defined(__linux__) && defined(__x86_64__)
#define _GNU_SOURCE
#include "script_image.h"
#include <sys/syscall.h>
#include <unistd.h>

extern char **environ;

int main(int argc, char **argv)
{
    /* The supervisor has already mounted the file system and installed seccomp.
     * Use the verified descriptor exactly once. Node only inherits its streams. */
    if (argc < 2 || !dunlin_script_image_sealed(DUNLIN_SCRIPT_IMAGE_FD) ||
        fcntl(DUNLIN_SCRIPT_IMAGE_FD, F_SETFD, FD_CLOEXEC) < 0) return 126;
    syscall(SYS_execveat, DUNLIN_SCRIPT_IMAGE_FD, "", argv + 1, environ, AT_EMPTY_PATH);
    return 126;
}
#else
typedef int dunlin_script_exec_optional_translation_unit;
#endif
