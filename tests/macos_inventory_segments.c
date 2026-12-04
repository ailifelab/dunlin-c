#define _XOPEN_SOURCE 700
#include "project_files.h"

#include <assert.h>
#include <errno.h>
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

static struct json_object *observations(char *raw, size_t count) {
    assert(raw);
    struct json_object *response = json_tokener_parse(raw), *rows = NULL;
    free(raw);
    assert(response && json_object_object_get_ex(response, "hostObservations", &rows));
    json_object_get(rows);
    json_object_put(response);
    assert(json_object_array_length(rows) == count);
    return rows;
}

static const char *field(struct json_object *rows, size_t row, const char *name) {
    struct json_object *value = NULL;
    assert(json_object_object_get_ex(json_object_array_get_idx(rows, row), name, &value));
    return json_object_get_string(value);
}

static const char *receipt_string(struct json_object *receipt, const char *name) {
    struct json_object *value = NULL;
    assert(json_object_object_get_ex(receipt, name, &value));
    assert(json_object_is_type(value, json_type_string));
    const char *text = json_object_get_string(value);
    assert(text && *text && strlen(text) == (size_t)json_object_get_string_len(value));
    return text;
}

static struct json_object *no_effect_receipt(const char *raw, const char *error) {
    assert(raw);
    struct json_object *receipt = json_tokener_parse(raw), *applied = NULL;
    assert(receipt && json_object_is_type(receipt, json_type_object));
    assert(!strcmp(receipt_string(receipt, "error"), error));
    assert(!strcmp(receipt_string(receipt, "path"), "out/sharecard.html"));
    assert(json_object_object_get_ex(receipt, "effectApplied", &applied));
    assert(json_object_is_type(applied, json_type_boolean) && !json_object_get_boolean(applied));
    assert(*receipt_string(receipt, "message"));
    return receipt;
}

static void absent(const char *root, const char *relative) {
    char path[4096];
    assert(snprintf(path, sizeof path, "%s/%s", root, relative) < (int)sizeof path);
    struct stat state;
    assert(lstat(path, &state) == -1 && errno == ENOENT);
}

static void unchanged_owned_file(const char *root) {
    char path[4096], bytes[5];
    assert(snprintf(path, sizeof path, "%s/out/sharecard.html", root) < (int)sizeof path);
    FILE *file = fopen(path, "rb");
    assert(file && fread(bytes, 1, sizeof bytes, file) == sizeof bytes);
    assert(!memcmp(bytes, "owned", sizeof bytes) && fgetc(file) == EOF && !ferror(file));
    assert(!fclose(file));
}

