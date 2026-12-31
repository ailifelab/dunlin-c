#define _POSIX_C_SOURCE 200809L
#include "schedules.h"
#include "agents.h"
#include "goal.h"
#include "internal.h"
#include "../modules/json_fields.h"
#include "dunlin/compact/json.h"
#include "dunlin/schedule_posix_zone.h"
#include "dunlin/schedule_zone_name.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SCHEDULE_ZONE_ROOT "/usr/share/zoneinfo"
#define SCHEDULE_PROMPT_MAX 65536
#define SCHEDULE_CATALOG_PAGE_SIZE 64

typedef struct json_object J;

static dl_schedule_scope scope(const char *chat) { return (dl_schedule_scope){"local",chat}; }

static int integer(J *o,const char *key,int64_t *out)
{
    J *value=get(o,key);
    if(!json_object_is_type(value,json_type_int)||json_object_get_uint64(value)>INT64_MAX)return 0;
    *out=json_object_get_int64(value);
    return 1;
}

static int valid(const char *id)
{
    if(!id)return 0;
    size_t n=strspn(id,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_");
    return n>0&&n<=64&&!id[n];
}

static J *reply(const char *error,J *data)
{
    J *out=json_object_new_object();
    if(!out){json_object_put(data);return NULL;}
    json_object_object_add(out,"ok",json_object_new_boolean(error==NULL));
    if(error)json_object_object_add(out,"error",json_object_new_string(error));
    if(data)json_object_object_add(out,"data",data);
    return out;
}

int dc_schedules_initialize(dc_store *s)
{
    /* Older owners could retain the interval flag when retiming a rule to "at".
     * Repair the flag under the owner lease, retaining the target and revision. */
    return dl_schedule_store_schema(s->db)==DL_SCHEDULE_STORE_OK&&
        sqlite3_exec(s->db,"CREATE TRIGGER IF NOT EXISTS session_schedule_chat_delete "
            "AFTER DELETE ON chats BEGIN "
            "DELETE FROM session_schedule_receipts WHERE identity='local' AND session=OLD.id;"
            "DELETE FROM session_schedules WHERE identity='local' AND session=OLD.id;END;"
            "CREATE INDEX IF NOT EXISTS session_schedule_catalog"
            " ON session_schedules(session,target_ms,id) WHERE identity='local' AND state=1;"
            "CREATE INDEX IF NOT EXISTS session_schedule_paused"
            " ON session_schedules(session,target_ms,id) WHERE identity='local' AND state=4;"
            "CREATE INDEX IF NOT EXISTS session_schedule_history"
            " ON session_schedule_receipts(session,decision_ms,id,revision,occurrence_ms) WHERE identity='local';"
            "UPDATE session_schedules SET recurring=0 WHERE identity='local' AND recurring=1"
            " AND CASE WHEN json_valid(rule) THEN json_extract(rule,'$.kind') END='at';",
            NULL,NULL,NULL)==SQLITE_OK&&
        dl_schedule_store_recover(s->db,"local")==DL_SCHEDULE_STORE_OK;
}

/* The workspace operation is scoped to the current leased identity and the
 * client's root chat. The request has no owner/principal override. */
static int controlled_chat(dc_store *s,const char *chat)
{
    sqlite3_stmt *q=NULL;
    const char *sql="SELECT 1 FROM chats c JOIN chat_properties p ON p.chat=c.id"
        " WHERE c.id=?1 AND p.archived=0"
        " AND NOT EXISTS(SELECT 1 FROM agent_jobs WHERE chat=?1 AND parent<>'')"
        " AND NOT EXISTS(SELECT 1 FROM extension_agent_sessions WHERE chat=?1 AND parent<>'')";
    int ok=sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)==SQLITE_OK&&
        sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT)==SQLITE_OK&&sqlite3_step(q)==SQLITE_ROW;
    sqlite3_finalize(q);
    return ok;
}

static int64_t wall_clock(void)
{
    struct timespec now;
    if(timespec_get(&now,TIME_UTC)!=TIME_UTC||now.tv_sec<1||
       (uint64_t)now.tv_sec>(uint64_t)DL_SCHEDULE_MAX_MS/1000)return -1;
    return (int64_t)now.tv_sec*1000+now.tv_nsec/1000000;
}

/* Reuse the same timing resolver for new rules and persisted recurring
 * occurrences. A one-shot always uses the previously committed UTC instant. */
