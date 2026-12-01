#include <limits.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    (void)argc;
    static const char entry[] = "/Contents/MacOS/dunlin";
    static const char target[] = "/Contents/Helpers/Dunlin Command.app/Contents/MacOS/dunlin";
    char executable[PATH_MAX], path[PATH_MAX];
    uint32_t capacity = sizeof executable;
    if (_NSGetExecutablePath(executable, &capacity) != 0 ||
        !realpath(executable, path)) {
        fputs("dunlin: cannot locate the Copilot command entry\n", stderr);
        return 126;
    }
    size_t length = strlen(path);
    size_t entry_length = sizeof entry - 1;
    if (length <= entry_length || strcmp(path + length - entry_length, entry) ||
        length - entry_length + sizeof target > sizeof path) {
        fputs("dunlin: invalid Copilot command entry path\n", stderr);
        return 126;
    }
    memcpy(path + length - entry_length, target, sizeof target);
    execv(path, argv);
    perror("dunlin: cannot launch embedded Command");
    return 126;
}
