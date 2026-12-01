#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void denied(const char *directory) {
    char path[PATH_MAX];
    int len = snprintf(path, sizeof path, "%s/generated", directory);
    assert(len > 0 && len < (int)sizeof path);
    int result = open(path, O_CREAT | O_WRONLY | O_EXCL, 0600);
    assert(result < 0 && (errno == EPERM || errno == EACCES));
}

int main(int argc, char **argv) {
    assert(argc == 6);
    assert(!strcmp(argv[5], "argument with spaces; literal"));
    assert(getenv("DUNLIN_TEST_SECRET") == NULL);
    for (int fd = 3; fd < 10; ++fd)
        assert(fcntl(fd, F_GETFD) < 0 && errno == EBADF);
    char cwd[PATH_MAX];
    assert(getcwd(cwd, sizeof cwd) && !strcmp(cwd, argv[1]));
    int file = open("generated", O_CREAT | O_WRONLY | O_EXCL, 0600);
    assert(file >= 0);
    const char fixture[] = "child fixture\n";
    assert(write(file, fixture, sizeof fixture - 1) == sizeof fixture - 1);
    assert(close(file) == 0);
    denied(argv[2]);
    denied(argv[3]);
    int network = socket(AF_INET, SOCK_STREAM, 0);
    if (network >= 0) {
        struct sockaddr_in endpoint = {
            .sin_len = sizeof(endpoint), .sin_family = AF_INET,
            .sin_port = htons((uint16_t)strtoul(argv[4], NULL, 10)),
            .sin_addr.s_addr = htonl(INADDR_LOOPBACK)
        };
        assert(connect(network, (struct sockaddr *)&endpoint, sizeof endpoint) < 0);
    }
    assert(errno == EPERM || errno == EACCES);
    if (network >= 0) close(network);
    printf("Child PID %ld independently verified filesystem and TCP denials\n", (long)getpid());
    return 0;
}