static dl_schedule_status timing(J *rule,int64_t now,const dl_schedule_record *stored,
    dl_schedule_occurrence *out,int *recurring)
{
    const char *kind=str(rule,"kind");
    if(!kind)return DL_SCHEDULE_INVALID;
    size_t fields=json_object_object_length(rule);
    int64_t value=0;
    if(!strcmp(kind,"at")){
        *recurring=0;
        if(stored)return dl_schedule_due(DL_SCHEDULE_AT,0,stored->target_ms,now,out);
        if(fields==2&&integer(rule,"utcMs",&value))
            return dl_schedule_first(DL_SCHEDULE_AT,value,now,&out->occurrence_ms);
        if(fields!=4)return DL_SCHEDULE_INVALID;
        const char *name=str(rule,"timeZone");
        dl_schedule_posix_zone *owner=dl_schedule_posix_zone_open(SCHEDULE_ZONE_ROOT,name);
        if(!owner)return DL_SCHEDULE_INVALID;
        dl_schedule_zone zone=dl_schedule_posix_zone_callbacks(owner);
        dl_schedule_status status=dl_schedule_local_at(&zone,str(rule,"date"),str(rule,"time"),
                                                       now,&out->occurrence_ms);
        dl_schedule_posix_zone_close(owner);
        return status;
    }
    if(!strcmp(kind,"every")||!strcmp(kind,"after")){
        const int repeats=!strcmp(kind,"every");
        if(fields!=2||!integer(rule,"seconds",&value))return DL_SCHEDULE_INVALID;
        const dl_schedule_kind type=repeats?DL_SCHEDULE_EVERY:DL_SCHEDULE_AFTER;
        *recurring=repeats;
        if(stored)return dl_schedule_due(type,repeats?value:0,stored->target_ms,now,out);
        return dl_schedule_first(type,value,now,&out->occurrence_ms);
    }
    dl_schedule_calendar calendar;
    dl_schedule_status status;
    if(!strcmp(kind,"cron")){
        if(fields!=3)return DL_SCHEDULE_INVALID;
        status=dl_schedule_calendar_cron(str(rule,"expression"),&calendar);
    }else if(!strcmp(kind,"weekly")){
        if(fields!=4||!integer(rule,"weekdayMask",&value)||value<1||value>127)return DL_SCHEDULE_INVALID;
        status=dl_schedule_calendar_clock(DL_SCHEDULE_WEEKLY,str(rule,"time"),(unsigned)value,&calendar);
    }else if(!strcmp(kind,"daily")){
        if(fields!=3)return DL_SCHEDULE_INVALID;
        status=dl_schedule_calendar_clock(DL_SCHEDULE_DAILY,str(rule,"time"),0,&calendar);
    }else return DL_SCHEDULE_INVALID;
    if(status!=DL_SCHEDULE_OK)return status;
    *recurring=1;
    dl_schedule_posix_zone *owner=dl_schedule_posix_zone_open(SCHEDULE_ZONE_ROOT,str(rule,"timeZone"));
    if(!owner)return DL_SCHEDULE_INVALID;
    dl_schedule_zone zone=dl_schedule_posix_zone_callbacks(owner);
    status=stored?dl_schedule_calendar_due(&calendar,&zone,stored->target_ms,now,out):
        dl_schedule_calendar_first(&calendar,&zone,now,&out->occurrence_ms);
    dl_schedule_posix_zone_close(owner);
    return status;
}

static const char *storage_error(dl_schedule_store_status status)
{
    if(status==DL_SCHEDULE_STORE_OK)return NULL;
    if(status==DL_SCHEDULE_STORE_INVALID)return "schedule_invalid_request";
    if(status==DL_SCHEDULE_STORE_MISSING)return "schedule_not_found";
    if(status==DL_SCHEDULE_STORE_STALE)return "schedule_stale";
    return "schedule_storage_error";
}

static J *view(const dl_schedule_record *record)
{
    J *data=json_object_new_object(),*rule=dunlin_json_parse(record->rule,strlen(record->rule));
    if(!data||!rule){json_object_put(data);json_object_put(rule);return NULL;}
    json_object_object_add(data,"id",json_object_new_string(record->id));
    json_object_object_add(data,"chat",json_object_new_string(record->session));
    json_object_object_add(data,"title",json_object_new_string(record->title));
    json_object_object_add(data,"prompt",json_object_new_string(record->prompt));
    json_object_object_add(data,"timing",rule);
    json_object_object_add(data,"revision",json_object_new_int64(record->revision));
    json_object_object_add(data,"targetMs",json_object_new_int64(record->target_ms));
    const char *state=record->state==DL_SCHEDULE_ACTIVE?"active":
        record->state==DL_SCHEDULE_PAUSED?"paused":
        record->state==DL_SCHEDULE_EXHAUSTED?"exhausted":"cancelled";
    json_object_object_add(data,"state",json_object_new_string(state));
    return data;
}

static J *read_schedule(dc_store *s,const char *chat,const char *id)
{
    dl_schedule_record record={0};
    const char *error=storage_error(dl_schedule_store_get(s->db,scope(chat),id,&record));
    if(error)return reply(error,NULL);
    J *data=view(&record);
    dl_schedule_record_clear(&record);
    return reply(data?NULL:"schedule_storage_error",data);
}

/* A cursor is the last returned sort key. It remains usable after that row is
 * edited or cancelled, and the query always stays within the requested chat. */
static J *schedule_page(J *items,int more,int history,int64_t as_of)
{
    J *data=json_object_new_object(),*next=more?json_object_new_object():NULL;
    if(!data)goto failed;
    if(as_of>=0&&!put(data,"asOfMs",json_object_new_int64(as_of)))goto failed;
    if(more){
        J *last=json_object_array_get_idx(items,json_object_array_length(items)-1);
        if(!put(next,"id",json_object_get(get(last,"id"))))goto failed;
        if(history){
            if(!put(next,"revision",json_object_get(get(last,"revision")))||
               !put(next,"occurrenceMs",json_object_get(get(last,"occurrenceMs"))))goto failed;
        }else if(!put(next,"targetMs",json_object_get(get(last,"targetMs"))))goto failed;
        if(!put(data,"next",json_object_get(next)))goto failed;
    }
    if(!put(data,"items",json_object_get(items)))goto failed;
    json_object_put(items);
    json_object_put(next);
    return reply(NULL,data);
failed:
    json_object_put(data);
    json_object_put(next);
    json_object_put(items);
    return reply("schedule_storage_error",NULL);
}

