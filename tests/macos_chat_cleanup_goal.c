/* 在真实写连接上建立目标，覆盖本轮结束至下一轮启动之间尚无 worker 的间隙。 */
#include <dunlin/desktop.h>
#include <dunlin/knowledge.h>
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef struct json_object J;
static J *reply(dc_store *s,const char *wire){
    char *raw=dc_workspace_request(s,wire);
    J *r=raw?json_tokener_parse(raw):NULL;dc_free(raw);
    if(!r||!json_object_get_boolean(json_object_object_get(r,"ok")))fprintf(stderr,"%s\n",json_object_to_json_string(r));
    assert(r&&json_object_get_boolean(json_object_object_get(r,"ok")));
    J *data=json_object_get(json_object_object_get(r,"data"));json_object_put(r);
    return data;
}
int main(int argc,char **argv){
    assert(argc==2);
    dc_store *s=dc_open(argv[1]);assert(s&&dc_bind_identity(s,"owner"));
    assert(dc_add_chat(s,"job","Active",""));
    const char *q="{\"op\":\"chats.cleanup.preview\",\"id\":\"job\",\"review\":true}";
    J *before=reply(s,q);
    assert(json_object_get_boolean(json_object_object_get(before,"canDelete")));
    J *goal=reply(s,"{\"op\":\"goal.create\",\"chat\":\"job\",\"objective\":\"Check state\",\"maxGoalRounds\":2}");
    assert(!strcmp("armed",json_object_get_string(json_object_object_get(goal,"activation"))));
    J *after=reply(s,q);
    assert(!json_object_get_boolean(json_object_object_get(after,"canDelete")));
    assert(strcmp(json_object_get_string(json_object_object_get(before,"review")),json_object_get_string(json_object_object_get(after,"review"))));
    assert(!dc_delete_reviewed_chat(s,"job",0,json_object_get_string(json_object_object_get(before,"review")),0));
    assert(!dc_delete_reviewed_chat(s,"job",0,json_object_get_string(json_object_object_get(after,"review")),0));
    json_object_put(goal);json_object_put(before);json_object_put(after);dc_close(s);
    puts("PASS armed goal blocked without an active worker, stale review rejected");
    return 0;
}
