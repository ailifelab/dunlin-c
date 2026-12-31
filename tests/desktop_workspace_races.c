#define _XOPEN_SOURCE 700
#include "../desktop/internal.h"
#include "dunlin/content_hash.h"
#include "dunlin/knowledge.h"
#include <assert.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef NDEBUG
#error 这些回归必须启用断言
#endif

typedef struct json_object J;
static J *get(J *o,const char *key){
    J *v=NULL;
    assert(o&&json_object_object_get_ex(o,key,&v));
    return v;
}
static void put(J *o,const char *key,const char *text){
    assert(!json_object_object_add(o,key,json_object_new_string(text)));
}
static J *request(dc_store *s,J *r){
    char *raw=dc_workspace_request(s,json_object_to_json_string_ext(r,JSON_C_TO_STRING_PLAIN));
    assert(raw);
    J *result=json_tokener_parse(raw);
    dc_free(raw);
    assert(result);
    return result;
}
static void apply(dc_store *s,J *r){
    J *result=request(s,r);
    if(!json_object_get_boolean(get(result,"ok")))fprintf(stderr,"%s\n",json_object_to_json_string(result));
    assert(json_object_get_boolean(get(result,"ok")));
    json_object_put(result);
    json_object_put(r);
}
static void execute(dc_store *s,const char *query){
    assert(sqlite3_exec(s->db,query,NULL,NULL,NULL)==SQLITE_OK);
}
static int number(dc_store *s,const char *query){
    sqlite3_stmt *q=NULL;
    assert(sqlite3_prepare_v2(s->db,query,-1,&q,NULL)==SQLITE_OK);
    assert(sqlite3_step(q)==SQLITE_ROW);
    int value=sqlite3_column_int(q,0);
    assert(sqlite3_step(q)==SQLITE_DONE);
    sqlite3_finalize(q);
    return value;
}

