#define _POSIX_C_SOURCE 200809L
#include "dunlin/agent_progress.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
typedef struct json_object J;
static J *parse(const char *s){return dunlin_json_parse(s,strlen(s));}
static J *get(J *o,const char *k){J *v=NULL;json_object_object_get_ex(o,k,&v);return v;}
static J *base_schema(void *ctx){return json_object_new_array();}
static int calls;
static ah_status base_check(void *ctx,const char *n,J *args,int *a,int *e,char *err,size_t cap){*a=1;*e=1;return AH_DONE;}
static ah_status base_call(void *ctx,const char *n,J *args,const ah_hooks *h,size_t limit,unsigned ms,char **out){calls++;*out=strdup("base result");return AH_DONE;}
static int cancelled(void *ctx){return 1;}
static void bad(const char *s){J *a=parse(s),*r=dl_agent_progress_normalize(a,0,4096,NULL,0);assert(!r);json_object_put(a);}
static void append(J *messages,const char *role,const char *content,const char *id){J *m=json_object_new_object();json_object_object_add(m,"role",json_object_new_string(role));json_object_object_add(m,"content",json_object_new_string(content));if(id)json_object_object_add(m,"tool_call_id",json_object_new_string(id));json_object_array_add(messages,m);}
static void propose(J *messages,const char *id,const char *args){J *m=parse("{\"role\":\"assistant\",\"tool_calls\":[{\"type\":\"function\",\"function\":{\"name\":\"todo_write\"}}]}");J *c=json_object_array_get_idx(get(m,"tool_calls"),0);json_object_object_add(c,"id",json_object_new_string(id));json_object_object_add(get(c,"function"),"arguments",json_object_new_string(args));json_object_array_add(messages,m);}
static void replay_boundaries(J *value,const char *plan)
{
    const char *result=json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN);
    J *messages=json_object_new_array();
    append(messages,"user","first",NULL);
    propose(messages,"id",plan);
    append(messages,"tool",result,"id");
    for(int i=0;i<24;i++){
        append(messages,"user","later",NULL);
        propose(messages,"id",plan);
        append(messages,"tool",result,"id");
    }
    propose(messages,"late",plan);
    append(messages,"user","last",NULL);
    append(messages,"tool",result,"late");
    propose(messages,"id",plan);
    propose(messages,"id","{}");
    append(messages,"tool",result,"id");
    propose(messages,"retry",plan);
    append(messages,"tool","not JSON","retry");
    append(messages,"tool",result,"retry");
    /* A valid JSON prefix followed by a NUL is not a complete proposal
     * or result. The first result consumes the pending call either way. */
    propose(messages,"nul-args",plan);
    J *msg=json_object_array_get_idx(messages,84);
    J *call=json_object_array_get_idx(get(msg,"tool_calls"),0);
    json_object_object_add(get(call,"function"),"arguments",json_object_new_string_len(plan,(int)strlen(plan)+1));
    append(messages,"tool",result,"nul-args");
    propose(messages,"nul-result",plan);
    append(messages,"tool",result,"nul-result");
    msg=json_object_array_get_idx(messages,87);
    json_object_object_add(msg,"content",json_object_new_string_len(result,(int)strlen(result)+1));
    append(messages,"tool",result,"nul-result");
    J *view=dl_agent_progress_project(messages,INT64_MAX);
    assert(view&&json_object_get_boolean(get(view,"hasHistory")));
    assert(json_object_get_int64(get(view,"sourceSequence"))==-1);
    assert(!json_object_array_length(get(view,"todos")));
    json_object_put(view);
    view=dl_agent_progress_project(messages,75);
    assert(json_object_get_int64(get(view,"sourceSequence"))==74);
    json_object_put(view);
    propose(messages,"current",plan);
    append(messages,"user","mail",NULL);
    json_object_object_add(json_object_array_get_idx(messages,90),AH_STEP_INPUT_MESSAGE_KEY,json_object_new_boolean(1));
    append(messages,"user","context",NULL);
    json_object_object_add(json_object_array_get_idx(messages,91),AH_TOOL_CONTEXT_MESSAGE_KEY,json_object_new_boolean(1));
    append(messages,"tool",result,"current");
    view=dl_agent_progress_project(messages,INT64_MAX);
    J *page=dl_agent_progress_history(messages,INT64_MAX,2);
    json_object_put(messages);
    assert(json_object_get_int64(get(view,"sourceSequence"))==92);
    assert(json_object_equal(get(view,"todos"),get(value,"todos")));
    J *rows=get(page,"items"),*first=json_object_array_get_idx(rows,0);
    assert(json_object_array_length(rows)==2);
    assert(json_object_get_int64(get(first,"turnSequence"))==76);
    assert(json_object_get_int64(get(first,"proposalSequence"))==89);
    assert(json_object_get_int64(get(page,"nextBefore"))==76);
    assert(json_object_equal(get(first,"snapshot"),value));
    json_object_put(view);
    json_object_put(page);
}