static J *list_schedules(dc_store *s,const char *chat,J *page_request,int paused)
{
    int64_t target=INT64_MIN;
    const char *after_id="";
    J *after=NULL;
    if(page_request&&json_object_object_get_ex(page_request,"after",&after)){
        after_id=str(after,"id");
        if(!json_object_is_type(after,json_type_object)||json_object_object_length(after)!=2||
           !valid(after_id)||!integer(after,"targetMs",&target)||
           target<DL_SCHEDULE_MIN_MS||target>DL_SCHEDULE_MAX_MS)
            return reply("schedule_invalid_request",NULL);
    }
    /* 先在本次快照内截取已到期的记录，再用多读一行的结果决定是否有下一页。 */
    int64_t as_of=-1;
    J *due=NULL;
    if(page_request&&json_object_object_get_ex(page_request,"dueOnly",&due)){
        if(paused||!json_object_is_type(due,json_type_boolean)||!json_object_get_boolean(due))
            return reply("schedule_invalid_request",NULL);
        as_of=wall_clock();
        if(as_of<0)return reply("schedule_clock_unavailable",NULL);
    }
    const size_t limit=page_request?SCHEDULE_CATALOG_PAGE_SIZE:DL_SCHEDULE_SCAN_MAX;
    sqlite3_stmt *q=NULL;
    const char *sql="SELECT id FROM session_schedules WHERE identity='local' AND session=?"
        " AND state=?5 AND (target_ms,id)>(?2,?3) AND target_ms<=?6 ORDER BY target_ms,id LIMIT ?4";
    J *array=json_object_new_array();
    if(!array||sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)!=SQLITE_OK||
       sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT)!=SQLITE_OK||
       sqlite3_bind_int64(q,2,target)!=SQLITE_OK||
       sqlite3_bind_text(q,3,after_id,-1,SQLITE_TRANSIENT)!=SQLITE_OK||
       sqlite3_bind_int(q,4,(int)limit+1)!=SQLITE_OK||
       sqlite3_bind_int(q,5,paused?DL_SCHEDULE_PAUSED:DL_SCHEDULE_ACTIVE)!=SQLITE_OK||
       sqlite3_bind_int64(q,6,as_of<0?INT64_MAX:as_of)!=SQLITE_OK)goto failed;
    int rc;
    while((rc=sqlite3_step(q))==SQLITE_ROW){
        if(json_object_array_length(array)==limit)break;
        const char *id=(const char *)sqlite3_column_text(q,0);
        dl_schedule_record record={0};
        if(dl_schedule_store_get(s->db,scope(chat),id,&record)!=DL_SCHEDULE_STORE_OK)goto failed;
        J *row=view(&record);
        dl_schedule_record_clear(&record);
        if(!row||json_object_array_add(array,row)){json_object_put(row);goto failed;}
    }
    /* Only the paged operation can represent a partial result. */
    if(rc!=SQLITE_DONE&&!(page_request&&rc==SQLITE_ROW))goto failed;
    sqlite3_finalize(q);
    return page_request?schedule_page(array,rc==SQLITE_ROW,0,as_of):reply(NULL,array);
failed:
    sqlite3_finalize(q);
    json_object_put(array);
    return reply("schedule_storage_error",NULL);
}

/* 只展示与原聊天消息一同提交的回执。到期和耗尽都不能证明执行成功。
 * 用完整回执键找回同一快照中的决策时间，避免批量投递在分页边界漏项。 */
static J *schedule_history(dc_store *s,const char *chat,J *request)
{
    static const char *const states[]={NULL,"running","completed","failed","stopped",
                                      "interrupted","effect_unknown"};
    const char *id="";
    int64_t revision=0,occurrence=0,decision=DL_SCHEDULE_MAX_MS+1;
    J *before=NULL;
    dl_schedule_receipt receipt;
    if(json_object_object_get_ex(request,"before",&before)){
        id=str(before,"id");
        if(!valid(id)||json_object_object_length(before)!=3||
           !integer(before,"revision",&revision)||revision<1||
           !integer(before,"occurrenceMs",&occurrence)||
           dl_schedule_store_receipt(s->db,scope(chat),id,revision,occurrence,&receipt)!=DL_SCHEDULE_STORE_OK)
            return reply("schedule_invalid_request",NULL);
        decision=receipt.decision_ms;
    }
    const char *sql="SELECT id,revision,occurrence_ms FROM session_schedule_receipts"
        " WHERE identity='local' AND session=?1 AND (decision_ms,id,revision,occurrence_ms)<(?2,?3,?4,?5)"
        " ORDER BY decision_ms DESC,id DESC,revision DESC,occurrence_ms DESC LIMIT ?6";
    sqlite3_stmt *q=NULL;
    J *rows=json_object_new_array();
    if(!rows||sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)!=SQLITE_OK||
       sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT)!=SQLITE_OK||
       sqlite3_bind_int64(q,2,decision)!=SQLITE_OK||sqlite3_bind_text(q,3,id,-1,SQLITE_TRANSIENT)!=SQLITE_OK||
       sqlite3_bind_int64(q,4,revision)!=SQLITE_OK||sqlite3_bind_int64(q,5,occurrence)!=SQLITE_OK||
       sqlite3_bind_int(q,6,SCHEDULE_CATALOG_PAGE_SIZE+1)!=SQLITE_OK)goto failed;
    int rc;
    while((rc=sqlite3_step(q))==SQLITE_ROW){
        if(json_object_array_length(rows)==SCHEDULE_CATALOG_PAGE_SIZE)break;
        id=(const char *)sqlite3_column_text(q,0);
        revision=sqlite3_column_int64(q,1);
        occurrence=sqlite3_column_int64(q,2);
        if(!valid(id)||strlen(id)!=(size_t)sqlite3_column_bytes(q,0)||
           sqlite3_column_type(q,1)!=SQLITE_INTEGER||sqlite3_column_type(q,2)!=SQLITE_INTEGER||
           dl_schedule_store_receipt(s->db,scope(chat),id,revision,occurrence,&receipt)!=DL_SCHEDULE_STORE_OK||
           occurrence>receipt.decision_ms)goto failed;
        J *row=json_object_new_object();
        if(!row||json_object_array_add(rows,row)){json_object_put(row);goto failed;}
        if(!put(row,"id",json_object_new_string(id))||
           !put(row,"revision",json_object_new_int64(revision))||
           !put(row,"occurrenceMs",json_object_new_int64(occurrence))||
           !put(row,"decisionMs",json_object_new_int64(receipt.decision_ms))||
           !put(row,"sourceSequence",json_object_new_int64(receipt.source_sequence))||
           !put(row,"run",json_object_new_string(receipt.run))||
           !put(row,"state",json_object_new_string(states[receipt.state])))goto failed;
    }
    if(rc!=SQLITE_DONE&&rc!=SQLITE_ROW)goto failed;
    sqlite3_finalize(q);
    return schedule_page(rows,rc==SQLITE_ROW,1,-1);
