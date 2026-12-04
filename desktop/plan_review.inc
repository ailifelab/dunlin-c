/* Plan state is owned by the Desktop identity, separately from tool grants. */
#define DC_PLAN_MAX_BYTES 16384
#define DC_PLAN_FEEDBACK_BYTES 4096
#define DC_PLAN_TOOL "exit_plan_mode"
static const char dc_plan_feedback_prefix[]="The user chose to keep planning; their feedback: ";

static int dc_plan_schema(dc_store *s)
{
    return exec(s,
        "BEGIN IMMEDIATE;"
        "CREATE TABLE IF NOT EXISTS chat_plan_modes("
        "chat TEXT PRIMARY KEY,active INTEGER NOT NULL DEFAULT 0,wanted INTEGER NOT NULL DEFAULT 0,"
        "revision INTEGER NOT NULL DEFAULT 0);"
        "CREATE TABLE IF NOT EXISTS chat_plan_events("
        "chat TEXT NOT NULL,revision INTEGER NOT NULL,source_count INTEGER NOT NULL,"
        "active INTEGER NOT NULL,PRIMARY KEY(chat,revision));"
        "CREATE TABLE IF NOT EXISTS chat_plan_reviews("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,chat TEXT NOT NULL,run TEXT NOT NULL,"
        "revision INTEGER NOT NULL,body TEXT NOT NULL,sha TEXT NOT NULL,state TEXT NOT NULL);"
        "CREATE INDEX IF NOT EXISTS chat_plan_review_history ON chat_plan_reviews(chat,id DESC);"
        "CREATE TABLE IF NOT EXISTS chat_plan_drafts(chat TEXT PRIMARY KEY,revision INTEGER NOT NULL,body TEXT NOT NULL);"
        "CREATE TABLE IF NOT EXISTS chat_plan_draft_reviews("
        "review INTEGER PRIMARY KEY,chat TEXT NOT NULL,revision INTEGER NOT NULL,feedback TEXT NOT NULL DEFAULT '',"
        "UNIQUE(chat,revision));"
        "CREATE TABLE IF NOT EXISTS chat_plan_live_feedback("
        "review INTEGER PRIMARY KEY,chat TEXT NOT NULL,max_bytes INTEGER NOT NULL,body TEXT);"
        "CREATE TRIGGER IF NOT EXISTS chat_plan_live_feedback_settle AFTER UPDATE OF state ON chat_plan_reviews"
        " WHEN NEW.state NOT IN ('reviewing','returned') BEGIN "
        "DELETE FROM chat_plan_live_feedback WHERE review=NEW.id AND chat=NEW.chat;END;"
        "CREATE TRIGGER IF NOT EXISTS chat_plan_live_feedback_delete AFTER DELETE ON chat_plan_reviews BEGIN "
        "DELETE FROM chat_plan_live_feedback WHERE review=OLD.id AND chat=OLD.chat;END;"
        "CREATE TRIGGER IF NOT EXISTS chat_plan_draft_delete AFTER DELETE ON chats BEGIN "
        "DELETE FROM chat_plan_drafts WHERE chat=OLD.id;DELETE FROM chat_plan_draft_reviews WHERE chat=OLD.id;END;"
        "CREATE TRIGGER IF NOT EXISTS chat_plan_delete AFTER DELETE ON chats BEGIN "
        "DELETE FROM chat_plan_modes WHERE chat=OLD.id;DELETE FROM chat_plan_reviews WHERE chat=OLD.id;END;"
        "CREATE TRIGGER IF NOT EXISTS chat_plan_event_delete AFTER DELETE ON chats BEGIN "
        "DELETE FROM chat_plan_events WHERE chat=OLD.id;END;"
        "UPDATE chat_plan_reviews SET state='interrupted' WHERE state='reviewing';"
        "COMMIT;");
}

typedef struct {int active,wanted;int64_t revision;} dc_plan_mode;

static int dc_plan_read(dc_store *s,const char *chat,dc_plan_mode *mode)
{
    sqlite3_stmt *q=prepare(s,"SELECT COALESCE(m.active,0),COALESCE(m.wanted,0),COALESCE(m.revision,0)"
        " FROM chats c LEFT JOIN chat_plan_modes m ON m.chat=c.id"
        " LEFT JOIN chat_properties p ON p.chat=c.id WHERE c.id=? AND COALESCE(p.archived,0)=0");
    if(q)bind(q,1,chat);
    int ok=q&&sqlite3_step(q)==SQLITE_ROW;
    if(ok)*mode=(dc_plan_mode){sqlite3_column_int(q,0),sqlite3_column_int(q,1),sqlite3_column_int64(q,2)};
    sqlite3_finalize(q);
    return ok;
}

