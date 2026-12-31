#include "../dunlin-compact/platform/workspace_snapshot.h"
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int cancel(void *p) { return ++*(int *)p == 3; }

static void empty(int fd) {
    DIR *d = fdopendir(openat(fd, ".", O_RDONLY | O_DIRECTORY));
    assert(d);
    struct dirent *e;
    while ((e = readdir(d))) assert(!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."));
    assert(!closedir(d));
}

int main(void) {
    assert(!mkdir("src", 0700) && !mkdir("dst", 0700));
    int src = open("src", O_RDONLY | O_DIRECTORY), dst = open("dst", O_RDONLY | O_DIRECTORY);
    assert(src >= 0 && dst >= 0 && !mkdirat(src, "nested", 0700));
    for (int i = 0; i < 3; ++i) {
        const char *name = i == 0 ? "first" : i == 1 ? "nested/next" : "nested/last";
        int f = openat(src, name, O_CREAT | O_EXCL | O_WRONLY, 0600);
        assert(f >= 0 && write(f, "abcd", 4) == 4 && !close(f));
    }
    assert(!symlinkat("first", src, "link"));
    int count = 0;
    workspace_snapshot_limits cases[] = {{16,5,1,0,0},{17,4,1,0,0},{17,5,0,0,0},{17,5,1,cancel,&count}};
    for (int i = 0; i < 4; ++i) {
        assert(workspace_snapshot_copy_checked(src, dst, NULL, 0, &cases[i]) == -1);
        assert(errno == (i == 3 ? ECANCELED : EFBIG));
        empty(dst);
    }
    workspace_snapshot_limits exact = {17,5,1,0,0};
    assert(!workspace_snapshot_copy_checked(src, dst, NULL, 0, &exact));
    struct stat s;
    assert(!fstatat(dst, "link", &s, AT_SYMLINK_NOFOLLOW) && S_ISLNK(s.st_mode));
    assert(!fstatat(dst, "nested/next", &s, 0) && s.st_size == 4);
    close(src);
    close(dst);
    puts("PASS cumulative bytes, entries, depth, cancellation leave destination empty; exact limit copies nested files and symlink");
}