failed:
    sqlite3_finalize(q);
    json_object_put(rows);
    return reply("schedule_storage_error",NULL);
}

static int canonicalize_rule_zone(J *rule)
{
    if(!get(rule,"timeZone"))return 1;
    const char *original=str(rule,"timeZone");
    const char *canonical=dl_schedule_zone_canonical(original);
    if(!canonical)return 0;
    if(!strcmp(original,canonical))return 1;
    J *value=json_object_new_string(canonical);
    if(!value)return 0;
    if(!json_object_object_add(rule,"timeZone",value))return 1;
    json_object_put(value);
    return 0;
}

static J *edit_schedule(dc_store *s,const char *chat,const char *id,J *request)
{
    int64_t now=wall_clock(),revision=0,seen=0;
    if(now<0)return reply("schedule_clock_unavailable",NULL);
    const char *title=str(request,"title"),*prompt=str(request,"prompt");
    J *rule=get(request,"timing");
    dl_schedule_record before={0};
    if(id){
        if(!integer(request,"revision",&revision)||!integer(request,"targetMs",&seen))
            return reply("schedule_invalid_request",NULL);
        const char *error=storage_error(dl_schedule_store_get(s->db,scope(chat),id,&before));
        if(error)return reply(error,NULL);
        if(revision!=before.revision||seen!=before.target_ms){
            dl_schedule_record_clear(&before);
            return reply("schedule_stale",NULL);
        }
        if(!title&&!get(request,"title"))title=before.title;
        if(!prompt&&!get(request,"prompt"))prompt=before.prompt;
    }
    J *prior=id?dunlin_json_parse(before.rule,strlen(before.rule)):NULL;
    int same=id&&prior&&(!rule||json_object_equal(prior,rule));
    int zone_ok=1;
    if(!same&&json_object_is_type(rule,json_type_object)){
        zone_ok=canonicalize_rule_zone(rule);
        same=zone_ok&&prior&&json_object_equal(prior,rule);
    }
    if(same)rule=prior;
    if(same&&(before.state==DL_SCHEDULE_ACTIVE||before.state==DL_SCHEDULE_PAUSED)&&title&&prompt&&
       !strcmp(title,before.title)&&!strcmp(prompt,before.prompt)){
        J *data=view(&before);
        json_object_put(prior);
        dl_schedule_record_clear(&before);
        return reply(data?NULL:"schedule_storage_error",data);
    }
    dl_schedule_occurrence first={.occurrence_ms=before.target_ms};
    int recurring=before.recurring;
    const char *error=NULL;
    if(!title||!*title||strlen(title)>480||!prompt||!*prompt||strlen(prompt)>16384||
       !json_object_is_type(rule,json_type_object)){
        error="schedule_invalid_request";
    }else if(!same&&(!zone_ok||timing(rule,now,NULL,&first,&recurring)!=DL_SCHEDULE_OK)){
        error="schedule_invalid_timing";
    }
    char generated[42];
    if(!error){
        if(!id){
            static const char hex[]="0123456789abcdef";
            unsigned char random[16];sqlite3_randomness(sizeof random,random);
            memcpy(generated,"schedule-",9);
            for(size_t i=0;i<sizeof random;++i){
                generated[9+i*2]=hex[random[i]>>4];generated[10+i*2]=hex[random[i]&15];
            }
            generated[41]=0;
        }
        dl_schedule_definition change={title,prompt,same?before.rule:json_object_to_json_string_ext(
            rule,JSON_C_TO_STRING_PLAIN),first.occurrence_ms,recurring};
        error=storage_error(id?dl_schedule_store_replace(s->db,scope(chat),id,revision,seen,&change,now):
            dl_schedule_store_add(s->db,scope(chat),generated,&change,now));
    }
    json_object_put(prior);
    dl_schedule_record_clear(&before);
    return error?reply(error,NULL):read_schedule(s,chat,id?id:generated);
}

/* 启用与真正投递共用同一份持久规则校验。若时区失效或周期标志损坏，
 * 保留暂停状态，避免一个错误条目阻断同批其他提醒。 */