/* Callers own the mode or draft write transaction. A pending manual review
 * expires atomically with a new draft or a changed mode. */
static int dc_plan_supersede_draft(dc_store *s,const char *chat)
{
    sqlite3_stmt *q=prepare(s,"UPDATE chat_plan_reviews SET state='superseded'"
        " WHERE chat=? AND state='submitted'");
    if(q)bind(q,1,chat);
    int ok=q&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    return ok;
}

static int dc_plan_set(dc_store *s,const char *chat,int wanted,int64_t revision)
{
    sqlite3_stmt *q=prepare(s,"INSERT INTO chat_plan_modes(chat,wanted,revision) VALUES(?,?,1)"
        " ON CONFLICT(chat) DO UPDATE SET wanted=excluded.wanted,revision=chat_plan_modes.revision+1"
        " WHERE chat_plan_modes.revision=? AND chat_plan_modes.revision<9223372036854775807");
    if(q){
        bind(q,1,chat);
        sqlite3_bind_int(q,2,wanted);
        sqlite3_bind_int64(q,3,revision);
    }
    int ok=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
    sqlite3_finalize(q);
    return ok&&dc_plan_supersede_draft(s,chat);
}

static int dc_plan_activate(dc_store *,const char *,dc_plan_mode *);

/* The session checkpoint is authoritative about whether a turn is open. */
static int dc_plan_idle(dc_store *s,const char *chat)
{
    sqlite3_stmt *q=prepare(s,"SELECT state IS NULL OR (json_valid(state) "
        "AND json_type(state,'$.active')='false' AND json_type(state,'$.pending') IS NULL)"
        " FROM chats WHERE id=?");
    if(q)bind(q,1,chat);
    int idle=q&&sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_int(q,0);
    sqlite3_finalize(q);
    return idle;
}

static int dc_plan_integer(J *v,int64_t minimum)
{
    return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>=minimum&&
        json_object_get_uint64(v)<=INT64_MAX;
}

static const char *dc_plan_string(J *v)
{
    const char *value=json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;
    return value&&strlen(value)==(size_t)json_object_get_string_len(v)?value:NULL;
}

static J *dc_plan_reply(J *data,const char *error)
{
    J *out=json_object_new_object();
    json_object_object_add(out,"ok",json_object_new_boolean(!error));
    if(error){
        json_object_put(data);
        json_object_object_add(out,"error",json_object_new_string(error));
    }else json_object_object_add(out,"data",data);
    return out;
}

static J *dc_plan_status(dc_plan_mode mode)
{
    J *out=json_object_new_object();
    json_object_object_add(out,"active",json_object_new_boolean(mode.active));
    json_object_object_add(out,"wanted",json_object_new_boolean(mode.wanted));
    json_object_object_add(out,"revision",json_object_new_int64(mode.revision));
    return out;
}

/* A runtime-owned child must report the unresolved decision to its live
 * owner. A root and a child whose owner has settled can use normal review. */
static int dc_plan_can_review(dc_store *s,const char *chat)
{
    sqlite3_stmt *q=prepare(s,"SELECT NOT EXISTS(SELECT 1 FROM agent_jobs j"
        " JOIN agent_jobs owner ON owner.id=j.parent WHERE j.chat=?1"
        " AND j.state IN ('running','waiting','cancel_requested')"
        " AND owner.state IN ('running','waiting','cancel_requested'))");
    if(q)bind(q,1,chat);
    int permitted=q&&sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_int(q,0);
    sqlite3_finalize(q);
    return permitted;
}

/* All review readers share the same projection. A NULL draft revision
 * identifies a proposal made by the Agent's exit_plan_mode tool. */
#define DC_PLAN_REVIEW_COLUMNS "r.id,r.revision,r.body,r.sha,r.state,r.run,d.revision,d.feedback," \
    "CASE WHEN r.state='returned' THEN f.body END"
#define DC_PLAN_REVIEW_FROM " FROM chat_plan_reviews r LEFT JOIN chat_plan_draft_reviews d ON d.review=r.id" \
    " LEFT JOIN chat_plan_live_feedback f ON f.review=r.id AND f.chat=r.chat"

