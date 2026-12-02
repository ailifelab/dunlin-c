#define _POSIX_C_SOURCE 200809L
#include "goal.h"
#include "schedules.h"
#include "internal.h"
#include "dunlin/agent_goal.h"
#include "dunlin/compact/agent.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define GOAL_OBJECTIVE_BYTES 16384
#define GOAL_REASON_BYTES 4096
#define GOAL_ID_BYTES 37

typedef struct json_object J;
typedef struct {
    dl_goal_state state;
    char id[GOAL_ID_BYTES+1];
    char *objective,*code,*message;
    int64_t created,updated;
} goal;

static sqlite3_stmt *prepare(dc_store *store,const char *sql)
{
    sqlite3_stmt *q=NULL;
    return sqlite3_prepare_v2(store->db,sql,-1,&q,NULL)==SQLITE_OK?q:NULL;
}

static int execute(dc_store *store,const char *sql)
{
    return sqlite3_exec(store->db,sql,NULL,NULL,NULL)==SQLITE_OK;
}

static void bind_text(sqlite3_stmt *q,int column,const char *value)
{
    sqlite3_bind_text(q,column,value,-1,SQLITE_TRANSIENT);
}

static int finish(sqlite3_stmt *q)
{
    int ok=q&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    return ok;
}

int dc_goal_activation_schema(dc_store *store)
{
    return execute(store,
        "CREATE TEMP TABLE IF NOT EXISTS goal_activation("
        "chat TEXT PRIMARY KEY,goal TEXT NOT NULL,revision INTEGER NOT NULL);"
        "CREATE TEMP TRIGGER IF NOT EXISTS goal_activation_delete AFTER DELETE ON main.chats BEGIN "
        "DELETE FROM goal_activation WHERE chat=OLD.id;END;");
}

int dc_goal_schema(dc_store *store)
{
    return execute(store,
        "CREATE TABLE IF NOT EXISTS chat_goal_changes("
        "seq INTEGER PRIMARY KEY,chat TEXT NOT NULL,source_count INTEGER NOT NULL,"
        "operation INTEGER NOT NULL,goal TEXT NOT NULL,revision INTEGER NOT NULL,"
        "objective TEXT NOT NULL,phase INTEGER NOT NULL,max_rounds INTEGER NOT NULL,"
        "started INTEGER NOT NULL,code TEXT NOT NULL,message TEXT NOT NULL,"
        "created INTEGER NOT NULL,updated INTEGER NOT NULL,UNIQUE(chat,goal,revision));"
        "CREATE INDEX IF NOT EXISTS chat_goal_current ON chat_goal_changes(chat,seq DESC);"
        "CREATE TABLE IF NOT EXISTS chat_goal_rounds("
        "chat TEXT NOT NULL,goal TEXT NOT NULL,revision INTEGER NOT NULL,round INTEGER NOT NULL,"
        "run TEXT NOT NULL,source_count INTEGER NOT NULL,status TEXT NOT NULL,reason TEXT NOT NULL DEFAULT '',"
        "blocker TEXT NOT NULL DEFAULT '',PRIMARY KEY(chat,goal,round),UNIQUE(chat,run));"
        "CREATE INDEX IF NOT EXISTS chat_goal_round_latest ON chat_goal_rounds(chat,source_count DESC);"
        "UPDATE chat_goal_rounds SET status='interrupted',reason='owner_recovered' WHERE status='running';"
        "CREATE TRIGGER IF NOT EXISTS chat_goal_round_delete AFTER DELETE ON chats BEGIN "
        "DELETE FROM chat_goal_rounds WHERE chat=OLD.id;END;"
        "CREATE TRIGGER IF NOT EXISTS chat_goal_delete AFTER DELETE ON chats BEGIN "
        "DELETE FROM chat_goal_changes WHERE chat=OLD.id;END;")&&dc_goal_activation_schema(store);
}

static J *get(J *o,const char *key)
{
    J *value=NULL;
    if(o)json_object_object_get_ex(o,key,&value);
    return value;
}

static const char *string(J *v)
{
    if(!json_object_is_type(v,json_type_string))return NULL;
    const char *value=json_object_get_string(v);
    return strlen(value)==(size_t)json_object_get_string_len(v)?value:NULL;
}

static int positive(J *v,int64_t *out)
{
    if(!json_object_is_type(v,json_type_int)||json_object_get_int64(v)<1||
       json_object_get_uint64(v)>DL_GOAL_MAX_COUNT)return 0;
    *out=json_object_get_int64(v);
    return 1;
}

