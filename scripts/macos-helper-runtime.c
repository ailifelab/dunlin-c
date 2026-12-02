#include <limits.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int has_runtime(const char *output, size_t length) {
    if (length == 0) return 0;
    if (length > INT_MAX) return -1;

    /* Match the first flags field from codesign --verbose=2. */
    regex_t pattern;
    if (regcomp(&pattern, " flags=0x[0-9a-f]+\\(([^)]*)\\)", REG_EXTENDED))
        return -1;

    regmatch_t matches[2] = {{.rm_so = 0, .rm_eo = (regoff_t)length}};
    int result = regexec(&pattern, output, 2, matches, REG_STARTEND);
    regfree(&pattern);
    if (result) return result == REG_NOMATCH ? 0 : -1;

    const char *token = output + matches[1].rm_so;
    const char *end = output + matches[1].rm_eo;
    while (token < end) {
        const char *comma = memchr(token, ',', (size_t)(end - token));
        const char *token_end = comma ? comma : end;
        if (token_end - token == 7 && !memcmp(token, "runtime", 7)) return 1;
        token = comma ? comma + 1 : end;
    }
    return 0;
}

int main(void) {
    char *output = NULL;
    size_t length = 0;
    FILE *capture = open_memstream(&output, &length);
    if (!capture) return 2;

    char buffer[4096];
    size_t count;
    int complete = 1;
    while ((count = fread(buffer, 1, sizeof buffer, stdin)) != 0) {
        if (fwrite(buffer, 1, count, capture) != count) {
            complete = 0;
            break;
        }
    }
    if (ferror(stdin)) complete = 0;
    if (fclose(capture)) complete = 0;

    int result = complete ? has_runtime(output, length) : -1;
    free(output);
    if (result < 0) {
        fputs("cannot inspect codesign runtime flags\n", stderr);
        return 2;
    }
    return result ? 0 : 1;
}
