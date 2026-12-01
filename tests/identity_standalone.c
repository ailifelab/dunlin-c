#define _POSIX_C_SOURCE 200809L
#include <dunlin/identity.h>
#include <json-c/json.h>
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static struct json_object *decode(char *wire)
{
    assert(wire);
    struct json_object *reply = json_tokener_parse(wire);
    free(wire);
    assert(reply);
    return reply;
}

static struct json_object *field(struct json_object *row, const char *key)
{
    struct json_object *value = NULL;
    assert(json_object_object_get_ex(row, key, &value));
    return value;
}

static struct json_object *row_for(struct json_object *reply, const char *id)
{
    assert(json_object_get_boolean(field(reply, "ok")));
    struct json_object *rows = field(reply, "data");
    for (size_t i = 0; i < (size_t)json_object_array_length(rows); ++i) {
        struct json_object *row = json_object_array_get_idx(rows, i);
        if (strcmp(json_object_get_string(field(row, "id")), id) == 0)
            return row;
    }
    return NULL;
}

static int64_t selected(struct json_object *reply, const char *id)
{
    struct json_object *row = row_for(reply, id);
    assert(row && json_object_get_boolean(field(row, "selected")));
    return json_object_get_int64(field(row, "epoch"));
}

static void rejected(dc_identity_catalog *catalog, const char *request, const char *code)
{
    struct json_object *reply = decode(dc_identity_request(catalog, request));
    assert(!json_object_get_boolean(field(reply, "ok")));
    assert(strcmp(json_object_get_string(field(reply, "error")), code) == 0);
    json_object_put(reply);
}

int main(int argc, char **argv)
{
    assert(argc == 2 || (argc == 3 && strcmp(argv[2], "reader") == 0));
    const char *root = argv[1];

    if (argc == 3) {
        assert(!dc_identity_open(root));
        struct json_object *snapshot = decode(dc_identity_snapshot(root));
        assert(selected(snapshot, "local") == 1 && row_for(snapshot, "second"));
        json_object_put(snapshot);
        puts("Independent process read the committed snapshot but could not acquire the writer lease.");
        return 0;
    }

    assert(!dc_identity_snapshot(root));
    DIR *directory = opendir(root);
    assert(directory);
    struct dirent *entry;
    while ((entry = readdir(directory)))
        assert(!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."));
    closedir(directory);

    dc_identity_catalog *catalog = dc_identity_open(root);
    assert(catalog);
    rejected(catalog, "{\"op\":\"list\",\"op\":\"list\"}", "invalid_json");
    rejected(catalog, "{\"op\":\"list\",\"nested\":[{\"k\":1,\"k\":2}]}", "invalid_json");
    rejected(catalog, "{\"op\":\"list\",\"unused\":1e400}", "invalid_json");
    struct json_object *state = decode(dc_identity_request(catalog,
        "{\"op\":\"create\",\"id\":\"second\",\"name\":\"测试身份\",\"kind\":\"person\",\"members\":[]}"));
    struct json_object *person = row_for(state, "second");
    assert(person && !strcmp(json_object_get_string(field(person, "name")), "测试身份"));
    const char *path = json_object_get_string(field(person, "directory"));
    char expected[4096];
    assert(snprintf(expected, sizeof expected, "%s/Identities/second", root) < (int)sizeof expected);
    struct stat storage;
    assert(!strcmp(path, expected) && !stat(path, &storage) && S_ISDIR(storage.st_mode));
    assert(storage.st_uid == geteuid() && (storage.st_mode & 077) == 0);
    int64_t old_epoch = selected(state, "local");
    assert(old_epoch == 1);
    json_object_put(state);

    state = decode(dc_identity_request(catalog,
        "{\"op\":\"create\",\"id\":\"family\",\"name\":\"测试组\",\"kind\":\"shared\",\"members\":[\"second\"]}"));
    assert(row_for(state, "family"));
    json_object_put(state);
    rejected(catalog, "{\"op\":\"remove\",\"id\":\"second\"}", "identity_selected_or_shared_member");

    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        execl(argv[0], argv[0], root, "reader", (char *)NULL);
        _exit(127);
    }
    int status;
    pid_t result;
    do {
        result = waitpid(child, &status, 0);
    } while (result < 0 && errno == EINTR);
    assert(result == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);

    state = decode(dc_identity_request(catalog, "{\"op\":\"select\",\"id\":\"second\",\"epoch\":1}"));
    assert(selected(state, "second") == old_epoch + 1);
    json_object_put(state);
    rejected(catalog, "{\"op\":\"select\",\"id\":\"local\",\"epoch\":1}", "identity_missing_or_stale_epoch");
    state = decode(dc_identity_snapshot(root));
    assert(selected(state, "second") == old_epoch + 1);
    json_object_put(state);
    dc_identity_close(catalog);

    catalog = dc_identity_open(root);
    assert(catalog);
    state = decode(dc_identity_request(catalog, "{\"op\":\"list\"}"));
    assert(selected(state, "second") == old_epoch + 1);
    json_object_put(state);
    dc_identity_close(catalog);
    puts("Fresh snapshot wrote nothing, private identity creation and group admission passed, stale epoch was refused and selection survived reopen.");
    return 0;
}
