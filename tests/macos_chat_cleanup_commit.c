/* 两个产品共用的实际删除回执。只在一次性身份根目录下创建测试记录。 */
#include <dunlin/desktop.h>
#include <dunlin/knowledge.h>
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
static void review(dc_store *store,const char *id,char out[65]){
    char q[256];
    snprintf(q,sizeof q,"{\"op\":\"chats.cleanup.preview\",\"id\":\"%s\",\"review\":true}",id);
    char *raw=dc_workspace_request(store,q);
    struct json_object *r=json_tokener_parse(raw);
    dc_free(raw);
    struct json_object *data=json_object_object_get(r,"data");
    assert(json_object_get_boolean(json_object_object_get(data,"canDelete")));
    const char *stamp=json_object_get_string(json_object_object_get(data,"review"));
    assert(stamp&&strlen(stamp)==64);
    memcpy(out,stamp,65);
    json_object_put(r);
}
static void put(const char *name){
    FILE *f=fopen(name,"wx");assert(f&&fputs("sentinel",f)>0&&fclose(f)==0);
}
int main(int argc,char **argv){
    assert(argc==2&&argv[1][0]=='/'&&!chdir(argv[1]));
    dc_store *s=dc_open(argv[1]);assert(s&&dc_bind_identity(s,"owner"));
    assert(!mkdir("changes",0700));
    put("changes/first.json");put("changes/second.json");
    assert(dc_add_chat(s,"first","One","")&&dc_add_chat(s,"second","Two",""));
    char a[65],b[65];review(s,"first",a);review(s,"second",b);
    assert(dc_clear_removed_chat_cache(s,"owner","first")==DC_CHAT_REMOVAL_UNKNOWN);
    assert(dc_commit_reviewed_chat(s,"other","first",0,a,0)==DC_CHAT_RETAINED);
    assert(dc_commit_reviewed_chat(s,"owner","first",0,NULL,0)==DC_CHAT_RETAINED);
    assert(dc_commit_reviewed_chat(s,"owner","first",0,b,0)==DC_CHAT_RETAINED);
    assert(dc_commit_reviewed_chat(s,"owner","first",0,a,1)==DC_CHAT_RETAINED);
    assert(dc_commit_reviewed_chat(s,"owner","first",0,a,2)==DC_CHAT_RETAINED);
    assert(dc_commit_reviewed_chat(s,"owner","../first",0,a,0)==DC_CHAT_RETAINED);
    assert(!access("changes/first.json",F_OK));
    assert(dc_rename_chat(s,"second","New"));
    assert(dc_commit_reviewed_chat(s,"owner","first",0,a,0)==DC_CHAT_REMOVED);
    assert(dc_commit_reviewed_chat(s,"owner","second",0,b,0)==DC_CHAT_RETAINED);
    assert(access("changes/first.json",F_OK)&&!access("changes/second.json",F_OK));
    review(s,"second",b);
    assert(!rename("changes","kept")&&!symlink("kept","changes"));
    assert(dc_commit_reviewed_chat(s,"owner","second",1,b,0)==DC_CHAT_CACHE_PENDING);
    assert(!access("kept/second.json",F_OK));
    assert(!unlink("changes")&&!rename("kept","changes"));
    assert(dc_clear_removed_chat_cache(s,"other","second")==DC_CHAT_REMOVAL_UNKNOWN);
    assert(!access("changes/second.json",F_OK));
    assert(dc_clear_removed_chat_cache(s,"owner","second")==DC_CHAT_REMOVED);
    assert(access("changes/second.json",F_OK));
    assert(dc_add_chat(s,"first","Recreated",""));
    put("changes/first.json");
    assert(dc_commit_reviewed_chat(s,"owner","first",0,a,0)==DC_CHAT_RETAINED);
    assert(!access("changes/first.json",F_OK));
    dc_close(s);
    puts("PASS partial commit, scoped review, foreign identity, stale and reused ID, stopped mode, cache redirect and verified retry");
}
