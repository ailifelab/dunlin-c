/* 查询被中断只能暂停凭据读取。正常完成且没有匹配项才代表当前身份无权使用。 */
#define _POSIX_C_SOURCE 200809L
#include "../desktop/internal.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../desktop/identity_access.inc"

static int interrupt_step(void *context) {
    sqlite3_stmt *q = sqlite3_next_stmt(context, NULL);
    return q && sqlite3_stmt_busy(q);
}

static int check(dc_store *store, const char *reference, const char *expected) {
    struct json_object *input = json_object_new_object();
    json_object_object_add(input, "reference", json_object_new_string(reference));
    struct json_object *reply = identity_credential_check(store, input);
    assert(reply);
    struct json_object *ok = NULL, *error = NULL;
    assert(json_object_object_get_ex(reply, "ok", &ok));
    json_object_object_get_ex(reply, "error", &error);
    int accepted = json_object_get_boolean(ok);
    const char *reason = error ? json_object_get_string(error) : NULL;
    int pass = expected ? !accepted && reason && !strcmp(expected, reason) : accepted && !reason;
    printf("%s expected=%s observed=%s\n", pass ? "PASS" : "FAIL", expected ? expected : "accepted",
           reason ? reason : (accepted ? "accepted" : "unknown"));
    json_object_put(reply);
    json_object_put(input);
    return pass;
}

int main(void) {
    dc_store store = {0};
    assert(sqlite3_open(":memory:", &store.db) == SQLITE_OK);
    assert(sqlite3_exec(store.db, "CREATE TABLE knowledge_meta(key,value);"
        "INSERT INTO knowledge_meta VALUES('owner','fixture');"
        "CREATE TABLE configuration_registry(providers,models);"
        "INSERT INTO configuration_registry VALUES('[{\"credentialID\":\"owned\"}]','[]');",
        NULL, NULL, NULL) == SQLITE_OK);
    assert(!dc_identity_access_error(&store, "fixture"));
    free(identity_error_reply("fixture"));
    int ok = check(&store, "owned", NULL);
    ok &= check(&store, "foreign", "identity_credential_denied");
    ok &= check(&store, "", "identity_credential_denied");
    sqlite3_progress_handler(store.db, 1, interrupt_step, store.db);
    ok &= check(&store, "owned", "identity_storage_error");
    sqlite3_progress_handler(store.db, 0, NULL, NULL);
    ok &= check(&store, "owned", NULL);
    ok &= check(&store, "foreign", "identity_credential_denied");
    assert(sqlite3_close(store.db) == SQLITE_OK);
    return !ok;
}