static J *dc_plan_review_row(sqlite3_stmt *q)
{
    J *row=json_object_new_object();
    if(!row)return NULL;
    json_object_object_add(row,"id",json_object_new_int64(sqlite3_column_int64(q,0)));
    json_object_object_add(row,"revision",json_object_new_int64(sqlite3_column_int64(q,1)));
    const char *keys[]={"plan","sha256","state","run"};
    for(int i=0;i<4;i++)json_object_object_add(row,keys[i],json_object_new_string((const char*)sqlite3_column_text(q,i+2)));
    if(sqlite3_column_type(q,6)!=SQLITE_NULL){
        json_object_object_add(row,"draftRevision",json_object_new_int64(sqlite3_column_int64(q,6)));
        json_object_object_add(row,"feedback",json_object_new_string((const char*)sqlite3_column_text(q,7)));
    }else if(sqlite3_column_type(q,8)!=SQLITE_NULL)
        json_object_object_add(row,"feedback",json_object_new_string((const char*)sqlite3_column_text(q,8)));
    return row;
}

static J *dc_plan_draft_request(dc_store *,const char *,const char *,J *);

static J *dc_plan_history(dc_store *s,const char *chat,J *request)
{
    J *before=get(request,"before");
    if(before&&!dc_plan_integer(before,1))return dc_plan_reply(NULL,"invalid_plan_cursor");
    sqlite3_stmt *q=prepare(s,"SELECT " DC_PLAN_REVIEW_COLUMNS DC_PLAN_REVIEW_FROM
        " WHERE r.chat=? AND (?2=0 OR r.id<?2) ORDER BY r.id DESC LIMIT 21");
    if(q){
        bind(q,1,chat);
        sqlite3_bind_int64(q,2,json_object_get_int64(before));
    }
    J *items=json_object_new_array();
    int rc=SQLITE_ERROR;
    int64_t last=0;
    while(q&&(rc=sqlite3_step(q))==SQLITE_ROW&&json_object_array_length(items)<20){
        J *row=dc_plan_review_row(q);
        last=sqlite3_column_int64(q,0);
        if(!row||json_object_array_add(items,row)){
            json_object_put(row);
            rc=SQLITE_ERROR;
            break;
        }
    }
    sqlite3_finalize(q);
    if(rc!=SQLITE_DONE&&rc!=SQLITE_ROW){
        json_object_put(items);
        return dc_plan_reply(NULL,"plan_storage_error");
    }
    J *data=json_object_new_object();
    json_object_object_add(data,"items",items);
    if(rc==SQLITE_ROW)json_object_object_add(data,"nextBefore",json_object_new_int64(last));
    return dc_plan_reply(data,NULL);
}

/* The live control changes wanted for the exact running checkpoint. Leave
 * submitted drafts and in-flight reviews on their existing decision path. */
static int dc_plan_live_scope(dc_store *s,const char *chat,const char *run)
{
    if(!run||strlen(run)!=64||strspn(run,"0123456789abcdef")!=64)return 0;
    sqlite3_stmt *q=prepare(s,"SELECT 1 FROM chats c WHERE c.id=?1 AND"
        " CASE WHEN json_valid(c.state) THEN json_type(c.state,'$.active')='true'"
        " AND json_extract(c.state,'$._dunlin_run')=?2 ELSE 0 END"
        " AND NOT EXISTS(SELECT 1 FROM chat_plan_reviews r WHERE r.chat=?1"
        " AND r.state IN('submitted','reviewing'))");
    if(q){bind(q,1,chat);bind(q,2,run);}
    int ok=q&&sqlite3_step(q)==SQLITE_ROW;
    sqlite3_finalize(q);
    return ok;
}

