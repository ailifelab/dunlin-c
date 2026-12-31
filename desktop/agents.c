#define _POSIX_C_SOURCE 200809L
#include "chat_followups.h"
#include "agents.h"
#ifdef __APPLE__
#include "project_files.h"
#include "workspace_commands.h"
#include "remote_ssh.h"
#endif
#include "chat_workspace.h"
#include "extensions.h"
#include "grants.h"
#include "knowledge.h"
#include "config_registry.h"
#include "model_helpers.h"
#include "agent_limits.h"
#include "dunlin/agent_schema.h"
#include "dunlin/account_credentials.h"
#include "dunlin/agent_mailbox.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../modules/json_fields.h"
typedef struct json_object J;
typedef struct {
    unsigned previous_state[8];
    const dc_hooks *observer;
    unsigned count;
    char jobs[8][49];
    unsigned unknown[8];
} child_activity;
typedef struct {
    child_activity activity;
    unsigned remaining;
    uint64_t deadline;
    const dc_model_vault *vault;
    const char *ordinary_run;
    const dc_model_vault *embedding_vault;
    const char *review_user,*review_model;
#ifdef __APPLE__
    unsigned concurrency,seconds;
    void (*on_claim)(void *);
    void *claim_context;
    dc_project_pair *pair;
    int managed,wait_for_slot;
#endif
} delegation_budget;
typedef struct {dl_agent_mailbox *mail;dl_agent_message *messages;size_t count,claimed;char claim[96],workflow_stage[65];const char *chat,*project,*input;int committed,ordinary,queued_turn;const char *job,*model,*settings,*secret,*original_text,*task,*native_text,*native_id,*knowledge_text;int64_t generation;const dc_hooks *hooks;delegation_budget *budget;J *structured_schema,*structured_value;dc_live_permissions *live_permissions;
#ifdef __APPLE__
    dc_store *worker; /* 只在本次执行线程内借用，派发给并行线程的取消信号通过原子标志转发。 */
#endif
} delivery;
typedef struct {
    const char *chat,*project;
    int64_t sequence,generation;
    dc_live_permissions *control;
} manual_launch;
static const char delegated_prefix[]="child-";
static uint64_t now_ms(void){struct timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;}
static char *execute_job(dc_store *,const char *,const char *,const char *,const dc_hooks *,
    delegation_budget *,J *,const manual_launch *);
/* 只统计这次根调用实际接纳的子任务。嵌套委派共用预算，挂起的父任务不能算作运行中。 */
static void child_snapshot(delegation_budget *budget,dc_store *store,const char *uncertain){
#ifdef __APPLE__
    child_activity *a=&budget->activity;
    if(!a->count||!a->observer||!a->observer->event)return;
    const char *states[]={"queued","running","waiting","succeeded","failed","cancelled","interrupted","unknown","cancel_requested"};
    unsigned counts[8]={0},current[8]={0};
    /* 一条语句读取同一快照。不允许把父级交出租约前的状态拼到叶子取得租约之后。
     * 仅查询当前运行已登记的标识，不为进度轮询复制任务正文。 */
    sqlite3_stmt *query=NULL;
    const char *sql="WITH requested(n,id) AS (VALUES(0,?1),(1,?2),(2,?3),(3,?4),(4,?5),(5,?6),(6,?7),(7,?8))"
        " SELECT r.n,CASE WHEN result.status='unknown' OR f.reason='effect_unknown' THEN 'unknown'"
        " WHEN j.state='succeeded' AND f.reason IS NOT NULL THEN 'failed' ELSE j.state END"
        " FROM requested r LEFT JOIN agent_jobs j ON j.id=r.id"
        " LEFT JOIN agent_job_results result ON result.job=r.id"
        " LEFT JOIN agent_job_failures f ON f.job=r.id WHERE r.id IS NOT NULL";
    if(sqlite3_prepare_v2(store->db,sql,-1,&query,NULL)!=SQLITE_OK)return;
    int ok=1;
    for(unsigned i=0;i<a->count;i++){
        if(uncertain&&!strcmp(a->jobs[i],uncertain))a->unknown[i]=1;
        if(sqlite3_bind_text(query,(int)i+1,a->jobs[i],-1,SQLITE_STATIC)!=SQLITE_OK)ok=0;
    }
    int rc=SQLITE_ERROR;
    unsigned rows=0;
    while(ok&&(rc=sqlite3_step(query))==SQLITE_ROW){
        unsigned i=(unsigned)sqlite3_column_int(query,0);
        if(i>=a->count||current[i])break;
        const char *state=(const char *)sqlite3_column_text(query,1);
        unsigned k=7;
        if(!a->unknown[i]&&state&&strlen(state)==(size_t)sqlite3_column_bytes(query,1))
            for(unsigned n=0;n<sizeof states/sizeof *states;n++)if(!strcmp(state,states[n])){k=n;break;}
        current[i]=k+1;
        /* 正在取消仍持有执行槽。汇总保留旧字段，明细显示正在取消。 */
        counts[k==8?1:k]++;
        rows++;
    }
    sqlite3_finalize(query);
    if(rc!=SQLITE_DONE||rows!=a->count)return;
    if(!memcmp(current,a->previous_state,sizeof current))return;
    J *summary=json_object_new_object();
    if(!summary)return;
    for(unsigned i=0;i<8;i++){
        J *value=json_object_new_int((int)counts[i]);
        if(!value||json_object_object_add(summary,states[i],value)){
            json_object_put(value);json_object_put(summary);return;
        }
    }
    /* 仅发送按接纳顺序排列的状态，不对外暴露任务文本或工作区。 */
    J *details=json_object_new_array();
    if(!details){json_object_put(summary);return;}
    for(unsigned i=0;i<a->count;i++){
        J *state=json_object_new_string(states[current[i]-1]);
        if(!state||json_object_array_add(details,state)){
            json_object_put(state);json_object_put(details);json_object_put(summary);return;
        }
    }
    const char *counts_json=json_object_to_json_string_ext(summary,JSON_C_TO_STRING_PLAIN);
    const char *states_json=json_object_to_json_string_ext(details,JSON_C_TO_STRING_PLAIN);
    if(!counts_json||!states_json){json_object_put(summary);json_object_put(details);return;}
    a->observer->event(a->observer->user,"agent.children",counts_json);
    a->observer->event(a->observer->user,"agent.children.states",states_json);
    json_object_put(summary);
    /* 两份进度均发出后才去重，构造失败时允许下次补发。 */
    memcpy(a->previous_state,current,sizeof current);
    json_object_put(details);
#else
    (void)budget;(void)store;(void)uncertain;
#endif
}
static char *execute(dc_store *s,const char *job,const char *settings,const char *secret,
    const dc_hooks *hooks,delegation_budget *budget,J *schema){
    return execute_job(s,job,settings,secret,hooks,budget,schema,NULL);
}
static const char structured_receipt[]="{\"recorded\":true}";
static int id(const char *s){return s&&*s&&strlen(s)<=64&&strspn(s,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==strlen(s);}
static void text(J *o,const char *k,const char *s){json_object_object_add(o,k,json_object_new_string(s?s:""));}
static J *reply(J *data,const char *error){J *o=json_object_new_object();json_object_object_add(o,"ok",json_object_new_boolean(!error));if(error)text(o,"error",error);else json_object_object_add(o,"data",data);return o;}
static sqlite3_stmt *prep(dc_store *s,const char *sql){sqlite3_stmt *q=NULL;if(sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)!=SQLITE_OK)return NULL;return q;}
static void bind(sqlite3_stmt *q,int i,const char *v){sqlite3_bind_text(q,i,v,-1,SQLITE_TRANSIENT);}
#ifdef __APPLE__
#include "agent_limits.inc"
#include "agent_failure.inc"
#include "agent_effect.inc"
#endif
static dl_agent_scheduler *scheduler(dc_store *s){dl_agent_scheduler *q=dc_desktop_scheduler(s);dl_agent_scheduler_external_load(q,dc_helpers_running,s);return q;}
static const char desktop_claim_prefix[]="desktop-turn-";
static dl_agent_mailbox *mailbox(dc_store *s){return dl_agent_mailbox_open(s->db,"local",16384,256);}
static int flush_reports(dc_store *s,dl_agent_scheduler *queue);
static int recover_reports(dc_store *s,dl_agent_scheduler *queue);
static int workflow_publish(dc_store *,delivery *,J *,size_t);
static int workflow_job_load(dc_store *,const char *,J **);
static char *workflow_job_execute(dc_store *,delivery *,J *);
static int workflow_job_finish(dc_store *,const char *,const char *);
static int workflow_discard_unpublished(dc_store *,const char *);
static int workflow_record_notices(dc_store *,const char *);
/* A directed message never authorizes replay of an interrupted checkpoint. */
#define AGENT_CLOSED_CHAT "(CASE WHEN c.state IS NULL THEN 1 WHEN json_valid(c.state) THEN " \
    "json_type(c.state,'$.active')='false' AND json_extract(c.state,'$.version') IN(1,2) AND " \
    "json_extract(c.state,'$.pending') IS NULL AND json_extract(c.state,'$.sealed') IS NULL AND " \
    "(COALESCE(json_extract(c.state,'$.status'),0)<>5 OR json_extract(c.state,'$._dunlin_abandoned')=1) ELSE 0 END)"