/* 仅在测试宿主挂回调。每个线程独占自己的 SQLite 连接，等待时不重入被暂停的连接。 */
struct gate {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    int reached,resume,finished,action;
    const char *table;
    dc_store *db;
    J *input,*output;
};
static void stop_at_gate(struct gate *g){
    assert(!pthread_mutex_lock(&g->mutex));
    if(!g->reached){
        g->reached=1;
        assert(!pthread_cond_signal(&g->changed));
        while(!g->resume)assert(!pthread_cond_wait(&g->changed,&g->mutex));
    }
    assert(!pthread_mutex_unlock(&g->mutex));
}
static int before_transaction(void *raw,int action,const char *op,const char *table,const char *db,const char *source){
    (void)table;(void)db;(void)source;
    if(action==SQLITE_TRANSACTION&&op&&!strcmp(op,"BEGIN"))stop_at_gate(raw);
    return SQLITE_OK;
}
static void after_write(void *raw,int action,const char *db,const char *table,sqlite3_int64 row){
    (void)db;(void)row;
    struct gate *g=raw;
    if(action==g->action&&!strcmp(table,g->table))stop_at_gate(g);
}
static void *operate(void *raw){
    struct gate *g=raw;
    sqlite3 *db=g->db->db;
    if(g->table)sqlite3_update_hook(db,after_write,g);
    else assert(sqlite3_set_authorizer(db,before_transaction,g)==SQLITE_OK);
    g->output=request(g->db,g->input);
    sqlite3_update_hook(db,NULL,NULL);
    assert(sqlite3_set_authorizer(db,NULL,NULL)==SQLITE_OK);
    assert(!pthread_mutex_lock(&g->mutex));
    g->finished=1;
    assert(!pthread_cond_signal(&g->changed));
    assert(!pthread_mutex_unlock(&g->mutex));
    return NULL;
}
enum scenario {
    RELINK_EARLY,RELINK_LATE,RELINK_ACTIVE,FORK_OWNER,FORK_REVISION,FORK_BINDING,FORK_REPLACEMENT,FORK_LATE,
    DELETE_JOIN,DELETE_LEAVE,DELETE_ACTIVE,DELETE_EPOCH,ARCHIVE_REVISION,MOVE_ACTIVE,MOVE_GONE,
#ifdef __APPLE__
    DELETE_CLAIM,DELETE_RESERVED,DELETE_ROLLBACK,
#endif
    CASES
};
static const char *names[]={
    "relink-before-begin","relink-before-commit","relink-active","fork-project","fork-project-revision",
    "fork-binding-revision","fork-before-capture","fork-before-commit","delete-join","delete-leave","delete-active",
    "delete-epoch","archive-revision","move-active","move-deleted",
#ifdef __APPLE__
    "delete-claimed","delete-reserved","delete-release-rollback",
#endif
};
static J *project_request(const char *path,int create){
    J *r=json_tokener_parse("{\"id\":\"primary\",\"name\":\"Primary\",\"model\":\"\",\"policy\":\"ask\","
                            "\"instructions\":\"\",\"context\":[],\"revision\":1}");
    put(r,"op",create?"projects.create":"projects.update");
    put(r,"path",path);
    if(!create){
        char dev[32],ino[32];
        struct stat st;
        assert(!stat(path,&st));
        snprintf(dev,sizeof dev,"%llu",(unsigned long long)st.st_dev);
        snprintf(ino,sizeof ino,"%llu",(unsigned long long)st.st_ino);
        put(r,"expectedDevice",dev);
        put(r,"expectedInode",ino);
        assert(!json_object_object_add(r,"relink",json_object_new_boolean(1)));
    }
    return r;
}
static void replace_folder(const char *path){
    assert(!rename(path,"parked"));
    assert(!mkdir(path,0700));
}
/* 在可写连接直接调用借用入口，确保即使外层误转发写命令也不会执行。 */
static void preview_allowlist(dc_store *s){
    const char *refused[]={"projects.list","projects.remove","chats.update","chats.workspace.apply",
        "chat.editLatest","chats.cleanup","files.write","files.read.extra","chats.search.extra",""};
    int writes=sqlite3_total_changes(s->db);
    J *r=json_tokener_parse("{\"id\":\"primary\",\"mode\":\"delete\",\"revision\":1,\"confirmed\":true}");
    for(size_t i=0;i<=sizeof refused/sizeof *refused;i++){
        if(i==sizeof refused/sizeof *refused){
            const char embedded[]="files.read\0suffix";
            assert(!json_object_object_add(r,"op",json_object_new_string_len(embedded,sizeof embedded-1)));
        }else put(r,"op",refused[i]);
        J *reply=dc_workspace_preview(s,r);
        assert(!json_object_get_boolean(get(reply,"ok")));
        assert(!strcmp(json_object_get_string(get(reply,"error")),"unsupported_read_view"));
        json_object_put(reply);
    }
    json_object_put(r);
    r=json_tokener_parse("{\"op\":\"chats.cleanup.preview\",\"id\":\"parent\"}");
    J *reply=dc_workspace_preview(s,r);
    assert(json_object_get_boolean(get(reply,"ok")));
    assert(json_object_get_int(get(get(reply,"data"),"messages"))==1);
    json_object_put(reply);json_object_put(r);
    assert(writes==sqlite3_total_changes(s->db));
    puts("PASS preview-allowlist");
}
static int check_case(enum scenario test){
    assert(!mkdir(names[test],0700)&&!chdir(names[test]));
    assert(!mkdir("data",0700)&&!mkdir("old",0700)&&!mkdir("new",0700));
    char root[PATH_MAX],old[PATH_MAX],next[PATH_MAX];
    assert(realpath("data",root)&&realpath("old",old)&&realpath("new",next));
    dc_store *s=dc_open(root);
    assert(s&&dc_bind_identity(s,"local"));
    apply(s,project_request(old,1));
    assert(dc_add_chat(s,"parent","Parent",old));
    execute(s,"UPDATE chats SET state='{\"version\":1,\"active\":false,\"rounds\":1,\"messages\":["
              "{\"role\":\"user\",\"content\":\"edit\"}]}' WHERE id='parent'");
    if(test==RELINK_EARLY)preview_allowlist(s);
    dc_store *other=dc_open_agent_worker(s);
    assert(other&&other->db!=s->db);
    struct gate g={.mutex=PTHREAD_MUTEX_INITIALIZER,.changed=PTHREAD_COND_INITIALIZER,.db=s};
    if(test<=RELINK_ACTIVE){
        g.input=project_request(next,0);
        if(test==RELINK_LATE){g.table="projects";g.action=SQLITE_UPDATE;}
    }else if(test<=FORK_LATE){
        g.input=json_tokener_parse("{\"op\":\"chat.editLatest\",\"chat\":\"parent\",\"child\":\"child\",\"sequence\":0}");
        char hash[65];
        dc_sha256("edit",4,hash);
        put(g.input,"sourceHash",hash);
        if(test==FORK_REPLACEMENT){g.table="chats";g.action=SQLITE_INSERT;}
        if(test==FORK_LATE){g.table="extension_forks";g.action=SQLITE_INSERT;}
    }else if(test==MOVE_ACTIVE||test==MOVE_GONE){
        g.input=json_tokener_parse("{\"op\":\"chats.update\",\"id\":\"parent\",\"field\":\"project\",\"value\":\"\"}");
    }else{
        g.input=json_tokener_parse("{\"op\":\"projects.remove\",\"id\":\"primary\",\"revision\":1,\"confirmed\":true}");
        put(g.input,"mode",test==ARCHIVE_REVISION?"archive":"delete");
#ifdef __APPLE__
        if(test==DELETE_RESERVED||test==DELETE_ROLLBACK){g.table="projects";g.action=SQLITE_DELETE;}
        if(test==DELETE_ROLLBACK)execute(s,"CREATE TRIGGER fail_delete AFTER DELETE ON projects BEGIN SELECT RAISE(ABORT,'test'); END");
#endif
    }
    pthread_t thread;
    assert(!pthread_create(&thread,NULL,operate,&g));
    assert(!pthread_mutex_lock(&g.mutex));
    while(!g.reached&&!g.finished)assert(!pthread_cond_wait(&g.changed,&g.mutex));
    assert(g.reached);
    int expected_success=0,passed=1;
#ifdef __APPLE__
    dc_chat_operation claim;
    int held=0;
#endif
    switch(test){
    case RELINK_EARLY:case RELINK_LATE:replace_folder(next);break;
    case RELINK_ACTIVE:case DELETE_ACTIVE:case MOVE_ACTIVE:
        execute(other,"UPDATE chats SET state=json_set(state,'$.active',json('true')) WHERE id='parent'");
        break;
    case FORK_OWNER:case DELETE_LEAVE:
        apply(other,json_tokener_parse("{\"op\":\"chats.update\",\"id\":\"parent\",\"field\":\"project\",\"value\":\"\"}"));
        break;
    case FORK_REVISION:case ARCHIVE_REVISION:apply(other,project_request(old,0));break;
    case FORK_BINDING:
        apply(other,json_tokener_parse("{\"op\":\"chats.update\",\"id\":\"parent\",\"field\":\"project\",\"value\":\"primary\"}"));
        break;
    case FORK_REPLACEMENT:case FORK_LATE:replace_folder(old);break;
    case DELETE_JOIN:assert(dc_add_chat(other,"joined","Joined",old));break;
    case DELETE_EPOCH:execute(other,"UPDATE trace_chat_epochs SET epoch='replacement' WHERE chat='parent'");break;
    case MOVE_GONE:assert(dc_delete_chat(other,"parent"));break;
#ifdef __APPLE__
    case DELETE_CLAIM:case DELETE_RESERVED:case DELETE_ROLLBACK:
        held=dc_chat_operation_begin(other,"parent",&claim);
        passed=held==(test==DELETE_CLAIM);
        expected_success=test==DELETE_RESERVED;
        break;
#endif
    default:assert(0);
    }
    assert(number(other,"SELECT COUNT(*) FROM projects WHERE id='primary'")==1);
    assert(number(other,"SELECT COUNT(*) FROM chats WHERE id='parent'")==(test!=MOVE_GONE));
    assert(number(other,"SELECT COUNT(*) FROM chats WHERE id='child'")==0);
    g.resume=1;
    assert(!pthread_cond_signal(&g.changed));
    assert(!pthread_mutex_unlock(&g.mutex));
    assert(!pthread_join(thread,NULL)&&g.finished);
    int succeeded=json_object_get_boolean(get(g.output,"ok"));
    passed=passed&&succeeded==expected_success&&sqlite3_get_autocommit(s->db);
    int revision=test==FORK_REVISION||test==ARCHIVE_REVISION?2:1;
    passed=passed&&number(s,"SELECT coalesce(max(revision),0) FROM projects")== (expected_success?0:revision);
    passed=passed&&number(s,"SELECT count(*) FROM chats")== (expected_success||test==MOVE_GONE?0:test==DELETE_JOIN?2:1);
    passed=passed&&number(s,"SELECT count(*) FROM chat_properties WHERE chat NOT IN(SELECT id FROM chats)")==0;
    passed=passed&&number(s,"SELECT count(*) FROM extension_forks")==0;
    passed=passed&&number(s,"SELECT count(*) FROM chat_properties WHERE chat='parent' AND project='primary'")==
           (expected_success||test==MOVE_GONE||test==DELETE_LEAVE||test==FORK_OWNER?0:1);
#ifdef __APPLE__
    if(held)dc_chat_operation_end(other,&claim);
    assert(dc_chat_operation_begin(other,"parent",&claim));
    dc_chat_operation_end(other,&claim);
#endif
    printf("%s %s observed=%s\n",passed?"PASS":"FAIL",names[test],succeeded?"commit":json_object_get_string(get(g.output,"error")));
    json_object_put(g.input);json_object_put(g.output);
    assert(!pthread_mutex_destroy(&g.mutex)&&!pthread_cond_destroy(&g.changed));
    dc_close(other);
    dc_close(s);
    assert(!chdir(".."));
    return passed;
}

int main(int argc,char **argv){
    assert(argc==2&&argv[1][0]=='/'&&!mkdir(argv[1],0700)&&!chdir(argv[1]));
    setbuf(stdout,NULL);
    int failed=0;
    for(int i=0;i<CASES;i++){
        alarm(20);
        if(!check_case((enum scenario)i))failed++;
        alarm(0);
    }
    return failed?1:0;
}
