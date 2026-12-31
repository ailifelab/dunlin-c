/* Exercise the real renderer at fixed offsets inside the refresh interval. */
#include "../dunlin-command/src/view.h"
#include "../dunlin-compact/platform/clock.h"
#include <assert.h>
#include <string.h>

static uint64_t now = 10000;
uint64_t ah_os_now_ms(void *user) { (void)user; return now; }

int main(void) {
    cli_view view;
    cli_view_init(&view, 1);
    view.ansi = 1;
    cli_view_activity(&view, "start", "fixture", 7);
    now += 1;
    cli_view_activity(&view, "output", "first\n", 6);
    assert(strstr(view.rendered, "first"));
    now += 1;
    cli_view_activity(&view, "output", "next\033[2J", 8);
    assert(strstr(view.rendered, "first"));
    now += 150;
    cli_view_activity(&view, "tick", NULL, 0);
    assert(strstr(view.rendered, "next\\x1b[2J") && !strchr(view.rendered, '\033'));
    cli_view_activity(&view, "finish", "completed", 9);
    assert(!view.drawn && !view.executing && !view.used);
    cli_view_activity(&view, "output", "late", 4);
    cli_view_activity(&view, "tick", NULL, 0);
    assert(!view.drawn && !view.used);
    cli_view_wait(&view);
    now += 1;
    cli_view_reason(&view, "reason", 6);
    assert(strstr(view.rendered, "reason") && !strstr(view.rendered, "next"));
    cli_view_clear(&view);
    cli_view_activity(&view, "start", "blank", 5);
    cli_view_activity(&view, "output", "\n", 1);
    assert(!view.latest[0] && !strstr(view.rendered, "等待命令输出"));
    cli_view_activity(&view, "finish", "completed", 9);
    puts("PASS first preview and reasoning visible immediately, burst throttled, controls escaped");
}
