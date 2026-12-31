/* 两代 SDK 分别编译成程序，轮流冷开同一份合成数据库。只比较持久化语义，
 * 不操作真实提醒、设备或存量会话。 */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sqlite3.h>
#include <dunlin/schedule_store.h>

#ifdef NDEBUG
#error "暂停兼容测试不得关闭断言"
#endif

static const dl_schedule_scope owner = {"Alice", "rest"};
static const dl_schedule_scope other = {"Bob", "rest"};
static const dl_schedule_definition reminder = {
    "break", "Time for a short break. Reply briefly without tools.", "after-utc", 61000, 0
};

static void check_row(sqlite3 *db, int state, int revision)
{
    dl_schedule_record row;
    memset(&row, 0, sizeof row);
    assert(dl_schedule_store_get(db, other, "rest", &row) == DL_SCHEDULE_STORE_MISSING);
    assert(dl_schedule_store_get(db, owner, "rest", &row) == DL_SCHEDULE_STORE_OK);
    assert((int)row.state == state && row.revision == revision && row.target_ms == 61000);
    dl_schedule_record_clear(&row);
}

static void no_delivery(sqlite3 *db, int revision)
{
    dl_schedule_record rows[1];
    size_t count = 9;
    memset(rows, 0, sizeof rows);
    assert(dl_schedule_store_due(db, owner, 65000, rows, 1, &count) == DL_SCHEDULE_STORE_OK);
    assert(count == 0);
    dl_schedule_delivery offer = {"rest", revision, 61000, {61000, 0, 0}};
    dl_schedule_commit commit = {"one", 1, 65000};
    assert(sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK);
    assert(dl_schedule_store_admit(db, owner, &offer, &commit) == DL_SCHEDULE_STORE_STALE);
    assert(sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL) == SQLITE_OK);
    dl_schedule_receipt receipt;
    assert(dl_schedule_store_receipt(db, owner, "rest", revision, 61000,
                                     &receipt) == DL_SCHEDULE_STORE_MISSING);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    assert(DL_SCHEDULE_ACTIVE == 1 && DL_SCHEDULE_EXHAUSTED == 2 && DL_SCHEDULE_CANCELLED == 3);
    sqlite3 *db = NULL;
    assert(sqlite3_open("synthetic.db", &db) == SQLITE_OK);
    assert(dl_schedule_store_schema(db) == DL_SCHEDULE_STORE_OK);
    if (!strcmp(argv[1], "layout")) {
        printf("record=%zu state_offset=%zu enum=%zu delivery=%zu receipt=%zu\n",
               sizeof(dl_schedule_record), offsetof(dl_schedule_record, state),
               sizeof(dl_schedule_record_state), sizeof(dl_schedule_delivery), sizeof(dl_schedule_receipt));
    }
#ifdef TEST_PAUSED
    else if (!strcmp(argv[1], "pause")) {
        assert(DL_SCHEDULE_PAUSED == 4);
        check_row(db, DL_SCHEDULE_ACTIVE, 1);
        /* 公共存储 API 尚无暂停入口，仅模拟拥有此库的宿主已经持久化暂停。 */
        assert(sqlite3_exec(db, "UPDATE session_schedules SET state=4, revision=2 "
                            "WHERE identity='Alice' AND id='rest' AND state=1 AND revision=1",
                            NULL, NULL, NULL) == SQLITE_OK);
        assert(sqlite3_changes(db) == 1);
        check_row(db, DL_SCHEDULE_PAUSED, 2);
        no_delivery(db, 2);
        puts("PASS candidate reads active from .1, paused=4 scan=0 admission=stale receipts=0");
    } else if (!strcmp(argv[1], "cancel")) {
        check_row(db, DL_SCHEDULE_PAUSED, 2);
        assert(dl_schedule_store_replace(db, owner, "rest", 2, 61000, &reminder, 65000) == DL_SCHEDULE_STORE_OK);
        check_row(db, DL_SCHEDULE_PAUSED, 3);
        assert(dl_schedule_store_cancel(db, owner, "rest", 2) == DL_SCHEDULE_STORE_STALE);
        no_delivery(db, 3);
        assert(dl_schedule_store_cancel(db, owner, "rest", 3) == DL_SCHEDULE_STORE_OK);
        check_row(db, DL_SCHEDULE_CANCELLED, 4);
        puts("PASS candidate edit preserves pause, stale cancel refused, exact cancel persisted");
    }
#else
    else if (!strcmp(argv[1], "create")) {
        assert(dl_schedule_store_add(db, owner, "rest", &reminder, 1000) == DL_SCHEDULE_STORE_OK);
        check_row(db, DL_SCHEDULE_ACTIVE, 1);
        puts("PASS .1 stored active=1");
    } else if (!strcmp(argv[1], "rollback")) {
        dl_schedule_record row;
        memset(&row, 0, sizeof row);
        assert(dl_schedule_store_get(db, owner, "rest", &row) == DL_SCHEDULE_STORE_STORAGE);
        no_delivery(db, 2);
        assert(dl_schedule_store_replace(db, owner, "rest", 2, 61000, &reminder, 65000) == DL_SCHEDULE_STORE_STALE);
        assert(dl_schedule_store_cancel(db, owner, "rest", 2) == DL_SCHEDULE_STORE_STALE);
        puts("INCOMPATIBLE .1 paused=4 get=storage edit=stale cancel=stale scan=0 admission=stale receipts=0");
    } else if (!strcmp(argv[1], "reopen")) {
        check_row(db, DL_SCHEDULE_CANCELLED, 4);
        no_delivery(db, 4);
        puts("PASS .1 sees cancelled=3 after candidate cancel, scan=0 admission=stale receipts=0");
    }
#endif
    else assert(0);
    assert(sqlite3_close(db) == SQLITE_OK);
    return 0;
}
