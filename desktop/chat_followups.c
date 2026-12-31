#define _POSIX_C_SOURCE 200809L
#include "chat_followups.h"
#include "plan_review.h"
#include "attachment_queue.h"
#include "dunlin/compact/json.h"
#include "dunlin/content_hash.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;

struct dc_chat_followup {
    const char *chat, *id, *profile;
    const dc_hooks *hooks;
    char digest[65], scope[112], attachment_revision[65];
    size_t attachment_count;
    int recovery_context;
    sqlite3_int64 revision;
};

struct dc_chat_steer {
    dc_store *store;
    sqlite3_int64 seq, revision;
    char chat[65], run[65], id[37], digest[65];
    char body[];
};

static sqlite3_stmt *query(dc_store *s,const char *sql)
{
    sqlite3_stmt *stmt=NULL;
    return sqlite3_prepare_v2(s->db,sql,-1,&stmt,NULL)==SQLITE_OK?stmt:NULL;
}

int dc_chat_followups_schema(dc_store *s)
{
    if(sqlite3_exec(s->db,
        "CREATE TABLE IF NOT EXISTS chat_followup_versions(chat TEXT PRIMARY KEY,revision INTEGER NOT NULL);"
        "CREATE TABLE IF NOT EXISTS chat_followups(seq INTEGER PRIMARY KEY,chat TEXT NOT NULL,id TEXT NOT NULL,"
        " body TEXT,digest TEXT NOT NULL,canonical_seq INTEGER,steer_run TEXT,submission_digest TEXT,"
        " withdrawn INTEGER NOT NULL DEFAULT 0 CHECK(withdrawn IN(0,1)),"
        " attachment_revision TEXT,attachment_count INTEGER NOT NULL DEFAULT 0,UNIQUE(chat,id));"
        "CREATE INDEX IF NOT EXISTS chat_followups_pending ON chat_followups(chat,seq) WHERE canonical_seq IS NULL;"
        "CREATE TRIGGER IF NOT EXISTS chat_followup_reserve_owner BEFORE INSERT ON chats"
        " WHEN substr(NEW.id,1,16)='" DC_FOLLOWUP_SINGLE_OWNER_PREFIX "'"
        " BEGIN SELECT RAISE(ABORT,'reserved_followup_attachment_owner');END;"
        "CREATE TRIGGER IF NOT EXISTS chat_followup_reserve_owner_update BEFORE UPDATE OF id ON chats"
        " WHEN NEW.id<>OLD.id AND substr(NEW.id,1,16)='" DC_FOLLOWUP_SINGLE_OWNER_PREFIX "'"
        " BEGIN SELECT RAISE(ABORT,'reserved_followup_attachment_owner');END;"
        "CREATE TRIGGER IF NOT EXISTS chat_followup_checkpoint AFTER UPDATE OF state ON chats"
        " BEGIN UPDATE chat_followup_versions SET revision=revision+1 WHERE chat=NEW.id;END;"
        "CREATE TRIGGER IF NOT EXISTS chat_followup_delete AFTER DELETE ON chats BEGIN"
        " DELETE FROM chat_followups WHERE chat=OLD.id;DELETE FROM chat_followup_versions WHERE chat=OLD.id;END;",
        NULL,NULL,NULL)!=SQLITE_OK)return 0;

    sqlite3_stmt *stmt=query(s,"PRAGMA table_info(chat_followups)");
    if(!stmt)return 0;
    int found_run=0,found_signature=0,found_withdrawn=0,found_attachment_revision=0,found_attachment_count=0,rc;
    while((rc=sqlite3_step(stmt))==SQLITE_ROW){
        const char *name=(const char *)sqlite3_column_text(stmt,1);
        if(name&&!strcmp(name,"steer_run"))found_run=1;
        if(name&&!strcmp(name,"submission_digest"))found_signature=1;
        if(name&&!strcmp(name,"withdrawn"))found_withdrawn=1;
        if(name&&!strcmp(name,"attachment_revision"))found_attachment_revision=1;
        if(name&&!strcmp(name,"attachment_count"))found_attachment_count=1;
    }
    sqlite3_finalize(stmt);
    return rc==SQLITE_DONE&&(found_run||sqlite3_exec(s->db,
        "ALTER TABLE chat_followups ADD COLUMN steer_run TEXT",NULL,NULL,NULL)==SQLITE_OK)
        &&(found_signature||sqlite3_exec(s->db,
        "ALTER TABLE chat_followups ADD COLUMN submission_digest TEXT",NULL,NULL,NULL)==SQLITE_OK)
        &&(found_withdrawn||sqlite3_exec(s->db,
        "ALTER TABLE chat_followups ADD COLUMN withdrawn INTEGER NOT NULL DEFAULT 0 CHECK(withdrawn IN(0,1))",
        NULL,NULL,NULL)==SQLITE_OK)
        &&(found_attachment_revision||sqlite3_exec(s->db,
        "ALTER TABLE chat_followups ADD COLUMN attachment_revision TEXT",NULL,NULL,NULL)==SQLITE_OK)
        &&(found_attachment_count||sqlite3_exec(s->db,
        "ALTER TABLE chat_followups ADD COLUMN attachment_count INTEGER NOT NULL DEFAULT 0",NULL,NULL,NULL)==SQLITE_OK)
        &&sqlite3_exec(s->db,
        "CREATE TRIGGER IF NOT EXISTS chat_followup_require_attachment_commit"
        " BEFORE UPDATE OF canonical_seq ON chat_followups"
        " WHEN OLD.attachment_count>0 AND NEW.canonical_seq>=0 AND NEW.attachment_revision IS NOT NULL"
        " BEGIN SELECT RAISE(ABORT,'followup_attachment_binding_required');END;"
        "CREATE TRIGGER IF NOT EXISTS chat_followup_require_attachment_delete BEFORE DELETE ON chats"
        " WHEN EXISTS(SELECT 1 FROM chat_followups WHERE chat=OLD.id AND canonical_seq IS NULL"
        " AND attachment_count>0 AND attachment_revision IS NOT NULL)"
        " BEGIN SELECT RAISE(ABORT,'followup_attachment_cleanup_required');END;",
        NULL,NULL,NULL)==SQLITE_OK;
}