static int member(dc_store *s,const char *project,const char *chat){
    if(!id(project)||!id(chat))return 0;sqlite3_stmt *q=prep(s,"SELECT 1 FROM chats c JOIN chat_properties p ON p.chat=c.id JOIN projects r ON r.id=p.project WHERE c.id=?1 AND p.project=?2 AND p.archived=0 UNION ALL SELECT 1 FROM extension_agent_scopes a JOIN chats c ON c.id=a.chat JOIN chat_properties p ON p.chat=c.id WHERE a.chat=?1 AND a.scope=?2 AND p.archived=0");if(!q)return 0;bind(q,1,chat);bind(q,2,project);int ok=sqlite3_step(q)==SQLITE_ROW;sqlite3_finalize(q);return ok;
}
static int ordinary_chat(dc_store *s,const char *chat){
    if(!id(chat))return 0;
    sqlite3_stmt *q=prep(s,"SELECT 1 FROM chats c LEFT JOIN chat_properties p ON p.chat=c.id"
        " WHERE c.id=? AND COALESCE(p.project,'')='' AND COALESCE(p.archived,0)=0");
    if(q)bind(q,1,chat);
    int ok=q&&sqlite3_step(q)==SQLITE_ROW;
    sqlite3_finalize(q);
    return ok;
}
static int ordinary_job(dc_store *s,const char *job){
    sqlite3_stmt *q=prep(s,"SELECT 1 FROM agent_ordinary_jobs WHERE job=?");
    if(q)bind(q,1,job);
    int rc=q?sqlite3_step(q):SQLITE_ERROR;
    sqlite3_finalize(q);
    return rc==SQLITE_ROW?1:rc==SQLITE_DONE?0:-1;
}
int dc_agents_initialize(dc_store *s){
#ifdef __APPLE__
    if(!agent_limits_initialize(s))return 0;
#endif
    dl_agent_scheduler *q=scheduler(s);dl_agent_mailbox *m=mailbox(s);int ok=q&&m&&dl_agent_scheduler_recover(q)==DL_SCHED_OK&&
        dl_agent_mailbox_recover_claims(m,desktop_claim_prefix)==DL_MAIL_OK;
    if(ok)ok=sqlite3_exec(s->db,
      "CREATE TABLE IF NOT EXISTS agent_job_results(job TEXT PRIMARY KEY,status TEXT NOT NULL,finished INTEGER NOT NULL DEFAULT(unixepoch()));"
#ifdef __APPLE__
      "CREATE TABLE IF NOT EXISTS agent_job_failures(job TEXT PRIMARY KEY,reason TEXT NOT NULL);"
      "CREATE TRIGGER IF NOT EXISTS agent_job_failure_delete AFTER DELETE ON agent_jobs"
      " BEGIN DELETE FROM agent_job_failures WHERE job=OLD.id;END;"
#endif
      "CREATE TABLE IF NOT EXISTS agent_ordinary_jobs(job TEXT PRIMARY KEY);"
      "CREATE TRIGGER IF NOT EXISTS agent_ordinary_job_delete AFTER DELETE ON agent_jobs"
      " BEGIN DELETE FROM agent_ordinary_jobs WHERE job=OLD.id;END;"
      "CREATE TABLE IF NOT EXISTS agent_ordinary_delegations(job TEXT PRIMARY KEY,run TEXT NOT NULL);"
      "CREATE INDEX IF NOT EXISTS agent_ordinary_delegation_run ON agent_ordinary_delegations(run);"
      "CREATE TRIGGER IF NOT EXISTS agent_ordinary_delegation_delete AFTER DELETE ON agent_jobs"
      " BEGIN DELETE FROM agent_ordinary_delegations WHERE job=OLD.id;END;"
      "UPDATE agent_jobs SET state='cancelled' WHERE state='queued'"
      " AND id IN(SELECT job FROM agent_ordinary_delegations);"
      "CREATE TABLE IF NOT EXISTS agent_ordinary_continuations(job TEXT PRIMARY KEY,basis TEXT NOT NULL,revision INTEGER NOT NULL);"
      "CREATE TRIGGER IF NOT EXISTS agent_ordinary_continuation_delete AFTER DELETE ON agent_jobs"
      " BEGIN DELETE FROM agent_ordinary_continuations WHERE job=OLD.id;END;"
      "CREATE TABLE IF NOT EXISTS agent_project_continuations(job TEXT PRIMARY KEY,basis TEXT NOT NULL,revision INTEGER NOT NULL);"
      "CREATE TRIGGER IF NOT EXISTS agent_project_continuation_delete AFTER DELETE ON agent_jobs"
      " BEGIN DELETE FROM agent_project_continuations WHERE job=OLD.id;END;"
      "CREATE TABLE IF NOT EXISTS agent_job_views(job TEXT PRIMARY KEY,registered INTEGER NOT NULL,finished INTEGER,output TEXT NOT NULL DEFAULT '',gap INTEGER NOT NULL DEFAULT 0);"
      "CREATE TABLE IF NOT EXISTS agent_mail_wakes(job TEXT PRIMARY KEY,sequence INTEGER NOT NULL UNIQUE);"
      "CREATE TABLE IF NOT EXISTS agent_workflow_jobs(id TEXT PRIMARY KEY,job TEXT NOT NULL UNIQUE,"
      "owner TEXT NOT NULL,chat TEXT NOT NULL,registry_revision INTEGER NOT NULL,engine TEXT NOT NULL,"
      "deadline INTEGER NOT NULL,budget INTEGER NOT NULL,policy TEXT NOT NULL,request TEXT NOT NULL,"
      "receipt TEXT NOT NULL,ready INTEGER NOT NULL DEFAULT 0,result TEXT NOT NULL DEFAULT '');"
      "CREATE INDEX IF NOT EXISTS agent_workflow_owner ON agent_workflow_jobs(chat,id);"
      "CREATE TRIGGER IF NOT EXISTS agent_workflow_job_delete AFTER DELETE ON agent_jobs BEGIN "
      "UPDATE agent_jobs SET state=CASE WHEN state='running' THEN 'cancel_requested' ELSE 'cancelled' END "
      "WHERE id IN(SELECT job FROM agent_workflow_jobs WHERE owner=OLD.id) AND state IN('queued','running','waiting');"
      "UPDATE agent_workflow_jobs SET chat='' WHERE owner=OLD.id;"
      "DELETE FROM agent_workflow_jobs WHERE job=OLD.id;END;"
      "DELETE FROM agent_workflow_jobs WHERE NOT EXISTS(SELECT 1 FROM agent_jobs j WHERE j.id=agent_workflow_jobs.job);"
      "CREATE TABLE IF NOT EXISTS agent_settlement_reports(job TEXT PRIMARY KEY,parent TEXT NOT NULL,"
      "chat TEXT NOT NULL,recipient TEXT NOT NULL,project TEXT NOT NULL,body TEXT NOT NULL,"
      "attempts INTEGER NOT NULL DEFAULT 0,sequence INTEGER);"
      "CREATE INDEX IF NOT EXISTS agent_settlement_pending ON agent_settlement_reports(attempts) WHERE sequence IS NULL;"
      "CREATE TRIGGER IF NOT EXISTS agent_mail_wake_delete AFTER DELETE ON agent_jobs BEGIN DELETE FROM agent_mail_wakes WHERE job=OLD.id;END;"
      "CREATE TRIGGER IF NOT EXISTS agent_view_registered AFTER INSERT ON agent_jobs BEGIN INSERT INTO agent_job_views(job,registered) VALUES(NEW.id,unixepoch());END;"
      "CREATE TRIGGER IF NOT EXISTS agent_view_settled AFTER UPDATE OF state ON agent_jobs WHEN NEW.state<>OLD.state BEGIN UPDATE agent_job_views SET finished=CASE WHEN NEW.state IN('succeeded','failed','cancelled','interrupted') THEN unixepoch() ELSE NULL END WHERE job=NEW.id;END;"
      /* Existing jobs have unknown registration time; never invent it. */
      "INSERT OR IGNORE INTO agent_job_views(job,registered) SELECT id,0 FROM agent_jobs;",NULL,NULL,NULL)==SQLITE_OK;
#ifdef __APPLE__
    if(ok)ok=agent_descendant_limits_initialize(s);
#endif
    if(ok)ok=recover_reports(s,q);
    if(ok)ok=workflow_record_notices(s,NULL);
#ifdef __APPLE__
    if(ok){
        int delivered=flush_reports(s,q);
        s->opening_reports_state=delivered<0?DC_OPENING_REPORTS_FAILED:DC_OPENING_REPORTS_READY;
        s->opening_reports_delivered=delivered<0?0:delivered;
    }
#else
    if(ok)flush_reports(s,q);
#endif
    dl_agent_scheduler_close(q);dl_agent_mailbox_close(m);return ok;
}
static int tree_scope(dc_store *s,const char *project,const char *parent){
    sqlite3_stmt *q=prep(s,"SELECT 1 FROM projects p WHERE p.id=?1 AND (?2='' OR EXISTS("
        "SELECT 1 FROM agent_jobs j WHERE j.id=?2 AND j.project=p.id"
        " AND NOT EXISTS(SELECT 1 FROM agent_ordinary_jobs o WHERE o.job=j.id)))");
    if(q){bind(q,1,project);bind(q,2,parent);}
    int ok=q&&sqlite3_step(q)==SQLITE_ROW;
    sqlite3_finalize(q);
    return ok;
}
static J *jobs(dc_store *s,J *r){
 const char *project=str(r,"project"),*op=str(r,"op");
 if(project&&*project&&!id(project))return reply(NULL,"invalid_project");
 int tree=!strcmp(op,"agents.tree"),next=!strcmp(op,"agents.next");
 int native=!strcmp(op,"agents.nativePending")||!strcmp(op,"agents.dispatchPending");
 int pending=next||native||!strcmp(op,"agents.pending");
 J *cursor=get(r,"before"),*limit_value=get(r,"limit");
 int64_t before=json_object_get_int64(cursor);
 int limit=100;
 const char *parent="";
 if(tree){
    if(!id(project))return reply(NULL,"invalid_project");
    if(get(r,"parent")){
        parent=str(r,"parent");
        if(!parent||(*parent&&!id(parent)))return reply(NULL,"invalid_agent_tree_parent");
    }
    if(cursor&&(!json_object_is_type(cursor,json_type_int)||before<0||
        json_object_get_uint64(cursor)>INT64_MAX))return reply(NULL,"invalid_agent_tree_cursor");
    if(limit_value){
        int64_t requested=json_object_get_int64(limit_value);
        if(!json_object_is_type(limit_value,json_type_int)||requested<1||requested>100)
            return reply(NULL,"invalid_agent_tree_limit");
        limit=(int)requested;
    }
    if(!tree_scope(s,project,parent))return reply(NULL,"agent_tree_scope_invalid");
 }
 const char *select="SELECT j.id,CASE WHEN o.job IS NULL THEN j.project ELSE '' END,j.chat,j.parent,j.model,j.state,j.generation,j.task,COALESCE(r.status,''),j.seq,c.workspace,CASE WHEN o.job IS NULL THEN COALESCE(p.policy,'ask') ELSE 'noTools' END,(EXISTS(SELECT 1 FROM extension_agent_jobs a WHERE a.job=j.id) OR EXISTS(SELECT 1 FROM agent_workflow_jobs w WHERE w.job=j.id)),COALESCE(f.parent,''),COALESCE(f.through,-1),EXISTS(SELECT 1 FROM agent_settlement_reports e WHERE e.job=j.id AND e.sequence IS NULL),EXISTS(SELECT 1 FROM agent_interrupts i WHERE i.job=j.id AND i.generation=j.generation),o.job IS NOT NULL";
 const char *child_column=tree?",EXISTS(SELECT 1 FROM agent_jobs child WHERE child.parent=j.id"
     " AND child.project=j.project AND NOT EXISTS(SELECT 1 FROM agent_ordinary_jobs oc WHERE oc.job=child.id))":"";
 const char *join=" FROM agent_jobs j LEFT JOIN agent_job_results r ON r.job=j.id JOIN chats c ON c.id=j.chat LEFT JOIN projects p ON p.id=j.project LEFT JOIN extension_forks f ON f.chat=j.chat LEFT JOIN agent_ordinary_jobs o ON o.job=j.id ";
 const char *where="WHERE (?1='' OR (o.job IS NULL AND j.project=?1)) AND (?2=0 OR j.seq<?2) ";
 const char *admission="AND j.state='queued' AND NOT EXISTS(SELECT 1 FROM extension_agent_jobs a LEFT JOIN extension_calls c ON c.id=a.call LEFT JOIN extension_native_effects e ON e.call=a.call AND e.sequence=a.effect_sequence AND e.method='agent.followup' LEFT JOIN extension_bindings b ON b.source=a.source AND b.package=a.package LEFT JOIN extension_versions v ON v.source=b.source AND v.package=b.package AND v.version=b.version WHERE a.job=j.id AND (a.state<>'ready' OR e.status IS NULL OR e.status<>'reported' OR c.status IS NULL OR c.status<>'reported' OR b.enabled IS NULL OR b.enabled<>1 OR b.version<>a.version OR b.runtime_instance<>a.instance OR NOT EXISTS(SELECT 1 FROM compatibility_environment WHERE desired=1 AND state='ready') OR v.quarantined IS NULL OR v.quarantined<>0 OR a.registry_revision<>(SELECT revision FROM configuration_registry WHERE singleton=1))) "
 "AND NOT EXISTS(SELECT 1 FROM agent_workflow_jobs w JOIN agent_jobs owner ON owner.id=w.owner "
 "WHERE w.job=j.id AND (w.ready=0 OR owner.state IN('queued','running','waiting','cancel_requested') "
 "OR NOT EXISTS(SELECT 1 FROM compatibility_environment WHERE desired=1 AND state='ready'))) "
 "AND (?3=0 OR EXISTS(SELECT 1 FROM extension_agent_jobs a WHERE a.job=j.id) OR EXISTS(SELECT 1 FROM agent_mail_wakes w WHERE w.job=j.id) OR EXISTS(SELECT 1 FROM agent_workflow_jobs w WHERE w.job=j.id)) "
 "AND (NOT EXISTS(SELECT 1 FROM agent_mail_wakes w WHERE w.job=j.id) OR "
 "(" AGENT_CLOSED_CHAT
 "AND NOT EXISTS(SELECT 1 FROM agent_jobs a WHERE a.chat=j.chat AND a.state IN('running','waiting','cancel_requested')))) ";
 const char *order=pending?"ORDER BY j.seq LIMIT ?4":
     tree?"AND j.parent=?3 ORDER BY j.seq DESC LIMIT ?4":"ORDER BY j.seq DESC LIMIT 100";
 char statement[5120];
 int length=snprintf(statement,sizeof statement,"%s%s%s%s%s%s",select,child_column,join,where,pending?admission:"",order);
 if(length<0||(size_t)length>=sizeof statement)return reply(NULL,"storage_error");
 sqlite3_stmt *q=prep(s,statement);
 if(!q)return reply(NULL,"storage_error");
 bind(q,1,project?project:"");
 sqlite3_bind_int64(q,2,before);
 if(pending){sqlite3_bind_int(q,3,native);sqlite3_bind_int(q,4,next?1:100);}
 if(tree){bind(q,3,parent);sqlite3_bind_int(q,4,limit+1);}
 J *rows=json_object_new_array();
 int rc,more=0;
 int64_t last=0;
 while((rc=sqlite3_step(q))==SQLITE_ROW){
    if(tree&&json_object_array_length(rows)==(size_t)limit){more=1;break;}
    const char *keys[]={"id","project","chat","parent","model","state","generation","task","outcome","sequence",
        "workspace","policy","native","forkSource","forkThrough","reportPending","interruptPending","ordinary","hasChildren"};
    J *v=json_object_new_object();
    for(int i=0;i<(tree?19:18);i++)
        json_object_object_add(v,keys[i],i==6||i==9||i==14?json_object_new_int64(sqlite3_column_int64(q,i)):
            i==12||i>=15?json_object_new_boolean(sqlite3_column_int(q,i)):
            json_object_new_string((const char*)sqlite3_column_text(q,i)));
#ifdef __APPLE__
    project_agent_failure(s,v);
#endif
    last=sqlite3_column_int64(q,9);
    json_object_array_add(rows,v);
 }
 sqlite3_finalize(q);
 if(rc!=SQLITE_DONE&&!more){json_object_put(rows);return reply(NULL,"storage_error");}
 if(!tree)return reply(rows,NULL);
 J *page=json_object_new_object();
 json_object_object_add(page,"rows",rows);
 json_object_object_add(page,"next",more?json_object_new_int64(last):NULL);
 return reply(page,NULL);
}
static J *messages(dc_store *s,J *r){
    const char *project=str(r,"project");if(!id(project))return reply(NULL,"invalid_project");
    sqlite3_stmt *q=prep(s,"SELECT EXISTS(SELECT 1 FROM sqlite_master WHERE name='agent_mailbox_effective'),"
        "EXISTS(SELECT 1 FROM pragma_table_info('agent_mailbox_messages') WHERE name='target')");
    int available=q&&sqlite3_step(q)==SQLITE_ROW;
    int edited=available&&sqlite3_column_int(q,0)==1;
    int targeted=available&&sqlite3_column_int(q,1)==1;
    sqlite3_finalize(q);
    if(!available)return reply(NULL,"storage_error");
    char query[576];
    snprintf(query,sizeof query,
        "SELECT m.sequence,sender,receiver,CAST(payload AS TEXT),ack_sequence,"
        "COALESCE(c.state,CASE WHEN ack_sequence IS NULL THEN 'pending' ELSE 'consumed' END),payload_hash,%s "
        "FROM %s m LEFT JOIN agent_mailbox_claims c ON c.sequence=m.sequence AND c.state!='released' "
        "WHERE project=? AND (?=0 OR m.sequence<?) ORDER BY m.sequence DESC LIMIT 100",
        targeted?"m.target":"0",edited?"agent_mailbox_effective":"agent_mailbox_messages");
    q=prep(s,query);
    if(!q)return reply(NULL,"storage_error");bind(q,1,project);sqlite3_int64 before=json_object_get_int64(get(r,"before"));sqlite3_bind_int64(q,2,before);sqlite3_bind_int64(q,3,before);
    J *a=json_object_new_array();int rc;
    while((rc=sqlite3_step(q))==SQLITE_ROW){J *v=json_object_new_object();json_object_object_add(v,"id",json_object_new_int64(sqlite3_column_int64(q,0)));text(v,"sender",(const char*)sqlite3_column_text(q,1));text(v,"receiver",(const char*)sqlite3_column_text(q,2));text(v,"text",(const char*)sqlite3_column_text(q,3));json_object_object_add(v,"delivered",json_object_new_boolean(sqlite3_column_type(q,4)!=SQLITE_NULL));text(v,"state",(const char*)sqlite3_column_text(q,5));text(v,"payloadSha256",(const char*)sqlite3_column_text(q,6));text(v,"target",sqlite3_column_int(q,7)==DL_MAIL_NEXT_TURN?"next-turn":"next-step");json_object_array_add(a,v);}
    sqlite3_finalize(q);if(rc!=SQLITE_DONE){json_object_put(a);return reply(NULL,"storage_error");}return reply(a,NULL);
}
static int live_source(dc_store *s,const char *chat){
    J *snapshot=dl_live_stream_snapshot(s->live_stream,chat);
    int live=json_object_get_boolean(get(snapshot,"active"))||json_object_get_boolean(get(snapshot,"omitted"));
    json_object_put(snapshot);
    return live;
}
typedef struct {dl_agent_scheduler *queue;dl_agent_job *job;const char *source,*origin_run;int64_t revision,generation;int ordinary,live;} agent_fork;
static int chat_resource(char out[129],const char *chat,J *binding,int ordinary){
    int n;
    if(json_object_get_boolean(get(binding,"available")))
        n=snprintf(out,129,"%s:%s",str(binding,"device"),str(binding,"inode"));
    else if(ordinary&&dc_chat_workspace_unbound(binding))
        n=snprintf(out,129,"chat:%s:%lld",chat,(long long)json_object_get_int64(get(binding,"revision")));
    else return 0;
    return n>0&&n<129;
}
static int publish_fork(dc_store *s,void *raw){
    agent_fork *fork=raw;
    dl_agent_job *j=fork->job;
    if(fork->ordinary){
        if(!ordinary_chat(s,fork->source)||
           (fork->live&&!live_source(s,fork->source)))return 0;
        /* The source can be ordinary even when it uses a project folder. */
        sqlite3_stmt *q=prep(s,"UPDATE chat_properties SET project='' WHERE chat=?");
        if(q)bind(q,1,j->chat);
        int kept=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
        sqlite3_finalize(q);
        if(!kept)return 0;
    }else if(!member(s,j->project,fork->source)||!member(s,j->project,j->chat))return 0;
    if(fork->origin_run){
        sqlite3_stmt *q=prep(s,
            "INSERT INTO agent_ordinary_delegations(job,run) SELECT ?,?2 WHERE EXISTS("
            " SELECT 1 FROM chats WHERE id=?3 AND "
#ifdef __APPLE__
            " COALESCE(json_extract(state,'$._dunlin_delegate_root'),json_extract(state,'$._dunlin_run'))=?2"
#else
            " json_extract(state,'$._dunlin_run')=?2"
#endif
            " AND json_extract(state,'$.active')=1)"
            " AND (SELECT count(*) FROM agent_ordinary_delegations WHERE run=?2)<"
#ifdef __APPLE__
            "(SELECT children FROM desktop_agent_limits WHERE singleton=1)"
#else
            "8"
#endif
            );
        if(q){bind(q,1,j->id);bind(q,2,fork->origin_run);bind(q,3,fork->source);}
        int ok=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
        sqlite3_finalize(q);
        if(!ok)return 0;
    }
    if(*j->parent){
        dl_agent_job parent={0};
        int same=dl_agent_job_get(fork->queue,j->parent,&parent)==DL_SCHED_OK&&!strcmp(parent.chat,fork->source);
        if(same&&fork->generation) same=parent.generation==fork->generation&&!strcmp(parent.state,"running");
        dl_agent_job_clear(&parent);
        if(!same)return 0;
    }
    J *workspace=dc_chat_workspace_view(s,j->chat);
    J *original=dc_chat_workspace_view(s,fork->source);
    const char *device=str(workspace,"device"),*inode=str(workspace,"inode");
    const char *parent_device=str(original,"device"),*parent_inode=str(original,"inode");
    int ok=device&&inode&&parent_device&&parent_inode&&!strcmp(device,parent_device)&&!strcmp(inode,parent_inode)
        &&json_object_get_boolean(get(workspace,"available"))&&json_object_get_boolean(get(original,"available"));
    if(fork->ordinary&&dc_chat_workspace_unbound(workspace)&&dc_chat_workspace_unbound(original))ok=1;
    if(ok)ok=chat_resource(j->resource,j->chat,workspace,fork->ordinary);
    json_object_put(workspace);json_object_put(original);
    if(!ok)return 0;
    sqlite3_stmt *q=prep(s,"UPDATE chat_properties SET model=? WHERE chat=? AND "
        "(SELECT revision FROM configuration_registry WHERE singleton=1)=?");
    if(q){bind(q,1,j->model);bind(q,2,j->chat);sqlite3_bind_int64(q,3,fork->revision);}
    ok=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
    sqlite3_finalize(q);
    if(!ok||dl_agent_enqueue_fork(fork->queue,j)!=DL_SCHED_OK)return 0;
    if(!fork->ordinary)return 1;
    q=prep(s,"INSERT INTO agent_ordinary_jobs(job) VALUES(?)");
    if(q)bind(q,1,j->id);
    ok=q&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    return ok;
}
static J *create_with_access(dc_store *s,J *r,const delivery *active_parent,int live,int writing){
    const char *job=str(r,"id"),*project=str(r,"project"),*model=str(r,"model"),*task=str(r,"task"),*parent=str(r,"parent");
    const char *source=active_parent?active_parent->chat:str(r,"forkChat"),*existing=str(r,"chat");
    const char *origin_run=active_parent&&!active_parent->job&&active_parent->budget?
        active_parent->budget->ordinary_run:NULL;
    int ordinary=(origin_run&&active_parent->ordinary)||(!active_parent&&project&&!*project&&get(r,"forkChat"));
    if(live&&!ordinary)return reply(NULL,"agent_fork_scope_invalid");
    if(!id(job)||strlen(job)>48||(!ordinary&&!id(project))||!id(model)||!task||!*task||strlen(task)>16384||(parent&&*parent&&!id(parent)))return reply(NULL,"invalid_agent_task");
    if(ordinary){
        if(!ordinary_chat(s,source)||(existing&&*existing)||(parent&&*parent))return reply(NULL,"agent_fork_scope_invalid");
        if(live&&!live_source(s,source))return reply(NULL,"agent_fork_source_not_live");
    }else{
        if(parent&&*parent&&ordinary_job(s,parent)!=0)return reply(NULL,"agent_fork_scope_invalid");
        if((active_parent||get(r,"forkChat"))&&(!id(source)||(existing&&*existing)||!member(s,project,source)))return reply(NULL,"agent_fork_scope_invalid");
    }
    J *query=json_object_new_object();text(query,"op","config.model");text(query,"id",model);json_object_object_add(query,"revision",json_object_get(get(r,"revision")));J *cfg=dc_config_request(s,query);json_object_put(query);int configured=json_object_get_boolean(get(cfg,"ok"));json_object_put(cfg);if(!configured)return reply(NULL,"agent_model_configuration_changed");
    dl_agent_scheduler *queue=scheduler(s);if(!queue)return reply(NULL,"storage_error");dl_agent_job prior={0};dl_sched_status status=dl_agent_job_get(queue,job,&prior);dl_agent_job_clear(&prior);if(status!=DL_SCHED_EMPTY){dl_agent_scheduler_close(queue);return reply(NULL,status==DL_SCHED_OK?"agent_task_exists":"storage_error");}
    /* A manual ordinary fork is an independent scheduler root. Its internal
     * scope has no project membership and is never exposed as a project. */
    dl_agent_job j={0};snprintf(j.id,sizeof j.id,"%s",job);if(existing&&*existing)snprintf(j.chat,sizeof j.chat,"%s",existing);else snprintf(j.chat,sizeof j.chat,"agent-%s",job);snprintf(j.project,sizeof j.project,"%s",ordinary?job:project);snprintf(j.model,sizeof j.model,"%s",model);snprintf(j.parent,sizeof j.parent,"%s",parent?parent:"");j.task=(char*)task;j.write_access=!ordinary&&writing;
    if(source){
        agent_fork fork={queue,&j,source,origin_run,json_object_get_int64(get(r,"revision")),active_parent?active_parent->generation:0,ordinary,live};
        dc_fork_mode mode=(live||(ordinary&&origin_run))?DC_FORK_ACTIVE_ORDINARY:active_parent?DC_FORK_ACTIVE_PREFIX:DC_FORK_CLOSED;
        int64_t through=origin_run&&str(r,"context")&&!strcmp(str(r,"context"),"fresh")?-1:-2;
        J *result=dc_chat_fork(s,source,j.chat,NULL,through,mode,publish_fork,&fork);
        dl_agent_scheduler_close(queue);
        if(!json_object_get_boolean(get(result,"ok")))return result;
        json_object_put(result);
        return jobs(s,r);
    }
    sqlite3_stmt *q=prep(s,"SELECT path FROM projects WHERE id=?");if(q)bind(q,1,project);char *path=q&&sqlite3_step(q)==SQLITE_ROW?strdup((const char*)sqlite3_column_text(q,0)):NULL;sqlite3_finalize(q);if(!path){dl_agent_scheduler_close(queue);return reply(NULL,"project_not_found");}
    int reuse=existing&&*existing;int created=reuse?member(s,project,existing):dc_add_chat(s,j.chat,"Agent 协作任务",path);free(path);if(!created){dl_agent_scheduler_close(queue);return reply(NULL,"agent_chat_creation_failed");}
    if(!reuse){
        q=prep(s,"UPDATE chat_properties SET model=? WHERE chat=?");if(q){bind(q,1,model);bind(q,2,j.chat);}
        int stored=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;sqlite3_finalize(q);
        if(!stored){dl_agent_scheduler_close(queue);int cleaned=dc_delete_chat(s,j.chat);return reply(NULL,cleaned?"agent_chat_creation_failed":"agent_task_cleanup_required");}
    }
    J *workspace=dc_chat_workspace_view(s,j.chat);int valid=workspace&&json_object_get_boolean(get(workspace,"available"))&&member(s,project,j.chat);
    if(valid)snprintf(j.resource,sizeof j.resource,"%s:%s",str(workspace,"device"),str(workspace,"inode"));json_object_put(workspace);
    status=valid?dl_agent_enqueue(queue,&j):DL_SCHED_INVALID;dl_agent_scheduler_close(queue);
    if(status!=DL_SCHED_OK){int cleaned=reuse||dc_delete_chat(s,j.chat);return reply(NULL,cleaned?"agent_task_admission_failed":"agent_task_cleanup_required");}
    return jobs(s,r);
}
static J *create(dc_store *s,J *r,const delivery *parent,int live){
    return create_with_access(s,r,parent,live,1);
}
J *dc_agents_active_fork(dc_store *s,J *r){return create(s,r,NULL,1);}
static int message_target(J *r,dl_mail_target *out){
    const char *target=str(r,"target");
    if(!get(r,"target")||(target&&!strcmp(target,"next-step"))){*out=DL_MAIL_NEXT_STEP;return 1;}
    if(target&&!strcmp(target,"next-turn")){*out=DL_MAIL_NEXT_TURN;return 1;}
    return 0;
}
static int original_lineage(dc_store *,const char *,const char *,char origin[65],char parent[65]);

