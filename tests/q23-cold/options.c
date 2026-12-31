#include <sqlite3.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* 仅对已经固定且只读的自有合成主库比较 SQLite 行为，不在原件上作转换。 */
static void test(sqlite3 *db,const char *label,const char *query){
    sqlite3_stmt *q=NULL;
    int prepare=sqlite3_prepare_v2(db,query,-1,&q,NULL);
    int step=prepare==SQLITE_OK?sqlite3_step(q):-1;
    printf("%s readonly=%d prepare=%d step=%d extended=%d errno=%d text=%s\n",label,
        sqlite3_db_readonly(db,"main"),prepare,step,sqlite3_extended_errcode(db),
        sqlite3_system_errno(db),step==SQLITE_ROW?(const char*)sqlite3_column_text(q,0):sqlite3_errmsg(db));
    sqlite3_finalize(q);
}
int main(void){
    const char *path="state/conversations.sqlite";
    const char *sql="SELECT count(*) FROM sqlite_master";
    struct stat st;
    assert(!stat(path,&st) && !(st.st_mode&0222) && st.st_size>100 && st.st_size<8*1024*1024);
    sqlite3 *db=NULL;
    const int flags=SQLITE_OPEN_READONLY|SQLITE_OPEN_NOFOLLOW;
    for(int mode=0;mode<3;mode++){
        assert(!sqlite3_open_v2(path,&db,flags,NULL));
        if(mode==1)test(db,"exclusive","PRAGMA locking_mode=EXCLUSIVE");
        if(mode==2)test(db,"query-only","PRAGMA query_only=ON");
        test(db,"schema",sql);
        sqlite3_close(db);
    }
    FILE *file=fopen(path,"rb");
    size_t n=(size_t)st.st_size;
    unsigned char *bytes=malloc(n);
    assert(file&&bytes&&fread(bytes,1,n,file)==n);
    fclose(file);
    assert(bytes[18]==2 && bytes[19]==2);
    for(int j=0;j<2;j++){
        if(j)bytes[18]=bytes[19]=1;
        assert(!sqlite3_open_v2(":memory:",&db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE|SQLITE_OPEN_MEMORY,NULL));
        int rc=sqlite3_deserialize(db,"main",bytes,n,n,SQLITE_DESERIALIZE_READONLY);
        printf("deserialize header=%d/%d rc=%d\n",bytes[18],bytes[19],rc);
        if(rc==SQLITE_OK){
            test(db,"schema-memory",sql);
            test(db,"owner-memory","SELECT value FROM knowledge_meta WHERE key='owner'");
        }
        sqlite3_close(db);
    }
    free(bytes);
}