static int valid_chat(const char *id)
{
    return id&&*id&&strlen(id)<=64&&
        strspn(id,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")==strlen(id);
}

static int valid_id(const char *id)
{
    return id&&strlen(id)==GOAL_ID_BYTES&&!strncmp(id,"goal-",5)&&
        strspn(id+5,"0123456789abcdef")==GOAL_ID_BYTES-5;
}

static int valid_code(const char *s)
{
    if(!s||*s<'a'||*s>'z'||strlen(s)>64)return 0;
    size_t segment=0;
    for(;*s;s++){
        if((*s>='a'&&*s<='z')||(*s>='0'&&*s<='9'))segment++;
        else if(*s=='-'&&segment)segment=0;
        else return 0;
    }
    return segment>0;
}

/* Same whitespace code points as String.trim in the reference. */
static size_t whitespace(const char *s)
{
    static const char *const unicode[]={
        "\xc2\xa0","\xe1\x9a\x80","\xe2\x80\x80","\xe2\x80\x81","\xe2\x80\x82",
        "\xe2\x80\x83","\xe2\x80\x84","\xe2\x80\x85","\xe2\x80\x86","\xe2\x80\x87",
        "\xe2\x80\x88","\xe2\x80\x89","\xe2\x80\x8a","\xe2\x80\xa8","\xe2\x80\xa9",
        "\xe2\x80\xaf","\xe2\x81\x9f","\xe3\x80\x80","\xef\xbb\xbf"
    };
    unsigned char first=(unsigned char)*s;
    if(first==' '||(first>='\t'&&first<='\r'))return 1;
    if(first<0x80)return 0;
    for(size_t i=0;i<sizeof unicode/sizeof *unicode;i++){
        size_t n=strlen(unicode[i]);
        if(!strncmp(s,unicode[i],n))return n;
    }
    return 0;
}

static char *text(J *value,size_t bound)
{
    const char *s=string(value);
    if(!s||strlen(s)>bound||!ah_utf8_text(s,strlen(s)))return NULL;
    size_t n;
    while((n=whitespace(s)))s+=n;
    const char *end=s;
    for(const char *p=s;*p;){
        n=whitespace(p);
        if(n)p+=n;
        else end=++p;
    }
    return end>s?strndup(s,(size_t)(end-s)):NULL;
}

static J *reply(J *data,const char *error)
{
    J *out=json_object_new_object();
    if(!out){json_object_put(data);return NULL;}
    json_object_object_add(out,"ok",json_object_new_boolean(!error));
    if(error){
        json_object_put(data);
        json_object_object_add(out,"error",json_object_new_string(error));
    }else json_object_object_add(out,"data",data);
    return out;
}

static const char *const phase_names[]={"","active","paused","blocked","complete"};
static J *view(const goal *g,int snapshot,int tombstone)
{
    if(g->state.phase==DL_GOAL_NONE&&!tombstone)return NULL;
    J *out=json_object_new_object();
    if(!out)return NULL;
    json_object_object_add(out,"id",json_object_new_string(g->id));
    json_object_object_add(out,"revision",json_object_new_int64(g->state.revision));
    if(tombstone)return out;
    json_object_object_add(out,"objective",json_object_new_string(g->objective));
    json_object_object_add(out,"phase",json_object_new_string(phase_names[g->state.phase]));
    json_object_object_add(out,"maxGoalRounds",json_object_new_int64(g->state.max_rounds));
    json_object_object_add(out,"roundsStarted",json_object_new_int64(g->state.started));
    json_object_object_add(out,"createdAt",json_object_new_int64(g->created));
    json_object_object_add(out,"updatedAt",json_object_new_int64(g->updated));
    if(!snapshot)
        json_object_object_add(out,"activation",json_object_new_string(g->state.armed?"armed":"disarmed"));
    if(g->state.phase==DL_GOAL_BLOCKED){
        J *reason=json_object_new_object();
        json_object_object_add(reason,"code",json_object_new_string(g->code));
        json_object_object_add(reason,"message",json_object_new_string(g->message));
        json_object_object_add(out,"blockedReason",reason);
    }
    return out;
}

static void clear(goal *g)
{
    free(g->objective);
    free(g->code);
    free(g->message);
}

/* One read observes the chat and its latest committed journal record. */
static const char *read_goal(dc_store *store,const char *chat,int snapshot,goal *g,int64_t *count)
{
#define STARTED "MAX(j.started,COALESCE((SELECT MAX(round) FROM chat_goal_rounds WHERE chat=c.id AND goal=j.goal),0))"
    const char *query=snapshot?
        "SELECT j.goal,j.revision,j.objective,j.phase,j.max_rounds," STARTED ",j.code,j.message,"
        "j.created,j.updated,0,COALESCE(json_array_length(c.state,'$.messages'),0)"
        " FROM main.chats c LEFT JOIN chat_properties p ON p.chat=c.id"
        " LEFT JOIN chat_goal_changes j ON j.seq=(SELECT seq FROM chat_goal_changes WHERE chat=c.id ORDER BY seq DESC LIMIT 1)"
        " WHERE c.id=? AND COALESCE(p.archived,0)=0":
        "SELECT j.goal,j.revision,j.objective,j.phase,j.max_rounds," STARTED ",j.code,j.message,"
        "j.created,j.updated,a.chat IS NOT NULL,COALESCE(json_array_length(c.state,'$.messages'),0)"
        " FROM main.chats c LEFT JOIN chat_properties p ON p.chat=c.id"
        " LEFT JOIN chat_goal_changes j ON j.seq=(SELECT seq FROM chat_goal_changes WHERE chat=c.id ORDER BY seq DESC LIMIT 1)"
        " LEFT JOIN temp.goal_activation a ON a.chat=c.id AND a.goal=j.goal AND a.revision=j.revision"
        " WHERE c.id=? AND COALESCE(p.archived,0)=0";
#undef STARTED
    sqlite3_stmt *q=prepare(store,query);
    if(q)bind_text(q,1,chat);
    int result=q?sqlite3_step(q):SQLITE_ERROR;
    const char *error=result==SQLITE_DONE?"goal_chat_unavailable":"goal_storage_error";
    if(result==SQLITE_ROW){
        *count=sqlite3_column_int64(q,11);
        const char *id=(const char*)sqlite3_column_text(q,0);
        int phase=sqlite3_column_int(q,3);
        if(!id||phase==DL_GOAL_NONE)error=NULL;
        else if(valid_id(id)&&phase>=DL_GOAL_ACTIVE&&phase<=DL_GOAL_COMPLETE){
            memcpy(g->id,id,sizeof g->id);
            g->state=(dl_goal_state){phase,sqlite3_column_int64(q,1),sqlite3_column_int64(q,4),
                sqlite3_column_int64(q,5),sqlite3_column_int(q,10)};
            g->created=sqlite3_column_int64(q,8);
            g->updated=sqlite3_column_int64(q,9);
            const char *fields[]={ (const char*)sqlite3_column_text(q,2),
                                   (const char*)sqlite3_column_text(q,6),
                                   (const char*)sqlite3_column_text(q,7) };
            if(fields[0]&&fields[1]&&fields[2]){
                g->objective=strdup(fields[0]);
                g->code=strdup(fields[1]);
                g->message=strdup(fields[2]);
                if(g->objective&&g->code&&g->message)error=NULL;
            }
        }
    }
    sqlite3_finalize(q);
    return error;
}

static int set_activation(dc_store *store,const char *chat,const goal *g)
{
    sqlite3_stmt *q=prepare(store,g->state.armed?
        "INSERT INTO temp.goal_activation VALUES(?,?,?)"
        " ON CONFLICT(chat) DO UPDATE SET goal=excluded.goal,revision=excluded.revision":
        "DELETE FROM temp.goal_activation WHERE chat=?");
    if(q){
        bind_text(q,1,chat);
        if(g->state.armed){
            bind_text(q,2,g->id);
            sqlite3_bind_int64(q,3,g->state.revision);
        }
    }
    return finish(q);
}

int dc_goal_copy_activation(dc_store *destination,dc_store *source,const char *chat)
{
    goal current={0},latest={0};
    int64_t count=0;
    const char *error=read_goal(source,chat,0,&current,&count);
    int ok=!error||!strcmp(error,"goal_chat_unavailable");
    if(!error&&current.state.armed){
        error=read_goal(destination,chat,0,&latest,&count);
        ok=!error||!strcmp(error,"goal_chat_unavailable");
        if(!error&&latest.state.phase==DL_GOAL_ACTIVE&&current.state.revision==latest.state.revision&&
           !strcmp(current.id,latest.id))
            ok=set_activation(destination,chat,&current);
    }
    clear(&current);
    clear(&latest);
    return ok;
}

static int save(dc_store *store,const char *chat,dl_goal_action action,const goal *g,int64_t count)
{
    sqlite3_stmt *q=prepare(store,
        "INSERT INTO chat_goal_changes(chat,source_count,operation,goal,revision,objective,phase,"
        "max_rounds,started,code,message,created,updated) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)");
    if(q){
        bind_text(q,1,chat);
        sqlite3_bind_int64(q,2,count);
        sqlite3_bind_int(q,3,action);
        bind_text(q,4,g->id);
        sqlite3_bind_int64(q,5,g->state.revision);
        bind_text(q,6,g->objective?g->objective:"");
        sqlite3_bind_int(q,7,g->state.phase);
        sqlite3_bind_int64(q,8,g->state.max_rounds);
        sqlite3_bind_int64(q,9,g->state.started);
        bind_text(q,10,g->code?g->code:"");
        bind_text(q,11,g->message?g->message:"");
        sqlite3_bind_int64(q,12,g->created);
        sqlite3_bind_int64(q,13,g->updated);
    }
    return finish(q)&&set_activation(store,chat,g);
}

static int new_id(dc_store *store,goal *g)
{
    sqlite3_stmt *q=prepare(store,"SELECT 'goal-'||lower(hex(randomblob(16)))");
    const char *id=q&&sqlite3_step(q)==SQLITE_ROW?(const char*)sqlite3_column_text(q,0):NULL;
    int ok=valid_id(id);
    if(ok)memcpy(g->id,id,sizeof g->id);
    sqlite3_finalize(q);
    return ok;
}

static const char *const operations[]={
    "goal.create","goal.edit","goal.pause","goal.resume","goal.blocked","goal.complete","goal.clear"
};

static const char *const status_errors[]={
    NULL,"goal_invalid_request","goal_exists","goal_not_found","goal_invalid_transition",
    "goal_round_budget","goal_revision_exhausted"
};

static int64_t now_ms(void)
{
    struct timespec now;
    if(timespec_get(&now,TIME_UTC)!=TIME_UTC||now.tv_sec<0||
       (uint64_t)now.tv_sec>(uint64_t)(DL_GOAL_MAX_COUNT-999)/1000)return -1;
    return (int64_t)now.tv_sec*1000+now.tv_nsec/1000000;
}

static const char *change(dc_store *store,const char *chat,J *request,dl_goal_action action,goal *g,int model)
{
    int64_t count=0,revision=0,max_rounds=0;
    const char *error=read_goal(store,chat,0,g,&count);
    if(error)return error;
    J *unused=NULL;
    int objective_present=json_object_object_get_ex(request,"objective",&unused);
    int rounds_present=json_object_object_get_ex(request,"maxGoalRounds",&unused);
    int reason_present=json_object_object_get_ex(request,"blockedReason",&unused);
    int has_revision=json_object_object_get_ex(request,"revision",&unused);
    int has_id=json_object_object_get_ex(request,"id",&unused);
    if(action==DL_GOAL_CREATE){
        if(!objective_present||has_id||has_revision)return "goal_invalid_request";
    }else{
        const char *id=string(get(request,"id"));
        if(!valid_id(id)||!positive(get(request,"revision"),&revision))return "goal_invalid_request";
        if(g->state.phase==DL_GOAL_NONE)return "goal_not_found";
        if(strcmp(id,g->id)||revision!=g->state.revision)return "goal_stale_revision";
        if(model&&action==DL_GOAL_RESUME&&g->state.phase==DL_GOAL_PAUSED)return "goal_host_resume_required";
    }
    if(((objective_present||rounds_present)&&action!=DL_GOAL_CREATE&&action!=DL_GOAL_EDIT)||
       (action==DL_GOAL_EDIT&&!objective_present&&!rounds_present)||
       (reason_present!=(action==DL_GOAL_BLOCK))||
       (rounds_present&&!positive(get(request,"maxGoalRounds"),&max_rounds)))
        return "goal_invalid_request";
    dl_goal_state next;
    dl_goal_status result=dl_goal_change(&g->state,action,max_rounds,&next);
    if(result!=DL_GOAL_OK)return status_errors[result];
    if(objective_present){
        char *objective=text(get(request,"objective"),GOAL_OBJECTIVE_BYTES);
        if(!objective)return "goal_invalid_objective";
        free(g->objective);
        g->objective=objective;
    }
    if(next.phase!=DL_GOAL_BLOCKED){
        free(g->code);g->code=NULL;
        free(g->message);g->message=NULL;
    }else if(action==DL_GOAL_BLOCK){
        J *reason=get(request,"blockedReason");
        const char *code=string(get(reason,"code"));
        if(!json_object_is_type(reason,json_type_object)||!valid_code(code))return "goal_invalid_blocker";
        free(g->code);g->code=strdup(code);
        free(g->message);g->message=text(get(reason,"message"),GOAL_REASON_BYTES);
        if(!g->code||!g->message)return "goal_invalid_blocker";
    }
    if(action==DL_GOAL_CLEAR){free(g->objective);g->objective=NULL;}
    int64_t updated=now_ms();
    if(updated<0)return "goal_clock_error";
    if(action==DL_GOAL_CREATE){
        if(!new_id(store,g))return "goal_storage_error";
        g->created=g->updated=updated;
    }else if(updated>g->updated)g->updated=updated;
    g->state=next;
    return save(store,chat,action,g,count)?NULL:"goal_storage_error";
}

static J *model_view(J *data)
{
    J *out=json_object_new_object();
    if(!out){json_object_put(data);return NULL;}
    if(data){
        J *activation=json_object_get(get(data,"activation"));
        json_object_object_del(data,"activation");
        json_object_object_del(data,"createdAt");
        json_object_object_del(data,"updatedAt");
        if(activation)json_object_object_add(out,"activation",activation);
    }
    json_object_object_add(out,"goal",data);
    return out;
}

static int active_root(dc_store *store,const char *chat,const char *run)
{
    if(!run)return 0;
    sqlite3_stmt *q=prepare(store,"SELECT 1 FROM chats c WHERE c.id=?1 AND json_valid(c.state)"
        " AND json_extract(c.state,'$._dunlin_run')=?2 AND json_type(c.state,'$.active')='true'"
        " AND NOT EXISTS(SELECT 1 FROM agent_jobs WHERE chat=?1 AND parent<>'')"
        " AND NOT EXISTS(SELECT 1 FROM extension_agent_sessions WHERE chat=?1 AND parent<>'')");
    if(q){bind_text(q,1,chat);bind_text(q,2,run);}
    int allowed=q&&sqlite3_step(q)==SQLITE_ROW;
    sqlite3_finalize(q);
    return allowed;
}

/* A scheduled continuation yields to drafts, queued attachments, inbox messages
 * and ordinary queued work. Repeated inside the source checkpoint transaction. */
int dc_chat_autonomous_ready(dc_store *store,const char *chat)
{
    sqlite3_stmt *q=prepare(store,"SELECT 1 FROM chats c JOIN chat_properties p ON p.chat=c.id"
        " WHERE c.id=?1 AND p.archived=0 AND p.active=0 AND p.draft=''"
        " AND json_extract(c.state,'$.pending') IS NULL AND json_extract(c.state,'$.sealed') IS NULL"
        " AND NOT EXISTS(SELECT 1 FROM agent_jobs WHERE chat=?1 AND"
        " (parent<>'' OR state IN('queued','running','waiting','cancel_requested')))"
        " AND NOT EXISTS(SELECT 1 FROM agent_jobs child JOIN agent_jobs parent ON parent.id=child.parent"
        " WHERE parent.chat=?1 AND child.state IN('queued','running','waiting','cancel_requested'))"
        " AND NOT EXISTS(SELECT 1 FROM extension_agent_sessions WHERE chat=?1 AND parent<>'')"
        " AND NOT EXISTS(SELECT 1 FROM agent_mailbox_messages m WHERE m.receiver=?1 AND m.ack_sequence IS NULL"
        " AND NOT EXISTS(SELECT 1 FROM agent_mailbox_claims a WHERE a.sequence=m.sequence AND a.state='discarded'))"
        " AND NOT EXISTS(SELECT 1 FROM extension_agent_inputs WHERE chat=?1 AND status='queued')");
    if(q)bind_text(q,1,chat);
    int ok=q&&sqlite3_step(q)==SQLITE_ROW;
    sqlite3_finalize(q);
    if(!ok)return 0;
    q=prepare(store,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='chat_attachment_queue'");
    int rc=q?sqlite3_step(q):SQLITE_ERROR;
    sqlite3_finalize(q);
    if(rc==SQLITE_DONE)return 1;
    if(rc!=SQLITE_ROW)return 0;
    q=prepare(store,"SELECT 1 FROM chat_attachment_queue WHERE chat=?");
    if(q)bind_text(q,1,chat);
    ok=q&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    return ok;
}

static const char *round_eligible(dc_store *store,const char *chat,const dc_goal_round *round,goal *g)
{
    int64_t count;
    const char *error=read_goal(store,chat,0,g,&count);
    if(error)return error;
    if(g->state.phase!=DL_GOAL_ACTIVE||!g->state.armed)return "goal_disarmed";
    if(g->state.revision!=round->revision||strcmp(g->id,round->id))return "goal_stale_revision";
    if(g->state.started>=g->state.max_rounds)return "goal_round_budget";
    if(!dc_chat_autonomous_ready(store,chat))return "goal_yield_to_input";
    return NULL;
}

char *dc_goal_next(dc_store *store,const char *chat,int64_t *revision)
{
    if(!store||!valid_chat(chat)||!revision)return NULL;
    goal g={0};
    int64_t count;
    char *id=NULL;
    if(!read_goal(store,chat,0,&g,&count)&&g.state.phase==DL_GOAL_ACTIVE&&g.state.armed&&
       g.state.started<g.state.max_rounds&&dc_chat_autonomous_ready(store,chat)){
        id=strdup(g.id);
        if(id)*revision=g.state.revision;
    }
    clear(&g);
    return id;
}

const char *dc_goal_offer(dc_store *store,const char *chat,dc_goal_round *round,char **prompt)
{
    *prompt=NULL;
    if(!valid_chat(chat)||!valid_id(round->id)||round->revision<1)return "goal_invalid_request";
    goal g={0};
    const char *error=round_eligible(store,chat,round,&g);
    if(!error){
        round->number=g.state.started+1;
        static const char format[]="Continue the existing goal in round %lld of %lld. "
            "Use get_goal for its current revision. Complete only with evidence. "
            "If the same concrete blocker prevents progress, report it through update_goal.\n\n%s";
        size_t size=sizeof format+strlen(g.objective)+48;
        *prompt=malloc(size);
        if(*prompt)snprintf(*prompt,size,format,(long long)round->number,(long long)g.state.max_rounds,g.objective);
        else error="goal_storage_error";
    }
    clear(&g);
    return error;
}

int dc_goal_admit(dc_store *store,const char *chat,const char *run,const dc_goal_round *round,int64_t count)
{
    goal g={0};
    int ok=!round_eligible(store,chat,round,&g)&&round->number==g.state.started+1;
    clear(&g);
    if(!ok)return 0;
    sqlite3_stmt *q=prepare(store,"INSERT INTO chat_goal_rounds(chat,goal,revision,round,run,source_count,status)"
        " VALUES(?,?,?,?,?,?,'running')");
    if(q){
        bind_text(q,1,chat);bind_text(q,2,round->id);
        sqlite3_bind_int64(q,3,round->revision);sqlite3_bind_int64(q,4,round->number);
        bind_text(q,5,run);sqlite3_bind_int64(q,6,count);
    }
    return finish(q);
}

int dc_goal_settle(dc_store *store,const char *chat,const char *run,const dc_goal_round *round,ah_status status)
{
    if(!execute(store,"BEGIN IMMEDIATE"))return 0;
    goal g={0};
    int64_t count;
    int ok=!read_goal(store,chat,0,&g,&count);
    int same=ok&&g.state.phase!=DL_GOAL_NONE&&!strcmp(g.id,round->id);
    int current=same&&g.state.revision==round->revision&&g.state.phase==DL_GOAL_ACTIVE;
    const char *reason=status!=AH_DONE?ah_status_name(status):
        same&&g.state.phase==DL_GOAL_COMPLETE?"goal_complete":
        same&&g.state.phase==DL_GOAL_BLOCKED?"goal_blocked":
        current&&g.state.started>=g.state.max_rounds?"round_budget":current?"continue":"goal_changed";
    int exhausted=current&&status==AH_DONE&&g.state.started>=g.state.max_rounds;
    if(current&&(exhausted||status==AH_CANCELLED)){
        dl_goal_action action=exhausted?DL_GOAL_BLOCK:DL_GOAL_PAUSE;
        int64_t updated=now_ms();
        ok=updated>=0&&dl_goal_change(&g.state,action,0,&g.state)==DL_GOAL_OK;
        if(updated>g.updated)g.updated=updated;
        if(ok&&exhausted){
            char message[128];
            snprintf(message,sizeof message,"Goal reached its configured limit of %lld rounds.",(long long)g.state.max_rounds);
            free(g.code);g.code=strdup("round-limit");
            free(g.message);g.message=strdup(message);
            ok=g.code&&g.message;
        }
        if(ok)ok=save(store,chat,action,&g,count);
    }else if(current&&status!=AH_DONE){
        g.state.armed=0;
        ok=set_activation(store,chat,&g);
    }
    sqlite3_stmt *q=ok?prepare(store,"UPDATE chat_goal_rounds SET status=?,reason=?"
        " WHERE chat=? AND run=? AND status='running'"):NULL;
    if(q){
        bind_text(q,1,ah_status_name(status));bind_text(q,2,reason);
        bind_text(q,3,chat);bind_text(q,4,run);
    }
    ok=finish(q)&&sqlite3_changes(store->db)==1;
    if(!ok||!execute(store,"COMMIT")){execute(store,"ROLLBACK");ok=0;}
    clear(&g);
    return ok;
}

static const char *authorize_round(dc_store *store,const char *chat,const char *run,
                                   dl_goal_action action,J *request)
{
    if(action!=DL_GOAL_FINISH&&action!=DL_GOAL_BLOCK)return "goal_direct_user_required";
    goal g={0};
    int64_t count;
    const char *error=read_goal(store,chat,0,&g,&count);
    sqlite3_stmt *q=!error&&g.state.armed?prepare(store,"SELECT 1 FROM chat_goal_rounds"
        " WHERE chat=? AND goal=? AND revision=? AND round=? AND run=? AND status='running'"):NULL;
    if(q){
        bind_text(q,1,chat);bind_text(q,2,g.id);sqlite3_bind_int64(q,3,g.state.revision);
        sqlite3_bind_int64(q,4,g.state.started);bind_text(q,5,run);
    }
    int allowed=q&&sqlite3_step(q)==SQLITE_ROW;
    sqlite3_finalize(q);
    if(!allowed)error="goal_round_authority_required";
    if(!error&&action==DL_GOAL_BLOCK){
        char *reason=text(get(get(request,"blockedReason"),"message"),GOAL_REASON_BYTES);
        int64_t rev=0;
        const char *id=string(get(request,"id"));
        if(!valid_id(id)||strcmp(id,g.id)||!positive(get(request,"revision"),&rev)||rev!=g.state.revision)
            error="goal_stale_revision";
        else if(!reason)error="goal_invalid_blocker";
        if(!error){
            q=prepare(store,"UPDATE chat_goal_rounds SET blocker=?1 WHERE chat=?2 AND run=?3"
                " AND (blocker='' OR blocker=?1)");
            if(q){bind_text(q,1,reason);bind_text(q,2,chat);bind_text(q,3,run);}
            if(!finish(q)||sqlite3_changes(store->db)!=1)error="goal_blocker_conflict";
        }
        if(!error){
            q=prepare(store,"SELECT count(*) FROM chat_goal_rounds WHERE chat=?1 AND goal=?2"
                " AND revision=?3 AND round IN(?4-1,?4-2) AND blocker=?5 AND status='completed'");
            if(q){
                bind_text(q,1,chat);bind_text(q,2,g.id);sqlite3_bind_int64(q,3,g.state.revision);
                sqlite3_bind_int64(q,4,g.state.started);bind_text(q,5,reason);
            }
            if(!q||sqlite3_step(q)!=SQLITE_ROW)error="goal_storage_error";
            else if(sqlite3_column_int(q,0)!=2)error="goal_blocker_needs_confirmation";
            sqlite3_finalize(q);
        }
        free(reason);
    }
    clear(&g);
    return error;
}

static J *round_history(dc_store *store,const char *chat)
{
    sqlite3_stmt *q=prepare(store,"SELECT r.goal,r.revision,r.round,r.run,r.status,r.reason,r.blocker"
        " FROM chat_goal_rounds r JOIN chats c ON c.id=r.chat JOIN chat_properties p ON p.chat=r.chat"
        " WHERE r.chat=? AND p.archived=0 ORDER BY r.source_count DESC LIMIT 20");
    if(q)bind_text(q,1,chat);
    J *out=json_object_new_array();
    int rc=SQLITE_ERROR;
    while(q&&out&&(rc=sqlite3_step(q))==SQLITE_ROW){
        J *row=json_object_new_object();
        if(!row){rc=SQLITE_ERROR;break;}
        const char *fields[]={"goalId","revision","round","run","status","reason","blocker"};
        for(int i=0;i<7;i++){
            J *value=i==1||i==2?json_object_new_int64(sqlite3_column_int64(q,i)):
                json_object_new_string((const char*)sqlite3_column_text(q,i));
            json_object_object_add(row,fields[i],value);
        }
        if(json_object_array_add(out,row)){json_object_put(row);rc=SQLITE_ERROR;break;}
    }
    sqlite3_finalize(q);
    return reply(out,rc==SQLITE_DONE?NULL:"goal_storage_error");
}

static J *request_goal(dc_store *store,J *request,const char *run,int autonomous,int snapshot,size_t model_limit)
{
    const char *op=string(get(request,"op")),*chat=string(get(request,"chat"));
    if(!op||!valid_chat(chat))return reply(NULL,"goal_invalid_request");
    if(!strcmp(op,"goal.rounds")&&!model_limit)return round_history(store,chat);
    goal g={0};
    if(!strcmp(op,"goal.get")){
        int64_t count;
        const char *error=read_goal(store,chat,snapshot,&g,&count);
        J *out=error?NULL:view(&g,snapshot&&!model_limit,0);
        if(!error&&g.state.phase!=DL_GOAL_NONE&&!out)error="goal_storage_error";
        if(!error&&model_limit){
            out=model_view(out);
            if(!out||strlen(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN))>model_limit)
                error="goal_result_budget";
        }
        clear(&g);
        return reply(out,error);
    }
    if(snapshot||sqlite3_db_readonly(store->db,"main")!=0)
        return reply(NULL,"goal_owner_required");
    int action=0;
    while((size_t)action<sizeof operations/sizeof *operations&&strcmp(op,operations[action]))action++;
    if((size_t)action>=sizeof operations/sizeof *operations)return reply(NULL,"goal_invalid_request");
    if(!sqlite3_get_autocommit(store->db)||!execute(store,"BEGIN IMMEDIATE"))
        return reply(NULL,"goal_storage_error");
    const char *error=NULL;
    if(model_limit&&!active_root(store,chat,run))error="goal_direct_user_required";
    else if(autonomous)error=authorize_round(store,chat,run,(dl_goal_action)action,request);
    if(error&&!strcmp(error,"goal_blocker_needs_confirmation")){
        if(!execute(store,"COMMIT")){execute(store,"ROLLBACK");error="goal_storage_error";}
        return reply(NULL,error);
    }
    if(!error)error=change(store,chat,request,(dl_goal_action)action,&g,model_limit!=0);
    J *out=error?NULL:view(&g,0,action==DL_GOAL_CLEAR);
    if(out&&model_limit){
        out=model_view(out);
        if(out&&strlen(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN))>model_limit)
            error="goal_result_budget";
    }
    if(!error&&(!out||!execute(store,"COMMIT")))error="goal_storage_error";
    if(error)execute(store,"ROLLBACK");
    clear(&g);
    return reply(out,error);
}