static void history_and_mail(J *snapshot_value,const char *plan){
 J *messages=json_object_new_array();
 append(messages,"user","initial user prompt",NULL);
 propose(messages,"owned",plan);
 const char *result=json_object_to_json_string_ext(snapshot_value,JSON_C_TO_STRING_PLAIN);
 append(messages,"tool",result,"owned");
 append(messages,"user","mid-round inbox",NULL);
 json_object_object_add(json_object_array_get_idx(messages,3),AH_STEP_INPUT_MESSAGE_KEY,json_object_new_boolean(1));
 append(messages,"user","tool context",NULL);
 json_object_object_add(json_object_array_get_idx(messages,4),AH_TOOL_CONTEXT_MESSAGE_KEY,json_object_new_boolean(1));
 J *view=dl_agent_progress_project(messages,4);
 assert(json_object_get_int64(get(view,"sourceSequence"))==2);
 assert(json_object_get_boolean(get(view,"hasHistory")));
 json_object_put(view);
 /* Repeating the exact plan records its origin without claiming changes. */
 propose(messages,"owned",plan);
 append(messages,"tool",result,"owned");
 append(messages,"user","next turn",NULL);
 view=dl_agent_progress_project(messages,INT64_MAX);
 assert(!json_object_array_length(get(view,"todos"))&&json_object_get_boolean(get(view,"hasHistory")));
 json_object_put(view);
 J *page=dl_agent_progress_history(messages,INT64_MAX,2),*rows=get(page,"items");
 assert(json_object_array_length(rows)==2&&json_object_get_int64(get(page,"nextBefore"))==6);
 J *row=json_object_array_get_idx(rows,0);
 assert(!strcmp(json_object_get_string(get(row,"kind")),"turnStart"));
 assert(json_object_get_int64(get(row,"turnSequence"))==7);
 row=json_object_array_get_idx(rows,1);
 assert(!json_object_get_boolean(get(row,"changed")));
 assert(json_object_get_int64(get(row,"proposalSequence"))==5&&json_object_get_int64(get(row,"turnSequence"))==0);
 json_object_put(page);
 page=dl_agent_progress_history(messages,6,2);rows=get(page,"items");
 assert(json_object_array_length(rows)==1&&!get(page,"nextBefore"));
 row=json_object_array_get_idx(rows,0);
 assert(json_object_get_boolean(get(row,"changed")));
 assert(json_object_get_int64(get(row,"sourceSequence"))==2&&json_object_get_int64(get(row,"proposalSequence"))==1);
 assert(!strcmp(json_object_get_string(get(row,"callID")),"owned"));
 json_object_put(page);
 assert(!dl_agent_progress_history(messages,0,2)&&!dl_agent_progress_history(messages,6,21));
 json_object_put(messages);
 puts("PASS independent host: immutable Todo history, scoped tool provenance, pagination, mid-step inputs and real turn reset");
}
static void large_progress(void)
{
    J *input=parse("{\"todos\":[]}");
    J *rows=get(input,"todos");
    for(int i=511;i>=0;i--){
        char label[32];
        snprintf(label,sizeof label," item %03d ",i);
        J *row=parse("{\"status\":\"pending\"}");
        assert(!json_object_object_add(row,"content",json_object_new_string(label)));
        assert(!json_object_array_add(rows,row));
    }
    J *result=dl_agent_progress_normalize(input,0,65536,NULL,0);
    assert(result&&json_object_get_int(get(get(result,"counts"),"pending"))==512);
    J *list=get(result,"todos");
    for(int i=0;i<512;i++){
        char label[32];
        snprintf(label,sizeof label,"item %03d",511-i);
        assert(!strcmp(label,json_object_get_string(get(json_object_array_get_idx(list,i),"content"))));
    }
    json_object_put(result);
    assert(!json_object_array_add(rows,parse("{\"content\":\"item 511\",\"status\":\"completed\"}")));
    assert(!dl_agent_progress_normalize(input,0,65536,NULL,0));
    json_object_put(input);
}
static void admission(ah_tool_service *tools,J *input,J *expected)
{
    char error[256],*wire=NULL;
    int approval=1,effect=1;
    J *copy=NULL;
    assert(!json_object_deep_copy(input,&copy,NULL));
    assert(tools->check(tools->ctx,"todo_write",copy,&approval,&effect,error,sizeof error)==AH_DONE);
    assert(!approval&&!effect&&!*error);
    const char *text=json_object_to_json_string_ext(expected,JSON_C_TO_STRING_PLAIN);
    size_t limit=strlen(text);
    assert(tools->call(tools->ctx,"todo_write",copy,NULL,limit,100,&wire)==AH_DONE);
    assert(!strcmp(wire,text));
    free(wire);
    assert(tools->call(tools->ctx,"todo_write",copy,NULL,limit-1,100,&wire)==AH_FAILED);
    free(wire);
    assert(json_object_equal(input,copy));
    /* A successful preflight must not authorize different arguments. */
    J *rows=get(copy,"todos");
    assert(!json_object_array_add(rows,parse("{\"content\":\" inspect environment \",\"status\":\"pending\"}")));
    assert(tools->call(tools->ctx,"todo_write",copy,NULL,4096,100,&wire)==AH_FAILED);
    free(wire);
    assert(tools->check(tools->ctx,"todo_write",copy,&approval,&effect,error,sizeof error)==AH_INVALID_ARGUMENTS);
    assert(*error&&!approval&&!effect);
    json_object_put(copy);
}
static void trimmed_labels(ah_tool_service *tools)
{
    /* Equal prefixes and different trailing UTF-8 whitespace must not
     * change comparison length or mutate the caller's strings. */
    const char *values[]={" \t🐦　", "🐦a", "　🐦 ab ", "🐦 b", "a🐦", "a🐦b", "a中", "a"};
    const char *clean[]={"🐦","🐦a","🐦 ab","🐦 b","a🐦","a🐦b","a中","a"};
    J *args=parse("{\"todos\":[]}"), *rows=get(args,"todos");
    char error[256];
    int approval,effect;
    for(size_t i=0;i<sizeof values/sizeof values[0];i++){
        J *row=parse("{\"status\":\"pending\"}");
        assert(!json_object_object_add(row,"content",json_object_new_string(values[i])));
        assert(!json_object_array_add(rows,row));
        assert(tools->check(tools->ctx,"todo_write",args,&approval,&effect,error,sizeof error)==AH_DONE);
        assert(!approval&&!effect&&!*error);
    }
    J *snapshot=dl_agent_progress_normalize(args,0,4096,NULL,0);
    assert(snapshot);
    J *duplicate=parse("{\"status\":\"completed\"}");
    assert(!json_object_array_add(rows,duplicate));
    for(size_t i=0;i<sizeof clean/sizeof clean[0];i++){
        char text[64];
        snprintf(text,sizeof text,"　%s\t ",clean[i]);
        assert(!json_object_object_add(duplicate,"content",json_object_new_string(text)));
        assert(tools->check(tools->ctx,"todo_write",args,&approval,&effect,error,sizeof error)==AH_INVALID_ARGUMENTS);
        assert(!approval&&!effect&&*error);
        assert(!dl_agent_progress_normalize(args,0,4096,NULL,0));
        assert(!strcmp(json_object_get_string(get(json_object_array_get_idx(rows,i),"content")),values[i]));
    }
    json_object_put(args);
    for(size_t i=0;i<sizeof clean/sizeof clean[0];i++)
        assert(!strcmp(json_object_get_string(get(json_object_array_get_idx(get(snapshot,"todos"),i),"content")),clean[i]));
    json_object_put(snapshot);
}
static void shuffled_progress(void)
{
    J *args=parse("{\"todos\":[]}");
    J *rows=get(args,"todos");
    for(int i=0;i<127;i++){
        char label[32];
        snprintf(label,sizeof label," %d ",(37*i)%127);
        J *row=parse("{\"status\":\"pending\"}");
        assert(!json_object_object_add(row,"content",json_object_new_string(label)));
        assert(!json_object_array_add(rows,row));
        J *valid=dl_agent_progress_normalize(args,0,65536,NULL,0);
        assert(valid);
        json_object_put(valid);
    }
    for(int i=0;i<127;i++){
        char label[32];
        snprintf(label,sizeof label,"　%d　",i);
        J *duplicate=parse("{\"status\":\"completed\"}");
        assert(!json_object_object_add(duplicate,"content",json_object_new_string(label)));
        assert(!json_object_array_put_idx(rows,127,duplicate));
        assert(!dl_agent_progress_normalize(args,0,65536,NULL,0));
    }
    json_object_put(args);
}
/* Compare strict approval with the former normalize-and-compare path.
 * Key order is irrelevant, while a byte trimmed from content is not. */
