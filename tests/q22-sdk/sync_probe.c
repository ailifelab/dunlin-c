/* 只在单线程夹具的私有进程内观察 SQLite 同步。原始文件仍由系统 VFS 打开和同步。 */
#include <assert.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int wz_fixture_main(int, char **);
static sqlite3_vfs *base;
static sqlite3_io_methods methods[2];
static const sqlite3_io_methods *original[2];
static unsigned counts[2];
static long long elapsed[2];
static int stall, delay;

static long long ns(void) {
    struct timespec ts;
    assert(!clock_gettime(CLOCK_MONOTONIC, &ts));
    return (long long)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static int observe(sqlite3_file *file, int flags) {
    int k = file->pMethods == &methods[1];
    assert(file->pMethods == &methods[k]);
    counts[k]++;
    if (stall) {
        stall = 0;
        fprintf(stderr, "INJECT before_sync=%s delay_ms=6500\n", k ? "journal" : "db");
        fflush(stderr);
        struct timespec ts = {6, 500000000};
        assert(!nanosleep(&ts, NULL));
    }
    if (delay) {
        unsigned n = counts[0]+counts[1];
        if (n==1 || n%10==0) {
            fprintf(stderr,"INJECT sync_count=%u each_ms=%d\n",n,delay);
            fflush(stderr);
        }
        struct timespec ts = {0, delay * 1000000L};
        assert(!nanosleep(&ts,NULL));
    }
    long long start = ns();
    int rc = original[k]->xSync(file, flags);
    elapsed[k] += ns() - start;
    return rc;
}

static int opened(sqlite3_vfs *v, const char *name, sqlite3_file *file, int flags, int *result) {
    (void)v;
    int rc = base->xOpen(base, name, file, flags, result);
    if (rc == SQLITE_OK && (flags & (SQLITE_OPEN_MAIN_DB | SQLITE_OPEN_MAIN_JOURNAL))) {
        int k = !!(flags & SQLITE_OPEN_MAIN_JOURNAL);
        assert(!original[k] || original[k] == file->pMethods);
        original[k] = file->pMethods;
        methods[k] = *original[k];
        methods[k].xSync = observe;
        file->pMethods = &methods[k];
    }
    return rc;
}

int main(int argc, char **argv) {
    assert(argc == 3 && (!strcmp(argv[2], "observe") || !strcmp(argv[2], "stall") || !strcmp(argv[2],"spread") || !strcmp(argv[2],"short")));
    stall = !strcmp(argv[2], "stall");
    delay = !strcmp(argv[2],"spread") ? 100 : (!strcmp(argv[2],"short") ? 10 : 0);
    base = sqlite3_vfs_find(NULL);
    assert(base);
    sqlite3_vfs copy = *base;
    copy.zName = "q22-observe";
    copy.xOpen = opened;
    copy.pNext = NULL;
    assert(sqlite3_vfs_register(&copy, 1) == SQLITE_OK);
    argv[2] = NULL;
    int status = wz_fixture_main(2, argv);
    assert(!status && counts[0] && counts[1]);
    printf("PASS db_sync=%u journal_sync=%u db_us=%lld journal_us=%lld\n",
           counts[0], counts[1], elapsed[0]/1000, elapsed[1]/1000);
    assert(sqlite3_vfs_unregister(&copy) == SQLITE_OK);
    return status;
}