static int bind(sqlite3_stmt *stmt,int index,const char *text)
{
    return sqlite3_bind_text(stmt,index,text,-1,SQLITE_TRANSIENT)==SQLITE_OK;
}

static J *get(J *object,const char *key)
{
    J *value=NULL;
    return object&&json_object_object_get_ex(object,key,&value)?value:NULL;
}

static const char *field(J *obj,const char *key)
{
    J *val=NULL;
    if(!json_object_object_get_ex(obj,key,&val)||!json_object_is_type(val,json_type_string))return NULL;
    const char *str=json_object_get_string(val);
    return strlen(str)==(size_t)json_object_get_string_len(val)?str:NULL;
}

static J *reply(J *data,const char *error)
{
    J *out=json_object_new_object();
    json_object_object_add(out,"ok",json_object_new_boolean(!error));
    if(data)json_object_object_add(out,"data",data);
    if(error)json_object_object_add(out,"error",json_object_new_string(error));
    return out;
}

static J *pending(dc_store *s,const char *chat)
{
    sqlite3_stmt *stmt=query(s,
        "SELECT (SELECT count(*) FROM chat_followups WHERE chat=?1 AND canonical_seq IS NULL AND body IS NOT NULL),"
        " (SELECT id FROM chat_followups WHERE chat=?1 AND canonical_seq IS NULL AND body IS NOT NULL ORDER BY seq LIMIT 1),"
        " (SELECT body FROM chat_followups WHERE chat=?1 AND canonical_seq IS NULL AND body IS NOT NULL ORDER BY seq LIMIT 1)"
        " FROM chats c JOIN chat_properties p ON p.chat=c.id WHERE c.id=?1 AND p.archived=0");
    J *out=NULL;
    if(stmt&&bind(stmt,1,chat)&&sqlite3_step(stmt)==SQLITE_ROW){
        int count=sqlite3_column_int(stmt,0);
        out=json_object_new_object();
        json_object_object_add(out,"count",json_object_new_int(count));
        if(count){
            J *head=json_object_new_object();
            json_object_object_add(head,"id",json_object_new_string((const char *)sqlite3_column_text(stmt,1)));
            json_object_object_add(head,"text",json_object_new_string((const char *)sqlite3_column_text(stmt,2)));
            json_object_object_add(out,"head",head);
        }
    }
    sqlite3_finalize(stmt);
    return out;
}

/* Called on the same SQLite snapshot as pending(). Full text and digest allow
 * editing any pending row without reconstructing it from a truncated preview. */
