#ifndef DUNLIN_SCRIPT_IMAGE_H
#define DUNLIN_SCRIPT_IMAGE_H
#include <fcntl.h>
#include <sys/stat.h>

/* One executable capability after the three standard streams and host RPC. */
enum { DUNLIN_SCRIPT_IMAGE_FD = 4 };
enum { DUNLIN_SCRIPT_SEALS = F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE };

static int dunlin_script_image_sealed(int fd)
{
    int seals = fcntl(fd, F_GET_SEALS);
    struct stat info;
    return seals >= 0 && (seals & DUNLIN_SCRIPT_SEALS) == DUNLIN_SCRIPT_SEALS &&
        !fstat(fd, &info) && S_ISREG(info.st_mode);
}
#endif
