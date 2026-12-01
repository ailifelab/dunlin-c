#include <assert.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Synthetic job-only descendants. Every child exits independently and the
 * final write is confined to the disposable staged directory. */
int main(int argc, char **argv) {
    assert(argc == 2);
    int ready[2];
    assert(pipe(ready) == 0);
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        close(ready[0]);
        if (!strcmp(argv[1], "detached") && setsid() < 0) _exit(2);
        assert(write(ready[1], "Y", 1) == 1);
        close(ready[1]);
        struct timespec interval = {0, 10000000};
        for (int attempt = 0; access("after-leader", F_OK); ++attempt) {
            if (attempt == 300) _exit(5);
            nanosleep(&interval, NULL);
        }
        int fd = open("late-output", O_CREAT | O_WRONLY | O_EXCL, 0600);
        if (fd < 0) _exit(3);
        const char proof[] = "descendant wrote after group cleanup\n";
        assert(write(fd, proof, sizeof proof - 1) == sizeof proof - 1);
        close(fd);
        _exit(0);
    }
    close(ready[1]);
    char status;
    return read(ready[0], &status, 1) == 1 && status == 'Y' ? 0 : 4;
}
