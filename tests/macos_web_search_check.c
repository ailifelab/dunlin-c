#define _POSIX_C_SOURCE 200809L
#include "../desktop/internal.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* 只给新建测试库注入内存回调。故意不链接系统凭据适配器。 */
typedef struct {
    dc_store *other;
    const char *directory, *reply;
    char reference[96];
    int reads, writes, reject, rotate;
} Fixture;

static int save(void *raw, const char *dir, const char *ref, const char *secret)
{
    Fixture *f = raw;
    assert(!strcmp(f->directory, dir));
    if (secret) {
        assert(strlen(ref) < sizeof f->reference);
        strcpy(f->reference, ref);
    }
    f->writes++;
    return 1;
}

static int load(void *raw, const char *dir, const char *ref, char **secret)
{
    Fixture *f = raw;
    assert(!strcmp(f->directory, dir) && !strcmp(ref, f->reference));
    f->reads++;
    *secret = f->reply ? strdup(f->reply) : NULL;
    if (f->rotate) {
        /* 模拟只读端查验期间另一连接已轮换。绝不重入原连接。 */
        f->rotate = 0;
        assert(dc_web_search_save_settings(f->other, 1, "next") == DC_WEB_SEARCH_SAVED);
    }
    return !f->reject;
}

static int forbidden(void *raw, const char *dir, int64_t rev, char **out)
{
    (void)raw; (void)dir; (void)rev; (void)out;
    abort();
}

int main(int argc, char **argv)
{
    if (argc != 2 || mkdir(argv[1], 0700))
        return 2;
    /* 保持单写者。另一端只打开 Command 检查所需的只读数据库。 */
    Fixture f = {.directory = argv[1], .other = dc_open(argv[1])};
    dc_store reader = {.directory = argv[1]}, *s = &reader;
    char file[4096];
    int n = snprintf(file, sizeof file, "%s/conversations.sqlite", argv[1]);
    assert(n > 0 && (size_t)n < sizeof file);
    assert(sqlite3_open_v2(file, &s->db, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOFOLLOW, NULL) == SQLITE_OK);
    dc_web_search_vault vault = {&f, load, save};
    dc_web_search_host host = {.revision = 1, .load = forbidden};
    assert(f.other && dc_web_search_set_host(s, &host));
    dc_web_search_set_vault(f.other, &vault);
    assert(!dc_web_search_check_credential(NULL, 1));
    assert(!dc_web_search_check_credential(s, 1));
    dc_web_search_set_vault(s, &vault);
    assert(!dc_web_search_check_credential(s, 0));
    assert(!dc_web_search_check_credential(s, 1));
    assert(dc_web_search_save_settings(f.other, 0, "first") == DC_WEB_SEARCH_SAVED);
    assert(!dc_web_search_check_credential(s, 2) && !f.reads);
    const char *invalid[] = {NULL, "", "space here", "bad\n", "\177", "\200"};
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        f.reply = invalid[i];
        assert(!dc_web_search_check_credential(s, 1));
    }
    char longKey[4098];
    memset(longKey, '!', sizeof longKey);
    longKey[4097] = 0;
    f.reply = longKey;
    assert(!dc_web_search_check_credential(s, 1));
    assert(dc_web_search_save_settings(f.other, 1, longKey) == DC_WEB_SEARCH_FAILED);
    longKey[4096] = 0;
    assert(dc_web_search_check_credential(s, 1));
    f.reject = 1;
    assert(!dc_web_search_check_credential(s, 1) && f.writes == 1);
    f.reject = 0;
    f.rotate = 1;
    assert(!dc_web_search_check_credential(s, 1));
    int count = f.reads;
    assert(!dc_web_search_check_credential(s, 1) && f.reads == count);
    assert(dc_web_search_check_credential(s, 2) && f.reads == count + 1);
    assert(dc_web_search_save_settings(f.other, 2, NULL) == DC_WEB_SEARCH_SAVED);
    assert(!dc_web_search_check_credential(s, 3) && f.reads == count + 1);
    assert(sqlite3_close(s->db) == SQLITE_OK);
    dc_close(f.other);
    puts("PASS quiet check: invalid, limits, denial, stale revision, rotation, no host fallback, disabled");
    return 0;
}
