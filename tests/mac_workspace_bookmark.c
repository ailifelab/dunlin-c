#include "workspace_bookmark.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    int fd = open(argv[1], O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 2;
    unsigned char *bytes = NULL;
    size_t size = 0;
    assert(workspace_bookmark_create(-1, &bytes, &size) == -1);
    assert(errno == EBADF && bytes == NULL && size == 0);
    int result = workspace_bookmark_create(fd, &bytes, &size);
    close(fd);
    if (result) {
        assert(bytes == NULL && size == 0);
        perror("workspace_bookmark_create");
        return 1;
    }
    result = fwrite(bytes, 1, size, stdout) == size && !fflush(stdout) ? 0 : 1;
    free(bytes);
    return result;
}