static J *listed(dc_store *s,const char *chat)
{
    J *out=pending(s,chat);
    if(!out)return NULL;
    sqlite3_stmt *stmt=query(s,
        "SELECT id,CAST(seq AS TEXT),substr(body,1,256),attachment_count,body,digest FROM chat_followups WHERE chat=?"
        " AND canonical_seq IS NULL AND body IS NOT NULL ORDER BY seq");
    J *rows=json_object_new_array();
    int rc=SQLITE_ERROR;
    if(stmt&&rows&&bind(stmt,1,chat)){
        while((rc=sqlite3_step(stmt))==SQLITE_ROW){
            J *item=json_object_new_object();
            json_object_object_add(item,"id",json_object_new_string((const char *)sqlite3_column_text(stmt,0)));
            json_object_object_add(item,"receipt",json_object_new_string((const char *)sqlite3_column_text(stmt,1)));
            json_object_object_add(item,"preview",json_object_new_string((const char *)sqlite3_column_text(stmt,2)));
            json_object_object_add(item,"attachmentCount",json_object_new_int(sqlite3_column_int(stmt,3)));
            json_object_object_add(item,"text",json_object_new_string((const char *)sqlite3_column_text(stmt,4)));
            json_object_object_add(item,"version",json_object_new_string((const char *)sqlite3_column_text(stmt,5)));
            if(json_object_array_add(rows,item)){
                json_object_put(item);
                rc=SQLITE_ERROR;
                break;
            }
        }
    }
    sqlite3_finalize(stmt);
    if(rc==SQLITE_DONE){
        json_object_object_add(out,"items",rows);
        return out;
    }
    json_object_put(rows);
    json_object_put(out);
    return NULL;
}

static J *list_followups(dc_store *s,const char *chat)
{
    if(sqlite3_exec(s->db,"BEGIN",NULL,NULL,NULL)!=SQLITE_OK)
        return reply(NULL,"followup_storage_error");
    J *out=listed(s,chat);
    if(out&&sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK)
        return reply(out,NULL);
    json_object_put(out);
    sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
    return reply(NULL,"followup_chat_unavailable");
}

static void attachment_scope(const char *chat,const char *id,char scope[112])
{
    snprintf(scope,112,"followup:%s:%s",chat,id);
}

static int run_hash(const char *run);
#include "chat_command_inbox.inc"
static J *withdraw(dc_store *s,const char *chat,const char *id,const char *receipt,const char *version)
{
    if(sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)
        return reply(NULL,"followup_storage_busy");
    /* Negative canonical sequence marks withdrawal. Older readers already
     * exclude every non-NULL sequence. Retain original routing and receipt. */
    sqlite3_stmt *stmt=query(s,
        "UPDATE chat_followups SET body=NULL,canonical_seq=-1,withdrawn=1"
        " WHERE chat=?1 AND id=?2 AND CAST(seq AS TEXT)=?3 AND (?4 IS NULL OR digest=?4)"
        " AND canonical_seq IS NULL AND body IS NOT NULL"
        " AND EXISTS(SELECT 1 FROM chats c JOIN chat_properties p ON p.chat=c.id"
        " WHERE c.id=?1 AND p.archived=0)");
    int changed=0;
    int ok=stmt&&bind(stmt,1,chat)&&bind(stmt,2,id)&&bind(stmt,3,receipt)&&bind(stmt,4,version)&&
        sqlite3_step(stmt)==SQLITE_DONE;
    if(ok)changed=sqlite3_changes(s->db)==1;
    sqlite3_finalize(stmt);
    const char *error=ok?"followup_changed":"followup_storage_error";
    if(ok&&!changed){
        /* A retry after a lost acknowledgment is successful only for the
         * exact withdrawn row, never for a row already in canonical history. */
        stmt=query(s,"SELECT 1 FROM chat_followups WHERE chat=? AND id=? AND CAST(seq AS TEXT)=?"
            " AND withdrawn=1 AND canonical_seq=-1 AND body IS NULL AND (?4 IS NULL OR digest=?4)");
        ok=stmt&&bind(stmt,1,chat)&&bind(stmt,2,id)&&bind(stmt,3,receipt)&&bind(stmt,4,version)&&sqlite3_step(stmt)==SQLITE_ROW;
        sqlite3_finalize(stmt);
    }
    if(ok&&changed){
        char scope[112];
        attachment_scope(chat,id,scope);
        ok=dc_attachment_queue_delete_scope(s,scope);
        if(!ok)error="followup_storage_error";
    }
    J *out=ok?(version?online_receipt(s,chat,id):listed(s,chat)):NULL;
    if(out&&sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK)return reply(out,NULL);
    json_object_put(out);
    sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
    return reply(NULL,ok?"followup_storage_error":error);
}

static int run_hash(const char *run)
{
    return run&&strlen(run)==64&&strspn(run,"0123456789abcdef")==64;
}

static int submission_id(const char *id)
{
    return id&&strlen(id)==36&&strspn(id,"0123456789abcdef-")==36;
}

/* V1 carries text and steering only. V2 also binds the frozen attachment
 * snapshot. Both are separate from the canonical input digest. */
static void submission_signature(const char *body_digest,const char *run,char out[65])
{
    char input[160];
    snprintf(input,sizeof input,"dunlin-followup-v1:%s:%s",body_digest,run?run:"");
    dc_sha256(input,strlen(input),out);
}


