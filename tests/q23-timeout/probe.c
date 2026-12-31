/* 只在独立宿主进程内注册。保留原 VFS、同步返回值和 SQLite 的退避策略。 */
#include "../q22-timeout/storage_probe.c"
#include "dunlin/hooks.h"

static atomic_int done;
static atomic_int holding;
static atomic_int slow_callback;
static atomic_int slow_input;
static pthread_t beat;
static const dc_hooks *upstream;
static uint64_t origin;

uint64_t q23_now(void) { return us(CLOCK_MONOTONIC); }

void q23_hold(int ms) {
    struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};
    while (nanosleep(&t, &t) < 0) assert(errno == EINTR);
}

/* 一个 Python 工作线程通过 PyDLL 持有解释器锁。服务线程用 CDLL 等到信号，
 * 原生端立即就绪，之后的返回延迟由解释器重新调度决定。 */
void q23_starve(void) {
    entry *e = start("gil.holder", -1);
    atomic_store(&holding, 1);
    q23_hold(2000);
    end(e, 0);
}

int q23_wait_for_signal(void) {
    entry *e = start("gil.server", -1);
    while (!atomic_load(&holding) && q23_now() - e->enter < 1000000) q23_hold(1);
    return end(e, atomic_load(&holding));
}

static void *sample(void *context) {
    (void)context;
    while (!atomic_load(&done)) {
        entry *e = start("native.tick", -1);
        q23_hold(10);
        end(e, 0);
    }
    return NULL;
}

static int sleep_observe(sqlite3_vfs *v, int microseconds) {
    (void)v;
    entry *e = start("sqlite.sleep", -1);
    int actual = base->xSleep(base, microseconds);
    return end(e, actual);
}

void q23_init(int stage, int delay, int callback) {
    assert(!q22_register());
    vfs.xSleep = sleep_observe;
    q22_reset(stage, 0, delay);
    atomic_store(&slow_callback, callback == 1 ? stage : 0);
    atomic_store(&slow_input, callback == 2);
}

void q23_begin(void) {
    assert(!pthread_create(&beat, NULL, sample, NULL));
}

void q23_finish(const char *path) {
    atomic_store(&done, 1);
    assert(!pthread_join(beat, NULL));
    q22_dump(path);
}

uint64_t q23_origin(void) { return origin; }

/* 事件正文只解析本夹具的读调用编号，避免保留聊天、参数、密钥或工作区路径。 */
static void notify(void *user, const char *name, const char *value) {
    (void)user;
    static const char *const labels[] = {
        "turn.start", "turn.end", "tool.pre_execute", "tool.start", "tool.post_execute",
        "tool.result", "tool.finalized", "chat.commit", "model.request", "model.request.end",
        "model.metrics", "model.transport", "model.response", "model.progress", "context.model.request",
        "context.model.metrics", "context.model.end", "context.compacted", "context.compacting", "delta"
    };
    const char *label = "other.event";
    for (size_t i = 0; i < sizeof labels / sizeof *labels; i++) {
        if (!strcmp(name, labels[i])) { label = labels[i]; break; }
    }
    int call = 0;
    if (!strncmp(name, "tool.", 5) && value) (void)sscanf(value, "owned-read-%d", &call);
    entry *e = start(label, -10 - call);
    /* 第一次用户输入提交通知时只暂停一次，验证尚未抵达 HTTP 的证据完整性。 */
    if (!strcmp(name, "chat.commit") && atomic_exchange(&slow_input, 0)) {
        e->delay = 2000;
        q23_hold(2000);
    }
    /* 工具已返回后单独暂停宿主回调，验证真实执行次数能否区别于未派发。 */
    if (call && !strcmp(name, "tool.post_execute") && call == atomic_load(&slow_callback)) {
        atomic_store(&slow_callback, 0);
        e->delay = 2000;
        q23_hold(2000);
    }
    if (upstream && upstream->event) upstream->event(upstream->user, name, value);
    end(e, 0);
}

static int approve(void *user, const char *name, const char *arguments) {
    (void)user; (void)name; (void)arguments;
    return end(start("approval.denied", -1), 0);
}

static int cancelled(void *user) {
    (void)user;
    entry *e = start("cancel.poll", -1);
    int rc = upstream && upstream->cancelled && upstream->cancelled(upstream->user);
    return end(e, rc);
}

typedef struct dc_store dc_store;
typedef char *(*run_fn)(dc_store *, const char *, const char *, const char *, const dc_hooks *, const char *);

/* 保留原有回调，先记录真实 C 边界，再把所有权原样交回 SDK 调用方。 */
char *q23_run(run_fn run, dc_store *store, const char *chat, const char *cfg, const char *prompt,
              const dc_hooks *hooks, const char *secret) {
    upstream = hooks;
    dc_hooks tapped = {NULL, notify, approve, cancelled};
    atomic_store(&phase, 0);
    entry *first = start("mark", -1);
    origin = first->enter;
    end(first, 0);
    char *raw = run(store, chat, cfg, prompt, &tapped, secret);
    q22_mark(99);
    return raw;
}