static void check_inventory_variants(ah_tool_service *service, const char *root) {
    char directory[4096], visible[4096], credential[4096], alias[4096], command[4096];
    assert(snprintf(directory, sizeof directory, "%s/inventory-XXXXXX", root) < (int)sizeof directory);
    assert(mkdtemp(directory));
    const char *relative = strrchr(directory, '/') + 1;
    assert(snprintf(visible, sizeof visible, "%s/visible", directory) < (int)sizeof visible);
    assert(snprintf(credential, sizeof credential, "%s/.ssh", directory) < (int)sizeof credential);
    assert(snprintf(alias, sizeof alias, "%s/alias", directory) < (int)sizeof alias);
    assert(!mkdir(visible, 0700) && !mkdir(credential, 0700) && !symlink("visible", alias));

    assert(snprintf(command, sizeof command, "ls; ls -l %s && pwd -L; pwd -P; sw_vers; test -d %s",
                    relative, relative) < (int)sizeof command);
    struct json_object *args = shell_args(command);
    assert(requires_approval(service, args) == 0);
    char *raw = NULL;
    assert(service->call(service->ctx, "shell", args, NULL, 32768, 1000, &raw) == AH_DONE);
    struct json_object *rows = observations(raw, 6), *listing = NULL, *name = NULL;
    assert(!strcmp(field(rows, 0, "status"), "found"));
    assert(json_object_object_get_ex(json_object_array_get_idx(rows, 1), "listing", &listing));
    assert(json_object_is_type(listing, json_type_array) && json_object_array_length(listing) == 1);
    assert(json_object_object_get_ex(json_object_array_get_idx(listing, 0), "name", &name));
    assert(!strcmp(json_object_get_string(name), "visible"));
    assert(!strcmp(field(rows, 2, "value"), root) && !strcmp(field(rows, 3, "value"), root));
    assert(!strcmp(field(rows, 4, "status"), "found") && strstr(field(rows, 4, "value"), "BuildVersion:"));
    assert(!strcmp(field(rows, 5, "status"), "found"));
    json_object_put(rows);
    json_object_put(args);

    args = shell_args("python99.999 --version && pwd; /usr/bin/env python3 -V; pwd");
    assert(requires_approval(service, args) == 0);
    raw = NULL;
    assert(service->call(service->ctx, "shell", args, NULL, 8192, 1000, &raw) == AH_DONE);
    rows = observations(raw, 4);
    assert(!strcmp(field(rows, 0, "status"), "unavailable"));
    assert(!strcmp(field(rows, 1, "status"), "skipped"));
    assert(!strcmp(field(rows, 2, "status"), "unavailable"));
    assert(!strcmp(field(rows, 3, "value"), root));
    json_object_put(rows);
    json_object_put(args);

    assert(!unlink(alias) && !rmdir(credential) && !rmdir(visible) && !rmdir(directory));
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
               error, sizeof error) == (i == 4 ? AH_TOOL_UNAVAILABLE : AH_DENIED));
        assert(strstr(error, i == 4 ? "project-relative" : "Automatic package installation"));
        if(i < 4)assert(strstr(error, "ask the user before arranging installation"));
        json_object_put(args);
    }
    struct json_object *args = json_tokener_parse(
        "{\"path\":\"out/sharecard.html\",\"text\":\"owned\",\"expected_sha256\":\"new\"}");
    absent(root, "out");
    absent(root, "out/sharecard.html");
    char *raw = NULL;
    ah_status status = service->call(service->ctx, "write_file", args, NULL, 8192, 1000, &raw);
    fprintf(stderr, "missing-parent status=%d receipt=%s\n", status, raw ? raw : "(null)");
    assert(status == AH_TOOL_REPORTED_FAILURE);
    struct json_object *receipt = no_effect_receipt(raw, "parent_missing");
    assert(!strcmp(receipt_string(receipt, "fix"), "先用 mkdir_workspace 创建 out，再只重试这次写入"));
    json_object_put(receipt);
    absent(root, "out");
    absent(root, "out/sharecard.html");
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
    unchanged_owned_file(root);
    status = service->call(service->ctx, "write_file", args, NULL, 8192, 1000, &raw);
    fprintf(stderr, "version-conflict status=%d receipt=%s\n", status, raw ? raw : "(null)");
    assert(status == AH_TOOL_REPORTED_FAILURE);
    receipt = no_effect_receipt(raw, "file_version_conflict");
    assert(!strcmp(receipt_string(receipt, "reason"), "target_exists"));
    assert(strstr(receipt_string(receipt, "message"), "expected_sha256"));
    json_object_put(receipt);
    unchanged_owned_file(root);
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
    assert(!unlink(path));
    assert(snprintf(path, sizeof path, "%s/out/sharecard.html", root) < (int)sizeof path);
    assert(!unlink(path));
    assert(snprintf(path, sizeof path, "%s/out", root) < (int)sizeof path);
    assert(!rmdir(path));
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
    struct json_object *rows = observations(raw, 3);
    assert(!strcmp(field(rows, 2, "value"), "/Applications/Safari.app"));
    json_object_put(rows);
    json_object_put(args);

    args = shell_args("command -v node; command -v npm; ls -d /Applications/Google\\ Chrome.app");
    assert(requires_approval(&service, args) == 0);
    raw = NULL;
    assert(service.call(service.ctx, "shell", args, NULL, 8192, 1000, &raw) == AH_DONE);
    rows = observations(raw, 3);
    const char *expected[] = {"node", "npm", "/Applications/Google Chrome.app"};
    for(size_t i = 0; i < 3; i++) {
        struct json_object *words = NULL;
        assert(json_object_object_get_ex(json_object_array_get_idx(rows, i), "argv", &words));
        assert(json_object_array_length(words) == 3);
        assert(!strcmp(json_object_get_string(json_object_array_get_idx(words, 2)), expected[i]));
        const char *status = field(rows, i, "status");
        assert(!strcmp(status, "found") || !strcmp(status, "not_found"));
    }
    json_object_put(rows);
    json_object_put(args);

    args = shell_args("command -v dunlin-owned-missing-program && command -v sh; command -v sh");
    assert(requires_approval(&service, args) == 0);
    raw = NULL;
    assert(service.call(service.ctx, "shell", args, NULL, 8192, 1000, &raw) == AH_DONE);
    rows = observations(raw, 3);
    assert(!strcmp(field(rows, 0, "status"), "not_found"));
    assert(!strcmp(field(rows, 1, "status"), "skipped"));
    assert(!strcmp(field(rows, 2, "status"), "found") && strstr(field(rows, 2, "value"), "/sh"));
    json_object_put(rows);
    json_object_put(args);

    /* Deliberate user contract extension: literal echo and absolute -d
     * metadata probes do not launch a command or enumerate directory contents. */
    const char *extended[] = {"pwd; echo python3 --version", "ls -d /private/tmp",
        "ls -d /opt/homebrew/bin/node /usr/local/bin/node 2>/dev/null; echo probe-done"};
    for(size_t i=0;i<sizeof extended/sizeof *extended;i++){
        args=shell_args(extended[i]);assert(requires_approval(&service,args)==0);
        assert(service.call(service.ctx,"shell",args,NULL,8192,1000,&raw)==AH_DONE);
        struct json_object *receipt=json_tokener_parse(raw),*cwd=NULL;
        assert(receipt&&json_object_object_get_ex(receipt,"cwd",&cwd)&&json_object_get_string(cwd)[0]=='/');
        json_object_put(receipt);free(raw);json_object_put(args);
    }

    const char *unrecognized[] = {
        "ls;rm -rf x",
        "command -v dunlin-owned-missing-program && node --version",
        "command -v sh; touch owned-side-effect",
        "command -v sh | cat",
        "command -v sh > owned-side-effect",
        "command -v $(uname)",
        "command -v \"$(uname)\"",
        "command -v sh\ntouch owned-side-effect",
        "command -v sh & command -v node",
        "command -v sh &&",
        "ls -R; pwd",
        "ls -l /; pwd",
        "ls -l .ssh; pwd",
        "pwd; node --version",
        "pwd; python3 --version extra",
        "pwd; ./python3 --version",
        "test -d .ssh",
    };
    for(size_t i = 0; i < sizeof unrecognized / sizeof *unrecognized; ++i) {
        args = shell_args(unrecognized[i]);
        assert(requires_approval(&service, args) == 1);
        json_object_put(args);
    }
    check_inventory_variants(&service, argv[1]);
    if(argc == 3)check_workspace_correction(&service, argv[1]);
    dc_project_tools_require_isolated_commands(&service, 1);
    args = shell_args("command -v node; ls -d /Applications/Safari.app");
    /* G2: the selected executor does not turn a bounded host observation
     * into an effect. Unrecognized commands below still need approval. */
    assert(requires_approval(&service, args) == 0);
    char *guest_raw = NULL;
    assert(service.call(service.ctx, "shell", args, NULL, 32768, 1000, &guest_raw) == AH_DONE);
    struct json_object *guest_rows = observations(guest_raw, 2);
    json_object_put(guest_rows);
    json_object_put(args);
    args = shell_args("command -v node; touch owned-side-effect");
    assert(requires_approval(&service, args) == 1);
    json_object_put(args);
    dc_project_tools_close(&service);
    puts("PASS bounded host observations, && short circuit, unknown syntax and Guest observation/effect separation");
}
