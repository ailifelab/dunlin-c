#define _POSIX_C_SOURCE 200809L
#include <dunlin/compact/session.h>
#include <dunlin/compact/tools.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* 在隔离工作目录中运行。仅 --legacy 核对 162 已知的两项跳过，不计为逐项通过。 */
typedef struct json_object J;
static int requests, approvals, dispatched, rejected, legacy;
static ah_tool_service native;
static const char prompt[] = "Update the fixture, inspect the files and then validate the JavaScript.";
static const char write_args[] = "{\"path\":\"summary.txt\",\"text\":\"owned write once\\n\"}";
static const char answer[] = "Files checked. JavaScript validation did not run.";
static const int ends[] = {0, 1, 13, 25, 28, 29};
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "FAIL line=%d requests=%d calls=%d %s\n", \
    __LINE__, requests, dispatched, #x); exit(1); } } while (0)

static J *field(J *obj, const char *key) {
    J *value = NULL;
    REQUIRE(obj && json_object_object_get_ex(obj, key, &value) && value);
    return value;
}
static const char *str(J *obj, const char *key) {
    J *v = field(obj, key);
    REQUIRE(json_object_is_type(v, json_type_string));
    return json_object_get_string(v);
}
static void put(J *obj, const char *key, const char *value) {
    json_object_object_add(obj, key, json_object_new_string(value));
}
static const char *tool(int i) {
    return i == 0 ? "write_file" : i >= 25 && i < 28 ? "exec" : "read_file";
}
static void proposal(int i, char id[32], char args[128]) {
    if (!i) {
        strcpy(id, "first-write");
        strcpy(args, write_args);
    } else if (i < 25 || i == 28) {
        if (i == 28) strcpy(id, "validation-read");
        else snprintf(id, 32, "read-%d", i-1);
        snprintf(args, 128, "{\"path\":\"file%d.js\"}", i == 28 ? 2 : i-1);
    } else {
        snprintf(id, 32, "invalid-%d", i-25);
        snprintf(args, 128, "{\"executable\":\"node\",\"argv\":[\"--check\",\"file%d.js\"]}", i-25);
    }
}

/* 固定离线输入，只允许新建的私有目录中这一笔精确写入。没有外部模型或命令执行通道。 */
static int approve(void *ctx, const char *name, const char *args) {
    (void)ctx;
    REQUIRE(requests == 1 && !approvals && !dispatched);
    REQUIRE(!strcmp(name, "write_file") && !strcmp(args, write_args));
    return ++approvals;
}
static ah_status check(void *ctx, const char *name, J *args, int *approval, int *effect,
                       char *error, size_t size) {
    ah_status rc = native.check(ctx, name, args, approval, effect, error, size);
    if (!strcmp(name, "exec")) {
        char id[32], expected[128];
        REQUIRE(requests == 4 && dispatched == 25 && rejected < 3);
        proposal(25 + rejected, id, expected);
        REQUIRE(!strcmp(json_object_to_json_string_ext(args, JSON_C_TO_STRING_PLAIN), expected));
        REQUIRE(rc == AH_INVALID_ARGUMENTS);
        ++rejected;
    }
    return rc;
}
static ah_status dispatch(void *ctx, const char *name, J *args, const ah_hooks *hooks,
                          size_t limit, unsigned timeout, char **out) {
    int i = dispatched == 25 ? 28 : dispatched;
    char id[32], expected[128];
    REQUIRE(dispatched < 26 && approvals == 1 && strcmp(name, "exec"));
    proposal(i, id, expected);
    REQUIRE(!strcmp(name, tool(i)));
    REQUIRE(!strcmp(json_object_to_json_string_ext(args, JSON_C_TO_STRING_PLAIN), expected));
    ++dispatched;
    return native.call(ctx, name, args, hooks, limit, timeout, out);
}

/* 同时核对持久快照和模型实际收到的每一组提案、回执及顺序。 */
static void history(J *rows, int rounds, int final) {
    const char invalid[] = "Invalid arguments. exec.executable must be an absolute path.";
    size_t pos = 0;
    REQUIRE(json_object_array_length(rows) == (size_t)(1 + rounds + ends[rounds] + final));
    J *user = json_object_array_get_idx(rows, pos++);
    REQUIRE(!strcmp(str(user, "role"), "user") && !strcmp(str(user, "content"), prompt));
    for (int r = 0; r < rounds; ++r) {
        J *a = json_object_array_get_idx(rows, pos++);
        REQUIRE(!strcmp(str(a, "role"), "assistant"));
        J *batch = field(a, "tool_calls");
        REQUIRE(json_object_array_length(batch) == (size_t)(ends[r+1]-ends[r]));
        for (int i = ends[r]; i < ends[r+1]; ++i) {
            char id[32], args[128], body[64];
            proposal(i, id, args);
            J *call = json_object_array_get_idx(batch, i-ends[r]);
            J *fn = field(call, "function");
            REQUIRE(!strcmp(str(call, "id"), id) && !strcmp(str(fn, "name"), tool(i)));
            REQUIRE(!strcmp(str(fn, "arguments"), args));
            J *row = json_object_array_get_idx(rows, pos++);
            REQUIRE(!strcmp(str(row, "role"), "tool") && !strcmp(str(row, "tool_call_id"), id));
            const char *text = str(row, "content");
            if (!i) REQUIRE(!strcmp(text, "written"));
            else if (i < 25 || i == 28) {
                snprintf(body, sizeof body, "const value = %d;\n", i == 28 ? 2 : i-1);
                REQUIRE(!strcmp(text, body));
            } else if (legacy && i > 25) {
                REQUIRE(!strcmp(text, "not executed: preceding command failed; awaiting correction"));
            } else REQUIRE(!strncmp(text, invalid, sizeof invalid-1));
        }
    }
    if (final) {
        J *last = json_object_array_get_idx(rows, pos);
        REQUIRE(!strcmp(str(last, "role"), "assistant") && !strcmp(str(last, "content"), answer));
    }
}

