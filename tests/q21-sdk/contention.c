/* 在独立进程的原 SDK 审批回调内暂停。用同一磁盘根模拟两个宿主，
 * 确保不同主体可以前进，同一会话的并发、过期决定和冷重送均无额外效果。 */
#define main sdk_local_action_examples
#include "local_action.c"
#undef main
#ifdef NDEBUG
#error "不得关闭本机动作断言"
#endif

static int ready_fd = -1, release_fd = -1;

static int wait_decision(void *raw, const char *name, const char *exact)
{
    host *h = raw;
    assert(h->prepared == 1 && !h->approved && !h->saves);
    assert(current(h, h->owner, "same-chat", h->request_id, name, exact));
    char decision = 0;
    assert(write(ready_fd, "R", 1) == 1 && read(release_fd, &decision, 1) == 1);
    assert(decision == 'Y' || decision == 'C');
    h->cancelled = decision == 'C';
    return approve(raw, name, exact);
}

/* 复用包内会话、目录、预留和真实文件回读。每次重新构造宿主，
 * 竞争失败若抵达审批、准备或效果边界，必须显式失败。 */
static void attempt(const char *person, const char *req, ah_status expected, int wait)
{
    host h = {0};
    h.test = OK;
    h.owner = person;
    h.request_id = req;
    h.scope = wire;
    memcpy(h.exact, wire, sizeof wire);
    assert(!ah_linux_sessions(&h.files, "sessions"));
    ah_session_service files = {&h, open_file, save_file, close_file};
    J *rows = json_tokener_parse("[{\"alias\":\"native_action\",\"schema\":"
                               "{\"name\":\"native_action\",\"inputSchema\":{\"type\":\"object\"}}}]");
    assert(rows);
    h.catalog = dl_tool_catalog_open(DL_TOOL_MCP, rows);
    json_object_put(rows);
    dl_tool_binding_v1 binding = {DL_TOOL_BINDING_ABI, sizeof binding, h.catalog, NULL, 0, &h, invoke, 1};
    ah_tool_service tools;
    assert(h.catalog && dl_tool_catalog_bind(&binding, &tools));
    ah_hooks hooks = {&h, cancelled, wait ? wait_decision : approve, event, now_ms};
    ah_agent agent = {NULL, NULL, &tools, &files, hooks, ah_default_limits()};
    agent.limits.max_output_bytes = 64;
    agent.limits.task_timeout_ms = 200;
    agent.limits.tool_timeout_ms = 100;
    ah_tool_reservation_v2 window = {
        {AH_TOOL_RESERVATION_ABI_V2, sizeof window, &h, prepare, returned, finish}, AH_RESERVE_EFFECT_WINDOW
    };
    ah_approved_effects_v1 effects = {&binding, entropy, dl_tool_catalog_execute};
    ah_local_action_v1 action = {AH_LOCAL_ACTION_ABI_V1, sizeof action, &agent, &window, &effects, current};
    ah_result r = ah_local_action_run_v1(&action, person, "same-chat", req, tool, wire, strlen(wire));
    assert(r.status == expected && !h.lease && r.text);
    if (expected == AH_DONE) assert(!strcmp(r.text, "confirmed"));
    free(r.text);
    assert(h.prepared == (unsigned)(expected != AH_BUSY) && h.approved == h.prepared);
    assert(h.finished == h.prepared && h.saves == 2u * (expected == AH_DONE));
    assert(h.returned == (unsigned)(expected == AH_DONE));
    dl_tool_catalog_close(h.catalog);
    ah_linux_sessions_close(&h.files);
}

static void inspect_writer(ah_status expected)
{
    char req[65] = "old", op[65] = "old";
    ah_session_service files;
    assert(!ah_linux_sessions(&files, "sessions"));
    assert(ah_local_action_pending_v1(&files, "Alice", "same-chat", req, op) == expected);
    assert(!*req && !*op);
    int calls = 0;
    assert(ah_session_publish_if_idle_v1(&files, publish, &calls) == expected);
    assert(calls == (expected == AH_DONE));
    ah_linux_sessions_close(&files);
}

static void compete(char decision)
{
    int ready[2], release[2];
    assert(!pipe(ready) && !pipe(release));
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        close(ready[0]);
        close(release[1]);
        ready_fd = ready[1];
        release_fd = release[0];
        alarm(30);
        attempt("Alice", request, decision == 'Y' ? AH_DONE : AH_CANCELLED, 1);
        _exit(0);
    }
    close(ready[1]);
    close(release[0]);
    char signal_byte = 0;
    assert(read(ready[0], &signal_byte, 1) == 1 && signal_byte == 'R');
    close(ready[0]);
    inspect_writer(AH_BUSY);
    attempt("Alice", request, AH_BUSY, 0);
    attempt("Alice", "fresh-id", AH_BUSY, 0);
    assert(dispatches() == 0);
    attempt("Bob", request, AH_DONE, 0);
    assert(dispatches() == 1);
    assert(write(release[1], &decision, 1) == 1);
    close(release[1]);
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
    inspect_writer(AH_DONE);
    long total = decision == 'Y' ? 2 : 1;
    assert(dispatches() == total);
    for (int n = 0; n < 2; ++n) {
        child = fork();
        assert(child >= 0);
        if (!child) {
            if (decision == 'Y') attempt("Alice", request, AH_BUSY, 0);
            attempt("Bob", request, AH_BUSY, 0);
            inspect_writer(AH_DONE);
            _exit(0);
        }
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
        assert(dispatches() == total);
    }
    printf("PASS contention same-owner=busy both-ids publication=busy other-owner=1 "
           "original=%ld decision=%s cold=2 replays=0\n", total - 1, decision == 'Y' ? "allow" : "cancel");
}

int main(void)
{
    umask(0077);
    alarm(90);
    assert(!mkdir("allow", 0700) && !chdir("allow"));
    compete('Y');
    assert(!chdir("..") && !mkdir("cancel", 0700) && !chdir("cancel"));
    compete('C');
    return 0;
}
