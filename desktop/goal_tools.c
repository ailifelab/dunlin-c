#define _POSIX_C_SOURCE 200809L
#include "goal.h"
#include "schedules.h"
#include "internal.h"
#include "dunlin/compact/json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
enum { GOAL_READ, GOAL_CREATE, GOAL_UPDATE };
static const char *const names[]={"get_goal","create_goal","update_goal"};
static const char schemas[]=
    "[{\"type\":\"function\",\"function\":{\"name\":\"get_goal\",\"description\":\"Read the current session goal.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}}},"
    "{\"type\":\"function\",\"function\":{\"name\":\"create_goal\","
    "\"description\":\"Create a durable goal only when the current direct user requests one.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{\"objective\":{\"type\":\"string\"},"
    "\"max_goal_rounds\":{\"type\":\"integer\"}},\"required\":[\"objective\"],\"additionalProperties\":false}}},"
    "{\"type\":\"function\",\"function\":{\"name\":\"update_goal\","
    "\"description\":\"Update the exact goal ID and revision. Complete only when the objective is achieved; report a concrete blocker when progress cannot continue.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{\"goal_id\":{\"type\":\"string\"},"
    "\"revision\":{\"type\":\"integer\"},\"action\":{\"type\":\"string\",\"enum\":[\"edit\",\"pause\",\"resume\",\"complete\",\"blocked\"]},"
    "\"objective\":{\"type\":\"string\"},\"max_goal_rounds\":{\"type\":\"integer\"},\"blocked_reason\":{\"type\":\"string\"}},"
    "\"required\":[\"goal_id\",\"revision\",\"action\"],\"additionalProperties\":false}}}]";

static J *get(J *o,const char *key)
{
    J *v=NULL;
    if(o)json_object_object_get_ex(o,key,&v);
    return v;
}

static const char *text(J *v)
{
    if(!json_object_is_type(v,json_type_string))return NULL;
    const char *s=json_object_get_string(v);
    return strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;
}

static int kind(const char *name)
{
    for(int i=GOAL_READ;i<=GOAL_UPDATE;i++)if(!strcmp(name,names[i]))return i;
    return -1;
}

static J *schema(void *raw)
{
    dc_goal_tools *tools=raw;
    J *array=tools->base->schema(tools->base->ctx);
    J *extra=dunlin_json_parse(schemas,sizeof schemas-1);
    int ok=json_object_is_type(array,json_type_array)&&extra;
    for(int i=GOAL_READ;ok&&i<=GOAL_UPDATE;i++){
        J *item=json_object_get(json_object_array_get_idx(extra,(size_t)i));
        if(json_object_array_add(array,item)){json_object_put(item);ok=0;}
    }
    if(ok)ok=dc_schedule_tool_schemas(array);
    json_object_put(extra);
    if(!ok){json_object_put(array);return NULL;}
    return array;
}

#ifdef __APPLE__
/* 自动换轮不能成为重放授权。只认本目标同一修订、已有真实文件变更的同一
 * 完整调用。普通观察可重复，新版本仍须通过原工具的版本检查与逐动作审批。 */
static ah_status check_previous_write(dc_goal_tools *tools,const char *name,J *args,char *error,size_t size)
{
    const dc_goal_round *round=tools->round;
    if(!round||!round->after_context_boundary||!tools->autonomous)return AH_DONE;
    sqlite3_stmt *q=NULL;
    const char *sql="SELECT t.arguments FROM chat_goal_rounds r JOIN tool_records t "
        "ON t.chat=r.chat AND t.run=r.run WHERE r.chat=?1 AND r.goal=?2 AND r.revision=?3 AND r.round<?4 "
        "AND t.name=?5 AND t.historical=0 AND EXISTS(SELECT 1 FROM file_operations f "
        "WHERE f.chat=t.chat AND f.run=t.run AND f.call_id=t.call_id AND f.proposal=t.proposal AND f.state='applied')";
    if(sqlite3_prepare_v2(tools->store->db,sql,-1,&q,NULL)!=SQLITE_OK)return AH_FAILED;
    sqlite3_bind_text(q,1,tools->chat,-1,SQLITE_TRANSIENT);
    sqlite3_bind_text(q,2,round->id,-1,SQLITE_TRANSIENT);
    sqlite3_bind_int64(q,3,round->revision);sqlite3_bind_int64(q,4,round->number);
    sqlite3_bind_text(q,5,name,-1,SQLITE_TRANSIENT);
    int rc;
    while((rc=sqlite3_step(q))==SQLITE_ROW){
        const char *raw=(const char *)sqlite3_column_text(q,0);
        J *previous=raw?dunlin_json_parse(raw,(size_t)sqlite3_column_bytes(q,0)):NULL;
        if(!previous){rc=SQLITE_ERROR;break;}
        int same=json_object_equal(previous,args);
        json_object_put(previous);
        if(same)break;
    }
    sqlite3_finalize(q);
    if(rc==SQLITE_ROW){
        snprintf(error,size,"The same goal already applied this file change. Inspect the current version instead of replaying it.");
        return AH_TOOL_UNAVAILABLE;
    }
    return rc==SQLITE_DONE?AH_DONE:AH_FAILED;
}
#endif