J *dc_plan_review_request(dc_store *s,J *request)
{
    const char *chat=dc_plan_string(get(request,"chat"));
    const char *op=dc_plan_string(get(request,"op"));
    dc_plan_mode mode;
    if(!valid(chat)||!op)return dc_plan_reply(NULL,"invalid_plan_request");
    int live=!strcmp(op,"plan.setActive");
    if(live||!strcmp(op,"plan.set")){
        J *revision=get(request,"revision"),*enabled=get(request,"enabled");
        if(!dc_plan_integer(revision,0)||!json_object_is_type(enabled,json_type_boolean))
            return dc_plan_reply(NULL,"invalid_plan_request");
        if(!exec(s,"BEGIN IMMEDIATE"))return dc_plan_reply(NULL,"plan_storage_error");
        const char *error=NULL;
        int wanted=json_object_get_boolean(enabled);
        if(live&&!dc_plan_live_scope(s,chat,dc_plan_string(get(request,"run"))))
            error="plan_live_scope_changed";
        else if(!dc_plan_read(s,chat,&mode))error="plan_chat_unavailable";
        else if(mode.revision!=json_object_get_int64(revision))error="plan_revision_changed";
        else if(mode.wanted!=wanted){
            if(!dc_plan_set(s,chat,wanted,mode.revision)||!dc_plan_read(s,chat,&mode))
                error="plan_storage_error";
            else if(!live&&dc_plan_idle(s,chat)&&!dc_plan_activate(s,chat,&mode))
                error="plan_storage_error";
        }
        if(!error&&!exec(s,"COMMIT"))error="plan_storage_error";
        if(error)exec(s,"ROLLBACK");
        return dc_plan_reply(error?NULL:dc_plan_status(mode),error);
    }
    if(!dc_plan_read(s,chat,&mode))return dc_plan_reply(NULL,"plan_chat_unavailable");
    if(!strcmp(op,"plan.status"))return dc_plan_reply(dc_plan_status(mode),NULL);
    if(!strcmp(op,"plan.reviews"))return dc_plan_history(s,chat,request);
    if(!strncmp(op,"plan.draft.",11))return dc_plan_draft_request(s,chat,op,request);
    return dc_plan_reply(NULL,"unsupported_operation");
}

static int dc_plan_activate(dc_store *s,const char *chat,dc_plan_mode *mode)
{
    int own=sqlite3_get_autocommit(s->db);
    if(own){
        if(!dc_plan_read(s,chat,mode))return 0;
        if(mode->active==mode->wanted)return 1;
        if(!exec(s,"BEGIN IMMEDIATE"))return 0;
    }
    int ok=dc_plan_read(s,chat,mode);
    if(ok&&mode->active!=mode->wanted){
        sqlite3_stmt *q=prepare(s,"UPDATE chat_plan_modes SET active=wanted WHERE chat=? AND revision=?");
        if(q){
            bind(q,1,chat);
            sqlite3_bind_int64(q,2,mode->revision);
        }
        ok=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
        sqlite3_finalize(q);
        q=ok?prepare(s,"INSERT INTO chat_plan_events(chat,revision,source_count,active)"
            " SELECT m.chat,m.revision,COALESCE(json_array_length(c.state,'$.messages'),0),m.active"
            " FROM chat_plan_modes m JOIN chats c ON c.id=m.chat WHERE m.chat=?"):NULL;
        if(q)bind(q,1,chat);
        ok=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
        sqlite3_finalize(q);
        if(ok)mode->active=mode->wanted;
    }
    if(!own)return ok;
    if(ok&&exec(s,"COMMIT"))return 1;
    exec(s,"ROLLBACK");
    return 0;
}

int dc_plan_fork(dc_store *s,const char *parent,const char *child,size_t cut,int full_prefix)
{
    sqlite3_stmt *q=prepare(s,"INSERT INTO chat_plan_events(chat,revision,source_count,active)"
        " SELECT ?1,revision,source_count,active FROM chat_plan_events WHERE chat=?2"
        " AND (source_count<?3 OR (source_count=?3 AND ?4))");
    if(q){
        bind(q,1,child);bind(q,2,parent);
        sqlite3_bind_int64(q,3,(int64_t)cut);
        sqlite3_bind_int(q,4,full_prefix);
    }
    int ok=q&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    q=ok?prepare(s,"INSERT INTO chat_plan_modes(chat,active,wanted,revision)"
        " SELECT chat,active,active,revision FROM chat_plan_events"
        " WHERE chat=? ORDER BY revision DESC LIMIT 1"):NULL;
    if(q)bind(q,1,child);
    ok=q&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    return ok;
}

typedef struct {
    lease *session;
    const ah_tool_service *base;
    const dunlin_context_projector_v1 *next;
    uint64_t *approval_ms;
    int active;
} dc_plan_run;

