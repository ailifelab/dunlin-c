#define _POSIX_C_SOURCE 200809L
#include "chat_followups.h"
#include "dunlin/content_hash.h"
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;

struct dc_chat_followup {
    const char *chat, *id, *profile;
    const dc_hooks *hooks;
    char digest[65];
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
        " body TEXT,digest TEXT NOT NULL,canonical_seq INTEGER,steer_run TEXT,UNIQUE(chat,id));"
        "CREATE INDEX IF NOT EXISTS chat_followups_pending ON chat_followups(chat,seq) WHERE canonical_seq IS NULL;"
        "CREATE TRIGGER IF NOT EXISTS chat_followup_checkpoint AFTER UPDATE OF state ON chats"
        " BEGIN UPDATE chat_followup_versions SET revision=revision+1 WHERE chat=NEW.id;END;"
        "CREATE TRIGGER IF NOT EXISTS chat_followup_delete AFTER DELETE ON chats BEGIN"
        " DELETE FROM chat_followups WHERE chat=OLD.id;DELETE FROM chat_followup_versions WHERE chat=OLD.id;END;",
        NULL,NULL,NULL)!=SQLITE_OK)return 0;

    sqlite3_stmt *stmt=query(s,"PRAGMA table_info(chat_followups)");
    if(!stmt)return 0;
    int found=0,rc;
    while((rc=sqlite3_step(stmt))==SQLITE_ROW){
        const char *name=(const char *)sqlite3_column_text(stmt,1);
        if(name&&!strcmp(name,"steer_run"))found=1;
    }
    sqlite3_finalize(stmt);
    return rc==SQLITE_DONE&&(found||sqlite3_exec(s->db,
        "ALTER TABLE chat_followups ADD COLUMN steer_run TEXT",NULL,NULL,NULL)==SQLITE_OK);
}