static J *edit_followup(dc_store *s,const char *chat,const char *id,const char *receipt,
                       const char *version,const char *body,int online)
{
    char digest[65];
    dc_sha256(body,strlen(body),digest);
    if(sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)
        return reply(NULL,"followup_storage_busy");
    char original_signature[65]="";
    sqlite3_stmt *stmt=query(s,
        "SELECT digest,steer_run FROM chat_followups WHERE chat=?1 AND id=?2"
        " AND CAST(seq AS TEXT)=?3 AND submission_digest IS NULL");
    int rc=stmt&&bind(stmt,1,chat)&&bind(stmt,2,id)&&bind(stmt,3,receipt)?sqlite3_step(stmt):SQLITE_ERROR;
    if(rc==SQLITE_ROW)submission_signature((const char *)sqlite3_column_text(stmt,0),
        (const char *)sqlite3_column_text(stmt,1),original_signature);
    sqlite3_finalize(stmt);
    if(rc!=SQLITE_ROW&&rc!=SQLITE_DONE){
        sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
        return reply(NULL,"followup_storage_error");
    }
    stmt=query(s,
        "UPDATE chat_followups SET body=?4,digest=?5,submission_digest=COALESCE(submission_digest,?7)"
        " WHERE chat=?1 AND id=?2 AND CAST(seq AS TEXT)=?3"
        " AND canonical_seq IS NULL AND body IS NOT NULL AND (digest=?6 OR digest=?5)"
        " AND EXISTS(SELECT 1 FROM chats c JOIN chat_properties p ON p.chat=c.id"
        " WHERE c.id=?1 AND p.archived=0)");
    int ok=stmt&&bind(stmt,1,chat)&&bind(stmt,2,id)&&bind(stmt,3,receipt)&&
        bind(stmt,4,body)&&bind(stmt,5,digest)&&bind(stmt,6,version)&&bind(stmt,7,original_signature)&&
        sqlite3_step(stmt)==SQLITE_DONE;
    int changed=ok&&sqlite3_changes(s->db)==1;
    sqlite3_finalize(stmt);
    const char *error=ok?"followup_changed":"followup_storage_error";
    J *out=changed?(online?online_receipt(s,chat,id):listed(s,chat)):NULL;
    if(out&&sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK)return reply(out,NULL);
    json_object_put(out);
    sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
    return reply(NULL,changed?"followup_storage_error":error);
}


