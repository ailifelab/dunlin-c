#include "goal.h"
#include "internal.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct json_object Json;

// 直接使用桌面目标模块生成响应，避免把 Swift 期望的字段误写入只读快照。
static Json *request(dc_store *store, const char *op, Json *previous, int snapshot) {
    Json *query = json_object_new_object();
    json_object_object_add(query, "op", json_object_new_string(op));
    json_object_object_add(query, "chat", json_object_new_string("chat"));
    if (!strcmp(op, "goal.create")) {
        json_object_object_add(query, "objective", json_object_new_string("合成目标"));
        json_object_object_add(query, "maxGoalRounds", json_object_new_int(3));
    }
    if (previous) {
        Json *data = json_object_object_get(previous, "data");
        json_object_object_add(query, "id", json_object_get(json_object_object_get(data, "id")));
        json_object_object_add(query, "revision", json_object_get(json_object_object_get(data, "revision")));
    }
    Json *reply = dc_goal_request(store, query, snapshot);
    json_object_put(query);
    assert(reply && json_object_get_boolean(json_object_object_get(reply, "ok")));
    puts(json_object_to_json_string_ext(reply, JSON_C_TO_STRING_PLAIN));
    return reply;
}

int main(void) {
    dc_store store = {.lock = -1};
    assert(sqlite3_open(":memory:", &store.db) == SQLITE_OK);
    assert(sqlite3_exec(store.db,
        "CREATE TABLE chats(id TEXT PRIMARY KEY,state TEXT);"
        "CREATE TABLE chat_properties(chat TEXT PRIMARY KEY,archived INTEGER);"
        "INSERT INTO chats VALUES('chat','{\"messages\":[]}');"
        "INSERT INTO chat_properties VALUES('chat',0);", NULL, NULL, NULL) == SQLITE_OK);
    assert(dc_goal_schema(&store));
    json_object_put(request(&store, "goal.get", NULL, 0));
    Json *created = request(&store, "goal.create", NULL, 0);
    json_object_put(request(&store, "goal.get", NULL, 1));
    json_object_put(request(&store, "goal.get", NULL, 0));
    Json *paused = request(&store, "goal.pause", created, 0);
    json_object_put(request(&store, "goal.get", NULL, 1));
    Json *resumed = request(&store, "goal.resume", paused, 0);
    json_object_put(request(&store, "goal.complete", resumed, 0));
    json_object_put(request(&store, "goal.get", NULL, 1));
    json_object_put(resumed);
    json_object_put(paused);
    json_object_put(created);
    assert(sqlite3_close(store.db) == SQLITE_OK);
    return 0;
}