static void canonical_progress(void)
{
    const char *cases[]={
        "{\"todos\":[]}",
        "{\"todos\":[{\"status\":\"pending\",\"content\":\"中/文\\nlabel\"}]}",
        "{\"todos\":[{\"content\":\"　a\",\"status\":\"pending\"}]}",
        "{\"todos\":[{\"content\":\"a\\u00a0\",\"status\":\"pending\"}]}",
        "{\"todos\":[{\"content\":\"a\\u0000b\",\"status\":\"pending\"}]}",
        "{\"todos\":[{\"content\":\"a\",\"status\":\"in_progress\"},{\"content\":\"b\",\"status\":\"in_progress\"}]}",
        "{\"todos\":[{\"content\":\"a\",\"status\":\"pending\"},{\"content\":\"a\",\"status\":\"completed\"}]}",
        "{\"todos\":[],\"extra\":true}"
    };
    for(size_t i=0;i<sizeof cases/sizeof *cases;i++){
        J *args=json_tokener_parse(cases[i]),*copy=NULL;
        assert(args&&!json_object_deep_copy(args,&copy,NULL));
        if(i==4)assert(json_object_get_string_len(get(json_object_array_get_idx(get(args,"todos"),0),"content"))==3);
        for(int parallel=0;parallel<2;parallel++){
            J *value=dl_agent_progress_normalize(args,parallel,SIZE_MAX,NULL,0);
            int exact=value&&json_object_equal(get(value,"todos"),get(args,"todos"));
            assert(exact==(i<2||(i==5&&parallel)));
            size_t n=value?strlen(json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN)):1;
            assert(dl_agent_progress_is_canonical(args,parallel,SIZE_MAX)==exact);
            assert(dl_agent_progress_is_canonical(args,parallel,n)==exact);
            assert(!dl_agent_progress_is_canonical(args,parallel,n-1));
            json_object_put(value);
        }
        assert(json_object_equal(args,copy));
        json_object_put(args);
        json_object_put(copy);
    }
}
static void invalid_fields(void)
{
    J *args=parse("{\"todos\":[{\"content\":\"work\",\"status\":\"in_progress\"}]}");
    assert(args && dl_agent_progress_is_canonical(args,0,SIZE_MAX));
    J *row=json_object_array_get_idx(get(args,"todos"),0);
    const char *keys[]={"content","status"};
    for(size_t i=0;i<2;i++){
        J *saved=json_object_get(get(row,keys[i]));
        J *bad_values[]={json_object_new_string_len("pending\0X",9),
                         json_object_new_string_len("\xc0\x80",2),json_object_new_int(1)};
        for(size_t j=0;j<sizeof bad_values/sizeof bad_values[0];j++){
            assert(bad_values[j] && !json_object_object_add(row,keys[i],bad_values[j]));
            assert(!dl_agent_progress_normalize(args,0,SIZE_MAX,NULL,0));
            assert(!dl_agent_progress_is_canonical(args,1,SIZE_MAX));
        }
        assert(!json_object_object_add(row,keys[i],saved));
        assert(dl_agent_progress_is_canonical(args,0,SIZE_MAX));
    }
    json_object_put(args);
}

