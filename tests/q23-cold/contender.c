#define _DARWIN_C_SOURCE
#include <assert.h>
#include <limits.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* 竞争者独立于读者进程，只对夹具自己创建的主库尝试 Apple VFS 锁。
 * 事务对照使用独立样本，其辅助文件属于夹具，不在候选内打开读写连接。 */
static void barrier(const char *mark){
    fprintf(stderr,"%s\n",mark);
    fflush(stderr);
    assert(getchar()=='g');
}
int main(int argc,char **argv){
    assert(argc==2);
    const char *path="state/conversations.sqlite";
    char cwd[PATH_MAX],absolute[PATH_MAX],expected[PATH_MAX];
    struct stat st;
    assert(realpath(".",cwd) && strstr(cwd,"/.tmp/q23-cold/"));
    assert(snprintf(expected,sizeof expected,"%s/%s",cwd,path)<(int)sizeof expected);
    assert(realpath(path,absolute) && !strcmp(expected,absolute));
    assert(!lstat(path,&st) && S_ISREG(st.st_mode) && st.st_uid==geteuid() &&
           st.st_nlink==1 && (st.st_mode&0777)==0600);
    setbuf(stdout,NULL);
    sqlite3 *db=NULL;
    assert(sqlite3_open_v2(absolute,&db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_NOFOLLOW|
                           SQLITE_OPEN_PRIVATECACHE,NULL)==SQLITE_OK);
    assert(!sqlite3_db_readonly(db,"main"));
    if(!strcmp(argv[1],"transaction")){
        assert(strstr(cwd,"/txn-"));
        assert(sqlite3_exec(db,"BEGIN IMMEDIATE",NULL,NULL,NULL)==SQLITE_OK);
        assert(sqlite3_txn_state(db,"main")==SQLITE_TXN_WRITE);
        puts("transaction\ttrue");
        barrier("transaction");
        assert(sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL)==SQLITE_OK);
        assert(sqlite3_get_autocommit(db));
        puts("rolled_back\ttrue");
    }else{
        sqlite3_file *f=NULL;
        assert(sqlite3_file_control(db,"main",SQLITE_FCNTL_FILE_POINTER,&f)==SQLITE_OK && f);
        int shared=f->pMethods->xLock(f,SQLITE_LOCK_SHARED);
        assert(shared==SQLITE_OK);
        int reserved=f->pMethods->xLock(f,SQLITE_LOCK_RESERVED);
        assert(reserved==SQLITE_OK);
        printf("shared\t%d\nreserved\t%d\n",shared,reserved);
        if(!strcmp(argv[1],"reserved"))barrier(argv[1]);
        else{
            int exclusive=f->pMethods->xLock(f,SQLITE_LOCK_EXCLUSIVE);
            printf("exclusive\t%d\n",exclusive);
            if(!strcmp(argv[1],"exclusive")){
                assert(exclusive==SQLITE_OK);
                barrier(argv[1]);
            }else assert(!strcmp(argv[1],"try"));
        }
        assert(f->pMethods->xUnlock(f,SQLITE_LOCK_NONE)==SQLITE_OK);
    }
    assert(sqlite3_close(db)==SQLITE_OK);
    return 0;
}