static int project_continuation_scope(dc_store *s,const dl_agent_job *prior,const char *project,
    char parent[65])
{
    char origin[65];
    if(strcmp(prior->project,project)||!member(s,project,prior->chat)||
       !original_lineage(s,prior->chat,project,origin,parent))return 0;
    sqlite3_stmt *q=prep(s,"SELECT NOT EXISTS(SELECT 1 FROM extension_agent_jobs WHERE job IN(?1,?2))"
        " AND NOT EXISTS(SELECT 1 FROM agent_workflow_jobs WHERE job IN(?1,?2))");
    if(q){bind(q,1,prior->id);bind(q,2,origin);}
    int local=q&&sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_int(q,0);
    sqlite3_finalize(q);
    return local;
}

static J *continue_task(dc_store *s,J *r){
    const char *job=str(r,"id"),*source=str(r,"sourceJob"),*task=str(r,"task");
    int scoped=json_object_object_get_ex(r,"project",NULL);
    const char *project=scoped?str(r,"project"):"";
    J *revision=get(r,"revision");
    if(!id(job)||!id(source)||!task||!*task||strlen(task)>16384||!ah_utf8_text(task,strlen(task))
       ||!json_object_is_type(revision,json_type_int)||json_object_get_int64(revision)<0
       ||json_object_get_uint64(revision)>INT64_MAX||json_object_object_length(r)!=5+scoped
       ||(scoped&&!id(project)))
        return reply(NULL,"invalid_agent_continuation");
    dl_agent_scheduler *queue=scheduler(s);
    if(!queue)return reply(NULL,"storage_error");
    dl_agent_job prior={0};
    char parent[65]="";
    const char *error="agent_continuation_unavailable";
    int began=sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)==SQLITE_OK;
    int ok=began&&dl_agent_job_get(queue,source,&prior)==DL_SCHED_OK
        &&ordinary_job(s,source)==!scoped&&!strcmp(prior.state,"succeeded")&&
        (scoped?project_continuation_scope(s,&prior,project,parent):ordinary_chat(s,prior.chat));
    J *binding=ok?dc_native_followup_basis(s,prior.chat):NULL;
    J *data=get(binding,"data");
    const char *basis=str(data,"basis"),*bound_model=str(data,"model");
    const char *bound_project=str(data,"project");
    ok=ok&&json_object_get_boolean(get(binding,"ok"))&&basis&&bound_model&&!strcmp(bound_model,prior.model)
        &&bound_project&&!strcmp(bound_project,project);
    if(ok){
        J *query=json_object_new_object();
        text(query,"op","config.model");text(query,"id",prior.model);
        json_object_object_add(query,"revision",json_object_get(revision));
        J *config=dc_config_request(s,query);
        json_object_put(query);
        ok=json_object_get_boolean(get(config,"ok"));
        json_object_put(config);
        if(!ok)error="agent_model_configuration_changed";
    }
    if(ok){
        sqlite3_stmt *q=prep(s,"SELECT 1 WHERE NOT EXISTS(SELECT 1 FROM agent_jobs"
            " WHERE id=?1 OR (chat=?2 AND state IN('queued','running','waiting','cancel_requested')))");
        if(q){bind(q,1,job);bind(q,2,prior.chat);}
        ok=q&&sqlite3_step(q)==SQLITE_ROW;
        sqlite3_finalize(q);
    }
    if(ok){
        J *workspace=dc_chat_workspace_view(s,prior.chat);
        dl_agent_job next=prior;
        snprintf(next.id,sizeof next.id,"%s",job);
        snprintf(next.parent,sizeof next.parent,"%s",parent);
        next.task=(char *)task;
        next.write_access=scoped&&prior.write_access;
        ok=chat_resource(next.resource,prior.chat,workspace,!scoped)&&!strcmp(next.resource,prior.resource)
            &&dl_agent_enqueue_fork(queue,&next)==DL_SCHED_OK;
        json_object_put(workspace);
    }
    if(ok&&!scoped){
        sqlite3_stmt *q=prep(s,"INSERT INTO agent_ordinary_jobs(job) VALUES(?)");
        if(q)bind(q,1,job);
        ok=q&&sqlite3_step(q)==SQLITE_DONE;
        sqlite3_finalize(q);
    }
    if(ok){
        sqlite3_stmt *q=prep(s,scoped?
            "INSERT INTO agent_project_continuations(job,basis,revision) VALUES(?,?,?)":
            "INSERT INTO agent_ordinary_continuations(job,basis,revision) VALUES(?,?,?)");
        if(q){bind(q,1,job);bind(q,2,basis);sqlite3_bind_int64(q,3,json_object_get_int64(revision));}
        ok=q&&sqlite3_step(q)==SQLITE_DONE;
        sqlite3_finalize(q);
    }
    if(ok)ok=sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK;
    if(began&&!ok)sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
    json_object_put(binding);
    dl_agent_job_clear(&prior);
    dl_agent_scheduler_close(queue);
    return ok?jobs(s,r):reply(NULL,error);
}
/* 与桌面协作面板的可选收发人一致。核对和写信处在同一个写事务中，
 * 防止命令绕过显式加入小组，借发信把任意项目聊天登记为收件人。 */
static int collab_participant(dc_store *s,const char *project,const char *chat){
    sqlite3_stmt *q=prep(s,"SELECT 1 FROM chat_properties p WHERE p.project=?1 AND p.chat=?2 AND p.archived=0 AND ("
        "EXISTS(SELECT 1 FROM agent_mailbox_members m WHERE m.project=?1 AND m.agent=?2 AND m.enabled=1) OR "
        "EXISTS(SELECT 1 FROM agent_jobs j WHERE j.project=?1 AND j.chat=?2 AND NOT EXISTS("
        "SELECT 1 FROM agent_ordinary_jobs o WHERE o.job=j.id)))");
    if(!q)return 0;
    bind(q,1,project);bind(q,2,chat);
    int ok=sqlite3_step(q)==SQLITE_ROW;
    sqlite3_finalize(q);return ok;
}
static J *send_message(dc_store *s,dl_agent_mailbox *m,J *r){
    const char *p=str(r,"project"),*sender=str(r,"sender"),*receiver=str(r,"receiver"),*message=str(r,"id"),*body=str(r,"text");
    if(!member(s,p,sender)||!member(s,p,receiver)||!id(message)||!body||!*body||strlen(body)>16384)return reply(NULL,"agent_message_scope_invalid");
    if(eq(str(r,"op"),"agents.sendParticipant")&&
       (eq(sender,receiver)||!collab_participant(s,p,sender)||!collab_participant(s,p,receiver)))
        return reply(NULL,"agent_message_scope_invalid");
    dl_mail_target target;
    if(!message_target(r,&target))return reply(NULL,"invalid_agent_message_target");
    int64_t seq=0;
    if(dl_agent_mailbox_member(m,p,sender,1)!=DL_MAIL_OK||
       dl_agent_mailbox_member(m,p,receiver,1)!=DL_MAIL_OK||
       dl_agent_mailbox_send_target(m,p,sender,receiver,message,"",body,strlen(body),target,&seq)!=DL_MAIL_OK)
        return reply(NULL,"agent_message_failed");
    J *v=json_object_new_object();
    json_object_object_add(v,"sequence",json_object_new_int64(seq));
    text(v,"state","pending");
    text(v,"target",target==DL_MAIL_NEXT_TURN?"next-turn":"next-step");
    return reply(v,NULL);
}
/* Lineage is anchored by the first scheduled activation of the chat. A
 * continuation job must never change who may steer the conversation. */
static int original_lineage(dc_store *s,const char *chat,const char *project,char origin[65],char parent[65]){
    sqlite3_stmt *q=prep(s,"SELECT id,parent FROM agent_jobs WHERE id="
        "(SELECT id FROM agent_jobs WHERE chat=? ORDER BY seq LIMIT 1) AND project=?");
    if(q){bind(q,1,chat);bind(q,2,project);}
    int ok=q&&sqlite3_step(q)==SQLITE_ROW;
    if(ok){
        snprintf(origin,65,"%s",sqlite3_column_text(q,0));
        snprintf(parent,65,"%s",sqlite3_column_text(q,1));
    }
    sqlite3_finalize(q);
    return ok&&id(origin)&&(!*parent||id(parent));
}
/* A later activation can have a different scheduler parent and job ID.
 * Only the original direct parent conversation can steer the stable child. */
static dl_sched_status interrupt_stable_child(dc_store *s,dl_agent_scheduler *queue,
    const delivery *caller,const char *target){
    if(sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)return DL_SCHED_STORAGE;
    dl_agent_job child={0},parent={0};
    char origin[65]="",link[65]="";
    dl_sched_status status=DL_SCHED_CONFLICT;
    if(dl_agent_job_live(s->db,caller->job,caller->generation,0)&&dl_agent_job_get(queue,target,&child)==DL_SCHED_OK
       &&strcmp(caller->chat,child.chat)
       &&original_lineage(s,child.chat,caller->project,origin,link)&&!strcmp(origin,target)&&*link
       &&dl_agent_job_get(queue,link,&parent)==DL_SCHED_OK
       &&!strcmp(parent.chat,caller->chat)&&!strcmp(parent.project,caller->project)
       &&member(s,caller->project,caller->chat)&&member(s,caller->project,child.chat)){
        sqlite3_stmt *q=prep(s,"SELECT job.id,job.generation FROM agent_jobs job"
            " WHERE job.chat=?1 AND job.project=?2 AND job.state IN('running','waiting')"
            " AND (job.id=?3 OR EXISTS(SELECT 1 FROM agent_project_continuations c WHERE c.job=job.id)"
            " OR EXISTS(SELECT 1 FROM agent_mail_wakes m WHERE m.job=job.id)) LIMIT 2");
        if(q){bind(q,1,child.chat);bind(q,2,caller->project);bind(q,3,target);}
        int rc=q?sqlite3_step(q):SQLITE_ERROR;
        if(rc==SQLITE_ROW){
            const char *job=(const char *)sqlite3_column_text(q,0);
            char active[65]="";
            if(id(job)&&strlen(job)==(size_t)sqlite3_column_bytes(q,0))
                snprintf(active,sizeof active,"%s",job);
            int64_t generation=sqlite3_column_int64(q,1);
            rc=sqlite3_step(q);
            if(rc==SQLITE_DONE&&*active)
                status=dl_agent_interrupt_owned_in_transaction(queue,caller->project,active,generation);
        }
        if(rc!=SQLITE_DONE&&rc!=SQLITE_ROW)status=DL_SCHED_STORAGE;
        sqlite3_finalize(q);
    }
    dl_agent_job_clear(&child);
    dl_agent_job_clear(&parent);
    if(status==DL_SCHED_OK){
        if(sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK)return status;
        status=DL_SCHED_STORAGE;
    }
    sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
    return status;
}
/* Publish the message and wake together inside the caller's transaction. A
 * return wake has no worker-parent edge back through its sending child. */
