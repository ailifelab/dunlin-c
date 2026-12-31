#define _POSIX_C_SOURCE 200809L
#include "attachment_queue.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);return json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;}
static int eq(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
static void field(J *o,const char *k,const char *s){json_object_object_add(o,k,json_object_new_string(s?s:""));}
static sqlite3_stmt *prep(dc_store *s,const char *sql){sqlite3_stmt *q=NULL;if(sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)!=SQLITE_OK)return NULL;return q;}
static void bind(sqlite3_stmt *q,int n,const char *v){if(q)sqlite3_bind_text(q,n,v?v:"",-1,SQLITE_TRANSIENT);}
static int done(sqlite3_stmt *q){int ok=q&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);return ok;}
static int sql(dc_store *s,const char *text){return sqlite3_exec(s->db,text,NULL,NULL,NULL)==SQLITE_OK;}
static int exists(dc_store *s){sqlite3_stmt *q=prep(s,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='chat_attachment_queue'");int yes=q&&sqlite3_step(q)==SQLITE_ROW;sqlite3_finalize(q);return yes;}
static int ensure_queue(dc_store *s){return sql(s,"CREATE TABLE IF NOT EXISTS chat_attachment_queue(position INTEGER PRIMARY KEY AUTOINCREMENT,chat TEXT NOT NULL,owner TEXT NOT NULL UNIQUE,id TEXT NOT NULL UNIQUE);CREATE INDEX IF NOT EXISTS chat_attachment_queue_chat ON chat_attachment_queue(chat,position);");}
int dc_attachment_queue_has_files(dc_store *s,const char *chat){
 sqlite3_stmt *q=prep(s,"SELECT 1 FROM chat_attachment_queue q JOIN attachment_drafts d ON d.scope=1 AND d.owner=q.owner AND d.id=q.id "
   "JOIN attachment_resources r ON r.sha=d.sha WHERE q.chat=? AND r.format=3 LIMIT 1");
 bind(q,1,chat);int found=q&&sqlite3_step(q)==SQLITE_ROW;sqlite3_finalize(q);return found;
}
static J *reply(J *value,const char *error){J *r=json_object_new_object();json_object_object_add(r,"ok",json_object_new_boolean(error==NULL));if(error)field(r,"error",error);else json_object_object_add(r,"data",value);return r;}
static J *items(dc_store *s,const char *chat,int internal){
 J *rows=json_object_new_array();if(!exists(s))return rows;sqlite3_stmt *q=prep(s,"SELECT owner,id FROM chat_attachment_queue WHERE chat=? ORDER BY (substr(owner,1,16)='" DC_FOLLOWUP_SINGLE_OWNER_PREFIX "') DESC,position");bind(q,1,chat);int rc=SQLITE_ERROR;
 while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){if(json_object_array_length(rows)>=(strncmp(chat,"followup:",9)==0?65:64)){rc=SQLITE_ERROR;break;}const char *owner=(const char*)sqlite3_column_text(q,0),*id=(const char*)sqlite3_column_text(q,1);dl_attachment_draft a;if(!owner||!id||dl_attachments_draft(s->attachments,DL_ATTACHMENT_CHAT,owner,&a)!=DL_ATTACHMENT_OK||!eq(id,a.id)){rc=SQLITE_ERROR;break;}J *row=dc_attachment_view(&a);if(internal)field(row,"_owner",owner);json_object_array_add(rows,row);}
 sqlite3_finalize(q);if(rc!=SQLITE_DONE){json_object_put(rows);return NULL;}return rows;
}
/* 只允许从当前队首派生冻结键，不能由客户端传入其他聊天的内部作用域。 */
J *dc_attachment_frozen_preview(dc_store *s,J *request,char scope[112]){
 const char *chat=str(request,"chat");
 if(!s||!chat||!scope)return NULL;
 sqlite3_stmt *q=prep(s,"SELECT id,CAST(seq AS TEXT),digest,attachment_revision,body FROM chat_followups "
     "WHERE chat=? AND canonical_seq IS NULL AND body IS NOT NULL ORDER BY seq LIMIT 1");
 int ok=q&&sqlite3_bind_text(q,1,chat,-1,SQLITE_STATIC)==SQLITE_OK&&sqlite3_step(q)==SQLITE_ROW;
 const char *keys[]={"id","receipt","version"};
 for(int i=0;ok&&i<3;i++)ok=eq(str(request,keys[i]),(const char *)sqlite3_column_text(q,i));
 J *rows=NULL,*caption=NULL,*result=NULL;
 if(ok){
  const char *revision=(const char *)sqlite3_column_text(q,3);
  const char *body=(const char *)sqlite3_column_text(q,4);
  char digest[65];
  int n=snprintf(scope,112,"followup:%s:%s",chat,str(request,"id"));
  ok=n>0&&n<112&&revision&&body&&strlen(body)==(size_t)sqlite3_column_bytes(q,4);
  if(ok){
   dc_sha256(body,strlen(body),digest);
   ok=eq(str(request,"version"),digest);
  }
  if(ok){
   rows=items(s,scope,0);
   const char *raw=rows?json_object_to_json_string_ext(rows,JSON_C_TO_STRING_PLAIN):NULL;
   if(raw){
    dc_sha256(raw,strlen(raw),digest);
    if(eq(revision,digest))caption=json_object_new_string(body);
   }
  }
 }
 sqlite3_finalize(q);
 if(caption&&(result=json_object_new_object())&&!json_object_object_add(result,"body",caption)){
  caption=NULL;
  if(!json_object_object_add(result,"items",rows))return result;
 }
 json_object_put(rows);json_object_put(caption);json_object_put(result);
 return NULL;
}
static J *pending(dc_store *s,const char *chat,int *has_single){
 if(has_single)*has_single=0;
 J *rows=json_object_new_array();
 if(s->attachments){
  dl_attachment_draft a;
  dl_attachment_status status=dl_attachments_draft(s->attachments,DL_ATTACHMENT_CHAT,chat,&a);
  if(status==DL_ATTACHMENT_OK){
   json_object_array_add(rows,dc_attachment_view(&a));
   if(has_single)*has_single=1;
  }else if(status!=DL_ATTACHMENT_NOT_FOUND){json_object_put(rows);return NULL;}
 }
 J *more=items(s,chat,0);if(!more){json_object_put(rows);return NULL;}for(size_t i=0;i<json_object_array_length(more);i++)json_object_array_add(rows,json_object_get(json_object_array_get_idx(more,i)));json_object_put(more);return rows;
}
static int revision(dc_store *s,const char *chat,const char *expected){J *all=pending(s,chat,NULL);if(!all)return 0;const char *raw=json_object_to_json_string_ext(all,JSON_C_TO_STRING_PLAIN);char hash[65];dc_sha256(raw,strlen(raw),hash);json_object_put(all);return eq(hash,expected);}
static J *pending_list(dc_store *s,const char *chat){
 int own=sqlite3_get_autocommit(s->db),has_single=0;
 if(own&&!sql(s,"BEGIN"))return reply(NULL,"attachment_storage_error");
 J *all=pending(s,chat,&has_single);
 if(own&&!sql(s,all?"COMMIT":"ROLLBACK")){
  sql(s,"ROLLBACK");
  json_object_put(all);
  return reply(NULL,"attachment_storage_error");
 }
 if(!all)return reply(NULL,"attachment_storage_error");
 const char *raw=json_object_to_json_string_ext(all,JSON_C_TO_STRING_PLAIN);
 char hash[65];dc_sha256(raw,strlen(raw),hash);
 J *out=json_object_new_object();
 json_object_object_add(out,"items",all);
 if(has_single)field(out,"singleID",str(json_object_array_get_idx(all,0),"id"));
 field(out,"revision",hash);
 return reply(out,NULL);
}
J *dc_attachment_queue_stage(dc_store *s,J *request,const char *chat,const char *name,dl_attachment_format format,const void *bytes,size_t size){
 dl_attachment_info info;dl_attachment_status check=dl_attachment_inspect(format,bytes,size,&info);
 if(check!=DL_ATTACHMENT_OK)return reply(NULL,check==DL_ATTACHMENT_LIMIT?"attachment_size_or_quota_limit":"attachment_invalid_format_or_name");
 if(!dc_attachment_prepare_write(s,info.format)||!ensure_queue(s))return reply(NULL,"attachment_storage_error");
 unsigned char nonce[16];sqlite3_randomness(sizeof nonce,nonce);char owner[40]="queued-";for(unsigned i=0;i<16;i++)snprintf(owner+7+i*2,3,"%02x",nonce[i]);dl_attachment_draft a;
 dl_attachment_status st=dl_attachments_stage(s->attachments,DL_ATTACHMENT_CHAT,owner,NULL,name,"file",format,bytes,size,&a);if(st!=DL_ATTACHMENT_OK)return reply(NULL,st==DL_ATTACHMENT_LIMIT?"attachment_size_or_quota_limit":"attachment_invalid_format_or_name");
 /* The module stages under a private owner in its own transaction. Publish
  * that draft to the chat only while holding the same writer lock as settlement. */
 const char *error="attachment_storage_error";
 if(sql(s,"BEGIN IMMEDIATE")){
  error=dc_attachment_draft_check(s,request,chat);
  if(!error){
   J *before=items(s,chat,0);
   if(!before)error="attachment_storage_error";
   else if(json_object_array_length(before)>=64)error="attachment_queue_limit";
   json_object_put(before);
  }
  if(!error){
   sqlite3_stmt *q=prep(s,"INSERT INTO chat_attachment_queue(chat,owner,id) VALUES(?,?,?)");
   bind(q,1,chat);bind(q,2,owner);bind(q,3,a.id);
   if(done(q)&&sql(s,"COMMIT"))return reply(dc_attachment_view(&a),NULL);
   error="attachment_storage_error";
  }
  sql(s,"ROLLBACK");
 }
 if(dl_attachments_remove(s->attachments,DL_ATTACHMENT_CHAT,owner,a.id)!=DL_ATTACHMENT_OK)
  error="attachment_storage_error";
 return reply(NULL,error);
}
J *dc_attachment_queue_request(dc_store *s,J *r){
 const char *op=str(r,"op"),*chat=str(r,"chat"),*id=str(r,"id");
 if(eq(op,"attachments.pendingList"))return pending_list(s,chat);
 if(!exists(s)||!id)return reply(NULL,"attachment_not_found");sqlite3_stmt *q=prep(s,"SELECT owner FROM chat_attachment_queue WHERE chat=? AND id=?");bind(q,1,chat);bind(q,2,id);char *owner=q&&sqlite3_step(q)==SQLITE_ROW?strdup((const char*)sqlite3_column_text(q,0)):NULL;sqlite3_finalize(q);if(!owner)return reply(NULL,"attachment_not_found");
 if(eq(op,"attachments.removeQueued")){
  if(!sql(s,"BEGIN IMMEDIATE")){free(owner);return reply(NULL,"attachment_storage_error");}
  const char *error=dc_attachment_draft_check(s,r,chat);
  if(error){sql(s,"ROLLBACK");free(owner);return reply(NULL,error);}
  int ok=revision(s,chat,str(r,"revision"));if(ok){q=prep(s,"DELETE FROM attachment_drafts WHERE scope=1 AND owner=? AND id=?");bind(q,1,owner);bind(q,2,id);ok=done(q)&&sqlite3_changes(s->db)==1;}
  if(ok){q=prep(s,"DELETE FROM chat_attachment_queue WHERE chat=? AND id=?");bind(q,1,chat);bind(q,2,id);ok=done(q)&&sqlite3_changes(s->db)==1;}
  if(ok)ok=sql(s,"DELETE FROM attachment_resources WHERE NOT EXISTS(SELECT 1 FROM attachment_drafts d WHERE d.sha=attachment_resources.sha) AND NOT EXISTS(SELECT 1 FROM attachment_messages m WHERE m.sha=attachment_resources.sha)");
  if(!ok||!sql(s,"COMMIT")){sql(s,"ROLLBACK");free(owner);return reply(NULL,"attachment_selection_changed");}free(owner);return reply(NULL,NULL);
 }
 if(!eq(op,"attachments.readQueued")){free(owner);return reply(NULL,"attachment_unsupported_operation");}
 dl_attachment_draft a;void *bytes=NULL;size_t n=0;dl_attachment_status status=dl_attachments_read(s->attachments,DL_ATTACHMENT_CHAT,owner,-1,id,NULL,&bytes,&n,&a);free(owner);if(status!=DL_ATTACHMENT_OK)return reply(NULL,"attachment_payload_invalid");J *out=dc_attachment_view(&a);
 int ok=dc_attachment_payload(out,a.content.format,bytes,n);free(bytes);
 if(!ok){json_object_put(out);return reply(NULL,"attachment_payload_invalid");}return reply(out,NULL);
}
static int validate_rows(dc_store *s,const char *chat,J *settings,J *rows){
 for(size_t i=0;i<json_object_array_length(rows);i++){J *m=json_object_array_get_idx(rows,i);void *data=NULL;size_t n=0;dl_attachment_draft a;int ok=dl_attachments_read(s->attachments,DL_ATTACHMENT_CHAT,str(m,"_owner"),-1,str(m,"id"),NULL,&data,&n,&a)==DL_ATTACHMENT_OK;free(data);if(!ok||(a.content.format==DL_ATTACHMENT_PNG&&(!dc_attachment_model_images(settings)||dc_attachment_policy(s,chat)!=1))){return 0;}}
    return 1;
}

int dc_attachment_queue_prepare(dc_store *s,const char *chat,const char *expected,J *settings,J **out){
    *out=NULL;
    J *rows=items(s,chat,1);
    if(!rows)return 0;
    if(!json_object_array_length(rows)){json_object_put(rows);return 1;}
    if(!revision(s,chat,expected)||!validate_rows(s,chat,settings,rows)){json_object_put(rows);return 0;}
    *out=rows;
    return 1;
}

/* The same public projection hashes before and after the owner transfer. */
static int matches_snapshot(J *rows,const char *expected,size_t count){
    if(!rows||!expected||json_object_array_length(rows)!=count)return 0;
    const char *wire=json_object_to_json_string_ext(rows,JSON_C_TO_STRING_PLAIN);
    char digest[65];
    dc_sha256(wire,strlen(wire),digest);
    return eq(digest,expected);
}

int dc_attachment_queue_move(dc_store *s,const char *chat,const char *scope,
    const char *expected,J *ids)
{
    if(sqlite3_get_autocommit(s->db)||!json_object_is_type(ids,json_type_array))return 0;
    sqlite3_stmt *schema=prep(s,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='attachment_drafts'");
    int present=schema?sqlite3_step(schema):SQLITE_ERROR;
    sqlite3_finalize(schema);
    if(present!=SQLITE_ROW&&present!=SQLITE_DONE)return 0;
    dl_attachment_store *reader=present==SQLITE_ROW?dl_attachments_reader(s->db):NULL;
    if(present==SQLITE_ROW&&!reader)return 0;
    dc_store view={.db=s->db,.attachments=reader};
    int single=0;
    J *rows=pending(&view,chat,&single);
    size_t count=json_object_array_length(ids);
    int ok=matches_snapshot(rows,expected,count);
    for(size_t i=0;ok&&i<count;i++){
        J *id=json_object_array_get_idx(ids,i);
        ok=json_object_is_type(id,json_type_string)&&json_object_get_string_len(id)==32&&
            eq(json_object_get_string(id),str(json_object_array_get_idx(rows,i),"id"));
    }
    if(ok&&count){
        ok=ensure_queue(s);
        sqlite3_stmt *q=ok?prep(s,"UPDATE chat_attachment_queue SET chat=? WHERE chat=?"):NULL;
        bind(q,1,scope);bind(q,2,chat);
        ok=done(q)&&sqlite3_changes(s->db)==(int)count-single;
        if(ok&&single){
            const char *id=str(json_object_array_get_idx(rows,0),"id");
            /* The schema reserves this owner prefix for new chat IDs.
             * Check legacy chats inside the same transaction as the move. */
            unsigned char nonce[16];
            sqlite3_randomness(sizeof nonce,nonce);
            char owner[sizeof DC_FOLLOWUP_SINGLE_OWNER_PREFIX+2*sizeof nonce]=DC_FOLLOWUP_SINGLE_OWNER_PREFIX;
            for(size_t i=0;i<sizeof nonce;i++)
                snprintf(owner+sizeof DC_FOLLOWUP_SINGLE_OWNER_PREFIX-1+2*i,3,"%02x",nonce[i]);
            q=prep(s,"UPDATE attachment_drafts SET owner=?1 WHERE scope=1 AND owner=?2 AND id=?3"
                " AND NOT EXISTS(SELECT 1 FROM chats WHERE id=?1)");
            bind(q,1,owner);bind(q,2,chat);bind(q,3,id);
            ok=done(q)&&sqlite3_changes(s->db)==1;
            q=ok?prep(s,"INSERT INTO chat_attachment_queue(chat,owner,id) VALUES(?,?,?)"):NULL;
            bind(q,1,scope);bind(q,2,owner);bind(q,3,id);
            ok=done(q)&&sqlite3_changes(s->db)==1;
        }
    }
    json_object_put(rows);
    dl_attachments_close(reader);
    return ok;
}

int dc_attachment_queue_prepare_from(dc_store *s,const char *scope,const char *chat,
    const char *expected,size_t count,J *settings,J **out)
{
    *out=NULL;
    J *public_rows=items(s,scope,0);
    int ok=matches_snapshot(public_rows,expected,count);
    json_object_put(public_rows);
    if(!ok||!count)return ok;
    J *rows=items(s,scope,1);
    if(!rows||json_object_array_length(rows)!=count||!validate_rows(s,chat,settings,rows)){
        json_object_put(rows);
        return 0;
    }
    *out=rows;
    return 1;
}

int dc_attachment_queue_inject(J **state,J *rows,const char *profile,size_t *start){
 if(!rows)return 1;if(!*state){*state=json_object_new_object();json_object_object_add(*state,"version",json_object_new_int(1));json_object_object_add(*state,"messages",json_object_new_array());json_object_object_add(*state,"active",json_object_new_boolean(0));json_object_object_add(*state,"rounds",json_object_new_int(0));}if(json_object_get_boolean(get(*state,"active")))return 0;J *messages=get(*state,"messages");if(!json_object_is_type(messages,json_type_array)||json_object_array_length(messages)+json_object_array_length(rows)+1>4096)return 0;*start=json_object_array_length(messages);
 size_t count=json_object_array_length(rows);
 for(size_t i=0;i<count;i++){J *a=NULL;if(json_object_deep_copy(json_object_array_get_idx(rows,i),&a,NULL)!=0)return 0;json_object_object_del(a,"_owner");J *m=json_object_new_object(),*parts=json_object_new_array();field(m,"role","user");char caption[320];snprintf(caption,sizeof caption,"[附件] %s",str(a,"name"));field(m,"content",caption);field(m,"_dunlin_profile",profile);struct timespec now;clock_gettime(CLOCK_REALTIME,&now);json_object_object_add(m,"_dunlin_time",json_object_new_int64((int64_t)now.tv_sec*1000+now.tv_nsec/1000000));json_object_array_add(parts,a);json_object_object_add(m,"_dunlin_attachments",parts);
  /* The following original prompt shares the resources in this atomic commit. */
  json_object_object_add(m,DC_QUEUED_ATTACHMENT_PARENT,json_object_new_int64((int64_t)(*start+count)));
  json_object_array_add(messages,m);}
 return 1;
}
int dc_attachment_queue_bind_from(dc_store *s,const char *scope,const char *chat,J *rows,J *state,size_t start){
 if(!rows)return 1;J *messages=get(state,"messages");for(size_t i=0;i<json_object_array_length(rows);i++){J *a=json_object_array_get_idx(rows,i),*m=json_object_array_get_idx(messages,start+i);char hash[65];if(!dc_attachment_message_hash(m,hash)||dl_attachments_bind_from(s->attachments,DL_ATTACHMENT_CHAT,str(a,"_owner"),chat,str(a,"id"),(int64_t)(start+i),hash)!=DL_ATTACHMENT_OK)return 0;sqlite3_stmt *q=prep(s,"DELETE FROM chat_attachment_queue WHERE chat=? AND id=? AND owner=?");bind(q,1,scope);bind(q,2,str(a,"id"));bind(q,3,str(a,"_owner"));if(!done(q)||sqlite3_changes(s->db)!=1)return 0;}return 1;
}
int dc_attachment_queue_bind(dc_store *s,const char *chat,J *rows,J *state,size_t start){
    return dc_attachment_queue_bind_from(s,chat,chat,rows,state,start);
}

/* Caller owns the transaction. Never delete a canonical attachment. */
static int delete_refs(dc_store *s,const char *key,int whole_chat)
{
    if(sqlite3_get_autocommit(s->db))return 0;
    if(!exists(s))return 1;
    const char *drafts=whole_chat?
        "DELETE FROM attachment_drafts WHERE scope=1 AND EXISTS(SELECT 1 FROM chat_attachment_queue q"
        " WHERE q.owner=attachment_drafts.owner AND q.id=attachment_drafts.id AND (q.chat=?1"
        " OR EXISTS(SELECT 1 FROM chat_followups f WHERE f.chat=?1 AND q.chat='followup:'||f.chat||':'||f.id)))":
        "DELETE FROM attachment_drafts WHERE scope=1 AND EXISTS(SELECT 1 FROM chat_attachment_queue q"
        " WHERE q.owner=attachment_drafts.owner AND q.id=attachment_drafts.id AND q.chat=?1)";
    sqlite3_stmt *q=prep(s,drafts);
    bind(q,1,key);
    if(!done(q))return 0;
    q=prep(s,whole_chat?
        "DELETE FROM chat_attachment_queue WHERE chat=?1 OR EXISTS(SELECT 1 FROM chat_followups f"
        " WHERE f.chat=?1 AND chat_attachment_queue.chat='followup:'||f.chat||':'||f.id)":
        "DELETE FROM chat_attachment_queue WHERE chat=?1");
    bind(q,1,key);
    return done(q)&&sql(s,"DELETE FROM attachment_resources"
        " WHERE NOT EXISTS(SELECT 1 FROM attachment_drafts d WHERE d.sha=attachment_resources.sha)"
        " AND NOT EXISTS(SELECT 1 FROM attachment_messages m WHERE m.sha=attachment_resources.sha)");
}

int dc_attachment_queue_delete_scope(dc_store *s,const char *scope){
    return delete_refs(s,scope,0);
}

int dc_attachment_queue_delete(dc_store *s,const char *chat){
    if(!delete_refs(s,chat,1))return 0;
    sqlite3_stmt *q=prep(s,"UPDATE chat_followups SET attachment_revision=NULL"
        " WHERE chat=? AND canonical_seq IS NULL AND attachment_revision IS NOT NULL");
    bind(q,1,chat);
    return done(q);
}