static int stored_occurrence(const dl_schedule_record *record,int64_t now,dl_schedule_occurrence *out)
{
    J *rule=dunlin_json_parse(record->rule,strlen(record->rule));
    int recurring=0;
    dl_schedule_status result=timing(rule,now,record,out,&recurring);
    json_object_put(rule);
    return result==DL_SCHEDULE_OK&&recurring==record->recurring;
}

/* 暂停只改变后续准入资格，不回退已准入的投递或改变其结果。启用保留原
 * 触发时间，错过的重复项由原调度器合并。修改版本使暂停前的邀约失效。 */
static J *change_schedule_state(dc_store *s,const char *chat,const char *id,J *request,int enable)
{
    int64_t revision,target;
    if(!integer(request,"revision",&revision)||revision<1||revision==INT64_MAX||
       !integer(request,"targetMs",&target)||target<DL_SCHEDULE_MIN_MS||target>DL_SCHEDULE_MAX_MS)
        return reply("schedule_invalid_request",NULL);
    if(enable){
        dl_schedule_record prior={0};
        const char *error=storage_error(dl_schedule_store_get(s->db,scope(chat),id,&prior));
        if(error)return reply(error,NULL);
        dl_schedule_occurrence occurrence={0};
        if(prior.revision!=revision||prior.target_ms!=target||prior.state!=DL_SCHEDULE_PAUSED)
            error="schedule_stale";
        else if(!stored_occurrence(&prior,target,&occurrence))error="schedule_invalid_timing";
        dl_schedule_record_clear(&prior);
        if(error)return reply(error,NULL);
    }
    sqlite3_stmt *q=NULL;
    const char *sql="UPDATE session_schedules SET state=?1,revision=revision+1"
        " WHERE identity='local' AND session=?2 AND id=?3 AND state=?4 AND revision=?5 AND target_ms=?6";
    int ok=sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)==SQLITE_OK&&
        sqlite3_bind_int(q,1,enable?DL_SCHEDULE_ACTIVE:DL_SCHEDULE_PAUSED)==SQLITE_OK&&
        sqlite3_bind_text(q,2,chat,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
        sqlite3_bind_text(q,3,id,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
        sqlite3_bind_int(q,4,enable?DL_SCHEDULE_PAUSED:DL_SCHEDULE_ACTIVE)==SQLITE_OK&&
        sqlite3_bind_int64(q,5,revision)==SQLITE_OK&&sqlite3_bind_int64(q,6,target)==SQLITE_OK&&
        sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    if(!ok)return reply("schedule_storage_error",NULL);
    return sqlite3_changes(s->db)==1?read_schedule(s,chat,id):reply("schedule_stale",NULL);
}

static J *request_schedule(dc_store *s,J *request,const char *op,const char *chat)
{
    if(!controlled_chat(s,chat))return reply("schedule_root_chat_required",NULL);
    const char *id=str(request,"id");
    if(!strcmp(op,"schedule.create"))return edit_schedule(s,chat,NULL,request);
    if(!strcmp(op,"schedule.list"))return list_schedules(s,chat,NULL,0);
    if(!strcmp(op,"schedule.listPage"))return list_schedules(s,chat,request,0);
    if(!strcmp(op,"schedule.pausedPage"))return list_schedules(s,chat,request,1);
    if(!strcmp(op,"schedule.history"))return schedule_history(s,chat,request);
    if(!valid(id))return reply("schedule_invalid_request",NULL);
    if(!strcmp(op,"schedule.get"))return read_schedule(s,chat,id);
    if(!strcmp(op,"schedule.update"))return edit_schedule(s,chat,id,request);
    if(!strcmp(op,"schedule.pause"))return change_schedule_state(s,chat,id,request,0);
    if(!strcmp(op,"schedule.enable"))return change_schedule_state(s,chat,id,request,1);
    if(!strcmp(op,"schedule.delete")){
        int64_t revision;
        if(!integer(request,"revision",&revision))return reply("schedule_invalid_request",NULL);
        /* 保留原客户端只提交版本号的契约。携带时间时还要防止同一版本的重复项已推进。 */
        J *value=NULL;
        if(json_object_object_get_ex(request,"targetMs",&value)){
            int64_t seen;
            if(!integer(request,"targetMs",&seen))return reply("schedule_invalid_request",NULL);
            dl_schedule_record before={0};
            const char *check=storage_error(dl_schedule_store_get(s->db,scope(chat),id,&before));
            if(check)return reply(check,NULL);
            int current=seen==before.target_ms;
            dl_schedule_record_clear(&before);
            if(!current)return reply("schedule_stale",NULL);
        }
        const char *error=storage_error(dl_schedule_store_cancel(s->db,scope(chat),id,revision));
        return error?reply(error,NULL):read_schedule(s,chat,id);
    }
    return reply("schedule_unsupported_operation",NULL);
}

J *dc_schedule_request(dc_store *s,J *request)
{
    const char *op=str(request,"op"),*chat=str(request,"chat");
    if(!op||!valid(chat)||dc_agents_job_input(s))return reply("schedule_root_chat_required",NULL);
    int reading=!strcmp(op,"schedule.get")||!strcmp(op,"schedule.listPage")||
        !strcmp(op,"schedule.pausedPage")||!strcmp(op,"schedule.history");
    const char *transaction=reading?"BEGIN":"BEGIN IMMEDIATE";
    if(sqlite3_exec(s->db,transaction,NULL,NULL,NULL)!=SQLITE_OK)
        return reply("schedule_storage_error",NULL);
    J *out=request_schedule(s,request,op,chat);
    if(json_object_get_boolean(get(out,"ok"))&&sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK)
        return out;
    sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
    if(out&&!json_object_get_boolean(get(out,"ok")))return out;
    json_object_put(out);
    return reply("schedule_storage_error",NULL);
}

static const char *basis(dc_store *s,const char *chat,const char *profile,char out[65])
{
    if(!valid(chat)||!valid(profile))return "schedule_route_required";
    if(!dc_chat_autonomous_ready(s,chat))return "schedule_chat_unavailable_or_busy";
    J *binding=dc_native_followup_basis(s,chat),*data=get(binding,"data");
    const char *current=str(data,"model"),*hash=str(data,"basis"),*error=NULL;
    if(!json_object_get_boolean(get(binding,"ok"))||!hash||strlen(hash)!=64)
        error="schedule_chat_unavailable_or_busy";
    else if(!current||strcmp(current,profile))error="schedule_route_changed";
    else memcpy(out,hash,65);
    json_object_put(binding);
    return error;
}

char *dc_schedule_next_due(dc_store *s,int64_t now_ms,const char *after_chat)
{
    if(!s||now_ms<DL_SCHEDULE_MIN_MS||now_ms>DL_SCHEDULE_MAX_MS||
       (after_chat&&!valid(after_chat))||dc_agents_job_input(s))return NULL;
    const char *sql=
        "SELECT x.session,p.model FROM session_schedules x"
        " JOIN chat_properties p ON p.chat=x.session"
        " WHERE x.identity='local' AND x.state=1 AND x.target_ms<=?1"
        " AND p.archived=0 AND p.active=0 AND p.draft='' AND p.model<>''"
        " GROUP BY x.session,p.model ORDER BY x.session<=?2,x.session";
    sqlite3_stmt *q=NULL;
    int ok=sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)==SQLITE_OK&&
        sqlite3_bind_int64(q,1,now_ms)==SQLITE_OK&&
        sqlite3_bind_text(q,2,after_chat?after_chat:"",-1,SQLITE_TRANSIENT)==SQLITE_OK;
    char *result=NULL;
    while(ok&&sqlite3_step(q)==SQLITE_ROW){
        const char *chat=(const char *)sqlite3_column_text(q,0);
        const char *model=(const char *)sqlite3_column_text(q,1);
        char binding[65];
        if(basis(s,chat,model,binding))continue;
        J *view=json_object_new_object();
        if(view){
            json_object_object_add(view,"chat",json_object_new_string(chat));
            json_object_object_add(view,"model",json_object_new_string(model));
            result=strdup(json_object_to_json_string_ext(view,JSON_C_TO_STRING_PLAIN));
            json_object_put(view);
        }
        break;
    }
    sqlite3_finalize(q);
    return result;
}