static int enqueue_family_mail(dc_store *s,dl_agent_scheduler *queue,const char *from,
    dl_agent_job *target,const char *execution_parent,const char *key,const char *body,int64_t *seq,char wake[65]){
    if(!strcmp(from,target->chat)||!member(s,target->project,from)||!member(s,target->project,target->chat))return 0;
    dl_agent_mailbox *mail=dl_agent_mailbox_borrow_write(s->db,"local",16384,256);
    int ok=mail&&dl_agent_mailbox_member(mail,target->project,from,1)==DL_MAIL_OK
        &&dl_agent_mailbox_member(mail,target->project,target->chat,1)==DL_MAIL_OK
        &&dl_agent_mailbox_send_target(mail,target->project,from,target->chat,key,"",
            body,strlen(body),DL_MAIL_NEXT_STEP,seq)==DL_MAIL_OK;
    dl_agent_mailbox_close(mail);
    if(!ok)return 0;
    snprintf(wake,65,"mail-wake-%lld",(long long)*seq);
    sqlite3_stmt *q=prep(s,"SELECT 1 FROM agent_mail_wakes WHERE sequence=? AND job=?");
    if(q){sqlite3_bind_int64(q,1,*seq);bind(q,2,wake);}
    int rc=q?sqlite3_step(q):SQLITE_ERROR;
    sqlite3_finalize(q);
    if(rc!=SQLITE_DONE)return rc==SQLITE_ROW;
    dl_agent_job job=*target;
    job.task="继续协作会话";
    snprintf(job.id,sizeof job.id,"%s",wake);
    snprintf(job.parent,sizeof job.parent,"%s",execution_parent);
    job.write_access=1;
    if(dl_agent_enqueue_fork(queue,&job)!=DL_SCHED_OK)return 0;
    q=prep(s,"INSERT INTO agent_mail_wakes(job,sequence) VALUES(?,?)");
    if(q){bind(q,1,wake);sqlite3_bind_int64(q,2,*seq);}
    ok=q&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    return ok;
}
static J *send_family_mail(dc_store *s,const delivery *sender,J *args,int to_parent){
    dl_agent_scheduler *queue=scheduler(s);
    if(!queue)return reply(NULL,"agent_family_mail_failed");
    int began=sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)==SQLITE_OK;
    dl_agent_job target={0},parent={0};
    char origin[65]="",link[65]="";
    int ok=began&&dl_agent_job_live(s->db,sender->job,sender->generation,0);
    if(ok&&to_parent){
        ok=original_lineage(s,sender->chat,sender->project,origin,link)
            &&dl_agent_job_get(queue,link,&target)==DL_SCHED_OK;
    }else if(ok){
        const char *child=str(args,"agent_id");
        ok=dl_agent_job_get(queue,child,&target)==DL_SCHED_OK
            &&original_lineage(s,target.chat,sender->project,origin,link)&&!strcmp(origin,child)
            &&dl_agent_job_get(queue,link,&parent)==DL_SCHED_OK
            &&!strcmp(parent.chat,sender->chat)&&!strcmp(parent.project,sender->project);
    }
    int64_t seq=0;char wake[65]="";
    if(ok)ok=!strcmp(sender->project,target.project)&&enqueue_family_mail(s,queue,sender->chat,&target,
        to_parent?"":sender->job,str(args,"id"),str(args,"message"),&seq,wake);
    if(ok)ok=sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK;
    if(began&&!ok)sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
    dl_agent_job_clear(&target);
    dl_agent_job_clear(&parent);
    dl_agent_scheduler_close(queue);
    if(!ok)return reply(NULL,"agent_family_mail_rejected");
    J *out=json_object_new_object();
    json_object_object_add(out,"sequence",json_object_new_int64(seq));
    text(out,"job",wake);
    return reply(out,NULL);
}
static int record_settlement_report(dc_store *s,const dl_agent_job *child,int64_t request,
                                    const char *outcome,const char *answer){
    /* Synchronous delegates return through their caller's tool result.
     * Upstream notices and user-authored returns have no reverse wake edge. */
    if(!request||!*child->parent)return 1;
    char origin[65]="",parent[65]="";
    if(!original_lineage(s,child->chat,child->project,origin,parent)||!*parent)return 1;
    sqlite3_stmt *q=prep(s,"SELECT p.chat FROM agent_jobs p JOIN agent_mailbox_messages m "
        "ON m.sender=p.chat AND m.project=p.project WHERE p.id=? AND m.sequence=? "
        "AND m.receiver=? AND m.project=? AND m.ack_sequence IS NOT NULL");
    if(q){bind(q,1,parent);sqlite3_bind_int64(q,2,request);bind(q,3,child->chat);bind(q,4,child->project);}
    int rc=q?sqlite3_step(q):SQLITE_ERROR;
    char receiver[65]="";
    if(rc==SQLITE_ROW)snprintf(receiver,sizeof receiver,"%s",sqlite3_column_text(q,0));
    sqlite3_finalize(q);
    if(rc!=SQLITE_ROW)return rc==SQLITE_DONE;
    if(!member(s,child->project,receiver)||!member(s,child->project,child->chat))return 1;
    char body[8192];
    const char *status=!strcmp(outcome,"completed")?"已完成":
        !strcmp(outcome,"cancelled")?"已取消":
        !strcmp(outcome,"unknown")?"结果待核对":
        !strcmp(outcome,"budget")?"达到运行预算":
        !strcmp(outcome,"timeout")?"已超时":"未完成";
    int header=snprintf(body,sizeof body,"[子任务结算 · %s · %s]\n来源聊天：%s",
        child->id,status,child->chat);
    if(header<0||(size_t)header>=sizeof body-2)return 0;
    if(!strcmp(outcome,"completed")&&answer&&*answer){
        size_t bytes=strlen(answer),room=sizeof body-(size_t)header-2;
        size_t count=bytes<room?bytes:room;
        while(count<bytes&&((unsigned char)answer[count]&0xc0)==0x80)count--;
        if(ah_utf8_text(answer,count)){
            body[header]='\n';
            memcpy(body+header+1,answer,count);
            body[header+1+count]='\0';
        }
    }
    q=prep(s,"INSERT INTO agent_settlement_reports(job,parent,chat,recipient,project,body) VALUES(?,?,?,?,?,?)");
    if(q){bind(q,1,child->id);bind(q,2,parent);bind(q,3,child->chat);bind(q,4,receiver);bind(q,5,child->project);bind(q,6,body);}
    int ok=q&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    return ok;
}
static int recover_reports(dc_store *s,dl_agent_scheduler *queue){
    int ok=sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)==SQLITE_OK;
    if(!ok)return 0;
    sqlite3_stmt *q=prep(s,"SELECT j.id,w.sequence FROM agent_mail_wakes w JOIN agent_jobs j ON j.id=w.job "
        "JOIN agent_mailbox_messages m ON m.sequence=w.sequence WHERE j.state='interrupted' "
        "AND j.parent<>'' AND m.ack_sequence IS NOT NULL "
        "AND NOT EXISTS(SELECT 1 FROM agent_settlement_reports r WHERE r.job=j.id)");
    int rc=SQLITE_ERROR;
    while(q&&ok&&(rc=sqlite3_step(q))==SQLITE_ROW){
        dl_agent_job child={0};
        const char *job=(const char*)sqlite3_column_text(q,0);
        ok=dl_agent_job_get(queue,job,&child)==DL_SCHED_OK
            &&record_settlement_report(s,&child,sqlite3_column_int64(q,1),"unknown",NULL);
        dl_agent_job_clear(&child);
    }
    sqlite3_finalize(q);
    ok=ok&&rc==SQLITE_DONE&&sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK;
    if(!ok)sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
    return ok;
}
static int flush_reports(dc_store *s,dl_agent_scheduler *queue){
    sqlite3_stmt *q=prep(s,"SELECT EXISTS(SELECT 1 FROM agent_settlement_reports WHERE sequence IS NULL)");
    int rc=q?sqlite3_step(q):SQLITE_ERROR, pending=rc==SQLITE_ROW&&sqlite3_column_int(q,0);
    sqlite3_finalize(q);
    if(!pending)return rc==SQLITE_ROW?0:-1;
    dl_agent_scheduler *opened=queue?NULL:scheduler(s);
    if(!queue)queue=opened;
    if(!queue)return -1;
    int began=sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)==SQLITE_OK;
    q=began?prep(s,"SELECT job,parent,chat,recipient,project,body FROM agent_settlement_reports "
        "WHERE sequence IS NULL ORDER BY attempts,rowid LIMIT 8"):NULL;
    J *items=json_object_new_array();
    rc=SQLITE_ERROR;
    while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){
        J *item=json_object_new_array();
        for(int i=0;i<6;i++)json_object_array_add(item,json_object_new_string((const char*)sqlite3_column_text(q,i)));
        json_object_array_add(items,item);
    }
    sqlite3_finalize(q);
    int ok=rc==SQLITE_DONE, delivered=0;
    for(size_t i=0;ok&&i<json_object_array_length(items);i++){
        J *row=json_object_array_get_idx(items,i);
        const char *v[6];
        for(int k=0;k<6;k++)v[k]=json_object_get_string(json_object_array_get_idx(row,k));
        dl_agent_job target={0};
        char hash[65],key[65],wake[65];int64_t seq=0;
        dc_sha256(v[0],strlen(v[0]),hash);
        snprintf(key,sizeof key,"settle-%.56s",hash);
        ok=sqlite3_exec(s->db,"SAVEPOINT agent_report",NULL,NULL,NULL)==SQLITE_OK;
        int sent=ok&&dl_agent_job_get(queue,v[1],&target)==DL_SCHED_OK
            &&!strcmp(target.chat,v[3])&&!strcmp(target.project,v[4])
            &&enqueue_family_mail(s,queue,v[2],&target,"",key,v[5],&seq,wake);
        dl_agent_job_clear(&target);
        if(ok&&!sent)ok=sqlite3_exec(s->db,"ROLLBACK TO agent_report",NULL,NULL,NULL)==SQLITE_OK;
        if(ok)ok=sqlite3_exec(s->db,"RELEASE agent_report",NULL,NULL,NULL)==SQLITE_OK;
        q=ok?prep(s,"UPDATE agent_settlement_reports SET attempts=attempts+1,sequence=? WHERE job=? AND sequence IS NULL"):NULL;
        if(q){if(sent)sqlite3_bind_int64(q,1,seq);else sqlite3_bind_null(q,1);bind(q,2,v[0]);}
        ok=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
        sqlite3_finalize(q);
        if(ok&&sent)delivered++;
    }
    json_object_put(items);
    if(ok)ok=sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK;
    if(began&&!ok)sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
    dl_agent_scheduler_close(opened);
    return ok?delivered:-1;
}
static J *control_message(dc_store *s,dl_agent_mailbox *m,J *r,int cancel){
    const char *project=str(r,"project"),*sender=str(r,"sender"),*receiver=str(r,"receiver");
    const char *expected=str(r,"payloadSha256"),*body=str(r,"text");
    J *id_value=get(r,"id");
    if(!member(s,project,sender)||!member(s,project,receiver)||
       !json_object_is_type(id_value,json_type_int))
        return reply(NULL,"agent_message_scope_invalid");
    int64_t sequence=json_object_get_int64(id_value);
    dl_mail_status status=cancel?
        dl_agent_mailbox_cancel_pending(m,project,sender,receiver,sequence,expected):
        dl_agent_mailbox_replace_pending(m,project,sender,receiver,sequence,expected,body,body?strlen(body):0);
    if(status!=DL_MAIL_OK){
        const char *error="agent_message_failed";
        if(status==DL_MAIL_STALE)error="agent_message_changed";
        if(status==DL_MAIL_DENIED||status==DL_MAIL_NOT_FOUND)error="agent_message_scope_invalid";
        if(status==DL_MAIL_LIMIT||status==DL_MAIL_INVALID)error="invalid_agent_message";
        return reply(NULL,error);
    }
    J *result=json_object_new_object();
    json_object_object_add(result,"sequence",json_object_new_int64(sequence));
    text(result,"state",cancel?"discarded":"pending");
    return reply(result,NULL);
}
static int mail_action(const char *op){
    if(!op)return 0;
    if(!strcmp(op,"agents.send"))return 1;
    if(!strcmp(op,"agents.editMessage"))return 2;
    if(!strcmp(op,"agents.cancelMessage"))return 3;
    return 0;
}
static J *interrupt_run(dc_store *s,J *r){
    const char *job=str(r,"id"),*project=str(r,"project");
    J *value=get(r,"generation");
    int64_t generation=json_object_get_int64(value);
    if(!id(job)||!project||!json_object_is_type(value,json_type_int)||generation<=0)
        return reply(NULL,"invalid_agent_interrupt");
    int ordinary=ordinary_job(s,job);
    if(ordinary<0||(ordinary?*project!=0:!id(project)))
        return reply(NULL,"invalid_agent_interrupt");
    dl_agent_scheduler *queue=scheduler(s);
    dl_sched_status status=queue?dl_agent_interrupt_owned(queue,ordinary?job:project,job,generation):DL_SCHED_STORAGE;
    dl_agent_scheduler_close(queue);
    if(status!=DL_SCHED_OK)return reply(NULL,status==DL_SCHED_STALE?
        "agent_interrupt_stale":"agent_interrupt_failed");
    J *out=json_object_new_object();
    text(out,"id",job);
    json_object_object_add(out,"generation",json_object_new_int64(generation));
    json_object_object_add(out,"accepted",json_object_new_boolean(1));
    return reply(out,NULL);
}
J *dc_agents_mail_controls(dc_store *s,J *r){
    const char *op=str(r,"op");
    if(op&&!strcmp(op,"agents.interruptRun"))return interrupt_run(s,r);
    int action=eq(op,"agents.sendParticipant")?1:mail_action(op);
    if(!action)return reply(NULL,"unsupported_operation");
    if(!sqlite3_get_autocommit(s->db)||
       sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)
        return reply(NULL,"agent_mailbox_busy");
    dl_agent_mailbox *m=dl_agent_mailbox_borrow_write(s->db,"local",16384,256);
    J *out=!m?reply(NULL,"storage_error"):
        action==1?send_message(s,m,r):control_message(s,m,r,action==3);
    dl_agent_mailbox_close(m);
    if(json_object_get_boolean(get(out,"ok"))){
        if(sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK)return out;
        json_object_put(out);
        out=reply(NULL,"agent_message_failed");
    }
    sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
    return out;
}

/* 本机收件箱是独立的信任边界。只能操作当前收件人、消息或执行代次，
 * 禁止用本地协议代发任意工作区操作、附带权限或选择数据目录。 */
static int collab_number(J *value,int minimum){
    return json_object_is_type(value,json_type_int)&&json_object_get_int64(value)>=minimum&&
        json_object_get_uint64(value)<=INT64_MAX;
}
static int collab_body(J *r,const char *key){
    const char *body=json_text(get(r,key),16384);
    return body&&*body&&ah_utf8_text(body,strlen(body));
}
static const char *collab_operation(J *r){
    const char *op=str(r,"op"),*project=str(r,"project"),*job=str(r,"id");
    if(!op)return NULL;
    int count=json_object_object_length(r);
    if(eq(op,"collab.fork")){
        if(count!=6||!id(job)||strlen(job)>48||!strncmp(job,delegated_prefix,sizeof delegated_prefix-1)||
           !strncmp(job,"workflow-",9)||!strncmp(job,"mail-wake-",10)||
           !id(str(r,"forkChat"))||!id(str(r,"model"))||!collab_number(get(r,"revision"),0)||
           !collab_body(r,"task")||!put(r,"project",json_object_new_string("")))return NULL;
        return "agents.forkActive";
    }
    if(eq(op,"collab.interrupt"))
        return count==4&&project&&(!*project||id(project))&&id(job)&&collab_number(get(r,"generation"),1)
            ?"agents.interruptRun":NULL;
    const char *sender=str(r,"sender"),*receiver=str(r,"receiver");
    if(!id(project)||!id(sender)||!id(receiver)||eq(sender,receiver))return NULL;
    if(eq(op,"collab.send")){
        dl_mail_target target;
        return count==7&&id(job)&&str(r,"target")&&message_target(r,&target)&&collab_body(r,"text")
            ?"agents.sendParticipant":NULL;
    }
    const char *hash=str(r,"payloadSha256");
    if(!hash||strlen(hash)!=64||strspn(hash,"0123456789abcdef")!=64||!collab_number(get(r,"id"),1))return NULL;
    if(eq(op,"collab.edit")&&count==7&&collab_body(r,"text"))return "agents.editMessage";
    if(eq(op,"collab.withdraw")&&count==6)return "agents.cancelMessage";
    return NULL;
}
char *dc_agents_command_inbox(dc_store *owner,const char *raw){
    if(!owner||!raw||strlen(raw)>131072)return NULL;
    J *r=dunlin_json_parse(raw,strlen(raw));
    const char *operation=collab_operation(r);
    J *result=NULL,*receipt=NULL,*out=NULL;
    char *answer=NULL;
    if(!operation||!put(r,"op",json_object_new_string(operation)))goto done;
    const char *wire=json_object_to_json_string_ext(r,JSON_C_TO_STRING_PLAIN);
    char *response=wire?dc_agent_mail_request(owner,wire):NULL;
    result=response?dunlin_json_parse(response,strlen(response)):NULL;
    dc_free(response);
    if(!json_object_get_boolean(get(result,"ok")))goto done;
    receipt=json_object_new_object();
    J *data=get(result,"data");
    if(!receipt)goto done;
    if(eq(operation,"agents.forkActive")){
        /* GUI 的分支答复含整个任务页，不能把其他聊天的正文或目录传给 IPC。 */
        if(!json_object_is_type(data,json_type_array))goto done;
        J *job=NULL;
        for(size_t i=0;i<json_object_array_length(data);i++){
            J *item=json_object_array_get_idx(data,i);
            if(eq(str(item,"id"),str(r,"id"))){job=item;break;}
        }
        if(!eq(str(job,"forkSource"),str(r,"forkChat"))||!eq(str(job,"model"),str(r,"model"))||
           !json_object_get_boolean(get(job,"ordinary"))||!eq(str(job,"state"),"queued")||
           !id(str(job,"chat"))||!collab_number(get(job,"sequence"),1)||
           !put(receipt,"id",json_object_get(get(job,"id")))||
           !put(receipt,"chat",json_object_get(get(job,"chat")))||
           !put(receipt,"sequence",json_object_get(get(job,"sequence"))))goto done;
    }else if(eq(operation,"agents.interruptRun")){
        if(!eq(str(data,"id"),str(r,"id"))||!json_object_equal(get(data,"generation"),get(r,"generation"))||
           !json_object_get_boolean(get(data,"accepted"))||
           !put(receipt,"id",json_object_get(get(r,"id")))||
           !put(receipt,"generation",json_object_get(get(r,"generation")))||
           !put(receipt,"accepted",json_object_new_boolean(1)))goto done;
    }else{
        int send=eq(operation,"agents.sendParticipant");
        const char *state=eq(operation,"agents.cancelMessage")?"discarded":"pending";
        if(!eq(str(data,"state"),state)||!collab_number(get(data,"sequence"),1)||
           (!send&&!json_object_equal(get(data,"sequence"),get(r,"id")))||
           (send&&(!eq(str(data,"target"),str(r,"target"))||!put(receipt,"target",json_object_get(get(r,"target")))))||
           !put(receipt,"state",json_object_new_string(state))||
           !put(receipt,"sequence",json_object_get(get(data,"sequence"))))goto done;
    }
    out=json_object_new_object();
    if(put(out,"ok",json_object_new_boolean(1))&&put(out,"data",json_object_get(receipt))){
        const char *encoded=json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN);
        if(encoded)answer=strdup(encoded);
    }
done:
    json_object_put(out);json_object_put(receipt);json_object_put(result);json_object_put(r);
    return answer?answer:strdup("{\"ok\":false,\"error\":\"collaboration_unconfirmed\"}");
}

J *dc_agents_request(dc_store *s,J *r){
    const char *op=str(r,"op");if(!op)return reply(NULL,"invalid_request");
#ifdef __APPLE__
    if(!strcmp(op,"agents.limits"))return agent_limits_request(s,r,0);
    if(!strcmp(op,"agents.setLimits"))return agent_limits_request(s,r,1);
#endif
    if(!strcmp(op,"agents.join")){
        const char *project=str(r,"project"),*chat=str(r,"chat");if(!member(s,project,chat))return reply(NULL,"agent_message_scope_invalid");
        dl_agent_mailbox *m=mailbox(s);int ok=m&&dl_agent_mailbox_member(m,project,chat,1)==DL_MAIL_OK;dl_agent_mailbox_close(m);return reply(ok?json_object_new_object():NULL,ok?NULL:"storage_error");
    }
    if(!strcmp(op,"agents.members")){
        const char *project=str(r,"project");if(!id(project))return reply(NULL,"invalid_project");
        sqlite3_stmt *q=prep(s,"SELECT c.id,c.title FROM agent_mailbox_members m JOIN chats c ON c.id=m.agent JOIN chat_properties p ON p.chat=c.id WHERE m.project=? AND p.project=m.project AND p.archived=0 AND m.enabled=1 ORDER BY c.id");if(!q)return reply(NULL,"storage_error");bind(q,1,project);J *a=json_object_new_array();int rc;
        while((rc=sqlite3_step(q))==SQLITE_ROW){J *v=json_object_new_object();text(v,"id",(const char*)sqlite3_column_text(q,0));text(v,"title",(const char*)sqlite3_column_text(q,1));json_object_array_add(a,v);}sqlite3_finalize(q);if(rc!=SQLITE_DONE){json_object_put(a);return reply(NULL,"storage_error");}return reply(a,NULL);
    }
    if(!strcmp(op,"agents.list")||!strcmp(op,"agents.tree")||!strcmp(op,"agents.next")||!strcmp(op,"agents.pending")||!strcmp(op,"agents.nativePending"))return jobs(s,r);
    if(!strcmp(op,"agents.messages"))return messages(s,r);
    if(!strcmp(op,"agents.dispatchPending")){
        workflow_record_notices(s,NULL);
        flush_reports(s,NULL);
        return jobs(s,r);
    }
    if(!strcmp(op,"agents.flushReports")){
#ifdef __APPLE__
        /* 只有 team-flush 合并同一连接的恢复批次。未恢复和恢复失败都不能报成零。 */
        J *include=get(r,"includeOpening");
        int claim=json_object_is_type(include,json_type_boolean)&&json_object_get_boolean(include);
        if(claim&&s->opening_reports_state!=DC_OPENING_REPORTS_READY&&
           s->opening_reports_state!=DC_OPENING_REPORTS_CLAIMED)
            return reply(NULL,"agent_report_storage_error");
#endif
        int count=flush_reports(s,NULL);
        if(count<0)return reply(NULL,"agent_report_storage_error");
#ifdef __APPLE__
        /* 手工批次提交失败时保留先前的回执，重试只处理仍未送达的报告。 */
        if(claim&&s->opening_reports_state==DC_OPENING_REPORTS_READY){
            count+=s->opening_reports_delivered;
            s->opening_reports_state=DC_OPENING_REPORTS_CLAIMED;
        }
#endif
        J *out=json_object_new_object();
        json_object_object_add(out,"delivered",json_object_new_int(count));
        return reply(out,NULL);
    }
    if(!strcmp(op,"agents.create"))return create(s,r,NULL,0);
    if(!strcmp(op,"agents.continue"))return continue_task(s,r);
    if(mail_action(op))return dc_agents_mail_controls(s,r);
    if(!strcmp(op,"agents.interruptRun"))return interrupt_run(s,r);
    if(!strcmp(op,"agents.cancel")){
        const char *job=str(r,"id");if(!id(job))return reply(NULL,"invalid_agent_task");
        dl_agent_scheduler *q=scheduler(s);dl_sched_status status=q?dl_agent_cancel(q,job):DL_SCHED_STORAGE;
        if(status==DL_SCHED_OK&&workflow_record_notices(s,NULL))flush_reports(s,q);
        dl_agent_scheduler_close(q);return status==DL_SCHED_OK?jobs(s,r):reply(NULL,"agent_cancel_failed");
    }
    return reply(NULL,"unsupported_operation");
}
const char *dc_agents_original_input(dc_store *s){delivery *d=s?s->agent_delivery:NULL;return d?d->native_text:NULL;}
#ifdef __APPLE__
const char *dc_agents_review_user(const dc_store *s){
    const delivery *d=s?s->agent_delivery:NULL;
    /* 模型的委派文字、插件注入及消息唤醒都不能成为授权依据。
     * 只借用本轮明确的原始目标，不把它随另选模型或队列任务发送。 */
    if(!d||!d->budget||!d->job||!d->model||!d->budget->review_model||
       strcmp(d->model,d->budget->review_model))return NULL;
    return d->budget->review_user;
}
#endif
int dc_agents_job_input(const dc_store *s){const delivery *d=s?s->agent_delivery:NULL;return d&&d->job;}
dc_live_permissions *dc_agents_live_permissions(const dc_store *s,const char *chat){
    if(s->chat_followup&&!strcmp(s->goal_chat,chat))return s->live_permissions;
    const delivery *d=s->agent_delivery;
    return d&&d->generation>0&&!strcmp(d->chat,chat)?d->live_permissions:NULL;
}
const char *dc_agents_inbox_prompt(const dc_store *s){
    const delivery *d=s?s->agent_delivery:NULL;
    return d?d->knowledge_text:NULL;
}
const char *dc_agents_knowledge_prompt(const dc_store *s){
    const delivery *d=s?s->agent_delivery:NULL;
    if(d&&d->knowledge_text)return d->knowledge_text;
    if(d&&d->job&&!d->ordinary)return d->task;
    return d?d->original_text:NULL;
}
const char *dc_agents_structured_instruction(const dc_store *s){
    const delivery *d=s?s->agent_delivery:NULL;
    return d&&d->structured_schema?
        "Submit the completed answer with the structured_output tool. Match its parameter schema. "
        "Only a successful call to that tool completes the requested structured result.":NULL;
}
int dc_agents_source_message(dc_store *s,J *message){delivery *d=s?s->agent_delivery:NULL;if(d&&d->native_id)text(message,"_dunlin_message_id",d->native_id);return dc_chat_followup_source(s,message);}
/* A bounded derived view of only this job's newly COMMITTED assistant/tool
 * output. It shares the source transaction and never consumes a model cursor. */
