#include "worker_guest_package.h"
#include "dunlin/compact/json.h"

#include <assert.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int is_cancelled(void *context)
{
    unsigned *calls = context;
    return ++*calls >= 8;
}

int main(int argc, char **argv)
{
    assert(argc == 5);
    FILE *manifest = fopen(argv[3], "rb");
    assert(manifest);
    char bytes[8192];
    size_t length = fread(bytes, 1, sizeof bytes, manifest);
    assert(!ferror(manifest) && feof(manifest) && !fclose(manifest));
    struct json_object *files = dunlin_json_parse(bytes, length);
    if (!files && !strcmp(argv[4], "reject")) {
        /* Exercise the verified package API against a malformed in-memory
         * value even when the normal, stricter manifest parser rejects it. */
        struct json_tokener *parser = json_tokener_new();
        assert(parser);
        files = json_tokener_parse_ex(parser, bytes, (int)length);
        json_tokener_free(parser);
    }
    assert(files);
    int image = open(argv[1], O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    assert(image >= 0);
    unsigned calls = 0;
    dc_hooks hooks = {.user = &calls, .cancelled = is_cancelled};
    int cancel = !strcmp(argv[4], "cancel");
    int ok = dc_worker_guest_append_package(image, argv[2], files, cancel ? &hooks : NULL);
    assert(ok == !strcmp(argv[4], "success"));
    if (cancel) assert(calls >= 8);
    assert(!close(image));
    json_object_put(files);
    return 0;
}