static int bind(sqlite3_stmt *stmt,int index,const char *text)
{
    return sqlite3_bind_text(stmt,index,text,-1,SQLITE_TRANSIENT)==SQLITE_OK;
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
        "SELECT (SELECT count(*) FROM chat_followups WHERE chat=?1 AND canonical_seq IS NULL),"
        " (SELECT id FROM chat_followups WHERE chat=?1 AND canonical_seq IS NULL ORDER BY seq LIMIT 1),"
        " (SELECT body FROM chat_followups WHERE chat=?1 AND canonical_seq IS NULL ORDER BY seq LIMIT 1)"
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

static int run_hash(const char *run)
{
    return run&&strlen(run)==64&&strspn(run,"0123456789abcdef")==64;
}

static int submission_id(const char *id)
{
    return id&&strlen(id)==36&&strspn(id,"0123456789abcdef-")==36;
}

static J *enqueue(dc_store *s,const char *chat,const char *id,const char *body,const char *run)
{
    char digest[65];
    dc_sha256(body,strlen(body),digest);
    if(sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)return reply(NULL,"followup_storage_busy");

    sqlite3_stmt *stmt=query(s,"SELECT digest FROM chat_followups WHERE chat=? AND id=?");
    int rc=stmt&&bind(stmt,1,chat)&&bind(stmt,2,id)?sqlite3_step(stmt):SQLITE_ERROR;
    int repeat=rc==SQLITE_ROW&&!strcmp((const char *)sqlite3_column_text(stmt,0),digest);
    sqlite3_finalize(stmt);
    const char *error=rc==SQLITE_ROW&&!repeat?"followup_submission_conflict":"followup_storage_error";
    int ok=repeat;
    if(rc==SQLITE_DONE){
        stmt=query(s,"INSERT INTO chat_followups(chat,id,body,digest,steer_run) SELECT ?1,?2,?3,?4,?5"
            " WHERE EXISTS(SELECT 1 FROM chats c JOIN chat_properties p ON p.chat=c.id WHERE c.id=?1 AND p.archived=0)"
            " AND (SELECT count(*) FROM chat_followups WHERE chat=?1 AND canonical_seq IS NULL)<256");
        ok=stmt&&bind(stmt,1,chat)&&bind(stmt,2,id)&&bind(stmt,3,body)&&bind(stmt,4,digest)&&
            (run?bind(stmt,5,run):sqlite3_bind_null(stmt,5)==SQLITE_OK)&&
            sqlite3_step(stmt)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
        sqlite3_finalize(stmt);
        if(!ok)error="followup_chat_unavailable_or_queue_full";
        if(ok){
            stmt=query(s,"INSERT OR IGNORE INTO chat_followup_versions VALUES(?,0)");
            ok=stmt&&bind(stmt,1,chat)&&sqlite3_step(stmt)==SQLITE_DONE;
            sqlite3_finalize(stmt);
            error="followup_storage_error";
        }
        if(ok){
            stmt=query(s,"UPDATE chat_properties SET draft='' WHERE chat=? AND draft=?");
            ok=stmt&&bind(stmt,1,chat)&&bind(stmt,2,body)&&sqlite3_step(stmt)==SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
    }
    J *snapshot=ok?pending(s,chat):NULL;
    if(snapshot&&sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK)return reply(snapshot,NULL);
    json_object_put(snapshot);
    sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
    return reply(NULL,error);
}

J *dc_chat_followups_request(dc_store *s,J *request)
{
    const char *op=field(request,"op"),*chat=field(request,"chat");
    if(!op||!chat||!*chat||strlen(chat)>64)return reply(NULL,"followup_invalid_chat");
    if(!strcmp(op,"chat.followups.list")){
        J *snapshot=pending(s,chat);
        return reply(snapshot,snapshot?NULL:"followup_chat_unavailable");
    }
    const char *id=field(request,"id"),*body=field(request,"text");
    if(strcmp(op,"chat.followups.enqueue")||!submission_id(id)||!body||!*body||
       strlen(body)>65536||!ah_utf8_text(body,strlen(body)))
        return reply(NULL,"followup_invalid_text");
    const char *run=field(request,"steerRun");
    if(json_object_object_get_ex(request,"steerRun",NULL)&&!run_hash(run))
        return reply(NULL,"followup_invalid_steer_run");
    return enqueue(s,chat,id,body,run);
}

static int eligible(dc_store *s,struct dc_chat_followup *delivery)
{
    sqlite3_stmt *stmt=query(s,
        "SELECT f.id,f.digest,v.revision FROM chats c JOIN chat_properties p ON p.chat=c.id"
        " JOIN chat_followup_versions v ON v.chat=c.id JOIN chat_followups f ON f.chat=c.id"
        " WHERE c.id=? AND p.model=? AND p.archived=0 AND f.canonical_seq IS NULL"
        " AND CASE WHEN c.state IS NULL THEN 1 WHEN json_valid(c.state) THEN"
        " json_type(c.state,'$.active')='false' AND json_type(c.state,'$.pending') IS NULL"
        " AND json_type(c.state,'$.sealed') IS NULL"
        " AND (COALESCE(json_extract(c.state,'$.status'),0)<>? OR json_extract(c.state,'$._dunlin_abandoned')=1)"
        " ELSE 0 END ORDER BY f.seq LIMIT 1");
    int ok=stmt&&bind(stmt,1,delivery->chat)&&bind(stmt,2,delivery->profile)&&
        sqlite3_bind_int(stmt,3,AH_UNKNOWN)==SQLITE_OK&&sqlite3_step(stmt)==SQLITE_ROW&&
        !strcmp((const char *)sqlite3_column_text(stmt,0),delivery->id)&&
        !strcmp((const char *)sqlite3_column_text(stmt,1),delivery->digest);
    if(ok)delivery->revision=sqlite3_column_int64(stmt,2);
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
    sqlite3_stmt *stmt=query(s,"UPDATE chat_followups SET canonical_seq=?1,body=NULL"
        " WHERE chat=?2 AND id=?3 AND canonical_seq IS NULL AND digest=?4"
        " AND seq=(SELECT min(seq) FROM chat_followups WHERE chat=?2 AND canonical_seq IS NULL)"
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
        " AND f.canonical_seq IS NULL AND p.archived=0 AND CASE WHEN json_valid(c.state) THEN"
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
        " WHERE seq=?2 AND chat=?3 AND steer_run=?4 AND id=?5 AND digest=?6 AND canonical_seq IS NULL"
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