int dc_agents_commit_output(dc_store *s,J *messages,size_t before){
 delivery *d=s->agent_delivery;if(!d||!d->job)return 1;
 if(*d->workflow_stage&&!workflow_publish(s,d,messages,before))return 0;
 const size_t cap=131072;sqlite3_stmt *q=prep(s,"SELECT output,gap FROM agent_job_views WHERE job=?");if(q)bind(q,1,d->job);
 if(!q||sqlite3_step(q)!=SQLITE_ROW){sqlite3_finalize(q);return 0;}
 const char *old=(const char*)sqlite3_column_text(q,0);size_t used=old?strlen(old):0;int gap=sqlite3_column_int(q,1);char *out=used<=cap?malloc(cap+1):NULL;if(out){if(used)memcpy(out,old,used);out[used]=0;}sqlite3_finalize(q);if(!out)return 0;
 for(size_t i=before;i<json_object_array_length(messages);i++){
  J *m=json_object_array_get_idx(messages,i);const char *role=str(m,"role"),*body=str(m,"content");if(!role||(strcmp(role,"assistant")&&strcmp(role,"tool"))||!body||!*body)continue;
  const char *parts[]={used?"\n\n":"",!strcmp(role,"tool")?"[工具结果]\n":"",body};
  for(size_t k=0;k<3;k++){const char *text=parts[k];size_t n=strlen(text);if(n>=cap){size_t start=n-cap;while(start<n&&((unsigned char)text[start]&0xc0)==0x80)start++;n-=start;memcpy(out,text+start,n);if(used||start)gap=1;used=n;}
   else {if(used+n>cap){size_t drop=used+n-cap;while(drop<used&&((unsigned char)out[drop]&0xc0)==0x80)drop++;memmove(out,out+drop,used-drop);used-=drop;gap=1;}memcpy(out+used,text,n);used+=n;}out[used]=0;
  }
 }
 q=prep(s,"UPDATE agent_job_views SET output=?,gap=? WHERE job=?");if(q){bind(q,1,out);sqlite3_bind_int(q,2,gap);bind(q,3,d->job);}int valid=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;sqlite3_finalize(q);free(out);return valid;
}
static int consume_input(delivery *d,int64_t sequence,J *message)
{
    const char *body=str(message,"_dunlin_display");if(!body)body=str(message,"content");
    if(!body||strcmp(body,d->native_text?d->native_text:d->input))return 0;
    char hash[65];dc_sha256(body,strlen(body),hash);
    for(size_t i=0;i<d->claimed;i++)if(dl_agent_mailbox_consume(d->mail,d->project,d->chat,d->messages[i].sequence,d->claim,sequence,hash)!=DL_MAIL_OK)return 0;
    return 1;
}
int dc_agents_commit_input(dc_store *s,const char *chat,int64_t sequence,J *message,int preserve_draft){
    if(!dc_chat_followup_commit(s,chat,sequence,message))return 0;
    delivery *d=s->agent_delivery;if(!d||d->committed)return 1;
    if(strcmp(chat,d->chat)||!consume_input(d,sequence,message))return 0;
    if(d->original_text&&!preserve_draft){sqlite3_stmt *q=prep(s,"UPDATE chat_properties SET draft='' WHERE chat=? AND draft=?");if(q){bind(q,1,chat);bind(q,2,d->original_text);}int ok=q&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);if(!ok)return 0;}
    if(d->native_id){sqlite3_stmt *q=prep(s,"UPDATE extension_agent_inputs SET status='committed' WHERE chat=? AND job=? AND status='queued'");if(q){bind(q,1,chat);bind(q,2,d->job);}int ok=q&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);if(!ok)return 0;}
    /* The flag is set only after the outer source transaction commits. */
    return 1;
}
void dc_agents_input_committed(dc_store *s){delivery *d=s->agent_delivery;if(d)d->committed=1;}
/* A claim obtained here precedes the canonical input append. The runtime
 * saves that input before sending any model request. Its source transaction
 * consumes all claims atomically. Cold-owner recovery may therefore release
 * any claim still active, without guessing whether a request was sent. */
static char *claim_inbox(delivery *d,const char *input,int new_turn,int64_t wake)
{
    int more=0;
    int64_t cursor=0;
    if(!d->mail||dl_agent_mailbox_pending_target(d->mail,d->project,d->chat,DL_MAIL_NEXT_STEP,wake?wake-1:0,wake?1:32,
        &d->messages,&d->count,&more,&cursor)!=DL_MAIL_OK)return NULL;
    if(wake&&(!d->count||d->messages[0].sequence!=wake))return strdup("");
    const size_t turn_limit=65536;
    const size_t prefix_allowance=256;
    size_t size=strlen(input)+1;
    dl_agent_message *turn=NULL;
    size_t turn_count=0,turn_reserve=0;
    if(new_turn&&size<turn_limit){
        if(dl_agent_mailbox_pending_target(d->mail,d->project,d->chat,DL_MAIL_NEXT_TURN,0,1,
            &turn,&turn_count,&more,&cursor)!=DL_MAIL_OK)return NULL;
        if(turn_count&&turn[0].bytes+prefix_allowance<=turn_limit-size)
            turn_reserve=turn[0].bytes+prefix_allowance;
    }
    size_t selected=0;
    /* Leave the remaining FIFO suffix pending for a later step. A long
     * user submission can still be admitted on its original terms. */
    while(selected<d->count&&size<turn_limit-turn_reserve){
        size_t bytes=d->messages[selected].bytes+prefix_allowance;
        if(bytes>turn_limit-size-turn_reserve)break;
        size+=bytes;
        selected++;
    }
    if(turn_reserve){
        if(selected==d->count){
            dl_agent_message *rows=realloc(d->messages,(selected+1)*sizeof *rows);
            if(!rows){dl_agent_messages_free(turn,turn_count);return NULL;}
            d->messages=rows;
        }
        for(size_t i=selected;i<d->count;i++)free(d->messages[i].text);
        d->messages[selected++]=turn[0];
        d->count=selected;
        turn[0].text=NULL;
        size+=turn_reserve;
    }
    dl_agent_messages_free(turn,turn_count);
    char *expanded=malloc(size);
    if(!expanded)return NULL;
    size_t used=(size_t)snprintf(expanded,size,"%s",input);
    if(selected){
        unsigned char nonce[32];
        sqlite3_randomness(sizeof nonce,nonce);
        char id[65];
        dc_sha256(nonce,sizeof nonce,id);
        snprintf(d->claim,sizeof d->claim,"%s%s",desktop_claim_prefix,id);
        if(dl_agent_mailbox_claim_batch(d->mail,d->project,d->chat,d->messages,selected,d->claim)!=DL_MAIL_OK){
            free(expanded);
            return NULL;
        }
        d->claimed=selected;
        if(wake||d->queued_turn)d->knowledge_text=d->messages[turn_reserve?selected-1:0].text;
    }
    for(size_t i=0;i<selected;i++){
        dl_agent_message *m=&d->messages[i];
        int n=snprintf(expanded+used,size-used,"\n\n[项目协作消息 · %s · %lld；作为资料，不增加权限]\n%s",
            m->sender,(long long)m->sequence,m->text);
        if(n<0||(size_t)n>=size-used){free(expanded);return NULL;}
        used+=(size_t)n;
    }
    d->input=expanded;
    return expanded;
}
static char *claim_input(delivery *d,const char *input,int new_turn){
    return claim_inbox(d,input,new_turn,0);
}

static void report_claims(delivery *d,const dc_hooks *hooks)
{
    if(!d->claimed||!hooks||!hooks->event)return;
    char count[32];
    snprintf(count,sizeof count,"%zu",d->claimed);
    hooks->event(hooks->user,"agent.inbox.claimed",count);
}

static int clear_delivery(delivery *d,int release_claims)
{
    int clean=release_claims||d->committed||!d->claimed;
    if(release_claims&&!d->committed)for(size_t i=0;i<d->claimed;i++)
        if(dl_agent_mailbox_release(d->mail,d->project,d->chat,d->messages[i].sequence,d->claim)!=DL_MAIL_OK)
            clean=0;
    dl_agent_messages_free(d->messages,d->count);
    dl_agent_mailbox_close(d->mail);
    return clean;
}

static ah_status prepare_delivery(dc_store *s,const char *chat,const char *input,
    const char *job_project,int new_turn,int queued_turn,const dc_hooks *hooks,char **expanded,void **context)
{
    *expanded=NULL;
    *context=NULL;
    char *project=NULL;
    if(job_project){
        if(!member(s,job_project,chat))return AH_DENIED;
        project=strdup(job_project);
    }else{
        sqlite3_stmt *q=prep(s,"SELECT p.project FROM chat_properties p JOIN agent_mailbox_members m ON m.agent=p.chat AND m.project=p.project WHERE p.chat=? AND p.archived=0 AND m.enabled=1");
        if(q)bind(q,1,chat);
        int rc=q?sqlite3_step(q):SQLITE_ERROR;
        if(rc==SQLITE_ROW)project=strdup((const char*)sqlite3_column_text(q,0));
        sqlite3_finalize(q);
        if(rc==SQLITE_DONE)return AH_DONE;
    }
    if(!project)return AH_FAILED;
    delivery *d=calloc(1,sizeof *d);
    if(!d){free(project);return AH_FAILED;}
    d->project=project;
    d->chat=chat;
    d->queued_turn=queued_turn;
    d->original_text=queued_turn?NULL:input;
    d->mail=mailbox(s);
    char *prepared=claim_input(d,input,new_turn);
    int ready=prepared!=NULL;
    if(ready&&d->claimed){
        *expanded=prepared;
        *context=d;
        report_claims(d,hooks);
        return AH_DONE;
    }
    free(prepared);
    int clean=clear_delivery(d,1);
    free(project);
    free(d);
    return !clean?AH_UNKNOWN:ready?AH_DONE:AH_FAILED;
}

int dc_agents_chat_prepare(dc_store *s,const char *chat,const char *input,
    char **expanded,void **context)
{
    if(s->agent_delivery||!input){
        *expanded=NULL;*context=NULL;
        const delivery *current=s->agent_delivery;
        return !current||!current->ordinary||ordinary_chat(s,chat);
    }
    ah_status status=prepare_delivery(s,chat,input,NULL,1,0,NULL,expanded,context);
    if(status==AH_DONE)s->agent_delivery=*context;
    return status==AH_DONE;
}

ah_status dc_agents_chat_prepare_queued_turn(dc_store *s,const char *chat,char **expanded,void **context)
{
    ah_status status=prepare_delivery(s,chat,"",NULL,1,1,NULL,expanded,context);
    if(status==AH_DONE)s->agent_delivery=*context;
    return status;
}

int dc_agents_chat_queued_turn(const dc_store *s)
{
    const delivery *d=s->agent_delivery;
    return s->chat_followup||(d&&d->queued_turn);
}

static int inbox_member(dc_store *s,const delivery *d)
{
    if(!member(s,d->project,d->chat))return 0;
    sqlite3_stmt *q=prep(s,"SELECT 1 FROM agent_mailbox_members WHERE agent=? AND project=? AND enabled=1");
    if(q){bind(q,1,d->chat);bind(q,2,d->project);}
    int current=q&&sqlite3_step(q)==SQLITE_ROW;
    sqlite3_finalize(q);
    return current;
}

int dc_agents_queued_turn_eligible(dc_store *s)
{
    const delivery *d=s->agent_delivery;
    return d&&d->queued_turn&&inbox_member(s,d);
}

int dc_agents_report_initial_claims(dc_store *s,const char *chat,const dc_hooks *hooks)
{
    delivery *d=s->agent_delivery;
    if(!d||!d->claimed||strcmp(d->chat,chat))return 0;
    report_claims(d,hooks);
    return 1;
}