static ah_status check(void *raw,const char *name,J *args,int *approval,int *effect,char *error,size_t size)
{
    dc_goal_tools *tools=raw;
    int tool=kind(name);
    if(tool<0){
        int schedule=dc_schedule_tool_index(name);
        if(schedule<0){
            ah_status result=tools->base->check(tools->base->ctx,name,args,approval,effect,error,size);
#ifdef __APPLE__
            if(result==AH_DONE&&*effect)return check_previous_write(tools,name,args,error,size);
#endif
            return result;
        }
        *approval=0;
        *effect=schedule!=DC_SCHEDULE_LIST;
        return AH_DONE;
    }
    *approval=0;
    *effect=tool!=GOAL_READ;
    return AH_DONE;
}

static int copy_field(J *from,const char *key,J *to,const char *alias)
{
    J *value=NULL;
    if(!json_object_object_get_ex(from,key,&value))return 1;
    json_object_get(value);
    if(!json_object_object_add(to,alias,value))return 1;
    json_object_put(value);
    return 0;
}

static int operation(J *request,J *args,int tool)
{
    if(!json_object_is_type(args,json_type_object))return 0;
    const char *op=tool==GOAL_READ?"goal.get":"goal.create";
    if(tool==GOAL_UPDATE){
        const char *action=text(get(args,"action"));
        if(!action)return 0;
        static const char *const actions[]={"edit","pause","resume","complete","blocked"};
        static const char *const operations[]={"goal.edit","goal.pause","goal.resume","goal.complete","goal.blocked"};
        op=NULL;
        for(size_t i=0;i<sizeof actions/sizeof actions[0];i++)
            if(!strcmp(actions[i],action)){op=operations[i];break;}
        if(!op||!get(args,"goal_id")||!get(args,"revision"))return 0;
    }
    json_object_object_foreach(args,key,value){
        if(tool!=GOAL_READ&&(!strcmp(key,"objective")||!strcmp(key,"max_goal_rounds"))){
            const char *alias=!strcmp(key,"max_goal_rounds")?"maxGoalRounds":key;
            if(!copy_field(args,key,request,alias))return 0;
        }else if(tool==GOAL_UPDATE&&(!strcmp(key,"goal_id")||!strcmp(key,"revision"))){
            if(!copy_field(args,key,request,!strcmp(key,"goal_id")?"id":key))return 0;
        }else if(tool==GOAL_UPDATE&&!strcmp(key,"action"))continue;
        else if(tool==GOAL_UPDATE&&!strcmp(key,"blocked_reason")&&!strcmp(op,"goal.blocked")){
            if(!text(value))return 0;
            J *reason=json_object_new_object();
            if(!reason)return 0;
            json_object_object_add(reason,"code",json_object_new_string("model-reported"));
            copy_field(args,key,reason,"message");
            json_object_object_add(request,"blockedReason",reason);
        }else return 0;
    }
    json_object_object_add(request,"op",json_object_new_string(op));
    return 1;
}

static ah_status call(void *raw,const char *name,J *args,const ah_hooks *hooks,size_t limit,
                      unsigned timeout,char **out)
{
    dc_goal_tools *tools=raw;
    int tool=kind(name);
    if(tool<0){
        int schedule=dc_schedule_tool_index(name);
        if(schedule<0)return tools->base->call(tools->base->ctx,name,args,hooks,limit,timeout,out);
        return dc_schedule_tool_call(tools->store,tools->chat,tools->run,schedule,args,hooks,limit,out);
    }
    *out=NULL;
    if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))return AH_CANCELLED;
    if(limit<64)return AH_BUDGET;
    J *request=json_object_new_object(),*reply=NULL;
    const char *error=NULL;
    if(!request)return AH_FAILED;
    if(!operation(request,args,tool))error="goal_invalid_request";
    else if(tool!=GOAL_READ&&((!tools->human_candidate&&!tools->autonomous)||!*tools->input_committed))
        error="goal_direct_user_required";
    else{
        json_object_object_add(request,"chat",json_object_new_string(tools->chat));
        reply=dc_goal_model_request(tools->store,request,tools->run,tools->autonomous,
            tool==GOAL_READ&&!tools->human_candidate&&!tools->autonomous,limit);
        if(!reply)error="goal_storage_error";
    }
    if(error){
        reply=json_object_new_object();
        if(reply)json_object_object_add(reply,"error",json_object_new_string(error));
    }
    if(reply){
        J *value=json_object_get_boolean(get(reply,"ok"))?get(reply,"data"):reply;
#ifdef __APPLE__
        /* 同一轮只能登记一个阻塞原因。补充后续步骤，不把登记回执当成终态，
         * 不改错误码，也不挤占小预算宿主原有的错误信息。 */
        const char *code=json_object_get_string(get(reply,"error"));
        if(tools->autonomous&&tool==GOAL_UPDATE&&code&&
           (!strcmp(code,"goal_blocker_needs_confirmation")||!strcmp(code,"goal_blocker_conflict"))){
            json_object_object_add(reply,"nextStep",json_object_new_string(
                "A blocker is already recorded for this round. Do not resubmit it now. "
                "Continue independent work or report remaining items. Recheck in the next round."));
            if(strlen(json_object_to_json_string_ext(reply,JSON_C_TO_STRING_PLAIN))>limit)
                json_object_object_del(reply,"nextStep");
        }
#endif
        if(value)*out=strdup(json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN));
    }
    json_object_put(reply);
    json_object_put(request);
    return *out?AH_DONE:(tool==GOAL_READ?AH_FAILED:AH_UNKNOWN);
}

ah_tool_service dc_goal_tool_adapter(dc_goal_tools *tools)
{
    return (ah_tool_service){tools,schema,check,call};
}