void dc_schedule_batch_clear(dc_schedule_batch *batch)
{
    free(batch->prompt);
}

static const char *prepare_reminders(dc_schedule_batch *batch,const char *profile,int64_t now,
    const dl_schedule_record *records,size_t count)
{
    batch->prompt=malloc(SCHEDULE_PROMPT_MAX);
    if(!batch->prompt)return "schedule_storage_error";
    memcpy(batch->profile,profile,strlen(profile)+1);
    batch->decision_ms=now;
    size_t used=0;
    for(size_t i=0;i<count;++i){
        const dl_schedule_record *record=&records[i];
        dl_schedule_occurrence occurrence={0};
        if(!stored_occurrence(record,now,&occurrence))return "schedule_unusable_rule";
        int written=snprintf(batch->prompt+used,SCHEDULE_PROMPT_MAX-used,
            "%s[Scheduled reminder] %s\n%s",used?"\n\n":"",record->title,record->prompt);
        if(written<0)return "schedule_storage_error";
        if((size_t)written>=SCHEDULE_PROMPT_MAX-used){batch->prompt[used]=0;break;}
        used+=(size_t)written;
        memcpy(batch->ids[i],record->id,strlen(record->id)+1);
        batch->deliveries[i]=(dl_schedule_delivery){batch->ids[i],record->revision,
                                                  record->target_ms,occurrence};
        ++batch->count;
    }
    return batch->count?NULL:"schedule_unusable_rule";
}

const char *dc_schedule_offer(dc_store *s,const char *chat,const char *profile,int64_t now,
    dc_schedule_batch *batch)
{
    const char *error=basis(s,chat,profile,batch->basis);
    if(error)return error;
    dl_schedule_record records[DL_SCHEDULE_SCAN_MAX]={0};
    size_t count=0;
    error=storage_error(dl_schedule_store_due(s->db,scope(chat),now,records,
                                              DL_SCHEDULE_SCAN_MAX,&count));
    if(error)return error;
    if(!count)return "schedule_not_due";
    error=prepare_reminders(batch,profile,now,records,count);
    /* Only the assembled prompt and delivery IDs survive into the model call. */
    for(size_t i=0;i<count;++i)dl_schedule_record_clear(&records[i]);
    return error;
}