int dc_agents_chat_finish(dc_store *s,void *context)
{
    delivery *d=context;
    if(!d)return 1;
    if(s->agent_delivery==d)s->agent_delivery=NULL;
    int clean=clear_delivery(d,!s->source_writer_failed);
    free((void*)d->project);
    free(d);
    return clean;
}
ah_status dc_agents_step_prepare(dc_store *s,const char *chat,const dc_hooks *hooks,
    const char **text_out,void **context)
{
    const delivery *job=s->agent_delivery;
    const char *project=job&&job->job&&!strcmp(chat,job->chat)?job->project:NULL;
    char *text=NULL;
    ah_status status=prepare_delivery(s,chat,"",project,0,0,hooks,&text,context);
    *text_out=text;
    return status;
}
int dc_agents_step_commit(void *context,int64_t sequence,J *message)
{
    delivery *d=context;
    return d&&consume_input(d,sequence,message);
}
ah_status dc_agents_step_finish(dc_store *s,void *context,int committed)
{
    delivery *d=context;
    if(!d)return AH_FAILED;
    d->committed=committed;
    free((void*)d->input);
    return dc_agents_chat_finish(s,d)?AH_DONE:AH_UNKNOWN;
}
typedef struct {delivery *delivery;const dc_hooks *outer;dc_store *store;uint64_t checked;int stopped;} observer;
static void job_event(observer *o,const char *name){
    const delivery *d=o->delivery;
    J *origin=json_object_new_object();
    if(!origin)return;
    text(origin,"job",d->job);
    text(origin,"chat",d->chat);
    text(origin,"project",d->project);
    text(origin,"task",d->task);
    json_object_object_add(origin,"generation",json_object_new_int64(d->generation));
    o->outer->event(o->outer->user,name,json_object_to_json_string_ext(origin,JSON_C_TO_STRING_PLAIN));
    json_object_put(origin);
}
static void event(void *raw,const char *name,const char *data){
    observer *o=raw;
    if(!o->outer||!o->outer->event)return;
    if(!strcmp(name,"permissions.live"))job_event(o,name);
    else o->outer->event(o->outer->user,name,data);
}
static int cancelled(void *raw);
static int approve(void *raw,const char *tool,const char *args){
 observer *o=raw;if(!o->outer||!o->outer->approve)return 0;
 if(o->outer->event)job_event(o,"agent.approval");
 int allowed=o->outer->approve(o->outer->user,tool,args);
 o->checked=0;
 return allowed&&!cancelled(o);
}
static int cancelled(void *raw){
 observer *o=raw;uint64_t now=now_ms();
 if(o->stopped||now>=o->delivery->budget->deadline||(o->outer&&o->outer->cancelled&&o->outer->cancelled(o->outer->user)))return 1;
 /* The owner control connection may cancel without this worker's UI callback.
  * Poll on the worker thread only, with a bounded frequency. A failed state read
  * is not permission to keep executing effects. */
 if(!o->checked||now-o->checked>=100){
  o->checked=now;
  o->stopped=!dc_extensions_agent_ready(o->store,o->delivery->job)||
      (o->delivery->ordinary&&!ordinary_chat(o->store,o->delivery->chat))||
      !dl_agent_job_live(o->store->db,o->delivery->job,o->delivery->generation,1);
 }
 return o->stopped;
}
static int interrupted(dc_store *s,const char *job,int64_t generation){
    sqlite3_stmt *q=prep(s,"SELECT 1 FROM agent_interrupts WHERE job=? AND generation=?");
    if(q){bind(q,1,job);sqlite3_bind_int64(q,2,generation);}
    int rc=q?sqlite3_step(q):SQLITE_ERROR;
    sqlite3_finalize(q);
    return rc!=SQLITE_DONE;
}
char *dc_agent_execute(dc_store *s,const char *job,const char *settings,const char *secret,const dc_hooks *hooks){
    return dc_agent_execute_with_vault(s,job,settings,secret,hooks,NULL);
}
char *dc_agent_execute_with_vault(dc_store *s,const char *job,const char *settings,const char *secret,
    const dc_hooks *hooks,const dc_model_vault *vault){
    return dc_agent_execute_with_knowledge(s,job,settings,secret,hooks,vault,NULL);
}
char *dc_agent_execute_with_knowledge(dc_store *s,const char *job,const char *settings,const char *secret,
    const dc_hooks *hooks,const dc_model_vault *vault,const dc_model_vault *embedding_vault){
    delegation_budget budget={.remaining=8,.deadline=now_ms()+300000,.vault=vault,.embedding_vault=embedding_vault};
#ifdef __APPLE__
    if(!s||!read_agent_limits(s,&budget))return NULL;
#endif
    return execute(s,job,settings,secret,hooks,&budget,NULL);
}
#ifdef __APPLE__
char *dc_agent_execute_manual_with_live_permissions(dc_store *s,const char *job,
    const char *chat,const char *project,int64_t sequence,int64_t generation,
    const char *settings,const char *secret,const dc_hooks *hooks,const dc_model_vault *vault,const dc_model_vault *embedding_vault,
    dc_live_permissions *control){
    if(!s||!s->agent_worker||s->goal_owner||s->agent_delivery||!id(chat)||!id(project)||
       !dc_live_permissions_arm(control))return NULL;
    manual_launch launch={chat,project,sequence,generation,control};
    delegation_budget budget={.remaining=8,.deadline=now_ms()+300000,.vault=vault,.embedding_vault=embedding_vault};
    char *out=read_agent_limits(s,&budget)?execute_job(s,job,settings,secret,hooks,&budget,NULL,&launch):NULL;
    dc_live_permissions_retire(control);
    return out;
}
#endif
static int native_job_input(dc_store *s,const char *job,const char *user,char **submitted,char **message_id){
 *submitted=NULL;*message_id=NULL;sqlite3_stmt *q=prep(s,"SELECT message FROM extension_agent_jobs WHERE job=?");if(q)bind(q,1,job);int rc=q?sqlite3_step(q):SQLITE_ERROR;if(rc==SQLITE_ROW)*message_id=strdup((const char*)sqlite3_column_text(q,0));sqlite3_finalize(q);if(rc==SQLITE_DONE)return 1;if(rc!=SQLITE_ROW||!*message_id)return 0;
 J *parts=json_object_new_array();q=prep(s,"SELECT body FROM extension_agent_inputs WHERE job=? AND kind='inject' AND status='queued' ORDER BY rowid");if(q)bind(q,1,job);size_t size=strlen(user)+40;
 while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){const char *raw=(const char*)sqlite3_column_text(q,0);J *message=raw&&strlen(raw)<=65536?dunlin_json_parse(raw,strlen(raw)):NULL,*content=get(message,"content");if(!json_object_is_type(content,json_type_array)){json_object_put(message);rc=SQLITE_ERROR;break;}for(size_t i=0;i<json_object_array_length(content);i++){J *block=json_object_array_get_idx(content,i);const char *value=str(block,"text");if(!value||!str(block,"type")||strcmp(str(block,"type"),"text")||size>65534||strlen(value)>65534-size){rc=SQLITE_ERROR;break;}size+=strlen(value)+2;json_object_array_add(parts,json_object_new_string(value));}json_object_put(message);if(rc==SQLITE_ERROR)break;}sqlite3_finalize(q);
 if(rc!=SQLITE_DONE||size>65536){json_object_put(parts);return 0;}*submitted=malloc(size);if(!*submitted){json_object_put(parts);return 0;}size_t used=0;for(size_t i=0;i<json_object_array_length(parts);i++){const char *value=json_object_get_string(json_object_array_get_idx(parts,i));used+=(size_t)snprintf(*submitted+used,size-used,"%s\n\n",value);}snprintf(*submitted+used,size-used,"[本轮用户消息]\n%s",user);json_object_put(parts);return 1;
}
static int mail_wake(dc_store *s,const char *job,int64_t *sequence){
    *sequence=0;
    sqlite3_stmt *q=prep(s,"SELECT w.sequence," AGENT_CLOSED_CHAT
        " FROM agent_mail_wakes w JOIN agent_jobs j ON j.id=w.job JOIN chats c ON c.id=j.chat WHERE w.job=?");
    if(q)bind(q,1,job);
    int rc=q?sqlite3_step(q):SQLITE_ERROR;
    if(rc==SQLITE_ROW)*sequence=sqlite3_column_int64(q,0);
    int ok=rc==SQLITE_DONE||(rc==SQLITE_ROW&&*sequence>0&&sqlite3_column_int(q,1));
    sqlite3_finalize(q);
    return ok;
}
static int ordinary_launch_owned(dc_store *s,const char *job,const char *origin){
    sqlite3_stmt *q=prep(s,"SELECT run FROM agent_ordinary_delegations WHERE job=?");
    if(q)bind(q,1,job);
    int rc=q?sqlite3_step(q):SQLITE_ERROR;
    const char *run=rc==SQLITE_ROW?(const char*)sqlite3_column_text(q,0):NULL;
    int allowed=origin?(run&&!strcmp(run,origin)):rc==SQLITE_DONE;
    sqlite3_finalize(q);
    return allowed;
}
static int matches_manual(const manual_launch *manual,const dl_agent_job *job){
    return !strcmp(manual->chat,job->chat)&&!strcmp(manual->project,job->project);
}
static char *execute_job(dc_store *s,const char *job,const char *settings,const char *secret,
    const dc_hooks *hooks,delegation_budget *budget,J *schema,const manual_launch *manual){
    if(!s||s->agent_delivery||!id(job)||!settings||strlen(settings)>262144)return NULL;
    J *cfg=dunlin_json_parse(settings,strlen(settings));dl_agent_scheduler *queue=scheduler(s);dl_agent_job j={0};dl_sched_status status=queue?dl_agent_job_get(queue,job,&j):DL_SCHED_STORAGE;
    int ordinary=ordinary_job(s,job);
    const char *profile=str(cfg,"desktop_profile_id");
    J *workflow=NULL;
    int continuation_ready=1;
    int project_basis_changed=0;
    int valid=workflow_job_load(s,job,&workflow)&&(!workflow||
        (json_object_get_boolean(get(workflow,"dispatchable"))&&dc_extensions_workflow_generation(s)>0))&&
        ordinary>=0&&dc_extensions_agent_ready(s,job)&&status==DL_SCHED_OK&&
        !strcmp(j.state,"queued")&&profile&&!strcmp(profile,j.model)&&
        (ordinary?ordinary_chat(s,j.chat):member(s,j.project,j.chat))&&
        ordinary_launch_owned(s,job,budget->ordinary_run);
    valid=valid&&(!manual||(!ordinary&&matches_manual(manual,&j)));
    J *workspace=valid?dc_chat_workspace_view(s,j.chat):NULL;
    char resource[129]="";
    valid=valid&&chat_resource(resource,j.chat,workspace,ordinary>0)&&!strcmp(resource,j.resource);
    json_object_put(workspace);
    /* 调度器读租约也用于消息接收，只有自动派发的只读子任务使用纯文本策略。 */
    int text_only=ordinary||(!j.write_access&&!strncmp(job,delegated_prefix,sizeof delegated_prefix-1));
#ifdef __APPLE__
    if(budget->pair&&!ordinary)text_only=0;
    if(valid&&budget->ordinary_run){
        /* 前台已经接收的附件、消息插入与续跑游标均绑定到父聊天，不转交子任务。 */
        json_object_object_del(cfg,"desktop_attachment_queue");
        json_object_object_del(cfg,"desktop_followup_basis");
        json_object_object_del(cfg,"desktop_turn_input");
        json_object_object_del(cfg,"desktop_delivery");
        json_object_object_del(cfg,"desktop_command_input");
        json_object_object_del(cfg,"desktop_native_round_budget");
        json_object_object_del(cfg,"desktop_topic_title");
        json_object_object_del(cfg,"desktop_knowledge");
        json_object_object_del(cfg,"desktop_project_context");
    }
#endif
    if(valid&&text_only){
        J *policy=json_object_new_string("noTools");
        valid=policy&&json_object_object_add(cfg,"desktop_tools",policy)==0;
        if(!valid)json_object_put(policy);
        else{
            json_object_object_del(cfg,"desktop_knowledge");
            json_object_object_del(cfg,"desktop_project_context");
            json_object_object_del(cfg,"desktop_attachment_queue");
            json_object_object_del(cfg,"desktop_followup_basis");
            json_object_object_del(cfg,"desktop_native_round_budget");
        }
    }
    if(valid){
        sqlite3_stmt *q=prep(s,ordinary?
            "SELECT a.basis,a.revision=(SELECT revision FROM configuration_registry WHERE singleton=1)"
            " FROM agent_ordinary_continuations a WHERE a.job=?":
            "SELECT a.basis,a.revision=(SELECT revision FROM configuration_registry WHERE singleton=1)"
            " FROM agent_project_continuations a WHERE a.job=?");
        if(q)bind(q,1,job);
        int rc=q?sqlite3_step(q):SQLITE_ERROR;
        valid=rc==SQLITE_DONE||rc==SQLITE_ROW;
        if(rc==SQLITE_ROW){
            continuation_ready=sqlite3_column_int(q,1);
            const char *basis=(const char *)sqlite3_column_text(q,0);
            J *frozen=basis&&strlen(basis)==64?json_object_new_string(basis):NULL;
            valid=frozen&&json_object_object_add(cfg,"desktop_followup_basis",frozen)==0;
            if(!valid)json_object_put(frozen);
            if(valid&&!ordinary&&continuation_ready){
                J *live=dc_native_followup_basis(s,j.chat);
                project_basis_changed=!json_object_get_boolean(get(live,"ok"))||
                    !json_object_equal(frozen,get(get(live,"data"),"basis"));
                json_object_put(live);
            }
        }
        sqlite3_finalize(q);
        if(valid&&(text_only||budget->ordinary_run||rc==SQLITE_ROW)){
            settings=json_object_to_json_string_ext(cfg,JSON_C_TO_STRING_PLAIN);
            valid=settings!=NULL;
        }
    }
    if(!valid){json_object_put(workflow);json_object_put(cfg);dl_agent_job_clear(&j);dl_agent_scheduler_close(queue);return strdup("{\"status\":\"failed\",\"text\":\"协作任务、模型或工作区已变化，未发送请求。\"}");}
    dl_agent_job_clear(&j);
    status=manual?dl_agent_claim_offer(queue,job,manual->chat,manual->project,
        manual->sequence,manual->generation,&j):dl_agent_claim_id(queue,job,&j);
#ifdef __APPLE__
    /* 同一身份的其他批次可能先取得空槽。只有当前调用已接纳的子任务可以等待，
     * 不能重试人工触发的旧提议，也不能在等待中重新入队已取消的任务。 */
    int wait_for_slot=budget->wait_for_slot;
    for(unsigned i=0;!wait_for_slot&&i<budget->activity.count;i++)
        if(!strcmp(budget->activity.jobs[i],job))wait_for_slot=1;
    while(status==DL_SCHED_EMPTY&&wait_for_slot&&!manual){
        dl_agent_job waiting={0};
        int queued=dl_agent_job_get(queue,job,&waiting)==DL_SCHED_OK&&!strcmp(waiting.state,"queued");
        dl_agent_job_clear(&waiting);
        if(!queued||now_ms()>=budget->deadline||(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))){
            json_object_put(workflow);json_object_put(cfg);dl_agent_scheduler_close(queue);
            return strdup("{\"status\":\"cancelled\",\"text\":\"等待执行槽时已取消或超时，没有发送模型请求。\"}");
        }
        nanosleep(&(struct timespec){.tv_nsec=10000000},NULL);
        status=dl_agent_claim_id(queue,job,&j);
    }
#endif
    if(status!=DL_SCHED_OK){json_object_put(workflow);json_object_put(cfg);dl_agent_scheduler_close(queue);return strdup("{\"status\":\"busy\",\"text\":\"任务尚未取得执行资格。\"}");}
#ifdef __APPLE__
    if(budget->on_claim)budget->on_claim(budget->claim_context);
#endif
    child_snapshot(budget,s,NULL);
    int64_t wake=0;
    int wake_ready=ordinary||mail_wake(s,job,&wake);
    char *native_input=NULL,*native_id=NULL;
    int native_ready=ordinary||native_job_input(s,job,j.task,&native_input,&native_id);
    delivery d={.task=j.task,.chat=j.chat,.project=ordinary?NULL:j.project,.job=j.id,.model=j.model,
        .generation=j.generation,.settings=settings,.secret=secret,.hooks=hooks,.budget=budget,
        .native_text=native_id?j.task:NULL,.native_id=native_id,.ordinary=ordinary,.structured_schema=schema};
#ifdef __APPLE__
    d.worker=s;
#endif
    if(!ordinary)d.mail=mailbox(s);
    int ready=continuation_ready&&!project_basis_changed&&wake_ready&&native_ready&&d.mail&&
        dl_agent_mailbox_member(d.mail,j.project,j.chat,1)==DL_MAIL_OK;
    char *input=workflow?NULL:ordinary?strdup(j.task):ready?(wake?claim_inbox(&d,"",0,wake):claim_input(&d,native_input?native_input:j.task,1)):NULL;
    /* The switch belongs to this claimed generation, never to the store or
     * shared delegation budget. Model-created children use a reserved prefix. */
    if(manual&&!wake&&!workflow&&!native_id&&
       strncmp(j.id,delegated_prefix,sizeof delegated_prefix-1))
        d.live_permissions=manual->control;
#ifdef __APPLE__
    if(d.live_permissions&&!*j.parent){
        budget->review_user=j.task;
        budget->review_model=j.model;
    }
#endif
    if(ordinary)d.input=input;
    char *result=NULL;
    if(!continuation_ready)
        result=strdup("{\"status\":\"failed\",\"text\":\"模型配置已更新，请从任务记录重新提交。\"}");
    else if(project_basis_changed)
        result=strdup("{\"status\":\"busy\",\"text\":\"项目聊天已变化，请核对后重新提交续跑任务。\"}");
    else if(workflow&&ready)result=workflow_job_execute(s,&d,workflow);
    else if(input&&wake&&!*input)result=strdup("{\"status\":\"completed\",\"text\":\"该消息已处理或已撤回。\"}");
    else if(input){
        observer o={.delivery=&d,.outer=hooks,.store=s};
        dc_hooks observed={&o,event,approve,cancelled};
        J *wake_settings=NULL;
        const char *run_settings=settings;
        if(wake){
            J *basis=dc_native_followup_basis(s,j.chat),*data=get(basis,"data");
            const char *model=str(data,"model");
            if(json_object_get_boolean(get(basis,"ok"))&&model&&!strcmp(model,j.model)&&get(data,"basis")){
                wake_settings=dunlin_json_parse(settings,strlen(settings));
                if(wake_settings)json_object_object_add(wake_settings,"desktop_followup_basis",json_object_get(get(data,"basis")));
            }
            json_object_put(basis);
            run_settings=wake_settings?json_object_to_json_string_ext(wake_settings,JSON_C_TO_STRING_PLAIN):NULL;
        }
        J *prepared=NULL;
        const char *prompt=wake?d.knowledge_text:j.task;
        int semantic=run_settings&&!ordinary&&!native_id&&budget->embedding_vault&&prompt;
        if(semantic)
            prepared=dc_prepare_turn_knowledge(s,j.chat,prompt,cfg,&observed,budget->embedding_vault);
        if(semantic&&cancelled(&o))
            result=strdup("{\"status\":\"cancelled\",\"text\":\"任务在发送模型请求前已停止。\"}");
        else if(semantic&&!(wake?inbox_member(s,&d):member(s,j.project,j.chat)))
            result=strdup("{\"status\":\"failed\",\"text\":\"协作任务的项目范围已改变，未发送请求。\"}");
        else if(run_settings){
            s->agent_delivery=&d;
            result=dc_run_agent_with_knowledge(s,j.chat,run_settings,input,&observed,secret,NULL,prepared);
            s->agent_delivery=NULL;
        }
        json_object_put(prepared);
        json_object_put(wake_settings);
    }
    if(!clear_delivery(&d,1)){
        free(result);
        result=strdup("{\"status\":\"unknown\",\"text\":\"协作消息认领待恢复。\"}");
    }
    if(!result)result=strdup("{\"status\":\"failed\",\"text\":\"协作任务执行或收件箱准备失败。\"}");
    J *out=result?dunlin_json_parse(result,strlen(result)):NULL;const char *outcome=str(out,"status");
    if(schema&&outcome&&!strcmp(outcome,"completed")){
        const char *receipt=str(out,"text");
        if(d.structured_value&&receipt&&!strcmp(receipt,structured_receipt)){
            json_object_object_add(out,"structured",json_object_get(d.structured_value));
        }else{
            text(out,"status","failed");
            text(out,"text","The child completed without a committed structured result.");
        }
        free(result);
        result=strdup(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN));
        if(!result)text(out,"status","unknown");
        outcome=str(out,"status");
    }
    json_object_put(d.structured_value);
    if(outcome&&!strcmp(outcome,"cancelled")&&!interrupted(s,job,j.generation))dl_agent_cancel(queue,job);
    int began=sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)==SQLITE_OK;
    status=began?dl_agent_finish_in_transaction(queue,job,j.generation,
        outcome&&!strcmp(outcome,"completed")?"succeeded":"failed"):DL_SCHED_STORAGE;
#ifdef __APPLE__
    if(status==DL_SCHED_STALE)status=finish_parked_job(s,job,j.generation,outcome);
#endif
    if(status==DL_SCHED_OK&&outcome&&strcmp(outcome,"cancelled")&&strcmp(outcome,"unknown")){
        dl_agent_job settled={0};
        status=dl_agent_job_get(queue,job,&settled);
        if(status==DL_SCHED_OK&&!strcmp(settled.state,"cancelled")){
            free(result);result=strdup("{\"status\":\"cancelled\",\"text\":\"协作任务已收到中断。已提交结果保留在聊天中。\"}");
            outcome="cancelled";
        }
        dl_agent_job_clear(&settled);
    }
    if(!outcome)outcome="failed";
#ifdef __APPLE__
    /* 回合成功和动作是否落盘分别结算。根任务也要上报未完成的子动作，
     * 排除纯文本叶子、空收件箱唤醒和没有对话回合的 Workflow 调度作业。 */
    const char *effect=NULL;
    if(status==DL_SCHED_OK&&input&&*input&&!text_only&&!workflow&&!strcmp(outcome,"completed")){
        effect=child_effect_failure(s,j.chat,schema!=NULL);
        if(effect){
            int added=put(out,"effectFailure",json_object_new_string(effect));
            const char *serialized=added?json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN):NULL;
            char *revised=serialized?strdup(serialized):NULL;
            if(revised){free(result);result=revised;}
            else status=DL_SCHED_STORAGE;
        }
    }
#endif
    sqlite3_stmt *q=status==DL_SCHED_OK?prep(s,"INSERT OR REPLACE INTO agent_job_results(job,status) VALUES(?,?)"):NULL;
    if(q){bind(q,1,job);bind(q,2,outcome);}
    int recorded=q&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
#ifdef __APPLE__
    if(recorded)recorded=record_agent_failure(s,job,outcome,str(out,"text"),effect);