static int dc_plan_valid_body(const char *body)
{
    if(!body)return 0;
    size_t n=strlen(body);
    if(n>DC_PLAN_MAX_BYTES||!ah_utf8_text(body,n))return 0;
    const char *heading=body+strspn(body," \r\n\t");
    if(heading[0]!='#'||(heading[1]!=' '&&heading[1]!='\t'))return 0;
    heading+=1+strspn(heading+1," \t");
    return *heading&&*heading!='\n'&&*heading!='\r';
}

static const char *dc_plan_text(J *args)
{
    const char *body=dc_plan_string(get(args,"plan"));
    if(!json_object_is_type(args,json_type_object)||json_object_object_length(args)!=1)return NULL;
    return dc_plan_valid_body(body)?body:NULL;
}

#include "plan_draft.inc"

static J *dc_plan_tool_schema(void *raw)
{
    dc_plan_run *run=raw;
    const char *spec="{\"type\":\"function\",\"function\":{\"name\":\"" DC_PLAN_TOOL "\","
        "\"description\":\"Submit an exact Markdown plan for user review in plan mode. Begin with an H1 heading.\","
        "\"parameters\":{\"type\":\"object\",\"required\":[\"plan\"],"
        "\"additionalProperties\":false,\"properties\":{\"plan\":{\"type\":\"string\"}}}}}";
    J *tools=run->base->schema(run->base->ctx),*definition=dunlin_json_parse(spec,strlen(spec));
    if(!json_object_is_type(tools,json_type_array)||!definition||json_object_array_add(tools,definition)){
        json_object_put(definition);
        json_object_put(tools);
        return NULL;
    }
    return tools;
}

static ah_status dc_plan_tool_check(void *raw,const char *name,J *args,int *approve,int *effect,char *error,size_t size)
{
    dc_plan_run *run=raw;
    if(strcmp(name,DC_PLAN_TOOL))return run->base->check(run->base->ctx,name,args,approve,effect,error,size);
    *approve=0;
    *effect=1; /* Durable review, with no automatic replay of an interrupted call. */
    if(dc_plan_text(args))return AH_DONE;
    if(size)snprintf(error,size,"Provide a bounded Markdown plan starting with an H1.");
    return AH_INVALID_ARGUMENTS;
}

static J *dc_plan_stage_feedback(dc_store *s,J *request)
{
    const char *op=dc_plan_string(get(request,"op")),*chat=dc_plan_string(get(request,"chat"));
    const char *sha=dc_plan_string(get(request,"sha256")),*feedback=dc_plan_string(get(request,"feedback"));
    J *id=get(request,"review"),*revision=get(request,"revision");
    if(!op||strcmp(op,"plan.feedback")||!valid(chat)||!dc_plan_integer(id,1)||
       !dc_plan_integer(revision,1)||!sha||strlen(sha)!=64||strspn(sha,"0123456789abcdef")!=64||
       !feedback||!*feedback||strlen(feedback)>DC_PLAN_FEEDBACK_BYTES||
       !ah_utf8_text(feedback,strlen(feedback)))
        return dc_plan_reply(NULL,"invalid_plan_feedback");
    if(!exec(s,"BEGIN IMMEDIATE"))return dc_plan_reply(NULL,"plan_feedback_unavailable");
    dc_plan_mode mode;
    int current=dc_plan_read(s,chat,&mode)&&mode.active&&mode.wanted&&
        mode.revision==json_object_get_int64(revision)&&dc_plan_can_review(s,chat);
    sqlite3_stmt *q=current?prepare(s,
        "UPDATE chat_plan_live_feedback SET body=?1 WHERE review=?2 AND chat=?3"
        " AND max_bytes>=length(CAST(?1 AS BLOB)) AND (body IS NULL OR body=?1)"
        " AND EXISTS(SELECT 1 FROM chat_plan_reviews WHERE id=?2 AND chat=?3"
        " AND sha=?4 AND revision=?5 AND state='reviewing')"):NULL;
    if(q){
        bind(q,1,feedback);
        sqlite3_bind_int64(q,2,json_object_get_int64(id));
        bind(q,3,chat);
        bind(q,4,sha);
        sqlite3_bind_int64(q,5,mode.revision);
    }
    int ok=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
    sqlite3_finalize(q);
    if(ok&&exec(s,"COMMIT"))return dc_plan_reply(NULL,NULL);
    exec(s,"ROLLBACK");
    return dc_plan_reply(NULL,"plan_feedback_rejected");
}

