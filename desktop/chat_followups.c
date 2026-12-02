#define _POSIX_C_SOURCE 200809L
#include "chat_followups.h"
#include "dunlin/compact/agent.h"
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

int dc_chat_followups_schema(dc_store *s)
{
    return sqlite3_exec(s->db,
        "CREATE TABLE IF NOT EXISTS chat_followup_versions(chat TEXT PRIMARY KEY,revision INTEGER NOT NULL);"
        "CREATE TABLE IF NOT EXISTS chat_followups(seq INTEGER PRIMARY KEY,chat TEXT NOT NULL,id TEXT NOT NULL,"
        " body TEXT,digest TEXT NOT NULL,canonical_seq INTEGER,UNIQUE(chat,id));"
        "CREATE INDEX IF NOT EXISTS chat_followups_pending ON chat_followups(chat,seq) WHERE canonical_seq IS NULL;"
        "CREATE TRIGGER IF NOT EXISTS chat_followup_checkpoint AFTER UPDATE OF state ON chats"
        " BEGIN UPDATE chat_followup_versions SET revision=revision+1 WHERE chat=NEW.id;END;"
        "CREATE TRIGGER IF NOT EXISTS chat_followup_delete AFTER DELETE ON chats BEGIN"
        " DELETE FROM chat_followups WHERE chat=OLD.id;DELETE FROM chat_followup_versions WHERE chat=OLD.id;END;",
        NULL,NULL,NULL)==SQLITE_OK;
}

static sqlite3_stmt *query(dc_store *s,const char *sql)
{
    sqlite3_stmt *stmt=NULL;
    return sqlite3_prepare_v2(s->db,sql,-1,&stmt,NULL)==SQLITE_OK?stmt:NULL;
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

static J *enqueue(dc_store *s,const char *chat,const char *id,const char *body)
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
        stmt=query(s,"INSERT INTO chat_followups(chat,id,body,digest) SELECT ?1,?2,?3,?4"
            " WHERE EXISTS(SELECT 1 FROM chats c JOIN chat_properties p ON p.chat=c.id WHERE c.id=?1 AND p.archived=0)"
            " AND (SELECT count(*) FROM chat_followups WHERE chat=?1 AND canonical_seq IS NULL)<256");
        ok=stmt&&bind(stmt,1,chat)&&bind(stmt,2,id)&&bind(stmt,3,body)&&bind(stmt,4,digest)&&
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
    if(strcmp(op,"chat.followups.enqueue")||!id||strlen(id)!=36||
       strspn(id,"0123456789abcdef-")!=36||!body||!*body||
       strlen(body)>65536||!ah_utf8_text(body,strlen(body)))
        return reply(NULL,"followup_invalid_text");
    return enqueue(s,chat,id,body);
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

int dc_chat_followup_source(dc_store *s,J *message)
{
    if(!s->chat_followup)return 1;
    J *id=json_object_new_string(s->chat_followup->id);
    if(id&&json_object_object_add(message,"_dunlin_message_id",id)==0)return 1;
    json_object_put(id);
    return 0;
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