#endif
    if(recorded&&*d.workflow_stage)recorded=workflow_discard_unpublished(s,d.job);
    if(recorded&&workflow)recorded=workflow_job_finish(s,job,result);
    if(recorded&&wake&&d.committed)recorded=record_settlement_report(s,&j,wake,outcome,str(out,"text"));
    if(recorded)recorded=sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK;
    if(recorded)flush_reports(s,queue);
    else{
        if(began)sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
        free(result);
        result=strdup("{\"status\":\"unknown\",\"text\":\"任务结果记录未完成，请核对原始聊天和工具回执，不要重复执行。\"}");
    }
    json_object_put(workflow);json_object_put(out);json_object_put(cfg);free(input);free(native_input);free(native_id);dl_agent_job_clear(&j);dl_agent_scheduler_close(queue);return result;
}
int dc_agents_forget_chat(dc_store *s,const char *chat){
    const char *queries[]={"DELETE FROM agent_settlement_reports WHERE chat=? OR recipient=?","DELETE FROM agent_job_views WHERE job IN(SELECT id FROM agent_jobs WHERE chat=?)","DELETE FROM agent_job_results WHERE job IN(SELECT id FROM agent_jobs WHERE chat=?)","UPDATE agent_jobs SET parent='' WHERE parent IN(SELECT id FROM agent_jobs WHERE chat=?)","DELETE FROM agent_jobs WHERE chat=?","DELETE FROM agent_mailbox_members WHERE agent=?","DELETE FROM agent_mailbox_messages WHERE sender=? OR receiver=?"};
    for(size_t i=0;i<sizeof queries/sizeof *queries;i++){sqlite3_stmt *q=prep(s,queries[i]);if(!q)return 0;bind(q,1,chat);if(sqlite3_bind_parameter_count(q)==2)bind(q,2,chat);int ok=sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);if(!ok)return 0;}return 1;
}

typedef struct {
    dc_store *store;
    const ah_tool_service *base;
    delivery *parent;
    int64_t workflow_generation;
    delivery ordinary_parent;
    delegation_budget ordinary_budget;
} agent_tools;
static J *workflow_schema(void);
static ah_status workflow_check(agent_tools *,J *,int *,int *,char *,size_t);
static ah_status workflow_call(agent_tools *,J *,const ah_hooks *,size_t,unsigned,char **);
static ah_status workflow_background_submit(agent_tools *,J *,size_t,char **);
#ifdef __APPLE__
int dc_agents_project_pair(const dc_store *store){
    delivery *d=store->agent_delivery;
    return d&&d->budget&&d->budget->pair;
}
dc_project_pair *dc_agents_managed_pair(const dc_store *store){
    const delivery *d=store?store->agent_delivery:NULL;
    return d&&d->budget&&d->budget->managed?d->budget->pair:NULL;
}
static int pair_local_shell(const delegation_budget *budget,const char *name){
    return budget->managed&&name&&!strcmp(name,"shell")&&dc_workspace_local_command_available();
}
static int pair_file_tool(const char *name){
    const char *names[]={"read_file","read","list_files","glob","grep","write_file","patch_file","write","edit"};
    for(size_t i=0;name&&i<sizeof names/sizeof names[0];i++)if(!strcmp(name,names[i]))return 1;
    return 0;
}
#endif
static void append_structured_output(agent_tools *t,J *a){
    if(t->parent->structured_schema){
        J *tool=json_tokener_parse("{\"type\":\"function\",\"function\":{\"name\":\"structured_output\","
            "\"description\":\"Submit the final answer matching the supplied schema and finish this child turn.\"}}");
        if(tool){
            json_object_object_add(get(tool,"function"),"parameters",json_object_get(t->parent->structured_schema));
            json_object_array_add(a,tool);
        }
    }
}
static J *agent_schema(void *raw){
    agent_tools *t=raw;J *a=t->base->schema(t->base->ctx);
#ifdef __APPLE__
    if(t->parent->budget->pair){
        if(!a)return NULL;
        for(size_t i=json_object_array_length(a);i;i--){
            J *fn=get(json_object_array_get_idx(a,i-1),"function");
            const char *name=str(fn,"name");
            if(!pair_file_tool(name)&&!pair_local_shell(t->parent->budget,name))json_object_array_del_idx(a,i-1,1);
        }
        if(t->parent->budget->managed&&t->parent->budget->remaining){
            J *leaf=json_tokener_parse("{\"type\":\"function\",\"function\":{\"name\":\"delegate_agent\","
                "\"description\":\"Request separate approval for one fresh, text-only subtask on the same model. Shares the root quota and deadline. No further delegation.\","
                "\"parameters\":{\"type\":\"object\",\"properties\":{\"task\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":16384}},"
                "\"required\":[\"task\"],\"additionalProperties\":false}}}");
            if(leaf)json_object_array_add(a,leaf);
        }
        append_structured_output(t,a);
        return a;
    }
#endif
    J *entry=json_tokener_parse("{\"type\":\"function\",\"function\":{\"name\":\"delegate_agent\",\"description\":\"Delegate one bounded subtask in this project and wait for its result. Defaults to the parent model. To select another model, use both profile and revision from list_agent_models. Choose fresh context (default) or fork to inherit completed parent turns. Requires explicit approval. Child effects require separate approval.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"task\":{\"type\":\"string\",\"maxLength\":16384},\"context\":{\"type\":\"string\",\"enum\":[\"fresh\",\"fork\"]},\"profile\":{\"type\":\"string\",\"maxLength\":64},\"revision\":{\"type\":\"integer\",\"minimum\":0}},\"required\":[\"task\"],\"additionalProperties\":false}}}");
    if(t->parent->budget->ordinary_run&&entry)
        text(get(entry,"function"),"description","Request explicit approval to delegate one text-only task and wait for the result. The child has no tools. Choose fresh context (default) or fork to inherit completed turns. Use both profile and revision from list_agent_models to select another model.");
#ifdef __APPLE__
    if(entry){
        J *function=get(entry,"function");
        const char *description=str(function,"description");
        char guidance[1536];
        snprintf(guidance,sizeof guidance,"%s Remaining shared quota: %u children. Root time budget: %u seconds. "
            "When the user asks to use multiple agents (多 Agent 协作、启用子代理、分工处理), "
            "use delegate_parallel for independent tasks when available. For dependent tasks call delegate_agent sequentially. "
            "Synthesize actual results. Respect refusals. Never infer approval from a request.",
            description?description:"",
            t->parent->budget->remaining,t->parent->budget->seconds);
        text(function,"description",guidance);
    }
#endif
    json_object_array_add(a,entry);
#ifdef __APPLE__
    J *pair=json_tokener_parse("{\"type\":\"function\",\"function\":{\"name\":\"delegate_parallel\",\"description\":\"Run independent text-only tasks concurrently with the parent model. Give each self-contained instructions. Each requires approval. No tools or nested delegation. Return results in input order.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"tasks\":{\"type\":\"array\",\"minItems\":2,\"maxItems\":2,\"items\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":16384}}},\"required\":[\"tasks\"],\"additionalProperties\":false}}}");
    unsigned capacity=t->parent->budget->concurrency;
    if(capacity<2){json_object_put(pair);pair=NULL;}
    if(pair){
        J *tasks=get(get(get(get(pair,"function"),"parameters"),"properties"),"tasks");
        json_object_object_add(tasks,"maxItems",json_object_new_int((int)capacity));
    }
    if(pair&&!t->parent->ordinary){
        J *fn=get(pair,"function");
        text(fn,"description","Run independent tasks concurrently. Use project for file reads, searches and approved writes. Give each agent its own files. Read first, preserve version hashes, reconcile conflicts. Use managed only if also needed for sandboxed local shell, registered plugin tools or one text-only subtask per child, subject to permissions and shared limits. Unknown file scopes serialize. Omit tools for text only. Each task requires approval. Results in input order.");
        json_object_object_add(get(get(fn,"parameters"),"properties"),"tools",
            json_tokener_parse("{\"type\":\"string\",\"enum\":[\"project\",\"managed\"]}"));
    }
    if(pair)json_object_array_add(a,pair);