int main(void){
 invalid_fields();
 canonical_progress();
 shuffled_progress();
 large_progress();
 const char *plan="{\"todos\":[{\"content\":\"　inspect environment \",\"status\":\"in_progress\"},{\"content\":\"verify python3\",\"status\":\"pending\"}]}";
 J *a=parse(plan),*v=dl_agent_progress_normalize(a,0,4096,NULL,0);assert(v);assert(!strcmp(json_object_get_string(get(json_object_array_get_idx(get(v,"todos"),0),"content")),"inspect environment"));
 bad("{}");bad("{\"todos\":null}");bad("{\"todos\":[],\"extra\":1}");bad("{\"todos\":[{\"content\":\" \",\"status\":\"pending\"}]}");bad("{\"todos\":[{\"content\":\"x\",\"status\":\"blocked\"}]}");bad("{\"todos\":[{\"content\":\"x\",\"status\":\"pending\",\"extra\":true}]}");bad("{\"todos\":[{\"content\":\"x\\u0000y\",\"status\":\"pending\"}]}");bad("{\"todos\":[{\"content\":\"x\",\"status\":\"pending\"},{\"content\":\" x \",\"status\":\"completed\"}]}");
 history_and_mail(v,plan);
 replay_boundaries(v,plan);
 const char *parallel="{\"todos\":[{\"content\":\"a\",\"status\":\"in_progress\"},{\"content\":\"b\",\"status\":\"in_progress\"}]}";bad(parallel);J *b=parse(parallel),*r=dl_agent_progress_normalize(b,1,4096,NULL,0);assert(r);json_object_put(b);json_object_put(r);assert(!dl_agent_progress_normalize(a,0,20,NULL,0));
 ah_tool_service base={NULL,base_schema,base_check,base_call},tools={0};assert(!dl_agent_progress_open(&base,"",0,&tools));assert(dl_agent_progress_open(&base,"injected-host/session",0,&tools));ah_tool_service collision={0};assert(!dl_agent_progress_open(&tools,"other",0,&collision));J *schemas=tools.schema(tools.ctx);assert(json_object_array_length(schemas)==1);json_object_put(schemas);
 admission(&tools,a,v);
 trimmed_labels(&tools);
 int approval=-1,effect=-1;char err[512],*out=NULL;assert(tools.check(tools.ctx,"todo_write",a,&approval,&effect,err,sizeof err)==AH_DONE);assert(!approval&&!effect);assert(tools.call(tools.ctx,"todo_write",a,NULL,4096,100,&out)==AH_DONE);assert(!calls);free(out);out=NULL;ah_hooks h={.cancelled=cancelled};assert(tools.call(tools.ctx,"todo_write",a,&h,4096,100,&out)==AH_CANCELLED&&!out);assert(tools.check(tools.ctx,"exec",a,&approval,&effect,err,sizeof err)==AH_DONE&&approval&&effect);assert(tools.call(tools.ctx,"exec",a,NULL,4096,100,&out)==AH_DONE&&calls==1);free(out);
 J *messages=json_object_new_array();append(messages,"user","check environment and python",NULL);propose(messages,"progress1",plan);r=dl_agent_progress_project(messages,INT64_MAX);assert(json_object_array_length(get(r,"todos"))==0);json_object_put(r);append(messages,"tool",json_object_to_json_string_ext(v,JSON_C_TO_STRING_PLAIN),"wrong-id");r=dl_agent_progress_project(messages,INT64_MAX);assert(json_object_array_length(get(r,"todos"))==0);json_object_put(r);append(messages,"tool",json_object_to_json_string_ext(v,JSON_C_TO_STRING_PLAIN),"progress1");r=dl_agent_progress_project(messages,INT64_MAX);assert(json_object_array_length(get(r,"todos"))==2);assert(json_object_get_int64(get(r,"sourceSequence"))==3);json_object_put(r);
 propose(messages,"bad-update","{\"todos\":[{\"content\":\"x\",\"status\":\"pending\"}]}");append(messages,"tool","cancelled","bad-update");append(messages,"assistant","Blocked: execution not approved; inspection remains unfinished.",NULL);r=dl_agent_progress_project(messages,INT64_MAX);assert(json_object_get_int(get(get(r,"counts"),"inProgress"))==1&&json_object_get_int(get(get(r,"counts"),"completed"))==0);json_object_put(r);
 const char *saved=json_object_to_json_string_ext(messages,JSON_C_TO_STRING_PLAIN);J *reopened=parse(saved);r=dl_agent_progress_project(reopened,INT64_MAX);assert(json_object_array_length(get(r,"todos"))==2);json_object_put(r);json_object_put(reopened);
 r=dl_agent_progress_project(messages,2);assert(json_object_array_length(get(r,"todos"))==0);json_object_put(r);append(messages,"user","simple new turn",NULL);r=dl_agent_progress_project(messages,INT64_MAX);assert(json_object_array_length(get(r,"todos"))==0);json_object_put(r);propose(messages,"clear","{\"todos\":[]}");append(messages,"tool","{\"todos\":[],\"counts\":{\"pending\":0,\"inProgress\":0,\"completed\":0}}","clear");r=dl_agent_progress_project(messages,INT64_MAX);assert(json_object_array_length(get(r,"todos"))==0&&json_object_get_int64(get(r,"sourceSequence"))==9);json_object_put(r);
 J *other=json_object_new_array();r=dl_agent_progress_project(other,INT64_MAX);assert(json_object_array_length(get(r,"todos"))==0);json_object_put(r);json_object_put(other);json_object_put(messages);json_object_put(v);json_object_put(a);dl_agent_progress_close(&tools);assert(!tools.ctx);puts("PASS independent C host: strict task lists, Unicode trim, explicit parallel policy, metadata has no effects, base approvals forwarded, cancellation, collision rejection, committed paired snapshots, invalid/cancelled updates retained, cursor/reopen/turn/session isolation");return 0;
}