J *dc_goal_request(dc_store *store,J *request,int snapshot)
{
    return request_goal(store,request,NULL,0,snapshot,0);
}

J *dc_goal_model_request(dc_store *store,J *request,const char *run,int autonomous,int snapshot,size_t limit)
{
    return limit?request_goal(store,request,run,autonomous,snapshot,limit):NULL;
}

int dc_goal_fork(dc_store *store,const char *parent,const char *child,size_t count)
{
    sqlite3_stmt *q=prepare(store,
        "INSERT INTO chat_goal_changes(chat,source_count,operation,goal,revision,objective,phase,"
        "max_rounds,started,code,message,created,updated)"
        " SELECT ?1,source_count,operation,goal,revision,objective,phase,max_rounds,started,"
        "code,message,created,updated FROM chat_goal_changes WHERE chat=?2 AND source_count<=?3 ORDER BY seq");
    if(q){
        bind_text(q,1,child);
        bind_text(q,2,parent);
        sqlite3_bind_int64(q,3,(int64_t)count);
    }
    if(!finish(q))return 0;
    q=prepare(store,"INSERT INTO chat_goal_rounds(chat,goal,revision,round,run,source_count,status,reason,blocker)"
        " SELECT ?1,goal,revision,round,run,source_count,status,reason,blocker FROM chat_goal_rounds"
        " WHERE chat=?2 AND source_count<=?3 AND status<>'running'");
    if(q){
        bind_text(q,1,child);bind_text(q,2,parent);
        sqlite3_bind_int64(q,3,(int64_t)count);
    }
    return finish(q);
}