J *dc_schedule_source(const dc_schedule_batch *batch)
{
    J *source=json_object_new_object(),*occurrences=json_object_new_array();
    if(!source||!occurrences){json_object_put(source);json_object_put(occurrences);return NULL;}
    json_object_object_add(source,"kind",json_object_new_string("schedule"));
    json_object_object_add(source,"occurrences",occurrences);
    for(size_t i=0;i<batch->count;++i){
        const dl_schedule_delivery *delivery=&batch->deliveries[i];
        J *row=json_object_new_object();
        if(!row){json_object_put(source);return NULL;}
        json_object_object_add(row,"id",json_object_new_string(delivery->id));
        json_object_object_add(row,"revision",json_object_new_int64(delivery->revision));
        json_object_object_add(row,"scheduledAtMs",json_object_new_int64(delivery->occurrence.occurrence_ms));
        json_object_array_add(occurrences,row);
    }
    return source;
}

int dc_schedule_check_admission(dc_store *s,const char *chat,const dc_schedule_batch *batch)
{
    char current[65];
    return !basis(s,chat,batch->profile,current)&&!strcmp(batch->basis,current);
}

int dc_schedule_admit(dc_store *s,const char *chat,const dc_schedule_batch *batch,const char *run,
    int64_t sequence)
{
    const dl_schedule_commit commit={run,sequence,batch->decision_ms};
    for(size_t i=0;i<batch->count;++i)
        if(dl_schedule_store_admit(s->db,scope(chat),&batch->deliveries[i],&commit)!=DL_SCHEDULE_STORE_OK)
            return 0;
    return 1;
}

int dc_schedule_settle(dc_store *s,const char *chat,const char *run,ah_status status)
{
    dl_schedule_receipt_state result=DL_SCHEDULE_FAILED;
    if(status==AH_DONE)result=DL_SCHEDULE_COMPLETED;
    else if(status==AH_CANCELLED)result=DL_SCHEDULE_STOPPED;
    else if(status==AH_UNKNOWN)result=DL_SCHEDULE_EFFECT_UNKNOWN;
    return dl_schedule_store_finish(s->db,scope(chat),run,result)==DL_SCHEDULE_STORE_OK;
}

static J *tool_error(const char *code)
{
    static const struct {const char *code,*message;} messages[]={
        {"subagent_session","A delegated subagent cannot use reminders."},
        {"invalid_selector","Supply exactly the supported scheduling parameters."},
        {"invalid_prompt","Supply a non-empty reminder title and prompt within their bounds."},
        {"invalid_rule","The reminder timing or ID is invalid."},
        {"invalid_time_zone","Use UTC or an available IANA Area/Location name."},
        {"not_future","The scheduled time must be in the future."},
        {"frequency_too_high","every_seconds must be at least 60."},
    };
    const char *message="The schedule operation failed.";
    for(size_t i=0;i<sizeof messages/sizeof *messages;++i)
        if(!strcmp(messages[i].code,code)){message=messages[i].message;break;}
    J *result=json_object_new_object();
    if(result){
        json_object_object_add(result,"code",json_object_new_string(code));
        json_object_object_add(result,"message",json_object_new_string(message));
    }
    return result;
}

static void copy_field(J *dest,J *source,const char *key,const char *alias)
{
    json_object_object_add(dest,alias,json_object_get(get(source,key)));
}

static J *model_view(J *record,int64_t now)
{
    int64_t target=0;
    J *rule=get(record,"timing");
    const char *kind=str(rule,"kind");
    if(!kind||!integer(record,"targetMs",&target))return NULL;
    int64_t seconds=target/1000-(target%1000<0);
    time_t epoch=(time_t)seconds;
    struct tm utc;
    char timestamp[32];
    if(!gmtime_r(&epoch,&utc))return NULL;
    int n=snprintf(timestamp,sizeof timestamp,"%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
        utc.tm_year+1900,utc.tm_mon+1,utc.tm_mday,utc.tm_hour,utc.tm_min,utc.tm_sec,
        (int)(target-seconds*1000));
    if(n!=24)return NULL;
    J *out=json_object_new_object();
    if(!out)return NULL;
    copy_field(out,record,"id","id");
    copy_field(out,record,"title","title");
    copy_field(out,record,"prompt","prompt");
    copy_field(out,rule,"kind","kind");
    json_object_object_add(out,"scheduledAt",json_object_new_string(timestamp));
    json_object_object_add(out,"state",json_object_new_string(target<=now?"overdue":"scheduled"));
    json_object_object_add(out,"deliveryMode",json_object_new_string("host"));
    if(!strcmp(kind,"after"))copy_field(out,rule,"seconds","afterSeconds");
    if(!strcmp(kind,"every"))copy_field(out,rule,"seconds","everySeconds");
    if(strcmp(kind,"at")&&get(rule,"timeZone"))copy_field(out,rule,"timeZone","timeZone");
    if(!strcmp(kind,"daily")||!strcmp(kind,"weekly")){
        const char *time=str(rule,"time");
        if(!time){json_object_put(out);return NULL;}
        char formatted[13];
        size_t length=strlen(time);
        if(length<8||length>12){json_object_put(out);return NULL;}
        memcpy(formatted,time,length);
        if(length==8)formatted[length++]='.';
        while(length<12)formatted[length++]='0';
        formatted[length]=0;
        json_object_object_add(out,"time",json_object_new_string(formatted));
    }
    if(!strcmp(kind,"weekly")){
        J *days=json_object_new_array();
        if(!days){json_object_put(out);return NULL;}
        unsigned mask=(unsigned)json_object_get_int(get(rule,"weekdayMask"));
        for(unsigned i=0;i<7;++i)if(mask&(1u<<i))json_object_array_add(days,json_object_new_int((int)i+1));
        json_object_object_add(out,"weekdays",days);
    }
    if(!strcmp(kind,"cron"))copy_field(out,rule,"expression","expression");
    return out;
}

