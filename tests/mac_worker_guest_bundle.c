#include "worker_guest_bundle.h"
#include "worker_guest_helper.h"
#include "worker_guest_package.h"
#include "dunlin/compact/json.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void require_reply(char *reply, const char *expected)
{
    if (!reply || !strstr(reply, expected)) fprintf(stderr, "Worker reply: %s\n", reply ? reply : "(null)");
    assert(reply && strstr(reply, "\"ok\":true") && strstr(reply, expected));
    free(reply);
}

int main(int argc, char **argv)
{
    assert(argc == 3 || argc == 5);
    int required = atoi(argv[2]);
    int task = open(argv[1], O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    assert(task >= 0);
    dunlin_worker_guest_files files;
    memset(&files, 0xff, sizeof files);
    int result = dunlin_worker_guest_stage_from_self(task, &files);
    int observed = result ? errno : 0;
    if (observed != required) fprintf(stderr, "Staging result %d, expected %d\n", observed, required);
    assert(observed == required);
    if (result) {
        assert(!files.helper[0] && !files.kernel[0] && !files.ramdisk[0]);
        close(task);
        return 0;
    }
    close(task);
    if (argc == 3) return 0;

    FILE *manifest = fopen(argv[4], "rb");
    assert(manifest);
    char bytes[8192];
    size_t length = fread(bytes, 1, sizeof bytes, manifest);
    assert(!ferror(manifest) && feof(manifest) && !fclose(manifest));
    struct json_object *expected = dunlin_json_parse(bytes, length);
    assert(expected);
    int image = open(files.ramdisk, O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    assert(image >= 0 && dc_worker_guest_append_package(image, argv[3], expected, NULL));
    assert(!close(image));
    json_object_put(expected);

    char *error = NULL;
    dc_worker *worker = dunlin_guest_worker_open_helper(files.helper, files.kernel, files.ramdisk,
        8000, 20000, NULL, &error);
    if (!worker) fprintf(stderr, "Worker startup: %s\n", error ? error : "(no error)");
    assert(worker && !error && dc_worker_alive(worker));
    require_reply(dc_worker_call(worker,"system.info","{}",NULL),"\"permissionModel\":\"sandboxed\"");
    require_reply(dc_worker_call(worker,"plugins.activate",
        "{\"id\":\"fixture\",\"root\":\"/opt/dunlin/package\",\"entry\":\"probe.py\"}",NULL),
        "\"state\":\"active\"");
    dc_worker_resource_input input = {"approved resource", 17, 2000};
    require_reply(dc_worker_call_with_resources(worker,"plugins.command",
        "{\"plugin\":\"fixture\",\"command\":\"fixture:probe\"}",NULL,NULL,NULL,
        "fixture", &input, 1), "\"resource\":\"approved resource\"");
    dc_worker_close(worker);
    puts("PASS signed app stages authenticated helper and boots actual approved Python package");
    return 0;
}