static int64_t dc_plan_begin_review(dc_store *s,lease *session,const char *body,const char *sha,
                                   dc_plan_mode *mode,size_t feedback_limit)
{
    if(!exec(s,"BEGIN IMMEDIATE"))return 0;
    int ok=dc_plan_read(s,session->id,mode)&&mode->active&&mode->wanted&&dc_plan_can_review(s,session->id);
    sqlite3_stmt *q=ok?prepare(s,"INSERT INTO chat_plan_reviews(chat,run,revision,body,sha,state)"
        " VALUES(?,?,?,?,?,'reviewing')"):NULL;
    if(q){
        bind(q,1,session->id);bind(q,2,session->run);
        sqlite3_bind_int64(q,3,mode->revision);
        bind(q,4,body);bind(q,5,sha);
    }
    int64_t id=q&&sqlite3_step(q)==SQLITE_DONE?sqlite3_last_insert_rowid(s->db):0;
    sqlite3_finalize(q);
    if(id&&feedback_limit){
        q=prepare(s,"INSERT INTO chat_plan_live_feedback(review,chat,max_bytes) VALUES(?,?,?)");
        if(q){
            sqlite3_bind_int64(q,1,id);
            bind(q,2,session->id);
            sqlite3_bind_int(q,3,(int)feedback_limit);
        }
        if(!q||sqlite3_step(q)!=SQLITE_DONE)id=0;
        sqlite3_finalize(q);
    }
    if(id&&exec(s,"COMMIT"))return id;
    exec(s,"ROLLBACK");
    return 0;
}

static int dc_plan_finish_review(dc_store *s,lease *session,int64_t review,int64_t revision,
                                int *decision,char **out)
{
    if(!exec(s,"BEGIN IMMEDIATE"))return 0;
    dc_plan_mode mode;
    int current=dc_plan_read(s,session->id,&mode)&&mode.active&&mode.wanted&&
        mode.revision==revision&&dc_plan_can_review(s,session->id);
    const char *outcome=*decision<0?"interrupted":!current?"superseded":
        *decision==1?"approved":*decision==2?"dismissed":"returned";
    if(!current&&*decision>=0)*decision=3;
    sqlite3_stmt *q=prepare(s,"UPDATE chat_plan_reviews SET state=? WHERE id=? AND chat=? AND state='reviewing'");
    if(q){
        bind(q,1,outcome);
        sqlite3_bind_int64(q,2,review);
        bind(q,3,session->id);
    }
    int ok=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
    sqlite3_finalize(q);
    if(ok&&*decision==1)ok=dc_plan_set(s,session->id,0,revision);
    if(ok&&*decision==0){
        q=prepare(s,"SELECT body FROM chat_plan_live_feedback WHERE review=? AND chat=? AND body IS NOT NULL");
        if(q){
            sqlite3_bind_int64(q,1,review);
            bind(q,2,session->id);
        }
        int rc=q?sqlite3_step(q):SQLITE_ERROR;
        if(rc==SQLITE_ROW){
            const char *body=(const char*)sqlite3_column_text(q,0);
            if(body){
                size_t size=sizeof dc_plan_feedback_prefix+(size_t)sqlite3_column_bytes(q,0);
                *out=malloc(size);
                if(*out)snprintf(*out,size,"%s%s",dc_plan_feedback_prefix,body);
            }
        }
        ok=rc==SQLITE_DONE||(rc==SQLITE_ROW&&*out);
        sqlite3_finalize(q);
    }
    if(ok&&exec(s,"COMMIT"))return 1;
    free(*out);
    *out=NULL;
    exec(s,"ROLLBACK");
    return 0;
}