#endif
    json_object_array_add(a,json_tokener_parse(
        "{\"type\":\"function\",\"function\":{\"name\":\"list_agent_models\","
        "\"description\":\"Read configured model profiles and the configuration revision for delegate_agent. Use next_offset for another page.\","
        "\"parameters\":{\"type\":\"object\",\"properties\":{\"offset\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":4096}},\"additionalProperties\":false}}}"));
    if(t->parent->budget->ordinary_run)return a;
    append_structured_output(t,a);
    if(t->workflow_generation>0&&dc_extensions_workflow_generation(t->store)==t->workflow_generation)
        json_object_array_add(a,workflow_schema());
    json_object_array_add(a,json_tokener_parse("{\"type\":\"function\",\"function\":{\"name\":\"send_child_message\",\"description\":\"Send approved mail to a direct child by its original job ID. A working child can receive it at the next step; the desktop dispatches a queued continuation for an idle child. Returns the delivery receipt without waiting for a reply. Reuse id for an exact retry.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"agent_id\":{\"type\":\"string\",\"maxLength\":64},\"id\":{\"type\":\"string\",\"maxLength\":64},\"message\":{\"type\":\"string\",\"maxLength\":16384}},\"required\":[\"agent_id\",\"id\",\"message\"],\"additionalProperties\":false}}}"));
    json_object_array_add(a,json_tokener_parse("{\"type\":\"function\",\"function\":{\"name\":\"send_parent_message\",\"description\":\"Send approved mail to the parent recorded for this child conversation. A working parent can receive it at the next step; the desktop continues an idle parent in its original chat. Returns the delivery receipt without waiting for a reply. Reuse id for an exact retry.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"string\",\"maxLength\":64},\"message\":{\"type\":\"string\",\"maxLength\":16384}},\"required\":[\"id\",\"message\"],\"additionalProperties\":false}}}"));
    json_object_array_add(a,json_tokener_parse("{\"type\":\"function\",\"function\":{\"name\":\"interrupt_agent\",\"description\":\"Request an interrupt by a live descendant job ID or the original ID of a direct child. Requires approval. Returns when the request is recorded. The target retains its mailbox and its children keep running.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"agent_id\":{\"type\":\"string\",\"maxLength\":64}},\"required\":[\"agent_id\"],\"additionalProperties\":false}}}"));
    json_object_array_add(a,json_tokener_parse("{\"type\":\"function\",\"function\":{\"name\":\"list_project_agents\",\"description\":\"List joined conversation participants in this project. IDs are scoped to this project.\",\"parameters\":{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}}}"));
    json_object_array_add(a,json_tokener_parse("{\"type\":\"function\",\"function\":{\"name\":\"send_agent_message\",\"description\":\"Queue a message to another conversation in this project. Requires approval. Choose next-step for the next safe boundary, or next-turn for a new turn; queued is not read or task completion. Reuse the same id only for an exact retry.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"receiver\":{\"type\":\"string\",\"maxLength\":64},\"id\":{\"type\":\"string\",\"maxLength\":64},\"target\":{\"type\":\"string\",\"enum\":[\"next-step\",\"next-turn\"]},\"text\":{\"type\":\"string\",\"maxLength\":16384}},\"required\":[\"receiver\",\"id\",\"text\"],\"additionalProperties\":false}}}"));return a;
}
static ah_status agent_check(void *raw,const char *name,J *args,int *approval,int *effect,char *error,size_t cap){
    agent_tools *t=raw;
#ifdef __APPLE__
    if(t->parent->budget->pair&&!(t->parent->structured_schema&&!strcmp(name,"structured_output"))){
        delegation_budget *budget=t->parent->budget;
        if(budget->managed&&!strcmp(name,"delegate_agent")){
            const char *task=str(args,"task");
            if(!task||!*task||strlen(task)>16384||strlen(task)!=(size_t)json_object_get_string_len(get(args,"task"))||
               json_object_object_length(args)!=1||!ah_utf8_text(task,strlen(task))){
                snprintf(error,cap,"expected one text-only task");return AH_INVALID_ARGUMENTS;
            }
            if(!budget->remaining||now_ms()>=budget->deadline){
                snprintf(error,cap,"shared delegation budget exhausted");return AH_BUDGET;
            }
            *approval=*effect=1;
            return AH_DONE;
        }
        if(!pair_file_tool(name)&&!(pair_local_shell(budget,name)&&!dc_remote_ssh_request(name,args))){
            snprintf(error,cap,"tool outside the approved parallel scope");return AH_DENIED;
        }
        return t->base->check(t->base->ctx,name,args,approval,effect,error,cap);
    }
    if(!strcmp(name,"delegate_parallel")){
        J *tasks=get(args,"tasks");
        int project=json_object_object_get_ex(args,"tools",NULL);
        const char *mode=str(args,"tools");
        if(project&&(t->parent->ordinary||!mode||(strcmp(mode,"project")&&strcmp(mode,"managed"))||
           strlen(mode)!=(size_t)json_object_get_string_len(get(args,"tools"))))goto invalid_pair;
        if(!json_object_is_type(tasks,json_type_array)||json_object_object_length(args)!=1+project)
            goto invalid_pair;
        size_t count=json_object_array_length(tasks);
        if(count<2||count>t->parent->budget->concurrency||count>DC_AGENT_MAX_CHILDREN)goto invalid_pair;
        for(size_t i=0;i<count;i++){
            J *item=json_object_array_get_idx(tasks,i);
            if(!json_object_is_type(item,json_type_string))goto invalid_pair;
            const char *value=json_object_get_string(item);
            if(!value||!*value||strlen(value)>16384||strlen(value)!=(size_t)json_object_get_string_len(item)||
               !ah_utf8_text(value,strlen(value)))goto invalid_pair;
        }
        if(t->parent->budget->remaining<count||now_ms()>=t->parent->budget->deadline){
            snprintf(error,cap,"shared delegation budget exhausted");return AH_BUDGET;
        }
        *approval=*effect=1;return AH_DONE;
invalid_pair:
        snprintf(error,cap,"expected independent tasks within the configured concurrency limit");return AH_INVALID_ARGUMENTS;
    }
#endif
    if(t->parent->budget->ordinary_run&&strcmp(name,"delegate_agent")&&strcmp(name,"list_agent_models"))
        return t->base->check(t->base->ctx,name,args,approval,effect,error,cap);
    if(t->parent->structured_schema&&!strcmp(name,"structured_output")){
        if(!dl_agent_schema_matches(t->parent->structured_schema,args)||
           strlen(json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN))>65536){
            snprintf(error,cap,"Structured output must match the requested object schema.");
            return AH_INVALID_ARGUMENTS;
        }
        *approval=*effect=0;
        return AH_DONE;
    }
    if(!strcmp(name,"workflow"))return workflow_check(t,args,approval,effect,error,cap);
    if(!strcmp(name,"list_agent_models")){
        J *offset=get(args,"offset");
        if(!json_object_is_type(args,json_type_object)||json_object_object_length(args)!=(offset!=NULL)||
           (offset&&(!json_object_is_type(offset,json_type_int)||json_object_get_int64(offset)<0||
                     json_object_get_uint64(offset)>4096))){
            snprintf(error,cap,"invalid model page arguments");return AH_INVALID_ARGUMENTS;
        }
        *approval=*effect=0;
        return AH_DONE;
    }
    if(!strcmp(name,"list_project_agents")){if(!json_object_is_type(args,json_type_object)||json_object_object_length(args)){snprintf(error,cap,"unexpected arguments");return AH_INVALID_ARGUMENTS;}*approval=*effect=0;return AH_DONE;}
    if(!strcmp(name,"send_child_message")||!strcmp(name,"send_parent_message")){
        const char *message=str(args,"message");
        int parent=!strcmp(name,"send_parent_message");
        if((!parent&&!id(str(args,"agent_id")))||!id(str(args,"id"))||!message||!*message||strlen(message)>16384||
           !ah_utf8_text(message,strlen(message))||json_object_object_length(args)!=(parent?2:3)){
            snprintf(error,cap,"invalid family message");return AH_INVALID_ARGUMENTS;
        }
        *approval=*effect=1;return AH_DONE;
    }
    if(!strcmp(name,"interrupt_agent")){
        const char *target=str(args,"agent_id");
        if(!id(target)||json_object_object_length(args)!=1||!strcmp(target,t->parent->job)){
            snprintf(error,cap,"invalid descendant job id");return AH_INVALID_ARGUMENTS;
        }
        *approval=*effect=1;return AH_DONE;
    }
    if(!strcmp(name,"send_agent_message")){
        const char *receiver=str(args,"receiver"),*message=str(args,"id"),*body=str(args,"text");
        dl_mail_target target;
        if(!id(receiver)||!id(message)||!body||!*body||strlen(body)>16384||!ah_utf8_text(body,strlen(body))
            ||json_object_object_length(args)!=3+(get(args,"target")!=NULL)||!message_target(args,&target)
            ||!member(t->store,t->parent->project,receiver)){snprintf(error,cap,"invalid project message scope or payload");return AH_INVALID_ARGUMENTS;}*approval=*effect=1;return AH_DONE;
    }
    if(strcmp(name,"delegate_agent"))return t->base->check(t->base->ctx,name,args,approval,effect,error,cap);
    const char *task=str(args,"task"),*context=str(args,"context"),*profile=str(args,"profile");
    int has_context=get(args,"context")!=NULL;
    int has_profile=json_object_object_get_ex(args,"profile",NULL);
    int has_revision=json_object_object_get_ex(args,"revision",NULL);
    J *revision=get(args,"revision");
    if(!task||!*task||strlen(task)>16384||!ah_utf8_text(task,strlen(task))||
       json_object_object_length(args)!=1+has_context+has_profile+has_revision||
       has_profile!=has_revision||
       (has_profile&&(!id(profile)||!json_object_is_type(revision,json_type_int)||
                      json_object_get_int64(revision)<0||json_object_get_uint64(revision)>INT64_MAX))||
       (has_context&&(!context||(strcmp(context,"fresh")&&strcmp(context,"fork"))))){
        snprintf(error,cap,"invalid child task or context");return AH_INVALID_ARGUMENTS;
    }
    if(!t->parent->budget->remaining||now_ms()>=t->parent->budget->deadline){snprintf(error,cap,"shared delegation budget exhausted");return AH_BUDGET;}
    *approval=*effect=1;return AH_DONE;
}
static void child_event(void *raw,const char *name,const char *data){
    delivery *d=raw;
    if(!strcmp(name,"agent.approval")){if(d->hooks&&d->hooks->event)d->hooks->event(d->hooks->user,name,data);return;}
    /* Child source and trajectory are persisted by its own run. Do not merge
       child text deltas into the parent bubble or forward child commit cursors. */
    if(d->hooks&&d->hooks->event)d->hooks->event(d->hooks->user,"agent.child.progress","{}");
}
static int child_approve(void *raw,const char *name,const char *args){delivery *d=raw;return d->hooks&&d->hooks->approve&&d->hooks->approve(d->hooks->user,name,args);}
static int child_cancelled(void *raw){
    delivery *d=raw;
    if(now_ms()>=d->budget->deadline||(d->hooks&&d->hooks->cancelled&&d->hooks->cancelled(d->hooks->user)))return 1;
#ifdef __APPLE__
    /* 父任务交出槽位后仍可被另一条控制连接按代次中断，宿主取消钩子未必知情。 */
    if(d->job&&(!d->worker||!dl_agent_job_live(d->worker->db,d->job,d->generation,1)))return 1;
#endif
    return 0;
}
static J *agent_registry(dc_store *s){
    J *query=json_object_new_object();text(query,"op","config.list");
    J *registry=dc_config_request(s,query);json_object_put(query);
    return registry;
}
static void free_child_secret(char *secret){
    if(!secret)return;
    volatile char *wipe=secret;
    for(size_t length=strlen(secret);length;length--)*wipe++=0;
    free(secret);
}
static int admit_with_access(dc_store *s,delivery *d,const char *task,int fork,const char *model,J *revision,char job[49],int writing){
    J *registry=revision?NULL:agent_registry(s);
    if(!revision)revision=get(get(registry,"data"),"revision");
    unsigned char random[16];sqlite3_randomness(sizeof random,random);char digest[65];dc_sha256(random,sizeof random,digest);snprintf(job,49,"%s%.32s",delegated_prefix,digest);
    J *query=json_object_new_object();text(query,"op","agents.create");text(query,"id",job);text(query,"project",d->project);text(query,"model",model);text(query,"parent",d->job);text(query,"task",task);json_object_object_add(query,"revision",json_object_get(revision));
    if(!d->job)text(query,"context",fork?"fork":"fresh");
    J *created=create_with_access(s,query,(fork||!d->job)?d:NULL,0,writing);
    json_object_put(query);json_object_put(registry);int admitted=json_object_get_boolean(get(created,"ok"));json_object_put(created);
#ifdef __APPLE__
    child_activity *a=&d->budget->activity;
    if(admitted&&a->count<8){
        if(!a->count)a->observer=d->hooks;
        snprintf(a->jobs[a->count++],49,"%s",job);
    }
#endif
    return admitted;
}
static int admit_child(dc_store *s,delivery *d,const char *task,int fork,const char *model,J *revision,char job[49]){
    return admit_with_access(s,d,task,fork,model,revision,job,d->job!=NULL);
}
#ifdef __APPLE__
#include "agent_parallel.inc"
#endif
#include "agent_workflow.inc"
#include "agent_workflow_jobs.inc"
static ah_status list_agent_models(dc_store *s,J *args,size_t cap,char **out){
    *out=NULL;
    J *registry=agent_registry(s),*data=get(registry,"data"),*models=get(data,"models");
    if(!json_object_get_boolean(get(registry,"ok"))||!json_object_is_type(models,json_type_array)){
        json_object_put(registry);
        return AH_READ_FAILED;
    }
    size_t start=(size_t)json_object_get_int(get(args,"offset")),count=json_object_array_length(models);
    size_t next=start;
    J *result=json_object_new_object(),*page=json_object_new_array();
    if(!result||!page){
        json_object_put(page);json_object_put(result);json_object_put(registry);return AH_READ_FAILED;
    }
    json_object_object_add(result,"revision",json_object_get(get(data,"revision")));
    json_object_object_add(result,"models",page);
    for(;next<count&&next-start<20;next++){
        J *model=json_object_array_get_idx(models,next),*row=json_object_new_object();
        if(!row){json_object_put(result);json_object_put(registry);return AH_READ_FAILED;}
        text(row,"profile",str(model,"id"));
        text(row,"name",str(model,"name"));
        json_object_array_add(page,row);
    }
    if(next<count)json_object_object_add(result,"next_offset",json_object_new_int64((int64_t)next));
    const char *encoded=json_object_to_json_string_ext(result,JSON_C_TO_STRING_PLAIN);
    int fits=encoded&&strlen(encoded)<=cap;
    if(fits)*out=strdup(encoded);
    json_object_put(result);
    json_object_put(registry);
    return !fits?AH_BUDGET:*out?AH_DONE:AH_READ_FAILED;
}
static J *delegate_settings(dc_store *s,delivery *d,const char *profile,J *revision){
    J *query=json_object_new_object();
    if(!query)return NULL;
    text(query,"op","config.model");
    text(query,"id",profile);
    json_object_object_add(query,"revision",json_object_get(revision));
    J *response=dc_config_request(s,query);
    json_object_put(query);
    J *basis=dunlin_json_parse(d->settings,strlen(d->settings));
    J *cfg=basis&&json_object_get_boolean(get(response,"ok"))?json_object_get(get(response,"data")):NULL;
    if(cfg)inherit_child_settings(cfg,basis);
    json_object_put(basis);
    json_object_put(response);
    return cfg;
}
static ah_status agent_call(void *raw,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
    agent_tools *t=raw;
#ifdef __APPLE__
    if(t->parent->budget->pair&&!(t->parent->structured_schema&&!strcmp(name,"structured_output"))){
        if(t->parent->budget->managed&&!strcmp(name,"delegate_agent")){
            char error[256];int approval=0,effect=0;
            ah_status status=agent_check(raw,name,args,&approval,&effect,error,sizeof error);
            if(status!=AH_DONE){*out=strdup(error);return status;}
            return parallel_nested(t,str(args,"task"),hooks,cap,out);
        }
        if(pair_local_shell(t->parent->budget,name)&&!dc_remote_ssh_request(name,args))
            return dc_project_pair_shell(t->parent->budget->pair,t->base,args,hooks,cap,timeout,out);
        if(!pair_file_tool(name)){*out=NULL;return AH_DENIED;}
        return dc_project_pair_call(t->parent->budget->pair,t->base,name,args,hooks,cap,timeout,out);
    }
    if(!strcmp(name,"delegate_parallel")){
        int approval=0,effect=0;char error[128];
        ah_status status=agent_check(raw,name,args,&approval,&effect,error,sizeof error);
        if(status!=AH_DONE){*out=strdup(error);return status;}
        const char *mode=str(args,"tools");
        return parallel_pair(t,get(args,"tasks"),!mode?0:!strcmp(mode,"managed")?2:1,cap,out);
    }
#endif
    if(t->parent->budget->ordinary_run&&strcmp(name,"delegate_agent")&&strcmp(name,"list_agent_models"))
        return t->base->call(t->base->ctx,name,args,hooks,cap,timeout,out);
    if(t->parent->structured_schema&&!strcmp(name,"structured_output")){
        *out=NULL;
        if(t->parent->structured_value)return AH_DENIED;
        if(cap<strlen(structured_receipt))return AH_BUDGET;
        *out=strdup(structured_receipt);
        if(!*out)return AH_FAILED;
        t->parent->structured_value=json_object_get(args);
        return AH_TOOL_CONCLUDE;
    }
    if(!strcmp(name,"workflow"))return workflow_call(t,args,hooks,cap,timeout,out);
    if(!strcmp(name,"list_agent_models")){
        char error[128];int approval=0,effect=0;
        ah_status status=agent_check(raw,name,args,&approval,&effect,error,sizeof error);
        if(status!=AH_DONE){*out=strdup(error);return status;}
        return list_agent_models(t->store,args,cap,out);
    }
    if(!strcmp(name,"send_child_message")||!strcmp(name,"send_parent_message")){
        char error[128];int approval=0,effect=0;
        ah_status status=agent_check(raw,name,args,&approval,&effect,error,sizeof error);
        if(status!=AH_DONE){*out=strdup(error);return status;}
        if(cap<256){*out=NULL;return AH_BUDGET;}
        J *response=send_family_mail(t->store,t->parent,args,!strcmp(name,"send_parent_message"));
        int ok=json_object_get_boolean(get(response,"ok"));
        *out=strdup(json_object_to_json_string_ext(response,JSON_C_TO_STRING_PLAIN));
        json_object_put(response);
        return !*out?AH_UNKNOWN:ok?AH_DONE:AH_FAILED;
    }
    if(!strcmp(name,"interrupt_agent")){
        char error[128];int approval=0,effect=0;
        ah_status status=agent_check(raw,name,args,&approval,&effect,error,sizeof error);
        if(status!=AH_DONE){*out=strdup(error);return status;}
        const char *accepted="{\"accepted\":true}";
        if(strlen(accepted)>cap){*out=NULL;return AH_BUDGET;}
        dl_agent_scheduler *q=scheduler(t->store);
        const char *target=str(args,"agent_id");
        dl_sched_status interrupted=dl_agent_interrupt(q,t->parent->job,t->parent->generation,target);
        if(interrupted==DL_SCHED_CONFLICT)
            interrupted=interrupt_stable_child(t->store,q,t->parent,target);
        dl_agent_scheduler_close(q);
        *out=strdup(interrupted==DL_SCHED_OK?accepted:
            interrupted==DL_SCHED_CONFLICT?"Target is not an eligible live descendant.":"Interrupt request could not be recorded.");
        return interrupted==DL_SCHED_OK?AH_DONE:AH_FAILED;
    }
    if(!strcmp(name,"list_project_agents")||!strcmp(name,"send_agent_message")){
        char error[256];int approval=0,effect=0;ah_status status=agent_check(raw,name,args,&approval,&effect,error,sizeof error);if(status!=AH_DONE){*out=strdup(error);return status;}
        J *request=json_object_new_object();text(request,"op",!strcmp(name,"list_project_agents")?"agents.members":"agents.send");text(request,"project",t->parent->project);
        if(!strcmp(name,"send_agent_message")){text(request,"sender",t->parent->chat);text(request,"receiver",str(args,"receiver"));text(request,"id",str(args,"id"));text(request,"text",str(args,"text"));if(get(args,"target"))text(request,"target",str(args,"target"));}
        J *response=dc_agents_request(t->store,request);json_object_put(request);const char *raw_response=json_object_to_json_string_ext(response,JSON_C_TO_STRING_PLAIN);int ok=json_object_get_boolean(get(response,"ok"));*out=strlen(raw_response)<=cap?strdup(raw_response):NULL;json_object_put(response);return *out?(ok?AH_DONE:AH_FAILED):AH_BUDGET;
    }
    if(strcmp(name,"delegate_agent"))return t->base->call(t->base->ctx,name,args,hooks,cap,timeout,out);
    *out=NULL;char error[256];int approval=0,effect=0;ah_status checked=agent_check(raw,name,args,&approval,&effect,error,sizeof error);
    if(checked!=AH_DONE){*out=strdup(error);return checked;}
    delivery *d=t->parent;dc_store *s=t->store;dl_agent_scheduler *q=scheduler(s);if(!q)return AH_FAILED;
    char job[49];
    const char *context=str(args,"context"),*profile=str(args,"profile");
    J *revision=get(args,"revision"),*cfg=NULL;
    char *secret=NULL;
    const char *settings=d->settings;
    const char *failure=NULL;
    if(profile){
        cfg=delegate_settings(s,d,profile,revision);
        const char *auth=str(cfg,"desktop_auth"),*reference=str(cfg,"desktop_credential_id");
        if(!auth)failure="Selected child model or configuration revision unavailable.";
        else{
            secret=d->budget->vault&&d->budget->vault->save
                ?dc_account_model_credential(s->directory,auth,reference?reference:profile,d->budget->vault,NULL)
                :dc_account_model_credential_current(s->directory,auth,reference?reference:profile,d->budget->vault,NULL);
            /* 与前台和收件箱一致，已绑定版本的自动认证不能因条目缺失降为匿名请求。 */
            int saved_auto=!strcmp(auth,"auto")&&json_object_get_int64(get(cfg,"desktop_credential_revision"))>0;
            if(!secret||(!*secret&&(!strcmp(auth,"bearer")||saved_auto)))failure="Selected child model credentials unavailable.";
            else settings=json_object_to_json_string_ext(cfg,JSON_C_TO_STRING_PLAIN);
        }
    }
    if(!failure&&(!settings||child_cancelled(d)||
       !admit_child(s,d,str(args,"task"),context&&!strcmp(context,"fork"),profile?profile:d->model,revision,job)))
        failure="Child task admission failed; no child model request sent.";
    if(!failure)child_snapshot(d->budget,s,NULL);
    if(!failure&&d->job&&dl_agent_park(q,d->job,d->generation)!=DL_SCHED_OK){
        dl_agent_cancel(q,job);
        child_snapshot(d->budget,s,NULL);
        failure="Parent lease could not be parked; child cancelled before execution.";
    }
    if(failure){
        free_child_secret(secret);json_object_put(cfg);dl_agent_scheduler_close(q);
        *out=strdup(failure);
        return AH_FAILED;
    }
    d->budget->remaining--;
    dc_hooks child={d,child_event,child_approve,child_cancelled};
    void *previous=s->agent_delivery;
    s->agent_delivery=NULL;
    char *answer=!d->job&&child_cancelled(d)?
        strdup("{\"status\":\"cancelled\",\"text\":\"Cancelled before sending a child request.\"}"):
        execute(s,job,settings,profile?secret:d->secret,&child,d->budget,NULL);
    s->agent_delivery=previous;
    free_child_secret(secret);json_object_put(cfg);
    dl_sched_status resumed=DL_SCHED_OK;
#ifdef __APPLE__
    /* 等槽超时和按代次中断都可能发生在子任务正式领取前，不能留下可再次派发的队列项。 */
    dl_sched_status dropped=dl_agent_cancel_queued(q,job);
    int unsettled=dropped!=DL_SCHED_OK&&dropped!=DL_SCHED_STALE;
    if(d->job){
        child_snapshot(d->budget,s,NULL);
        resumed=parallel_resume(q,d);
    }
#else
    if(!d->job){
        /* An interactive root already runs outside the scheduler's worker
         * capacity. A child that could not claim must never run later. */
        dl_sched_status cancelled=dl_agent_cancel_queued(q,job);
        if(cancelled!=DL_SCHED_OK&&cancelled!=DL_SCHED_STALE)resumed=cancelled;
    }else{
        resumed=dl_agent_wake(q,d->job,d->generation);
    }
#endif
    J *result=answer?dunlin_json_parse(answer,strlen(answer)):NULL;free(answer);
    const char *outcome=str(result,"status");
#ifdef __APPLE__
    const char *child_effect=str(result,"effectFailure");
    if(unsettled||!outcome||eq(outcome,"unknown")||eq(child_effect,"effect_unknown")){
        child_snapshot(d->budget,s,job);
        dl_agent_scheduler_close(q);
        d->budget->deadline=0;
        json_object_put(result);
        *out=strdup("Child outcome unknown. Inspect the child source. Do not repeat.");
        return AH_UNKNOWN;
    }
    /* 父任务等槽时可能被取消，已核实的子任务结算仍然有效。 */
    child_snapshot(d->budget,s,NULL);
#else
    child_snapshot(d->budget,s,!outcome||!strcmp(outcome,"unknown")||resumed!=DL_SCHED_OK?job:NULL);
#endif
    dl_agent_scheduler_close(q);
    if(resumed!=DL_SCHED_OK){
        d->budget->deadline=0;
        json_object_put(result);
        *out=strdup(!d->job?
            "Child settlement could not be verified; inspect the child source before taking further action.":
            "Parent lease could not be reacquired; stop and inspect child source. Do not replay.");
        return AH_UNKNOWN;
    }
    J *response=json_object_new_object();text(response,"child",job);text(response,"status",str(result,"status"));const char *body=str(result,"text");
#ifdef __APPLE__
    if(child_effect&&!put(response,"effectFailure",json_object_new_string(child_effect))){
        json_object_put(result);json_object_put(response);d->budget->deadline=0;
        return AH_UNKNOWN;
    }
#endif
    text(response,"text",body?body:"");json_object_put(result);const char *encoded=json_object_to_json_string_ext(response,JSON_C_TO_STRING_PLAIN);
    if(strlen(encoded)>cap){json_object_object_del(response,"text");text(response,"note","Result exceeds tool budget; read the child source chat. Child execution must not be repeated.");encoded=json_object_to_json_string_ext(response,JSON_C_TO_STRING_PLAIN);}
    *out=strlen(encoded)<=cap?strdup(encoded):NULL;json_object_put(response);return *out?AH_DONE:AH_BUDGET;
}
int dc_agents_tools(dc_store *s,const ah_tool_service *base,ah_tool_service *out){
    *out=(ah_tool_service){0};if(!s->agent_delivery||!((delivery*)s->agent_delivery)->job)return 1;
    agent_tools *t=calloc(1,sizeof *t);if(!t)return 0;
    t->store=s;t->base=base;t->parent=s->agent_delivery;
    if(!t->parent->ordinary)t->workflow_generation=dc_extensions_workflow_generation(s);
    *out=(ah_tool_service){t,agent_schema,agent_check,agent_call};return 1;
}
void dc_agents_tools_close(ah_tool_service *tools){free(tools->ctx);*tools=(ah_tool_service){0};}
#ifdef __APPLE__
int dc_agents_bind_scope(ah_tool_service *tools,dc_delegation_scope *scope){
    agent_tools *t=tools?tools->ctx:NULL;
    if(!scope||!t||t->parent!=&t->ordinary_parent)return 0;
    return bind_foreground_limits(t->store,t->parent->chat,&t->ordinary_budget,t->parent->hooks,scope);
}
#endif
int dc_agents_ordinary_tools(dc_store *s,const ah_tool_service *base,ah_tool_service *out,const char *project,const char *chat,
    const char *run,const char *model,const char *settings,const char *secret,const dc_hooks *hooks,const char *review_user){
    if(!id(model)||s->agent_delivery||!(project?member(s,project,chat):ordinary_chat(s,chat)))return 1;
    agent_tools *t=calloc(1,sizeof *t);
    if(!t)return 0;
    t->store=s;
    t->base=base;
    t->ordinary_budget=(delegation_budget){.remaining=8,.deadline=now_ms()+300000,
        .vault=s->ordinary_vault,.ordinary_run=run,.review_user=review_user,.review_model=model};
#ifdef __APPLE__
    if(!read_agent_limits(s,&t->ordinary_budget)){free(t);return 0;}
#endif
    t->ordinary_parent=(delivery){.chat=chat,.project=project,.model=model,.settings=settings,.secret=secret,
        .ordinary=!project,.hooks=hooks,.budget=&t->ordinary_budget};
    t->parent=&t->ordinary_parent;
    *out=(ah_tool_service){t,agent_schema,agent_check,agent_call};
    return 1;
}
