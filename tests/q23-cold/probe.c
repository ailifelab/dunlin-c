#define _DARWIN_C_SOURCE
#include "desktop/attachments.h"
#include "dunlin/knowledge.h"
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* 每个子进程只载入一个指定产物。操作目标固定在调用方新建的私有工作目录。 */
static const char *stage = "startup";
static void trace(void *unused, int rc, const char *message) {
    (void)unused;
    fprintf(stderr, "%s\trc=%d\t%s\n", stage, rc, message);
}
static void report(sqlite3 *db, const char *label, int rc) {
    printf("%s.%s\t{\"rc\":%d,\"primary\":%d,\"extended\":%d,\"errno\":%d}\n",
           stage,label,rc,sqlite3_errcode(db),sqlite3_extended_errcode(db),sqlite3_system_errno(db));
    fprintf(stderr, "%s.%s\t%s\n", stage,label,sqlite3_errmsg(db));
}
static void explain(const char *path, const char *name, const char *sql) {
    sqlite3 *db=NULL;
    sqlite3_stmt *q=NULL;
    stage=name;
    int rc=sqlite3_open_v2(path,&db,SQLITE_OPEN_READONLY|SQLITE_OPEN_NOFOLLOW,NULL);
    assert(db);
    report(db,"open",rc);
    assert(rc==SQLITE_OK && sqlite3_db_readonly(db,"main")==1);
    assert(sqlite3_busy_timeout(db,1000)==SQLITE_OK);
    rc=sqlite3_prepare_v2(db,sql,-1,&q,NULL);
    report(db,"prepare",rc);
    if(rc==SQLITE_OK) {
        rc=sqlite3_step(q);
        report(db,"step",rc);
        if(rc==SQLITE_ROW && sqlite3_column_type(q,0)==SQLITE_INTEGER)
            printf("%s.scalar\t%lld\n",stage,sqlite3_column_int64(q,0));
    }
    sqlite3_finalize(q);
    assert(sqlite3_close(db)==SQLITE_OK);
}
#define LOAD(sym) __typeof__(&sym) fn_##sym=(__typeof__(&sym))dlsym(lib,#sym);assert(fn_##sym)
#define EMIT(label,call) do { stage=(label); char *result=(call); \
    printf("%s\t%s\n",stage,result?result:"null"); fn_dc_free(result); } while(0)
int main(int argc,char **argv) {
    assert(argc==4);
    setbuf(stdout,NULL);
    assert(sqlite3_config(SQLITE_CONFIG_LOG,trace,NULL)==SQLITE_OK);
    void *lib=dlopen(argv[1],RTLD_LOCAL|RTLD_NOW);
    if(!lib){fprintf(stderr,"%s\n",dlerror());return 2;}
    LOAD(dc_open); LOAD(dc_close); LOAD(dc_bind_identity); LOAD(dc_add_chat);
    LOAD(dc_read_view); LOAD(dc_read_identity_view); LOAD(dc_free);
    LOAD(dc_attachments_initialize); LOAD(dl_attachments_close); LOAD(dc_identity_access_error);
    char root[4096],path[4096];
    assert(realpath("state",root));
    assert(strstr(root,"/.tmp/q23-cold/") && !strcmp(root+strlen(root)-6,"/state"));
    assert(snprintf(path,sizeof path,"%s/conversations.sqlite",root)<(int)sizeof path);
    printf("sqlite\t\"%s\"\n",sqlite3_libversion());
    printf("source\t\"%s\"\n",sqlite3_sourceid());
    if(!strcmp(argv[2],"create")) {
        assert(access(path,F_OK)<0);
        stage="create";
        dc_store *owner=fn_dc_open(root);
        assert(owner);
        if(!strcmp(argv[3],"bound")) assert(fn_dc_bind_identity(owner,"local"));
        char work[4096];
        assert(realpath("work",work) && fn_dc_add_chat(owner,"owned","Q23",work));
        fn_dc_close(owner);
        puts("created\ttrue");
        return 0;
    }
    assert(!strcmp(argv[2],"read"));
    const char *body="{\"op\":\"chat.outcomes\",\"chat\":\"owned\"}";
    EMIT("plain",fn_dc_read_view(root,body));
    EMIT("bound",fn_dc_read_identity_view(root,"local",body));
    EMIT("mismatch",fn_dc_read_identity_view(root,"other",body));
    EMIT("absent",fn_dc_read_identity_view(root,NULL,body));
    EMIT("page",fn_dc_read_identity_view(root,"local","{\"op\":\"chats.list\"}"));
    EMIT("plain_page",fn_dc_read_view(root,"{\"op\":\"chats.list\"}"));
    EMIT("write",fn_dc_read_identity_view(root,"local","{\"op\":\"chats.update\"}"));
    if(!strcmp(argv[3],"guard"))return 0;
    const char *tables="SELECT count(*) FROM sqlite_master WHERE type='table' AND name IN('attachment_resources','attachment_drafts','attachment_messages')";
    explain(path,"schema",tables);
    explain(path,"owner","SELECT value FROM knowledge_meta WHERE key='owner'");
    explain(path,"constant","SELECT 1");
    stage="attachment";
    dc_store s={.directory=root,.lock=-1};
    int rc=sqlite3_open_v2(path,&s.db,SQLITE_OPEN_READONLY|SQLITE_OPEN_NOFOLLOW,NULL);
    assert(rc==SQLITE_OK && sqlite3_db_readonly(s.db,"main")==1 && sqlite3_get_autocommit(s.db));
    assert(sqlite3_busy_timeout(s.db,1000)==SQLITE_OK);
    int init=fn_dc_attachments_initialize(&s,0);
    report(s.db,"initialize",init);
    fn_dl_attachments_close(s.attachments);
    assert(sqlite3_close(s.db)==SQLITE_OK);
    stage="identity";
    rc=sqlite3_open_v2(path,&s.db,SQLITE_OPEN_READONLY|SQLITE_OPEN_NOFOLLOW,NULL);
    assert(rc==SQLITE_OK && sqlite3_db_readonly(s.db,"main")==1);
    assert(sqlite3_busy_timeout(s.db,1000)==SQLITE_OK);
    const char *error=fn_dc_identity_access_error(&s,"local");
    report(s.db,"check",error!=NULL);
    printf("identity.error\t\"%s\"\n",error?error:"");
    assert(sqlite3_close(s.db)==SQLITE_OK);
    return 0;
}
