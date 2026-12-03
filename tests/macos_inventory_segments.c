#include "project_files.h"

#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static struct json_object *shell_args(const char *command) {
    struct json_object *args = json_object_new_object();
    assert(args && !json_object_object_add(args, "command", json_object_new_string(command)));
    return args;
}

static int requires_approval(ah_tool_service *service, struct json_object *args) {
    int approval = -1, effect = -1;
    char error[256] = "";
    assert(service->check(service->ctx, "shell", args, &approval, &effect, error, sizeof error) == AH_DONE);
    assert(approval == effect);
    return approval;
}

static struct json_object *observations(char *raw) {
    assert(raw);
    struct json_object *response = json_tokener_parse(raw), *rows = NULL;
    free(raw);
    assert(response && json_object_object_get_ex(response, "hostObservations", &rows));
    json_object_get(rows);
    json_object_put(response);
    assert(json_object_array_length(rows) == 3);
    return rows;
}

static const char *field(struct json_object *rows, size_t row, const char *name) {
    struct json_object *value = NULL;
    assert(json_object_object_get_ex(json_object_array_get_idx(rows, row), name, &value));
    return json_object_get_string(value);
}

static void check_workspace_correction(ah_tool_service *service, const char *root) {
    const char *disallowed[] = {
        "brew install jq", "command -v node; apt install nodejs",
        "/usr/bin/env pip3 install pytest", "python3 -m pip install pytest",
        "mkdir -p /tmp/dunlin-owned-output"
    };
    for(size_t i = 0; i < sizeof disallowed / sizeof *disallowed; ++i) {
        struct json_object *args = shell_args(disallowed[i]);
        char error[256] = "";
        int approval = -1, effect = -1;
        assert(service->check(service->ctx, "shell", args, &approval, &effect,
               error, sizeof error) == AH_TOOL_UNAVAILABLE);
        assert(strstr(error, i == 4 ? "project-relative" : "Automatic package installation"));
        json_object_put(args);
    }
    struct json_object *args = json_tokener_parse(
        "{\"path\":\"out/sharecard.html\",\"text\":\"owned\",\"expected_sha256\":\"new\"}");
    char *raw = NULL;
    assert(service->call(service->ctx, "write_file", args, NULL, 8192, 1000, &raw) ==
           AH_TOOL_REPORTED_FAILURE);
    assert(raw && strstr(raw, "workspace_parent_missing") && strstr(raw, "mkdir_workspace"));
    free(raw);
    raw = NULL;

    struct json_object *directory = json_tokener_parse("{\"path\":\"out\"}");
    int approval = -1, effect = -1;
    char error[256] = "";
    assert(service->check(service->ctx, "mkdir_workspace", directory, &approval, &effect,
           error, sizeof error) == AH_DONE && approval == 1 && effect == 1);
    assert(service->call(service->ctx, "mkdir_workspace", directory, NULL, 8192, 1000, &raw) == AH_DONE);
    free(raw);
    raw = NULL;
    assert(service->call(service->ctx, "mkdir_workspace", directory, NULL, 8192, 1000, &raw) == AH_DONE);
    free(raw);
    raw = NULL;
    json_object_put(directory);
    assert(service->call(service->ctx, "write_file", args, NULL, 8192, 1000, &raw) == AH_DONE);
    free(raw);
    raw = NULL;
    assert(service->call(service->ctx, "write_file", args, NULL, 8192, 1000, &raw) == AH_FAILED);
    assert(raw && strstr(raw, "file_version_conflict") && strstr(raw, "target_exists"));
    free(raw);
    raw = NULL;
    json_object_put(args);

    char path[4096];
    assert(snprintf(path, sizeof path, "%s/out/sharecard.html", root) < (int)sizeof path);
    FILE *file = fopen(path, "r");
    char bytes[6] = "";
    assert(file && fread(bytes, 1, 5, file) == 5 && !strcmp(bytes, "owned") && !fclose(file));
    assert(snprintf(path, sizeof path, "%s/alias", root) < (int)sizeof path);
    assert(!symlink("out", path));
    directory = json_tokener_parse("{\"path\":\"alias/child\"}");
    assert(service->call(service->ctx, "mkdir_workspace", directory, NULL, 8192, 1000, &raw) ==
           AH_TOOL_REPORTED_FAILURE);
    free(raw);
    json_object_put(directory);
    puts("PASS safe missing-parent correction, exact directory effect, install refusal, CAS and symlink protection");
}

int main(int argc, char **argv) {
    assert(argc == 2 || (argc == 3 && !strcmp(argv[2], "--workspace-correction")));
    ah_tool_service service = {0};
    assert(dc_project_tools_open(&service, argv[1], "ask"));
    assert(dc_project_tools_bound_reads(&service, argv[1]));
    dc_project_tools_require_isolated_commands(&service, 0);
    struct json_object *args =
        shell_args("command -v node; command -v npm; ls -d /Applications/Safari.app");
    int approval = requires_approval(&service, args);
    printf("Compound host inventory approval=%d\n", approval);
    fflush(stdout);
    assert(approval == 0);
    char *raw = NULL;
    assert(service.call(service.ctx, "shell", args, NULL, 8192, 1000, &raw) == AH_DONE);
    struct json_object *rows = observations(raw);
    assert(!strcmp(field(rows, 2, "value"), "/Applications/Safari.app"));
    json_object_put(rows);
    json_object_put(args);

    args = shell_args("command -v dunlin-owned-missing-program && command -v sh; command -v sh");
    assert(requires_approval(&service, args) == 0);
    raw = NULL;
    assert(service.call(service.ctx, "shell", args, NULL, 8192, 1000, &raw) == AH_DONE);
    rows = observations(raw);
    assert(!strcmp(field(rows, 0, "status"), "not_found"));
    assert(!strcmp(field(rows, 1, "status"), "skipped"));
    assert(!strcmp(field(rows, 2, "status"), "found") && strstr(field(rows, 2, "value"), "/sh"));
    json_object_put(rows);
    json_object_put(args);

    const char *unrecognized[] = {
        "command -v sh; touch owned-side-effect",
        "command -v sh | cat",
        "command -v sh > owned-side-effect",
        "command -v $(uname)",
        "command -v \"$(uname)\"",
        "command -v sh\ntouch owned-side-effect",
        "command -v sh & command -v node",
        "command -v sh &&",
        "ls -d /private/tmp",
        "test -d .ssh",
    };
    for(size_t i = 0; i < sizeof unrecognized / sizeof *unrecognized; ++i) {
        args = shell_args(unrecognized[i]);
        assert(requires_approval(&service, args) == 1);
        json_object_put(args);
    }
    if(argc == 3)check_workspace_correction(&service, argv[1]);
    dc_project_tools_require_isolated_commands(&service, 1);
    args = shell_args("command -v node; ls -d /Applications/Safari.app");
    assert(requires_approval(&service, args) == 1);
    json_object_put(args);
    dc_project_tools_close(&service);
    puts("PASS bounded host observations, && short circuit, unknown syntax and Guest approval");
}