static J *edit_result(const char *id,const char *flag,const char *error)
{
    J *result=json_object_new_object();
    if(result){
        json_object_object_add(result,"id",json_object_new_string(id));
        json_object_object_add(result,flag,json_object_new_boolean(error==NULL));
        if(error)json_object_object_add(result,"code",json_object_new_string(error));
    }
    return result;
}

static int live_chat_run(dc_store *s,const char *chat,const char *run)
{
    sqlite3_stmt *q=NULL;
    const char *sql="SELECT 1 FROM chats WHERE id=?1 AND json_valid(state)"
        " AND json_extract(state,'$._dunlin_run')=?2 AND json_type(state,'$.active')='true'";
    int exists=sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)==SQLITE_OK&&
        sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
        sqlite3_bind_text(q,2,run,-1,SQLITE_TRANSIENT)==SQLITE_OK&&sqlite3_step(q)==SQLITE_ROW;
    sqlite3_finalize(q);
    return exists;
}

static J *model_operation(dc_store *s,const char *chat,dc_schedule_tool tool,J *request,int *changed)
{
    const char *op=str(request,"op"),*id=str(request,"id");
    const int edit=tool==DC_SCHEDULE_UPDATE||tool==DC_SCHEDULE_DELETE;
    const char *flag=tool==DC_SCHEDULE_UPDATE?"updated":"deleted";
    if(edit){
        if(!valid(id))return tool_error("invalid_rule");
        dl_schedule_record current={0};
        dl_schedule_store_status status=dl_schedule_store_get(s->db,scope(chat),id,&current);
        if(status==DL_SCHEDULE_STORE_MISSING)return edit_result(id,flag,"schedule_not_found");
        if(status!=DL_SCHEDULE_STORE_OK)return tool_error("internal_error");
        dl_schedule_record_state state=current.state;
        json_object_object_add(request,"revision",json_object_new_int64(current.revision));
        json_object_object_add(request,"targetMs",json_object_new_int64(current.target_ms));
        dl_schedule_record_clear(&current);
        if(state==DL_SCHEDULE_CANCELLED||state==DL_SCHEDULE_PAUSED)
            return edit_result(id,flag,"schedule_not_found");
        if(state==DL_SCHEDULE_EXHAUSTED&&tool==DC_SCHEDULE_UPDATE)
            return edit_result(id,flag,"schedule_ended");
    }
    int64_t now=wall_clock(),at;
    if(now<0)return tool_error("internal_error");
    J *rule=get(request,"timing");
    if(integer(rule,"utcMs",&at)&&at<=now)return tool_error("not_future");
    const char *zone_name=str(rule,"timeZone");
    if(zone_name){
        const char *canonical=dl_schedule_zone_canonical(zone_name);
        dl_schedule_posix_zone *zone=dl_schedule_posix_zone_open(SCHEDULE_ZONE_ROOT,canonical);
        if(!zone)return tool_error("invalid_time_zone");
        dl_schedule_posix_zone_close(zone);
    }
    J *operation=request_schedule(s,request,op,chat),*data=get(operation,"data"),*value=NULL;
    if(json_object_get_boolean(get(operation,"ok"))){
        *changed=tool!=DC_SCHEDULE_LIST;
        if(tool==DC_SCHEDULE_DELETE)value=edit_result(id,"deleted",NULL);
        else if(tool==DC_SCHEDULE_LIST){
            value=json_object_new_array();
            for(size_t i=0;value&&i<json_object_array_length(data);++i){
                J *row=model_view(json_object_array_get_idx(data,i),now);
                if(!row||json_object_array_add(value,row)){json_object_put(row);json_object_put(value);value=NULL;}
            }
        }else value=model_view(data,now);
    }else{
        const char *error=str(operation,"error");
        if(error&&!strcmp(error,"schedule_invalid_timing"))value=tool_error("invalid_rule");
        else if(edit&&error&&!strcmp(error,"schedule_stale"))value=edit_result(id,flag,"schedule_conflict");
        else value=tool_error("internal_error");
    }
    json_object_put(operation);
    return value;
}

ah_status dc_schedule_model_request(dc_store *s,const char *chat,const char *run,dc_schedule_tool tool,
    J *request,const ah_hooks *hooks,size_t limit,char **out)
{
    int began=sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)==SQLITE_OK,changed=0;
    if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user)){
        if(began)sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
        return AH_CANCELLED;
    }
    J *value=NULL;
    const char *error=str(request,"_error");
    if(!began)value=tool_error("internal_error");
    else if(dc_agents_job_input(s)||!controlled_chat(s,chat))value=tool_error("subagent_session");
    else if(!live_chat_run(s,chat,run))value=tool_error("internal_error");
    else if(error)value=tool_error(error);
    else value=model_operation(s,chat,tool,request,&changed);
    const char *raw=value?json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN):NULL;
    ah_status status=AH_FAILED;
    if(raw){
        if(strlen(raw)>limit)status=AH_BUDGET;
        else if((*out=strdup(raw)))status=AH_DONE;
    }
    if(began){
        if(status==AH_DONE&&hooks&&hooks->cancelled&&hooks->cancelled(hooks->user)){
            free(*out);*out=NULL;status=AH_CANCELLED;
        }
        if(status==AH_DONE&&changed){
            if(sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)!=SQLITE_OK){
                sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
                free(*out);*out=NULL;status=AH_FAILED;
            }
        }else sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
    }
    json_object_put(value);
    return status;
}
