#define _POSIX_C_SOURCE 200809L
#include "context_usage.h"
#include "internal.h"
#include "turn_feedback.h"
#include "task_progress.h"
#include "permissions.h"
#include "plan_review.h"
#include "goal.h"
#include "schedules.h"
#include "model_helpers.h"
#include "media_records.h"
#include "agents.h"
#include "trajectory.h"
#include "file_history.h"
#include "grants.h"
#include "config_registry.h"
#include "model_switch.h"
#include "model_identity.h"
#include "extensions.h"
#include "../modules/json_fields.h"
#include "tool_records.h"
#include "chat_workspace.h"
#include "chat_followups.h"
#include "attachments.h"
#include "compaction.h"
#include "recovery.h"
#include "dunlin/compact/json.h"
#include "dunlin/compact/agent.h"
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include "identity_access.inc"
#ifdef __APPLE__
#include <errno.h>
/* 旧桌面接口没有会话参数，禁止直接以访客目录打开完整宿主或只读视图。 */
int dc_guest_restricted_path(const char *directory){
    char root[PATH_MAX],path[PATH_MAX];
    if(!directory||!realpath(directory,root))return 1;
    char *id=strrchr(root,'/');
    if(!id||id==root)return 0;
    *id++=0;
    char *parent=strrchr(root,'/');
    if(!parent||strcmp(parent,"/Identities"))return 0;
    *parent=0;
    if(snprintf(path,sizeof path,"%s/identities.sqlite",root)>=(int)sizeof path)return 1;
    if(access(path,F_OK))return errno!=ENOENT;
    sqlite3 *db=NULL;
    sqlite3_stmt *q=NULL;
    int restricted=1;
    if(sqlite3_open_v2(path,&db,SQLITE_OPEN_READONLY|SQLITE_OPEN_NOFOLLOW,NULL)==SQLITE_OK&&
       sqlite3_prepare_v2(db,"SELECT 1 FROM identities WHERE id=? AND kind IN ('person','shared')",
                          -1,&q,NULL)==SQLITE_OK&&
       sqlite3_bind_text(q,1,id,-1,SQLITE_TRANSIENT)==SQLITE_OK)
        restricted=sqlite3_step(q)!=SQLITE_ROW;
    sqlite3_finalize(q);
    sqlite3_close(db);
    return restricted;
}
#endif
static struct json_object *chat_page_error(const char *error){
    struct json_object *out=json_object_new_object();
    if(put(out,"ok",json_object_new_boolean(0))&&put(out,"error",json_object_new_string(error)))return out;
    json_object_put(out);
    return NULL;
}

