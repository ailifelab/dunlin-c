/* 默认命令面需要真实签名助手才能进入审批。该宿主只允许一个固定的回环委派，
 * 每条命令一律拒绝；撤回用例还须命中当前动作的专属授权。 */
#include "dunlin/desktop.h"
#include "dunlin/grant_cancellation.h"
#include <assert.h>
#include <json-c/json.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
typedef struct {
    sqlite3 *reader;
    dl_grant_cancellation *active,*foreign;
    J *origin,*audit;
    int cancel;
} probe;

static const char *field(J *value,const char *key){
    const char *text=json_object_get_string(json_object_object_get(value,key));
    assert(text);
    return text;
}
static void event(void *raw,const char *name,const char *payload){
    probe *host=raw;
    if(strcmp(name,"agent.approval"))return;
    assert(!host->origin);
    host->origin=json_tokener_parse(payload);
    assert(host->origin&&!strcmp(field(host->origin,"project"),"fixture"));
}
static int approve(void *raw,const char *name,const char *args){
    probe *host=raw;
    assert(host->origin&&args);
    sqlite3_stmt *q=NULL;
    const char *sql="SELECT g.id,j.id,j.task,j.generation,t.call_id FROM grant_records g "
        "JOIN tool_records t ON t.grant_id=g.id AND t.chat=g.chat AND t.arguments=g.args AND t.name=g.tool "
        "JOIN agent_jobs j ON j.chat=g.chat WHERE g.status='awaiting' AND g.chat=? AND g.tool=? AND g.args=?";
    assert(sqlite3_prepare_v2(host->reader,sql,-1,&q,NULL)==SQLITE_OK);
    assert(sqlite3_bind_text(q,1,field(host->origin,"chat"),-1,SQLITE_STATIC)==SQLITE_OK);
    assert(sqlite3_bind_text(q,2,name,-1,SQLITE_STATIC)==SQLITE_OK);
    assert(sqlite3_bind_text(q,3,args,-1,SQLITE_STATIC)==SQLITE_OK);
    assert(sqlite3_step(q)==SQLITE_ROW);
    sqlite3_int64 id=sqlite3_column_int64(q,0);
    assert(id>0&&!strcmp((const char *)sqlite3_column_text(q,1),field(host->origin,"job")));
    assert(!strcmp((const char *)sqlite3_column_text(q,2),field(host->origin,"task")));
    assert(sqlite3_column_int64(q,3)==json_object_get_int64(json_object_object_get(host->origin,"generation")));
    const char *call=(const char *)sqlite3_column_text(q,4);
    assert(call&&!strncmp(call,"fixed-",6)&&!strcmp(call+6,name));
    assert(sqlite3_step(q)==SQLITE_DONE);
    sqlite3_finalize(q);
    assert(!dl_grant_cancellation_request(host->foreign,(uint64_t)id));
    J *row=json_object_new_array();
    json_object_array_add(row,json_object_new_string(name));
    json_object_array_add(row,json_tokener_parse(args));
    json_object_array_add(row,json_object_new_int64(id));
    json_object_array_add(row,host->origin);
    json_object_array_add(host->audit,row);
    int parent=!strcmp(field(host->origin,"job"),"root");
    host->origin=NULL;
    if(!strcmp(name,"delegate_agent"))
        return parent&&json_object_array_length(host->audit)==1&&
            !strcmp(args,"{\"task\": \"owned child\", \"profile\": \"child\", \"revision\": 1}");
    assert(!strcmp(name,"shell")&&!strcmp(args,"{\"command\": \"printf owned > shell-receipt.txt\"}"));
    if(host->cancel)assert(dl_grant_cancellation_request(host->active,(uint64_t)id)==1);
    return 0;
}
int main(int argc,char **argv){
    if(argc!=4||!strstr(argv[1],"/build/"))return 2;
    J *config=json_tokener_parse(argv[2]);
    assert(config&&!strcmp(field(config,"model"),"parent")&&!strcmp(field(config,"desktop_tools"),"ask"));
    assert(!strncmp(field(config,"base_url"),"http://127.0.0.1:",17));
    assert(!json_object_object_get(config,"desktop_file_profile"));
    json_object_put(config);
    probe host={.active=dl_grant_cancellation_open(),.foreign=dl_grant_cancellation_open(),
                .audit=json_object_new_array(),.cancel=!strcmp(argv[3],"cancel")};
    dc_store *store=dc_open(argv[1]);
    assert(store&&host.active&&host.foreign&&dc_set_grant_cancellation(store,host.active));
    char file[4096];
    assert(snprintf(file,sizeof file,"%s/conversations.sqlite",argv[1])<(int)sizeof file);
    assert(sqlite3_open_v2(file,&host.reader,SQLITE_OPEN_READONLY,NULL)==SQLITE_OK);
    dc_hooks hooks={.user=&host,.event=event,.approve=approve};
    char *reply=dc_agent_execute(store,"root",argv[2],"",&hooks);
    assert(reply&&!host.origin);
    for(size_t i=0;i<json_object_array_length(host.audit);i++){
        J *row=json_object_array_get_idx(host.audit,i);
        assert(!dl_grant_cancellation_request(host.active,json_object_get_uint64(json_object_array_get_idx(row,2))));
    }
    J *out=json_object_new_object();
    json_object_object_add(out,"result",json_tokener_parse(reply));
    json_object_object_add(out,"audit",host.audit);
    puts(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN));
    json_object_put(out);
    dc_free(reply);
    sqlite3_close(host.reader);
    dc_close(store);
    dl_grant_cancellation_close(host.active);
    dl_grant_cancellation_close(host.foreign);
    return 0;
}