static ah_status dc_plan_tool_call(void *raw,const char *name,J *args,const ah_hooks *hooks,
                                   size_t limit,unsigned timeout,char **out)
{
    dc_plan_run *run=raw;
    if(strcmp(name,DC_PLAN_TOOL))return run->base->call(run->base->ctx,name,args,hooks,limit,timeout,out);
    lease *session=run->session;
    const dc_hooks *owner=session->hooks;
    *out=NULL;
    if(!run->active||!owner||!owner->approve){
        *out=strdup("Plan review is unavailable for this caller or step.");
        return *out?AH_DONE:AH_FAILED;
    }
    const char *body=dc_plan_text(args);
    if(!body||limit<64)return AH_INVALID_ARGUMENTS;
    if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))return AH_CANCELLED;
    char sha[65];
    dc_sha256(body,strlen(body),sha);
    dc_plan_mode mode;
    size_t feedback_limit=limit-(sizeof dc_plan_feedback_prefix-1);
    if(feedback_limit>DC_PLAN_FEEDBACK_BYTES)feedback_limit=DC_PLAN_FEEDBACK_BYTES;
    int64_t review=dc_plan_begin_review(session->store,session,body,sha,&mode,feedback_limit);
    if(!review){
        *out=strdup("Plan review is unavailable while the mode is changing or this agent has a live owner.");
        return *out?AH_DONE:AH_FAILED;
    }
    J *details=json_object_new_object();
    json_object_object_add(details,"chat",json_object_new_string(session->id));
    json_object_object_add(details,"review",json_object_new_int64(review));
    json_object_object_add(details,"revision",json_object_new_int64(mode.revision));
    json_object_object_add(details,"sha256",json_object_new_string(sha));
    json_object_object_add(details,"plan",json_object_new_string(body));
    json_object_object_add(details,"feedbackLimit",json_object_new_int((int)feedback_limit));
    uint64_t start=ah_linux_now_ms(NULL);
    int decision=owner->approve(owner->user,DC_PLAN_TOOL,json_object_to_json_string_ext(details,JSON_C_TO_STRING_PLAIN));
    *run->approval_ms+=ah_linux_now_ms(NULL)-start;
    json_object_put(details);
    if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))decision=-1;
    if(decision!=1&&decision!=2&&decision!=-1)decision=0;
    if(!dc_plan_finish_review(session->store,session,review,mode.revision,&decision,out))return AH_UNKNOWN;
    if(decision<0)return AH_CANCELLED;
    if(!*out)*out=strdup(decision==1?"{\"approved\":true}":decision==2?"{\"approved\":false}":
        decision==3?"The plan review was superseded. No approval was recorded.":
        "The user returned the plan. Stay in plan mode and revise it before asking again.");
    if(!*out)return AH_UNKNOWN;
    return decision==2?AH_TOOL_CONCLUDE:AH_DONE;
}

/* Share exactly the model-visible plan instruction without activating a mode.
 * Activation remains exclusively in the actual request projector below. */
static J *dc_plan_prompt_view(J *history,int active,int review_channel){
    J *view=NULL;
    if(!active)return json_object_get(history);
    if(active){
        view=json_object_new_array();
        J *guide=json_object_new_object();
        json_object_object_add(guide,"role",json_object_new_string("system"));
        const char *instruction=review_channel?
            "Plan mode is active. Prepare a plan first. Submit the complete Markdown plan with "
            "exit_plan_mode for human review. Wait for approval before proceeding with the plan. "
            "Each tool operation still has its own existing permission policy.":
            "Plan mode is active. Prepare and present a plan. This run has no review channel. "
            "Ask the user to switch modes before proceeding with the plan.";
        json_object_object_add(guide,"content",json_object_new_string(instruction));
        json_object_array_add(view,guide);
        for(size_t i=0;i<json_object_array_length(history);i++)
            json_object_array_add(view,json_object_get(json_object_array_get_idx(history,i)));
    }
    return view;
}
static dunlin_model_status dc_plan_project(void *raw,const dunlin_model_config *model,
    const dunlin_protocol_options *options,J *history,J *tools,const dunlin_model_events *events,
    J **out,char *error,size_t size)
{
    dc_plan_run *run=raw;
    dc_plan_mode mode;
    /* The core persists model_retry while reusing a same-step assembly,
     * including a resumed retry after restart. Pending mode waits. */
    lease *session=run->session;
    int retrying=get(session->original,"model_retry")!=NULL;
    int read=retrying?dc_plan_read(session->store,session->id,&mode):
        dc_plan_activate(session->store,session->id,&mode);
    if(!read){
        if(size)snprintf(error,size,"Cannot read or apply plan mode.");
        return DUNLIN_MODEL_INVALID;
    }
    run->active=mode.active;
    J *view=dc_plan_prompt_view(history,mode.active,
        run->base&&session->hooks&&session->hooks->approve);
    if(!view){if(size)snprintf(error,size,"Cannot prepare plan mode.");return DUNLIN_MODEL_INVALID;}
    dunlin_model_status result=DUNLIN_MODEL_OK;
    if(run->next)result=run->next->project(run->next->user,model,options,view,tools,events,out,error,size);
    else *out=json_object_get(view);
    json_object_put(view);
    return result;
}