static const char *chat_lookup_id(struct json_object *request){
    const char *id=json_text(get(request,"id"),64);
    return id&&*id&&!id[strspn(id,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")]?id:NULL;
}

/* 单条查询与分页共用投影和行编码。按主键定位时不排序、不跨快照拼页，
 * 也不把草稿、目录或消息带入侧栏摘要。 */
#define CHAT_SUMMARY_SELECT \
    "SELECT c.id,c.title,COALESCE(" DC_CHAT_MODEL_ID ",''),COALESCE(m.project,'')," \
    "COALESCE(m.archived,0),COALESCE(m.active,0),COALESCE(m.pinned,0),c.updated " \
    "FROM chats c LEFT JOIN chat_properties m ON m.chat=c.id " DC_ACTIVE_RUN_JOIN
static struct json_object *chat_page(dc_store *store,struct json_object *request){
    int exact=eq(str(request,"op"),"chats.summary");
    const char *id=exact?chat_lookup_id(request):NULL;
    struct json_object *offset=NULL,*limit=NULL;
    int has_offset=json_object_object_get_ex(request,"offset",&offset);
    int has_limit=json_object_object_get_ex(request,"limit",&limit);
    if(exact){
        if(!id||json_object_object_length(request)!=2)return chat_page_error("invalid_request");
    }else if(!eq(str(request,"op"),"chats.list")||
       json_object_object_length(request)!=1+has_offset+has_limit||
       (has_offset&&(!json_object_is_type(offset,json_type_int)||
                     json_object_get_int64(offset)<0||json_object_get_int64(offset)>INT_MAX))||
       (has_limit&&(!json_object_is_type(limit,json_type_int)||
                    json_object_get_int64(limit)<1||json_object_get_int64(limit)>100)))
        return chat_page_error("invalid_request");
    sqlite3_int64 start=has_offset?json_object_get_int64(offset):0;
    int count=has_limit?json_object_get_int(limit):25;
    const char *query=exact?CHAT_SUMMARY_SELECT " WHERE c.id=?1":
        CHAT_SUMMARY_SELECT DC_CHAT_LIST_ORDER " LIMIT ?1 OFFSET ?2";
    sqlite3_stmt *q=NULL;
    struct json_object *rows=NULL,*data=NULL,*out=NULL;
    if(sqlite3_prepare_v2(store->db,query,-1,&q,NULL)!=SQLITE_OK)goto error;
    if(exact){
        if(sqlite3_bind_text(q,1,id,-1,SQLITE_STATIC)!=SQLITE_OK)goto error;
    }else{
        rows=json_object_new_array();
        if(!rows||sqlite3_bind_int(q,1,count+1)!=SQLITE_OK||sqlite3_bind_int64(q,2,start)!=SQLITE_OK)goto error;
    }
    /* 多读一行判断末页，避免另一次查询看到不同的写入快照。 */
    int n=0,rc;
    while((rc=sqlite3_step(q))==SQLITE_ROW && n<count){
        struct json_object *row=json_object_new_object();
        const char *keys[]={"id","title","model","project"};
        for(int i=0;i<4;i++){
            const char *value=(const char *)sqlite3_column_text(q,i);
            if(!value||!put(row,keys[i],json_object_new_string_len(value,sqlite3_column_bytes(q,i)))){
                json_object_put(row);
                goto error;
            }
        }
        if(!put(row,"archived",json_object_new_boolean(sqlite3_column_int(q,4)))||
           !put(row,"active",json_object_new_boolean(sqlite3_column_int(q,5)))||
           !put(row,"pinned",json_object_new_boolean(sqlite3_column_int(q,6)))||
           !put(row,"updated",json_object_new_int64(sqlite3_column_int64(q,7)))||
           (!exact&&json_object_array_add(rows,row))){
            json_object_put(row);
            goto error;
        }
        if(exact){data=row;break;}
        n++;
    }
    if(rc!=SQLITE_DONE&&rc!=SQLITE_ROW)goto error;
    sqlite3_finalize(q);
    q=NULL;
    if(exact&&!data)return chat_page_error("chat_not_found");
    if(!exact){
        data=json_object_new_object();
        if(!put(data,"chats",json_object_get(rows))||
           !put(data,"next_offset",json_object_new_int64(start+n))||
           !put(data,"has_more",json_object_new_boolean(rc==SQLITE_ROW)))goto error;
    }
    out=json_object_new_object();
    if(!put(out,"ok",json_object_new_boolean(1))||
       !put(out,"data",json_object_get(data)))goto error;
    json_object_put(rows);
    json_object_put(data);
    return out;
error:
    sqlite3_finalize(q);
    json_object_put(rows);
    json_object_put(data);
    json_object_put(out);
    return chat_page_error("storage_error");
}
#undef CHAT_SUMMARY_SELECT

/* 私有草稿只能显式读取。写前预检还要避开尚未结算的授权，防止打开
 * 普通写宿主时的启动恢复改变授权状态。预检结果不能替代写租约。 */
static struct json_object *chat_draft(dc_store *store,struct json_object *request){
    const char *id=chat_lookup_id(request);
    struct json_object *check=NULL;
    int saving=json_object_object_get_ex(request,"checkSave",&check);
    if(!id||json_object_object_length(request)!=2+saving||
       (saving&&(!json_object_is_type(check,json_type_boolean)||!json_object_get_boolean(check))))
        return chat_page_error("invalid_request");
    const char *query="SELECT m.draft, CASE WHEN ?2 THEN m.active=0 AND m.archived=0 AND "
        "CASE WHEN c.state IS NULL THEN 1 WHEN json_valid(c.state) THEN "
        "json_type(c.state,'$.version')='integer' AND json_extract(c.state,'$.version') IN(1,2) AND "
        "json_type(c.state,'$.active')='false' AND json_type(c.state,'$.pending') IS NULL "
        "AND json_type(c.state,'$." AH_PENDING_OPERATION_KEY "') IS NULL AND json_type(c.state,'$.sealed') IS NULL "
        "AND json_type(c.state,'$.parallel_reads') IS NULL AND json_type(c.state,'$.pending_arguments') IS NULL "
        "AND (json_type(c.state,'$.status') IS NULL OR (json_type(c.state,'$.status')='integer' AND "
        "(json_extract(c.state,'$.status') BETWEEN ?3 AND ?4 OR json_extract(c.state,'$.status')=?5))) ELSE 0 END "
        "AND NOT EXISTS(SELECT 1 FROM run_records WHERE chat=?1 AND finished IS NULL) "
        "AND NOT EXISTS(SELECT 1 FROM grant_records WHERE status IN('awaiting','issued_once')) "
        "AND NOT EXISTS(SELECT 1 FROM capability_leases WHERE state IN('active','revoking')) END "
        "FROM chats c JOIN chat_properties m ON m.chat=c.id WHERE c.id=?1";
    sqlite3_stmt *q=NULL;
    struct json_object *out=NULL,*data=NULL;
    const char *error="storage_error";
    if(sqlite3_prepare_v2(store->db,query,-1,&q,NULL)!=SQLITE_OK||
       sqlite3_bind_text(q,1,id,-1,SQLITE_STATIC)!=SQLITE_OK||sqlite3_bind_int(q,2,saving)!=SQLITE_OK||
       sqlite3_bind_int(q,3,AH_DONE)!=SQLITE_OK||sqlite3_bind_int(q,4,AH_BUDGET)!=SQLITE_OK||
       sqlite3_bind_int(q,5,AH_TIMEOUT)!=SQLITE_OK)goto done;
    int rc=sqlite3_step(q);
    if(rc==SQLITE_DONE){error="chat_not_found";goto done;}
    if(rc!=SQLITE_ROW||sqlite3_column_type(q,0)!=SQLITE_TEXT)goto done;
    const char *text=(const char *)sqlite3_column_text(q,0);
    int bytes=sqlite3_column_bytes(q,0);
    if(!text||bytes>65536||!ah_utf8_text(text,(size_t)bytes))goto done;
    data=json_object_new_object();
    if(!put(data,"draft",json_object_new_string_len(text,bytes)))goto done;
    if(saving&&!put(data,"canSave",json_object_new_boolean(sqlite3_column_int(q,1)&&
       !dc_media_chat_busy(store,id)&&!dc_extensions_chat_busy(store,id))))goto done;
    out=json_object_new_object();
    if(!put(out,"ok",json_object_new_boolean(1))||!put(out,"data",json_object_get(data))){
        json_object_put(out);
        out=NULL;
    }
done:
    sqlite3_finalize(q);
    json_object_put(data);
    return out?out:chat_page_error(error);
}

static char *read_view(const char *directory,const char *principal,const char *raw,dc_identity_reader_fn domain){
 if(!directory||strlen(directory)>3968||!raw||strlen(raw)>(domain?65536u:4096u))return NULL;
#ifdef __APPLE__
 if(dc_guest_restricted_path(directory))return NULL;
#endif
 char parent[4096],path[4096];struct stat st;
 if(!realpath(directory,parent)||stat(parent,&st)||!S_ISDIR(st.st_mode)||st.st_uid!=geteuid()||(st.st_mode&077))return NULL;
 snprintf(path,sizeof path,"%s/conversations.sqlite",parent);if(lstat(path,&st)||!S_ISREG(st.st_mode)||st.st_nlink!=1||st.st_uid!=geteuid())return NULL;
 dc_store s={.directory=parent,.lock=-1};if(sqlite3_open_v2(path,&s.db,SQLITE_OPEN_READONLY|SQLITE_OPEN_NOFOLLOW,NULL)!=SQLITE_OK){sqlite3_close(s.db);return NULL;}sqlite3_busy_timeout(s.db,1000);
 if(principal){const char *error=dc_identity_access_error(&s,principal);if(error){sqlite3_close(s.db);return identity_error_reply(error);}}
 if(!domain&&!dc_attachments_initialize(&s,0)){sqlite3_close(s.db);return NULL;}
 struct json_object *request=dunlin_json_parse(raw,strlen(raw)),*v=NULL;if(request)json_object_object_get_ex(request,"op",&v);const char *op=json_object_get_string(v);struct json_object *result=NULL;
 if(!json_object_is_type(v,json_type_string)||!op||strlen(op)!=(size_t)json_object_get_string_len(v))op=NULL;
 if(domain){if(op)result=domain(&s,request);}
 else if(op&&!strcmp(op,"chat.followups.list"))result=dc_chat_followups_request(&s,request);
 else if(op&&(!strcmp(op,"extensions.list")||!strcmp(op,"extensions.config.get")||
              !strcmp(op,"extensions.switches")||!strcmp(op,"extensions.faults")||
              !strcmp(op,"extensions.faultPolicy.get")||!strcmp(op,"compat.status")||
              !strcmp(op,"compat.transitions")))result=dc_extensions_read(&s,request);
 else if(op&&(!strcmp(op,"trace.status")||!strcmp(op,"trace.segments")||!strcmp(op,"trace.events")||!strcmp(op,"trace.export"))){s.trajectory=dl_trajectory_open_reader(parent);result=dc_trajectory_request(&s,request);}
 else if(op&&(!strcmp(op,"receipts.list")||!strcmp(op,"receipts.detail")||!strcmp(op,"receipts.status")||!strcmp(op,"receipts.pending")))result=dc_file_history_request(&s,request);
 else if(op&&(!strcmp(op,"media.recording")||!strcmp(op,"media.list")||!strcmp(op,"media.items")||!strcmp(op,"media.frames")||!strcmp(op,"media.frame.read")))result=dc_media_request(&s,request);
 else if(op&&(!strcmp(op,"plan.status")||!strcmp(op,"plan.reviews")||!strcmp(op,"plan.draft.get")))result=dc_plan_review_request(&s,request);
 else if(op&&(!strcmp(op,"goal.get")||!strcmp(op,"goal.rounds")))result=dc_goal_request(&s,request,1);
 else if(op&&(!strcmp(op,"schedule.listPage")||!strcmp(op,"schedule.get")||
              !strcmp(op,"schedule.pausedPage")||!strcmp(op,"schedule.history")))
    result=dc_schedule_request(&s,request);
 else if(op&&(!strcmp(op,"permissions.get")||!strcmp(op,"permissions.shell.get")))result=dc_permissions_request(&s,request);
#ifdef __linux__
 else if(op&&!strcmp(op,"permissions.default.get"))result=dc_permissions_request(&s,request);
#endif
 else if(op&&(!strcmp(op,"chats.list")||!strcmp(op,"chats.summary")))result=chat_page(&s,request);
 else if(op&&!strcmp(op,"chats.draft"))result=chat_draft(&s,request);
 else if(op&&!strcmp(op,"chats.metadata"))result=dc_chat_metadata(&s,request);
 else if(op&&!strcmp(op,"context.usage"))result=dc_context_usage_request(&s,request);
 else if(op&&(!strcmp(op,"files.read")||!strcmp(op,"files.list")||!strcmp(op,"files.references")||
             !strcmp(op,"chats.cleanup.preview")||!strcmp(op,"chats.search"))){
    if(!strcmp(op,"chats.search")){
        /* 索引为派生数据。不得因读取触发补建索引、启动恢复或抢写租约。 */
        int n=snprintf(path,sizeof path,"%s/history.sqlite",parent);
        if(n>0&&(size_t)n<sizeof path&&!lstat(path,&st)&&S_ISREG(st.st_mode)&&st.st_nlink==1&&st.st_uid==geteuid())
            s.index=dl_index_open_readonly(path);
    }
    result=dc_workspace_preview(&s,request);
    if(s.index){dl_index_close(s.index);s.index=NULL;}
 }
 /* 持有者可能正在生成回复。只读快照只查看中断记录与已压缩上下文，不恢复或重试动作。 */
 else if(op&&!strcmp(op,"recovery.inspect"))result=dc_recovery_request(&s,request);
 else if(op&&(!strcmp(op,"context.records")||!strcmp(op,"context.record")||!strcmp(op,"context.sources")))
    result=dc_compaction_request(&s,request);
 else if(op&&!strcmp(op,"projects.list"))result=dc_workspace_projects(&s);
 else if(op&&!strcmp(op,"native.followup.basis")){
  struct json_object *chat=NULL;json_object_object_get_ex(request,"chat",&chat);
  result=dc_native_followup_basis(&s,json_object_is_type(chat,json_type_string)&&
     strlen(json_object_get_string(chat))==(size_t)json_object_get_string_len(chat)?json_object_get_string(chat):NULL);
 }
 else if(op&&(!strcmp(op,"grants.list")||!strcmp(op,"grants.platform.list")||!strcmp(op,"grants.platform.page")||!strcmp(op,"grants.platform.attempts")))result=dc_grants_request(&s,request);
 #ifdef __APPLE__
 else if(op&&!strcmp(op,"agents.limits"))result=dc_agents_request(&s,request);
#endif
 else if(op&&(!strcmp(op,"agents.list")||!strcmp(op,"agents.tree")||!strcmp(op,"agents.next")||!strcmp(op,"agents.pending")||!strcmp(op,"agents.nativePending")||!strcmp(op,"agents.messages")||!strcmp(op,"agents.members")))result=dc_agents_request(&s,request);
 else if(op&&!strcmp(op,"helpers.pending"))result=dc_helpers_pending(&s);
#ifdef __APPLE__
 /* 与 Command 共用辅助请求的脱敏投影。无身份绑定的通用读取不能枚举历史。 */
 else if(principal&&*principal&&op&&!strcmp(op,"helpers.history"))result=dc_helpers_history(&s,request);
 else if(principal&&*principal&&op&&!strcmp(op,"helpers.status"))result=dc_helpers_status(&s,request);
#endif
 else if(op&&(!strcmp(op,"config.list")||!strcmp(op,"config.model")||!strcmp(op,"config.resolve")))result=dc_config_request(&s,request);
 else if(op&&!strcmp(op,"identity.credential.check"))result=identity_credential_check(&s,request);
 else if(op&&(!strcmp(op,"tools.list")||!strcmp(op,"tools.detail")||!strcmp(op,"tools.locate")))result=dc_tool_records_request(&s,request);
 else if(op&&!strcmp(op,"chats.model.preview"))result=dc_model_switch_request(&s,request);
 else if(op&&(!strcmp(op,"chats.workspace.get")||!strcmp(op,"chats.workspace.preview")||!strcmp(op,"chats.workspace.migration")))result=dc_chat_workspace_request(&s,request);
 else if(op&&(!strcmp(op,"attachments.pending")||!strcmp(op,"attachments.read")||!strcmp(op,"attachments.pendingList")||!strcmp(op,"attachments.readQueued")))result=dc_attachments_request(&s,request);
 else if(op&&!strcmp(op,"chat.outcomes"))result=dc_turn_feedback_request(&s,request);
 else if(op&&(!strcmp(op,"chat.progress")||!strcmp(op,"chat.progress.history")||!strcmp(op,"agents.progress")))result=dc_task_progress_request(&s,request);
 else if(op&&!strcmp(op,"chat.messages")){
  struct json_object *chat=NULL,*cursor=NULL;json_object_object_get_ex(request,"chat",&chat);
  const char *id=json_object_is_type(chat,json_type_string)?json_object_get_string(chat):NULL;
  int has_cursor=json_object_object_get_ex(request,"through",&cursor);
  int valid_cursor=!has_cursor||(json_object_is_type(cursor,json_type_int)&&json_object_get_int64(cursor)>=0&&json_object_get_uint64(cursor)<=INT64_MAX);
  char *messages=id&&strlen(id)<=64&&(size_t)json_object_get_string_len(chat)==strlen(id)&&valid_cursor?dc_messages_through(&s,id,has_cursor?json_object_get_int64(cursor):INT64_MAX):NULL;
  struct json_object *data=messages?dunlin_json_parse(messages,strlen(messages)):NULL;free(messages);
  if(data){result=json_object_new_object();json_object_object_add(result,"ok",json_object_new_boolean(1));json_object_object_add(result,"data",data);}
 }
 if(!result){result=json_object_new_object();json_object_object_add(result,"ok",json_object_new_boolean(0));json_object_object_add(result,"error",json_object_new_string("unsupported_read_view"));}
 char *out=strdup(json_object_to_json_string_ext(result,JSON_C_TO_STRING_PLAIN));json_object_put(result);json_object_put(request);dl_trajectory_close(s.trajectory);dl_attachments_close(s.attachments);sqlite3_close(s.db);return out;
}
char *dc_read_view(const char *directory,const char *raw){return read_view(directory,NULL,raw,NULL);}
char *dc_read_identity_view(const char *directory,const char *principal,const char *raw){
 if(!principal)return identity_error_reply("identity_not_bound");
 return read_view(directory,principal,raw,NULL);
}
int dc_reader_snapshot_begin(dc_store *s){
 return s&&s->db&&sqlite3_exec(s->db,"BEGIN",NULL,NULL,NULL)==SQLITE_OK;
}
int dc_reader_snapshot_end(dc_store *s){
 return s&&s->db&&sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL)==SQLITE_OK;
}
char *dc_read_identity_domain(const char *directory,const char *principal,const char *raw,dc_identity_reader_fn domain){
 if(!principal||!domain)return identity_error_reply("identity_not_bound");
 return read_view(directory,principal,raw,domain);
}
char *dc_identity_credential_check(const char *directory,const char *reference){
 if(!reference||!*reference||strlen(reference)>256)return identity_error_reply("identity_credential_denied");
 struct json_object *request=json_object_new_object();if(!request)return NULL;
 json_object_object_add(request,"op",json_object_new_string("identity.credential.check"));
 json_object_object_add(request,"reference",json_object_new_string(reference));
 char *out=read_view(directory,NULL,json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN),NULL);
 json_object_put(request);return out;
}