static dunlin_model_status model(const dunlin_model_config *cfg, J *rows, J *tools,
        const dunlin_model_events *events, J **out, char *error, size_t size) {
    (void)cfg; (void)events; (void)error; (void)size;
    REQUIRE(requests < 6 && json_object_array_length(tools));
    int r = requests++;
    history(rows, r, 0);
    *out = json_object_new_object();
    put(*out, "role", "assistant");
    if (r == 5) put(*out, "content", answer);
    else {
        J *batch = json_object_new_array();
        json_object_object_add(*out, "tool_calls", batch);
        for (int i = ends[r]; i < ends[r+1]; ++i) {
            char id[32], args[128];
            proposal(i, id, args);
            J *call = json_object_new_object(), *fn = json_object_new_object();
            put(call, "id", id);
            put(call, "type", "function");
            put(fn, "name", tool(i));
            put(fn, "arguments", args);
            json_object_object_add(call, "function", fn);
            json_object_array_add(batch, call);
        }
    }
    return DUNLIN_MODEL_OK;
}

/* 只改独立读出的快照，错误路径不允许保存，也不污染真实续跑。 */
static ah_status bad_open(void *ctx, const char *id, void **lease, J **state) {
    *lease = ctx;
    REQUIRE(ah_session_read_snapshot(ctx, id, state) == AH_DONE && *state);
    J *rows = field(*state, "messages");
    history(rows, 4, 0);
    put(json_object_array_get_idx(rows, json_object_array_length(rows)-1), "tool_call_id", "stale");
    return AH_DONE;
}
static int bad_save(void *lease, J *state) {
    (void)lease; (void)state;
    REQUIRE(0);
    return -1;
}
static void bad_close(void *lease) { (void)lease; }

static void run(ah_agent_v2 *a, const char *input, ah_status expected, const char *detail) {
    ah_result result = ah_agent_run_round_slice(a, "r03", input);
    printf("status=%d requests=%d calls=%d approvals=%d rejected=%d detail=%s\n",
           (int)result.status, requests, dispatched, approvals, rejected, result.text ? result.text : "");
    REQUIRE(result.status == expected);
    if (detail) REQUIRE(result.text && !strcmp(result.text, detail));
    free(result.text);
}
int main(int argc, char **argv) {
    legacy = argc == 2 && !strcmp(argv[1], "--legacy");
    REQUIRE(argc == 1 || legacy);
    char root[] = "r03-XXXXXX";
    REQUIRE(mkdtemp(root) && !chdir(root) && !mkdir("work", 0700));
    printf("root=%s\n", root);
    for (int i = 0; i < 24; ++i) {
        char path[64];
        snprintf(path, sizeof path, "work/file%d.js", i);
        FILE *f = fopen(path, "wx");
        REQUIRE(f && fprintf(f, "const value = %d;\n", i) > 0 && !fclose(f));
    }
    ah_session_service store;
    REQUIRE(!ah_linux_sessions(&store, "state") && !ah_linux_tools(&native, "work"));
    ah_tool_service tools = native;
    tools.check = check;
    tools.call = dispatch;
    dunlin_model_config cfg = {.model="fixture"};
    ah_agent_v2 agent = {.base={.model=model, .model_config=&cfg, .tools=&tools, .sessions=&store,
        .hooks={.now_ms=ah_linux_now_ms, .approve=approve}, .limits=ah_default_limits()}};
    agent.base.limits.max_rounds = 4;
    run(&agent, prompt, AH_ROUND_PAUSED, NULL);
    REQUIRE(requests == 4 && dispatched == 25 && approvals == 1);
    REQUIRE(rejected == (legacy ? 1 : 3));
    ah_linux_sessions_close(&store);
    REQUIRE(!ah_linux_sessions(&store, "state"));
    ah_session_service mismatch = {&store, bad_open, bad_save, bad_close};
    agent.base.sessions = &mismatch;
    run(&agent, NULL, AH_FAILED, "invalid session pairing");
    REQUIRE(requests == 4 && dispatched == 25 && approvals == 1);
    puts("PASS R03 mismatched last receipt rejected without save or dispatch");
    agent.base.sessions = &store;
    run(&agent, NULL, AH_DONE, answer);
    REQUIRE(requests == 6 && dispatched == 26 && approvals == 1);
    run(&agent, NULL, AH_DONE, answer);
    REQUIRE(requests == 6 && dispatched == 26 && approvals == 1);
    J *snapshot = NULL;
    REQUIRE(ah_session_read_snapshot(&store, "r03", &snapshot) == AH_DONE && snapshot);
    REQUIRE(!json_object_get_boolean(field(snapshot, "active")));
    history(field(snapshot, "messages"), 5, 1);
    json_object_put(snapshot);
    FILE *f = fopen("work/summary.txt", "r");
    char body[64];
    REQUIRE(f && fgets(body, sizeof body, f) && !strcmp(body, "owned write once\n"));
    REQUIRE(fgetc(f) == EOF && !ferror(f) && !fclose(f));
    ah_linux_sessions_close(&store);
    ah_linux_tools_close(&native);
    puts(legacy ? "LEGACY R03 25 committed, 1 invalid, 2 skipped, resumed once" :
                  "PASS R03 25 committed, 3 invalid, 1 follow-up read, 6 requests, no replay");
    return 0;
}