static J *enqueue(dc_store *s,const char *chat,const char *id,const char *body,const char *run,
    const char *attachment_revision,J *ids,int online)
{
    char digest[65],signature[65];
    dc_sha256(body,strlen(body),digest);
    size_t attachment_count=ids?json_object_array_length(ids):0;
    const char *canonical=*body?body:"请查看附件。";
    if(attachment_revision){
        char metadata[320], ids_digest[65];
        const char *wire=json_object_to_json_string_ext(ids,JSON_C_TO_STRING_PLAIN);
        dc_sha256(wire,strlen(wire),ids_digest);
        snprintf(metadata,sizeof metadata,"dunlin-followup-v2:%s:%s:%s:%s",
            digest,run?run:"",attachment_revision,ids_digest);
        dc_sha256(metadata,strlen(metadata),signature);
    }else submission_signature(digest,run,signature);
    if(!*body)dc_sha256(canonical,strlen(canonical),digest);
    if(sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)return reply(NULL,"followup_storage_busy");

    sqlite3_stmt *stmt=query(s,"SELECT digest,steer_run,submission_digest FROM chat_followups WHERE chat=? AND id=?");
    int rc=stmt&&bind(stmt,1,chat)&&bind(stmt,2,id)?sqlite3_step(stmt):SQLITE_ERROR;
    int repeat=0;
    if(rc==SQLITE_ROW){
        char legacy[65];
        const char *saved=(const char *)sqlite3_column_text(stmt,2);
        if(!saved){
            submission_signature((const char *)sqlite3_column_text(stmt,0),
                (const char *)sqlite3_column_text(stmt,1),legacy);
            saved=legacy;
        }
        repeat=!strcmp(saved,signature);
    }
    sqlite3_finalize(stmt);
    const char *error=rc==SQLITE_ROW&&!repeat?"followup_submission_conflict":"followup_storage_error";
    int ok=repeat;
    if(rc==SQLITE_DONE){
        if(run&&online&&!online_current(s,chat,run)){
            sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
            return reply(NULL,"followup_run_changed");
        }
        stmt=query(s,"INSERT INTO chat_followups(chat,id,body,digest,steer_run,submission_digest,attachment_revision,attachment_count)"
            " SELECT ?1,?2,?3,?4,?5,?6,?7,?8"
            " WHERE EXISTS(SELECT 1 FROM chats c JOIN chat_properties p ON p.chat=c.id WHERE c.id=?1 AND p.archived=0)"
            " AND (SELECT count(*) FROM chat_followups WHERE chat=?1 AND canonical_seq IS NULL AND body IS NOT NULL)<256");
        ok=stmt&&bind(stmt,1,chat)&&bind(stmt,2,id)&&bind(stmt,3,canonical)&&bind(stmt,4,digest)&&
            (run?bind(stmt,5,run):sqlite3_bind_null(stmt,5)==SQLITE_OK)&&bind(stmt,6,signature)&&
            (attachment_revision?bind(stmt,7,attachment_revision):sqlite3_bind_null(stmt,7)==SQLITE_OK)&&
            sqlite3_bind_int(stmt,8,(int)attachment_count)==SQLITE_OK&&sqlite3_step(stmt)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
        sqlite3_finalize(stmt);
        if(!ok)error="followup_chat_unavailable_or_queue_full";
        if(ok&&attachment_revision){
            char scope[112];
            attachment_scope(chat,id,scope);
            ok=dc_attachment_queue_move(s,chat,scope,attachment_revision,ids);
            if(!ok)error="attachment_selection_changed";
        }
        if(ok){
            stmt=query(s,"INSERT OR IGNORE INTO chat_followup_versions VALUES(?,0)");
            ok=stmt&&bind(stmt,1,chat)&&sqlite3_step(stmt)==SQLITE_DONE;
            sqlite3_finalize(stmt);
            error="followup_storage_error";
        }
        if(ok&&!online){
            stmt=query(s,"UPDATE chat_properties SET draft='' WHERE chat=? AND draft=?");
            ok=stmt&&bind(stmt,1,chat)&&bind(stmt,2,body)&&sqlite3_step(stmt)==SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
    }
    J *snapshot=ok?(online?online_receipt(s,chat,id):listed(s,chat)):NULL;
    if(snapshot&&sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK)return reply(snapshot,NULL);
    json_object_put(snapshot);
    sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
    return reply(NULL,error);
}

J *dc_chat_followups_request(dc_store *s,J *request)
{
    const char *op=field(request,"op"),*chat=field(request,"chat");
    if(!op||!chat||!*chat||strlen(chat)>64)return reply(NULL,"followup_invalid_chat");
    if(!strcmp(op,"chat.followups.list"))return list_followups(s,chat);
    const char *id=field(request,"id"),*body=field(request,"text");
    if(!strcmp(op,"chat.followups.withdraw")||!strcmp(op,"chat.followups.edit")){
        const char *r=field(request,"receipt");
        if(!submission_id(id)||!r||!*r||strlen(r)>19||strspn(r,"0123456789")!=strlen(r))
            return reply(NULL,"followup_invalid_receipt");
        if(!strcmp(op,"chat.followups.withdraw"))return withdraw(s,chat,id,r,NULL);
        const char *version=field(request,"version");
        if(!run_hash(version)||!body||!*body||strlen(body)>65536||!ah_utf8_text(body,strlen(body)))
            return reply(NULL,"followup_invalid_text");
        return edit_followup(s,chat,id,r,version,body,0);
    }
    const char *run=field(request,"steerRun"),*revision=field(request,"attachmentRevision");
    J *ids=NULL;
    int has_ids=json_object_object_get_ex(request,"attachmentIDs",&ids);
    if(json_object_object_get_ex(request,"steerRun",NULL)&&!run_hash(run))
        return reply(NULL,"followup_invalid_steer_run");
    if(json_object_object_get_ex(request,"attachmentRevision",NULL)||has_ids){
        if(!run_hash(revision)||run||!json_object_is_type(ids,json_type_array)||
           json_object_array_length(ids)>65)return reply(NULL,"followup_invalid_attachments");
        for(size_t i=0;i<json_object_array_length(ids);i++){
            J *row=json_object_array_get_idx(ids,i);
            const char *value=json_object_is_type(row,json_type_string)?json_object_get_string(row):NULL;
            if(!value||strlen(value)!=32||strspn(value,"0123456789abcdef")!=32)
                return reply(NULL,"followup_invalid_attachments");
        }
    }
    if(strcmp(op,"chat.followups.enqueue")||!submission_id(id)||!body||
       (!*body&&(!ids||!json_object_array_length(ids)))||strlen(body)>65536||
       !ah_utf8_text(body,strlen(body))||
       strspn(chat,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")!=strlen(chat))
        return reply(NULL,"followup_invalid_text");
    return enqueue(s,chat,id,body,run,revision,ids,0);
}

J *dc_chat_queue_online(dc_store *s,J *request){
    const char *op=field(request,"op"),*chat=field(request,"chat");
    if(!s||!s->chat_inputs||!chat||!*chat||strlen(chat)>64||!op||
       chat[strspn(chat,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")])
        return reply(NULL,"followup_invalid_chat");
    int n=json_object_object_length(request);
    if(!strcmp(op,"plan.setActive")){
        const char *run=field(request,"run");
        /* 先核实当前宿主仍持有输入槽，再由计划事务复核检查点、修订和待审状态。 */
        if(n!=5||!run_hash(run)||!online_current(s,chat,run))
            return reply(NULL,"plan_live_scope_changed");
        return dc_plan_review_request(s,request);
    }
    if(!strcmp(op,"queue.live")&&n==2){
        char run[65];
        int live=input_target(s,chat,run)&&online_current(s,chat,run);
        J *data=json_object_new_object();
        if(!data)return NULL;
        json_object_object_add(data,"chat",json_object_new_string(chat));
        json_object_object_add(data,"available",json_object_new_boolean(live));
        if(live)json_object_object_add(data,"run",json_object_new_string(run));
        return reply(data,NULL);
    }
    const char *id=field(request,"id"),*text=field(request,"text"),*run=field(request,"run");
    const char *receipt=field(request,"receipt"),*version=field(request,"version");
    if(!submission_id(id))return reply(NULL,"followup_invalid_submission");
    if(receipt&&*receipt&&strlen(receipt)<=19&&!receipt[strspn(receipt,"0123456789")]&&run_hash(version)){
        if(n==5&&!strcmp(op,"queue.withdraw"))return withdraw(s,chat,id,receipt,version);
        if(n==6&&!strcmp(op,"queue.edit")&&text&&*text&&strlen(text)<=65536&&ah_utf8_text(text,strlen(text)))
            return edit_followup(s,chat,id,receipt,version,text,1);
    }
    if(!text||!*text||strlen(text)>65536||!ah_utf8_text(text,strlen(text)))
        return reply(NULL,"followup_invalid_text");
    if((n==4&&!strcmp(op,"queue.post"))||(n==5&&!strcmp(op,"queue.insert")&&run_hash(run)))
        return enqueue(s,chat,id,text,run,NULL,NULL,1);
    return reply(NULL,"followup_invalid_request");
}

int dc_chat_followup_safe_failure(dc_store *s,const char *chat,J *checkpoint)
{
    J *status=NULL;
    const char *prior=checkpoint?field(checkpoint,"_dunlin_run"):NULL;
    return prior&&run_hash(prior)&&json_object_object_get_ex(checkpoint,"status",&status)&&
        json_object_get_int(status)==AH_FAILED&&
        !json_object_get_boolean(get(checkpoint,"active"))&&!get(checkpoint,"pending")&&
        !get(checkpoint,AH_PENDING_OPERATION_KEY)&&!get(checkpoint,"sealed")&&
        !get(checkpoint,"parallel_reads")&&!get(checkpoint,"repair")&&
        !get(checkpoint,"required_retry")&&!get(checkpoint,"proposal_retry")&&!get(checkpoint,"model_retry")&&
        dc_chat_foreground_turn(s,chat,checkpoint)&&dc_chat_settled_receipts(s,chat,checkpoint);
}

static int eligible(dc_store *s,struct dc_chat_followup *delivery)
{
    sqlite3_stmt *stmt=query(s,
        "SELECT f.id,f.digest,v.revision,f.attachment_revision,f.attachment_count,c.state FROM chats c JOIN chat_properties p ON p.chat=c.id"
        " JOIN chat_followup_versions v ON v.chat=c.id JOIN chat_followups f ON f.chat=c.id"
        " WHERE c.id=? AND p.model=? AND p.archived=0 AND f.canonical_seq IS NULL AND f.body IS NOT NULL"
        " AND CASE WHEN c.state IS NULL THEN 1 WHEN json_valid(c.state) THEN"
        " json_type(c.state,'$.active')='false' AND json_type(c.state,'$.pending') IS NULL"
        " AND json_type(c.state,'$.sealed') IS NULL"
        " AND COALESCE(json_extract(c.state,'$.status'),0)<>?"
        " ELSE 0 END ORDER BY f.seq LIMIT 1");
    int ok=stmt&&bind(stmt,1,delivery->chat)&&bind(stmt,2,delivery->profile)&&
        sqlite3_bind_int(stmt,3,AH_UNKNOWN)==SQLITE_OK&&sqlite3_step(stmt)==SQLITE_ROW&&
        !strcmp((const char *)sqlite3_column_text(stmt,0),delivery->id)&&
        !strcmp((const char *)sqlite3_column_text(stmt,1),delivery->digest);
    if(ok){
        delivery->revision=sqlite3_column_int64(stmt,2);
        const char *revision=(const char *)sqlite3_column_text(stmt,3);
        int count=sqlite3_column_int(stmt,4);
        ok=count>=0&&count<=65&&(!count||run_hash(revision));
        if(ok&&count){
            delivery->attachment_count=(size_t)count;
            memcpy(delivery->attachment_revision,revision,65);
            attachment_scope(delivery->chat,delivery->id,delivery->scope);
        }
        const char *raw=(const char *)sqlite3_column_text(stmt,5);
        J *checkpoint=raw?dunlin_json_parse(raw,strlen(raw)):NULL,*status=NULL;
        int terminal_status=checkpoint&&json_object_object_get_ex(checkpoint,"status",&status)?json_object_get_int(status):-1;
        if(terminal_status==AH_BUDGET||terminal_status==AH_ROUND_PAUSED||
           get(checkpoint,AH_PENDING_OPERATION_KEY)||get(checkpoint,"parallel_reads"))ok=0;
        if(terminal_status==AH_FAILED){
            ok=ok&&dc_chat_followup_safe_failure(s,delivery->chat,checkpoint);
            delivery->recovery_context=ok;
        }
        json_object_put(checkpoint);
    }
    sqlite3_finalize(stmt);
    return ok;
}

static int source_id(J *message,const char *source)
{
    J *id=json_object_new_string(source);
    if(id&&json_object_object_add(message,"_dunlin_message_id",id)==0)return 1;
    json_object_put(id);
    return 0;
}

int dc_chat_followup_source(dc_store *s,J *message)
{
    return !s->chat_followup||source_id(message,s->chat_followup->id);
}

int dc_chat_followup_commit(dc_store *s,const char *chat,int64_t sequence,J *message)
{
    const struct dc_chat_followup *delivery=s->chat_followup;
    if(!delivery)return 1;
    if(strcmp(chat,delivery->chat)||sqlite3_get_autocommit(s->db)||
        (delivery->hooks&&delivery->hooks->cancelled&&delivery->hooks->cancelled(delivery->hooks->user)))return 0;
    const char *body=field(message,"_dunlin_display");
    if(!body)body=field(message,"content");
    char digest[65];
    if(!body)return 0;
    dc_sha256(body,strlen(body),digest);
    if(strcmp(digest,delivery->digest))return 0;

    /* The canonical UPDATE in session_save increments revision in this same
     * transaction. Any intervening writer makes the whole append roll back. */
    sqlite3_stmt *stmt=query(s,"UPDATE chat_followups SET canonical_seq=?1,body=NULL,attachment_revision=NULL"
        " WHERE chat=?2 AND id=?3 AND canonical_seq IS NULL AND body IS NOT NULL AND digest=?4"
        " AND seq=(SELECT min(seq) FROM chat_followups WHERE chat=?2 AND canonical_seq IS NULL AND body IS NOT NULL)"
        " AND EXISTS(SELECT 1 FROM chat_followup_versions WHERE chat=?2 AND revision-1=?5)"
        " AND EXISTS(SELECT 1 FROM chat_properties WHERE chat=?2 AND archived=0 AND model=?6)");
    int ok=stmt&&sqlite3_bind_int64(stmt,1,sequence)==SQLITE_OK&&bind(stmt,2,chat)&&
        bind(stmt,3,delivery->id)&&bind(stmt,4,digest)&&
        sqlite3_bind_int64(stmt,5,delivery->revision)==SQLITE_OK&&bind(stmt,6,delivery->profile)&&
        sqlite3_step(stmt)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
    sqlite3_finalize(stmt);
    return ok;
}

ah_status dc_chat_steer_prepare(dc_store *s,const char *chat,const char *run,
    const char **text,void **delivery)
{
    if(text)*text=NULL;
    if(delivery)*delivery=NULL;
    if(!text||!delivery||!s||!chat||!*chat||strlen(chat)>64||!run_hash(run))return AH_FAILED;
    sqlite3_stmt *stmt=query(s,
        "SELECT f.seq,f.id,f.body,f.digest,v.revision FROM chat_followups f"
        " JOIN chat_followup_versions v ON v.chat=f.chat JOIN chats c ON c.id=f.chat"
        " JOIN chat_properties p ON p.chat=f.chat WHERE f.chat=?1 AND f.steer_run=?2"
        " AND f.canonical_seq IS NULL AND f.body IS NOT NULL AND p.archived=0 AND CASE WHEN json_valid(c.state) THEN"
        " json_type(c.state,'$.active')='true' AND json_extract(c.state,'$._dunlin_run')=?2"
        " ELSE 0 END ORDER BY f.seq LIMIT 1");
    int rc=stmt&&bind(stmt,1,chat)&&bind(stmt,2,run)?sqlite3_step(stmt):SQLITE_ERROR;
    struct dc_chat_steer *d=NULL;
    if(rc==SQLITE_ROW){
        const char *id=(const char *)sqlite3_column_text(stmt,1);
        const char *body=(const char *)sqlite3_column_text(stmt,2);
        const char *digest=(const char *)sqlite3_column_text(stmt,3);
        int bytes=sqlite3_column_bytes(stmt,2);
        if(submission_id(id)&&body&&bytes>0&&bytes<=65536&&
           strlen(body)==(size_t)bytes&&ah_utf8_text(body,(size_t)bytes)&&digest){
            char hash[65];
            dc_sha256(body,(size_t)bytes,hash);
            if(!strcmp(hash,digest))d=malloc(sizeof *d+(size_t)bytes+1);
            if(d){
                d->store=s;
                d->seq=sqlite3_column_int64(stmt,0);
                d->revision=sqlite3_column_int64(stmt,4);
                strcpy(d->chat,chat);
                strcpy(d->run,run);
                strcpy(d->id,id);
                memcpy(d->digest,hash,sizeof d->digest);
                memcpy(d->body,body,(size_t)bytes+1);
            }
        }
    }
    sqlite3_finalize(stmt);
    if(d){
        *text=d->body;
        *delivery=d;
    }
    return d||rc==SQLITE_DONE?AH_DONE:AH_FAILED;
}

int dc_chat_steer_source(void *delivery,J *message)
{
    const struct dc_chat_steer *d=delivery;
    return d&&json_object_is_type(message,json_type_object)&&source_id(message,d->id);
}

int dc_chat_steer_commit(dc_store *s,void *delivery,int64_t sequence,J *message)
{
    const struct dc_chat_steer *d=delivery;
    if(!d||!s||s!=d->store||sequence<0||sqlite3_get_autocommit(s->db))return 0;
    const char *id=field(message,"_dunlin_message_id"),*body=field(message,"content");
    const char *role=field(message,"role");
    if(!id||strcmp(id,d->id)||!body||!role||strcmp(role,"user"))return 0;
    char digest[65];
    dc_sha256(body,strlen(body),digest);
    if(strcmp(digest,d->digest))return 0;

    /* The checkpoint UPDATE advances the revision within this transaction.
     * An intervening checkpoint change or a competing admission invalidates
     * this delivery and the caller rolls back the append. */
    sqlite3_stmt *stmt=query(s,"UPDATE chat_followups SET canonical_seq=?1,body=NULL"
        " WHERE seq=?2 AND chat=?3 AND steer_run=?4 AND id=?5 AND digest=?6 AND canonical_seq IS NULL AND body IS NOT NULL"
        " AND EXISTS(SELECT 1 FROM chat_followup_versions WHERE chat=?3 AND revision-1=?7)"
        " AND EXISTS(SELECT 1 FROM chats c JOIN chat_properties p ON p.chat=c.id"
        " WHERE c.id=?3 AND p.archived=0 AND CASE WHEN json_valid(c.state) THEN"
        " json_type(c.state,'$.active')='true' AND json_extract(c.state,'$._dunlin_run')=?4 ELSE 0 END)");
    int ok=stmt&&sqlite3_bind_int64(stmt,1,sequence)==SQLITE_OK&&
        sqlite3_bind_int64(stmt,2,d->seq)==SQLITE_OK&&bind(stmt,3,d->chat)&&bind(stmt,4,d->run)&&
        bind(stmt,5,id)&&bind(stmt,6,digest)&&sqlite3_bind_int64(stmt,7,d->revision)==SQLITE_OK&&
        sqlite3_step(stmt)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
    sqlite3_finalize(stmt);
    return ok;
}

void dc_chat_steer_finish(void *delivery)
{
    free(delivery);
}

const char *dc_chat_followup_scope(dc_store *s,const char **revision,size_t *count)
{
    const struct dc_chat_followup *delivery=s->chat_followup;
    *revision=delivery?delivery->attachment_revision:NULL;
    *count=delivery?delivery->attachment_count:0;
    return *count?delivery->scope:NULL;
}

int dc_chat_followup_recovery_context(dc_store *s)
{
    return s->chat_followup&&s->chat_followup->recovery_context;
}

char *dc_run_chat_followup(dc_store *s,const char *chat,const char *profile,const char *id,
    const char *settings,const char *text,const dc_hooks *hooks,const char *secret,
    int *committed,const dc_model_vault *vault,const char *prepared,dc_live_permissions *control)
{
    if(committed)*committed=0;
    if(!s||!s->goal_owner||!chat||strcmp(s->goal_chat,chat)||s->chat_followup||
        !profile||!id||!text||!*text||strlen(text)>65536)return NULL;
    struct dc_chat_followup delivery={.chat=chat,.id=id,.profile=profile,.hooks=hooks};
    dc_sha256(text,strlen(text),delivery.digest);
    if(!eligible(s,&delivery))
        return strdup("{\"status\":\"busy\",\"text\":\"排队消息仍已保存，请核对聊天状态后继续。\"}");
    s->chat_followup=&delivery;
    char *result=dc_run_message_with_live_permissions(s,chat,settings,text,hooks,secret,NULL,
        committed,vault,prepared,NULL,control);
    s->chat_followup=NULL;
    return result;
}
