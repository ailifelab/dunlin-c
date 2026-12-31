#define _XOPEN_SOURCE 700
#include "../../desktop/knowledge.h"
#include "dunlin/knowledge.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
#include "dunlin/compact/agent.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <inttypes.h>
#include "graph_store.h"
#include "index_outbox.h"
#include "vector_store.h"
#include <time.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(o)json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);return json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;}
static int eq(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
static int text(const char *p,size_t cap,int empty){return p&&(empty||*p)&&strlen(p)<=cap&&ah_utf8_text(p,strlen(p));}
static int ident(const char *p){return text(p,128,0)&&strspn(p,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:/@+")==strlen(p);}
static sqlite3_stmt *prep(dc_store *s,const char *sql){sqlite3_stmt *q=NULL;return sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)==SQLITE_OK?q:NULL;}
static void bind(sqlite3_stmt *q,int i,const char *p){sqlite3_bind_text(q,i,p?p:"",-1,SQLITE_TRANSIENT);}
static int step(sqlite3_stmt *q){int ok=q&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);return ok;}
static int sql(dc_store *s,const char *query){return sqlite3_exec(s->db,query,NULL,NULL,NULL)==SQLITE_OK;}
static int finish_write(dc_store *s,int ready){
 if(ready&&sql(s,"COMMIT"))return 1;
 sql(s,"ROLLBACK");
 return 0;
}
static J *reply(int ok,const char *error,J *data){J *r=json_object_new_object();json_object_object_add(r,"ok",json_object_new_boolean(ok));if(error)json_object_object_add(r,"error",json_object_new_string(error));if(data)json_object_object_add(r,"data",data);return r;}
static J *fail(const char *e){return reply(0,e,NULL);}
int dc_knowledge_schema(dc_store *s){
 if(!sql(s,"BEGIN IMMEDIATE"))return 0;
 int ready=dc_graph_schema(s->db)==DC_GRAPH_OK;
 return finish_write(s,ready&&dc_knowledge_outbox_schema(s->db)&&dc_knowledge_vector_schema(s->db));
}
int dc_bind_identity(dc_store *s,const char *principal){
 if(!s||!ident(principal)||!sql(s,"BEGIN IMMEDIATE"))return 0;
 return finish_write(s,dc_graph_bind_owner(s->db,principal)==DC_GRAPH_OK);
}
static char *owner(dc_store *s){sqlite3_stmt *q=prep(s,"SELECT value FROM knowledge_meta WHERE key='owner'");char *p=q&&sqlite3_step(q)==SQLITE_ROW?strdup((const char*)sqlite3_column_text(q,0)):NULL;sqlite3_finalize(q);return p;}
static int exists(dc_store *s,const char *query,const char *id){sqlite3_stmt *q=prep(s,query);if(q)bind(q,1,id);int found=q&&sqlite3_step(q)==SQLITE_ROW;sqlite3_finalize(q);return found;}
static int scope_valid(dc_store *s,const char *scope,const char *id){if(!scope||!id)return 0;if(eq(scope,"global"))return !*id;if(eq(scope,"project"))return ident(id)&&exists(s,"SELECT 1 FROM projects WHERE id=?",id);if(eq(scope,"chat"))return ident(id)&&exists(s,"SELECT 1 FROM chats WHERE id=?",id);return 0;}
static J *node(sqlite3_stmt *q){
 J *o=json_object_new_object();const char *keys[]={"sequence","id","owner","kind","scope","scopeID","name","body","revision","state","sourceChat","sourceSequence","sourceHash","independent","created","updated"};for(int i=0;i<16;i++){J *v=NULL;if(i==0||i==8||i==11||i==14||i==15)v=json_object_new_int64(sqlite3_column_int64(q,i));else if(i==7){const char *raw=(const char*)sqlite3_column_text(q,i);v=raw?dunlin_json_parse(raw,strlen(raw)):NULL;}else if(i==13)v=json_object_new_boolean(sqlite3_column_int(q,i));else v=json_object_new_string((const char*)sqlite3_column_text(q,i));json_object_object_add(o,keys[i],v);}return o;
}
static const char *columns="seq,id,owner,kind,scope,scope_id,name,body,revision,state,source_chat,source_seq,source_hash,independent,created,updated";
static J *find_node(dc_store *s,const char *principal,const char *id){char query[512];snprintf(query,sizeof query,"SELECT %s FROM graph_nodes WHERE owner=? AND id=? AND state<>'deleted'",columns);sqlite3_stmt *q=prep(s,query);if(q){bind(q,1,principal);bind(q,2,id);}J *o=q&&sqlite3_step(q)==SQLITE_ROW?node(q):NULL;sqlite3_finalize(q);return o;}
static J *visible_node(dc_store *s,const char *principal,const char *id){
 J *current=find_node(s,principal,id);
 if(current&&scope_valid(s,str(current,"scope"),str(current,"scopeID")))return current;
 json_object_put(current);return NULL;
}
/* A retrieval hit is usable only when its owning document still supplies the
 * same visible bytes. Do not follow a link through a different scope. */
static int chunk_location(dc_store *s,J *chunk,J **location){
 if(location)*location=NULL;
 J *body=get(chunk,"body"),*start_value=get(body,"start"),*end_value=get(body,"end");
 const char *document=str(body,"document"),*text=str(body,"text"),*hash=str(chunk,"sourceHash");
 if(!eq(str(chunk,"kind"),"chunk")||!eq(str(chunk,"state"),"active")||!ident(document)||
    !scope_valid(s,str(chunk,"scope"),str(chunk,"scopeID"))||
    !text||!hash||strlen(hash)!=64||strspn(hash,"0123456789abcdef")!=64||
    !eq(hash,str(body,"sourceHash"))||!json_object_is_type(start_value,json_type_int)||
    !json_object_is_type(end_value,json_type_int))return 0;
 int64_t start=json_object_get_int64(start_value),end=json_object_get_int64(end_value);
 if(start<0||end<=start||end>262144||end-start!=json_object_get_string_len(get(body,"text")))return 0;
 sqlite3_stmt *q=prep(s,"SELECT d.revision,json_extract(d.body,'$.text') FROM graph_nodes d"
     " JOIN graph_edges e ON e.target=d.id AND e.owner=d.owner AND e.type='partOf'"
     " WHERE d.id=? AND d.owner=? AND d.scope=? AND d.scope_id=? AND d.source_hash=?"
     " AND d.kind='document' AND d.state='active' AND e.source=?"
     " AND json_extract(d.body,'$.sha256')=d.source_hash");
 if(!q)return 0;
 bind(q,1,document);bind(q,2,str(chunk,"owner"));bind(q,3,str(chunk,"scope"));
 bind(q,4,str(chunk,"scopeID"));bind(q,5,hash);bind(q,6,str(chunk,"id"));
 int row=sqlite3_step(q);
 const unsigned char *source=row==SQLITE_ROW?sqlite3_column_text(q,1):NULL;
 int valid=source&&end<=sqlite3_column_bytes(q,1)&&!memcmp(source+start,text,(size_t)(end-start));
 if(valid&&location){
  J *value=json_object_new_object();
  if(value){
   json_object_object_add(value,"document",json_object_new_string(document));
   json_object_object_add(value,"documentRevision",json_object_new_int64(sqlite3_column_int64(q,0)));
   json_object_object_add(value,"startByte",json_object_new_int64(start));
   json_object_object_add(value,"endByte",json_object_new_int64(end));
   *location=value;
  }else valid=0;
 }
 sqlite3_finalize(q);
 return valid;
}
static J *resolve_source(dc_store *s,J *request,const char *principal){
 const char *id=str(request,"id"),*scope=str(request,"scope"),*scope_id=str(request,"scopeID");
 J *revision=get(request,"revision");
 if(!ident(id)||!scope_valid(s,scope,scope_id)||!json_object_is_type(revision,json_type_int)||
    json_object_get_int64(revision)<1||json_object_get_uint64(revision)>INT64_MAX)
  return fail("invalid_knowledge_source");
 J *chunk=find_node(s,principal,id),*location=NULL;
 if(chunk&&(eq(str(chunk,"scope"),"global")||
    (eq(str(chunk,"scope"),scope)&&eq(str(chunk,"scopeID"),scope_id)))&&
    eq(str(chunk,"sourceHash"),str(request,"sourceHash"))&&
    json_object_equal(revision,get(chunk,"revision"))&&chunk_location(s,chunk,&location)){
  json_object_object_add(location,"sourceHash",json_object_get(get(chunk,"sourceHash")));
  json_object_object_add(location,"text",json_object_get(get(get(chunk,"body"),"text")));
 }
 json_object_put(chunk);
 return location?reply(1,NULL,location):fail("knowledge_source_changed");
}
static int contains_reference(J *rows,const char *id){
 for(size_t i=0;i<json_object_array_length(rows);i++)
  if(eq(str(json_object_array_get_idx(rows,i),"id"),id))return 1;
 return 0;
}
static int has_related_seed(J *reference,J *rows,size_t index){
 const char *origin=str(reference,"relatedTo");
 J *location=get(reference,"sourceLocation");
 if(!origin||!location)return 0;
 for(size_t i=0;i<index;i++){
  J *seed=json_object_array_get_idx(rows,i),*seed_location=get(seed,"sourceLocation");
  if(!eq(str(seed,"id"),origin))continue;
  if(get(seed,"relatedTo")||!eq(str(seed_location,"document"),str(location,"document"))||
     !json_object_equal(get(seed_location,"documentRevision"),get(location,"documentRevision"))||
     !eq(str(seed,"scope"),str(reference,"scope"))||!eq(str(seed,"scopeID"),str(reference,"scopeID"))||
     !eq(str(seed,"sourceHash"),str(reference,"sourceHash")))return 0;
  int64_t distance=json_object_get_int64(get(seed_location,"startByte"))-
                   json_object_get_int64(get(location,"startByte"));
  return distance&&distance>=-2048&&distance<=2048;
 }
 return 0;
}
/* Expand one step through the seed's verified document. The adjacent range
 * must resolve to these same source bytes and visibility before use. */
static J *related_chunk(dc_store *s,const char *principal,J *seed,J *selected){
 J *location=get(seed,"sourceLocation");
 const char *document=str(location,"document"),*origin=str(seed,"id");
 J *offset=get(location,"startByte");
 if(!eq(str(seed,"kind"),"chunk")||!document||!origin||!json_object_is_type(offset,json_type_int))
  return NULL;
 const int64_t start=json_object_get_int64(offset);
 const int64_t lower=start>2048?start-2048:0,upper=start+2048;
 char query[1536];
 /* Start with this document's incoming edges so each seed only looks up
  * its own fragments. The CROSS JOIN fixes that lookup order in SQLite. */
 snprintf(query,sizeof query,"SELECT %s FROM ("
     " SELECT source FROM graph_edges WHERE owner=?1 AND type='partOf' AND target=?6"
     " ) AS fragment CROSS JOIN graph_nodes ON graph_nodes.id=fragment.source"
     " WHERE owner=?1 AND kind='chunk' AND state='active'"
     " AND scope=?2 AND scope_id=?3 AND source_hash=?4 AND id<>?5"
     " AND json_extract(body,'$.document')=?6 AND json_type(body,'$.start')='integer'"
     " AND json_extract(body,'$.start') BETWEEN ?7 AND ?8 AND json_extract(body,'$.start')<>?9"
     " ORDER BY abs(json_extract(body,'$.start')-?9),json_extract(body,'$.start') DESC,seq LIMIT 4",columns);
 sqlite3_stmt *q=prep(s,query);
 if(!q)return NULL;
 bind(q,1,principal);bind(q,2,str(seed,"scope"));bind(q,3,str(seed,"scopeID"));
 bind(q,4,str(seed,"sourceHash"));bind(q,5,origin);bind(q,6,document);
 sqlite3_bind_int64(q,7,lower);sqlite3_bind_int64(q,8,upper);sqlite3_bind_int64(q,9,start);
 J *out=NULL;
 while(sqlite3_step(q)==SQLITE_ROW){
  const char *id=(const char*)sqlite3_column_text(q,1);
  if(contains_reference(selected,id))continue;
  J *candidate=node(q),*candidate_location=NULL;
  if(chunk_location(s,candidate,&candidate_location)&&
     json_object_equal(get(location,"documentRevision"),get(candidate_location,"documentRevision"))){
   json_object_object_add(candidate,"relatedTo",json_object_new_string(origin));
   json_object_object_add(candidate,"sourceLocation",candidate_location);
   out=candidate;
   break;
  }
  json_object_put(candidate_location);
  json_object_put(candidate);
 }
 sqlite3_finalize(q);
 return out;
}
static int index_node(dc_store *s,const char *id,const char *text){sqlite3_stmt *q=prep(s,"DELETE FROM knowledge_fts WHERE node=?");if(q)bind(q,1,id);if(!step(q))return 0;if(!text||!*text)return 1;char *terms=dl_index_terms(text,0);if(!terms)return 0;q=prep(s,"INSERT INTO knowledge_fts(node,terms) VALUES(?,?)");if(q){bind(q,1,id);bind(q,2,terms);}int ok=step(q);free(terms);return ok;}
static int insert_node(dc_store *s,const char *principal,const char *id,const char *kind,const char *scope,const char *scope_id,const char *name,J *body,const char *source_chat,int source_seq,const char *hash,int independent){sqlite3_stmt *q=prep(s,"INSERT INTO graph_nodes(id,owner,kind,scope,scope_id,name,body,source_chat,source_seq,source_hash,independent) VALUES(?,?,?,?,?,?,?,?,?,?,?)");if(q){const char *v[]={id,principal,kind,scope,scope_id,name,json_object_to_json_string_ext(body,JSON_C_TO_STRING_PLAIN),source_chat};for(int i=0;i<8;i++)bind(q,i+1,v[i]);sqlite3_bind_int(q,9,source_seq);bind(q,10,hash);sqlite3_bind_int(q,11,independent);}return step(q);}
static int edge(dc_store *s,const char *principal,const char *source,const char *type,const char *target){sqlite3_stmt *q=prep(s,"INSERT OR IGNORE INTO graph_edges(source,type,target,owner) VALUES(?,?,?,?)");if(q){bind(q,1,source);bind(q,2,type);bind(q,3,target);bind(q,4,principal);}return step(q);}
static J *list_nodes(dc_store *s,J *r,const char *principal,const char *kind){
 const char *scope=str(r,"scope"),*scope_id=str(r,"scopeID");int all=eq(scope,"all")&&eq(scope_id,"");if(!all&&!scope_valid(s,scope,scope_id))return fail("invalid_knowledge_scope");int64_t after=json_object_get_int64(get(r,"after"));if(after<0)return fail("invalid_cursor");int limit=json_object_get_int(get(r,"limit"));if(limit<=0)limit=50;if(limit>100)return fail("knowledge_page_limit_exceeded");char query[1024];snprintf(query,sizeof query,"SELECT %s FROM graph_nodes WHERE owner=? AND kind=? AND (?='all' OR (scope=? AND scope_id=?)) AND state<>'deleted' AND seq>? "
     "AND ((scope='global' AND scope_id='') "
     "OR (scope='project' AND EXISTS(SELECT 1 FROM projects p WHERE p.id=graph_nodes.scope_id)) "
     "OR (scope='chat' AND EXISTS(SELECT 1 FROM chats c WHERE c.id=graph_nodes.scope_id))) "
     "ORDER BY seq LIMIT ?",columns);sqlite3_stmt *q=prep(s,query);if(q){bind(q,1,principal);bind(q,2,kind);bind(q,3,scope);bind(q,4,scope);bind(q,5,scope_id);sqlite3_bind_int64(q,6,after);sqlite3_bind_int(q,7,limit+1);}if(!q)return fail("storage_error");J *rows=json_object_new_array();int rc,more=0;int64_t cursor=after;while((rc=sqlite3_step(q))==SQLITE_ROW){if(json_object_array_length(rows)==(size_t)limit){more=1;break;}cursor=sqlite3_column_int64(q,0);json_object_array_add(rows,node(q));}sqlite3_finalize(q);if(rc!=SQLITE_DONE&&!more){json_object_put(rows);return fail("storage_error");}J *data=json_object_new_object();json_object_object_add(data,"rows",rows);json_object_object_add(data,"next",json_object_new_int64(cursor));json_object_object_add(data,"hasMore",json_object_new_boolean(more));return reply(1,NULL,data);
}
static J *source_message(dc_store *s,const char *chat,int seq){sqlite3_stmt *q=prep(s,"SELECT json_extract(m.value,'$._dunlin_display'),json_extract(m.value,'$.content'),json_extract(m.value,'$.role') FROM chats c,json_each(c.state,'$.messages') m WHERE c.id=? AND CAST(m.key AS INTEGER)=? AND json_type(m.value,'$.content')='text'");if(q){bind(q,1,chat);sqlite3_bind_int(q,2,seq);}J *out=NULL;if(q&&sqlite3_step(q)==SQLITE_ROW){const char *display=(const char*)sqlite3_column_text(q,0),*body=(const char*)sqlite3_column_text(q,1),*role=(const char*)sqlite3_column_text(q,2);out=json_object_new_object();json_object_object_add(out,"text",json_object_new_string(display?display:body));json_object_object_add(out,"role",json_object_new_string(role));}sqlite3_finalize(q);return out;}
static int source_enabled(dc_store *s,const char *chat){
 sqlite3_stmt *q=prep(s,"SELECT NOT EXISTS(SELECT 1 FROM paused_memory_sources WHERE chat=?)");
 if(q)bind(q,1,chat);
 int enabled=q&&sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_int(q,0);
 sqlite3_finalize(q);return enabled;
}
static J *source_policy(dc_store *s,J *r){
 const char *chat=str(r,"chat");J *enabled=get(r,"enabled");
 if(!scope_valid(s,"chat",chat))return fail("invalid_knowledge_scope");
 if(enabled){
  if(!json_object_is_type(enabled,json_type_boolean))return fail("invalid_source_policy");
  sqlite3_stmt *q=prep(s,json_object_get_boolean(enabled)?"DELETE FROM paused_memory_sources WHERE chat=?":"INSERT OR IGNORE INTO paused_memory_sources(chat) VALUES(?)");
  if(q)bind(q,1,chat);
  if(!step(q))return fail("storage_error");
 }
 J *data=json_object_new_object();
 json_object_object_add(data,"enabled",json_object_new_boolean(source_enabled(s,chat)));
 return reply(1,NULL,data);
}
static J *memory_create(dc_store *s,J *r,const char *principal){
 const char *id=str(r,"id"),*body=str(r,"text"),*subject=str(r,"subject"),*kind=str(r,"kind"),*scope=str(r,"scope"),*scope_id=str(r,"scopeID"),*chat=str(r,"sourceChat");int seq=json_object_get_int(get(r,"sourceSequence"));if(!ident(id)||!text(body,4096,0)||!ident(subject)||(!eq(kind,"fact")&&!eq(kind,"preference")&&!eq(kind,"inference"))||!scope_valid(s,scope,scope_id)||!exists(s,"SELECT 1 FROM memory_subjects WHERE id=?",subject))return fail("invalid_memory_assertion");
 if(get(r,"expiresAt")&&(!json_object_is_type(get(r,"expiresAt"),json_type_int)||json_object_get_int64(get(r,"expiresAt"))<0))return fail("invalid_memory_expiry");
 J *payload=json_object_new_object();json_object_object_add(payload,"text",json_object_new_string(body));json_object_object_add(payload,"subject",json_object_new_string(subject));json_object_object_add(payload,"kind",json_object_new_string(kind));json_object_object_add(payload,"status",json_object_new_string("proposed"));json_object_object_add(payload,"speaker",json_object_new_string(principal));json_object_object_add(payload,"speakerType",json_object_new_string("user"));json_object_object_add(payload,"expiresAt",json_object_new_int64(json_object_get_int64(get(r,"expiresAt"))));char hash[65]="";J *message=NULL;int independent=json_object_get_boolean(get(r,"independent"));
 if(chat&&*chat){if(!ident(chat)||seq<0||(message=source_message(s,chat,seq))==NULL){json_object_put(payload);return fail("memory_source_missing");}const char *original=str(message,"text");dc_sha256(original,strlen(original),hash);if(!eq(str(r,"sourceHash"),hash)){json_object_put(payload);json_object_put(message);return fail("memory_source_changed");}json_object_object_add(payload,"sourceRole",json_object_get(get(message,"role")));if(!eq(str(message,"role"),"user")){json_object_object_add(payload,"speaker",json_object_new_string("agent"));json_object_object_add(payload,"speakerType",json_object_get(get(message,"role")));}if(strlen(original)<=8192)json_object_object_add(payload,"sourceQuote",json_object_new_string(original));else json_object_object_add(payload,"sourceQuoteOmitted",json_object_new_boolean(1));}
 else {chat="";seq=-1;independent=1;}
 if(!sql(s,"BEGIN IMMEDIATE")){json_object_put(payload);json_object_put(message);return fail("storage_error");}
 if(*chat&&!source_enabled(s,chat)){sql(s,"ROLLBACK");json_object_put(payload);json_object_put(message);return fail("memory_source_paused");}
 int ok=insert_node(s,principal,id,"memory",scope,scope_id,kind,payload,chat,seq,hash,independent);if(ok&&*chat){char evidence_hash[65],target[96];J *evidence=json_object_new_object();json_object_object_add(evidence,"chat",json_object_new_string(chat));json_object_object_add(evidence,"sequence",json_object_new_int(seq));json_object_object_add(evidence,"sourceHash",json_object_new_string(hash));json_object_object_add(evidence,"scope",json_object_new_string(scope));json_object_object_add(evidence,"scopeID",json_object_new_string(scope_id));const char *raw=json_object_to_json_string_ext(evidence,JSON_C_TO_STRING_PLAIN);dc_sha256(raw,strlen(raw),evidence_hash);snprintf(target,sizeof target,"evidence:%s",evidence_hash);json_object_object_add(evidence,"role",json_object_get(get(message,"role")));if(get(payload,"sourceQuote"))json_object_object_add(evidence,"quote",json_object_get(get(payload,"sourceQuote")));J *existing=find_node(s,principal,target);if(!existing)ok=insert_node(s,principal,target,"evidence",scope,scope_id,"聊天原文",evidence,chat,seq,hash,independent);json_object_put(existing);json_object_put(evidence);if(ok)ok=edge(s,principal,id,"derivedFrom",target);}if(ok)ok=sql(s,"COMMIT");else sql(s,"ROLLBACK");json_object_put(payload);json_object_put(message);return ok?reply(1,NULL,find_node(s,principal,id)):fail("memory_conflict_or_storage_error");
}
static J *memory_update(dc_store *s,J *r,const char *principal){
 const char *id=str(r,"id"),*status=str(r,"status");if(!ident(id)||(!eq(status,"confirmed")&&!eq(status,"rejected")&&!eq(status,"proposed")))return fail("invalid_memory_status");J *n=find_node(s,principal,id);if(!n||!eq(str(n,"kind"),"memory")){json_object_put(n);return fail("memory_not_found");}if(json_object_get_int64(get(n,"revision"))!=json_object_get_int64(get(r,"revision"))){json_object_put(n);return fail("revision_conflict");}J *body=get(n,"body");const char *corrected=str(r,"text");if(corrected&&!text(corrected,4096,0)){json_object_put(n);return fail("invalid_memory_text");}if(corrected)json_object_object_add(body,"text",json_object_new_string(corrected));json_object_object_add(body,"status",json_object_new_string(status));
 if(!sql(s,"BEGIN IMMEDIATE")){json_object_put(n);return fail("storage_error");}sqlite3_stmt *q=prep(s,"UPDATE graph_nodes SET body=?,revision=revision+1,updated=unixepoch() WHERE id=? AND owner=? AND revision=? AND state='active'");if(q){bind(q,1,json_object_to_json_string_ext(body,JSON_C_TO_STRING_PLAIN));bind(q,2,id);bind(q,3,principal);sqlite3_bind_int64(q,4,json_object_get_int64(get(n,"revision")));}int ok=step(q)&&sqlite3_changes(s->db)==1;if(ok)ok=index_node(s,id,eq(status,"confirmed")?str(body,"text"):NULL);if(ok)ok=sql(s,"COMMIT");else sql(s,"ROLLBACK");json_object_put(n);return ok?reply(1,NULL,find_node(s,principal,id)):fail("revision_conflict_or_storage_error");
}
static size_t boundary(const char *text,size_t at){while(at&&((unsigned char)text[at]&192)==128)at--;return at;}
static J *document_create(dc_store *s,J *r,const char *principal){
 const char *id=str(r,"id"),*name=str(r,"name"),*content=str(r,"text"),*scope=str(r,"scope"),*scope_id=str(r,"scopeID");if(!ident(id)||strlen(id)>96||!text(name,256,0)||!text(content,262144,0)||!scope_valid(s,scope,scope_id)||eq(scope,"chat"))return fail("invalid_knowledge_document");size_t len=strlen(content);char hash[65];dc_sha256(content,len,hash);J *body=json_object_new_object();json_object_object_add(body,"text",json_object_new_string(content));json_object_object_add(body,"sha256",json_object_new_string(hash));if(!sql(s,"BEGIN IMMEDIATE")){json_object_put(body);return fail("storage_error");}int ok=insert_node(s,principal,id,"document",scope,scope_id,name,body,"",-1,hash,1);json_object_put(body);
 size_t start=0;int chunks=0;while(ok&&start<len){size_t end=len-start>2048?boundary(content,start+2048):len;char chunk_id[256];snprintf(chunk_id,sizeof chunk_id,"%s:chunk:%d",id,chunks++);J *b=json_object_new_object();json_object_object_add(b,"text",json_object_new_string_len(content+start,(int)(end-start)));json_object_object_add(b,"document",json_object_new_string(id));json_object_object_add(b,"start",json_object_new_int64((int64_t)start));json_object_object_add(b,"end",json_object_new_int64((int64_t)end));json_object_object_add(b,"sourceHash",json_object_new_string(hash));ok=insert_node(s,principal,chunk_id,"chunk",scope,scope_id,name,b,"",-1,hash,1)&&index_node(s,chunk_id,str(b,"text"))&&edge(s,principal,chunk_id,"partOf",id);json_object_put(b);if(end==len)break;start=boundary(content,end-256);}
 if(ok)ok=sql(s,"COMMIT");else sql(s,"ROLLBACK");return ok?reply(1,NULL,find_node(s,principal,id)):fail("document_conflict_or_storage_error");
}
/* Match the original document identity and metadata as well as the edge.
 * Bind the original scope before changing it on the document and chunks. */
#define DOCUMENT_CHUNKS \
 " FROM graph_edges e JOIN graph_nodes n ON n.id=e.source AND n.owner=e.owner" \
 " WHERE e.target=?1 AND e.owner=?2 AND e.type='partOf'" \
 " AND n.kind='chunk' AND n.state='active' AND n.scope=?3 AND n.scope_id=?4 AND n.source_hash=?5" \
 " AND json_extract(CASE WHEN json_valid(n.body) THEN n.body END,'$.document')=?1"

static sqlite3_stmt *document_statement(dc_store *s,const char *query,J *node){
 sqlite3_stmt *q=prep(s,query);
 if(!q)return NULL;
 bind(q,1,str(node,"id"));bind(q,2,str(node,"owner"));
 bind(q,3,str(node,"scope"));bind(q,4,str(node,"scopeID"));
 if(eq(str(node,"kind"),"document"))bind(q,5,str(node,"sourceHash"));
 else sqlite3_bind_null(q,5);
 return q;
}

/* Relocating a document also changes each chunk's revision; a running or
 * recovered request must revalidate every previously selected source. */
static J *document_maintain(dc_store *s,J *r,const char *principal,int move){
 const char *id=str(r,"id"),*scope=str(r,"scope"),*scope_id=str(r,"scopeID");
 if(!ident(id))return fail("knowledge_not_found");
 if(!sql(s,"BEGIN IMMEDIATE"))return fail("storage_error");
 const char *error=NULL;
 J *doc=find_node(s,principal,id);
 if(!doc||!eq(str(doc,"kind"),"document"))error="knowledge_not_found";
 else if(json_object_get_int64(get(r,"revision"))!=json_object_get_int64(get(doc,"revision")))error="revision_conflict";
 else if(move&&(!scope_valid(s,scope,scope_id)||eq(scope,"chat")))error="invalid_knowledge_scope";
 if(!error&&move){
  sqlite3_stmt *q=document_statement(s,"UPDATE graph_nodes SET scope=?6,scope_id=?7,"
      "revision=revision+1,updated=unixepoch() WHERE owner=?2 AND state='active'"
      " AND (id=?1 OR id IN(SELECT n.id" DOCUMENT_CHUNKS "))",doc);
  if(q){bind(q,6,scope);bind(q,7,scope_id);}
  if(!step(q)||sqlite3_changes(s->db)<1)error="storage_error";
 }else if(!error){
  sqlite3_stmt *q=document_statement(s,"SELECT n.id,json_extract(n.body,'$.text')" DOCUMENT_CHUNKS,doc);
  int rc=SQLITE_ERROR,count=0;
  while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){
   if(!index_node(s,(const char*)sqlite3_column_text(q,0),(const char*)sqlite3_column_text(q,1)))break;
   count++;
  }
  sqlite3_finalize(q);
  if(!count||rc!=SQLITE_DONE)error="storage_error";
  else if(!sql(s,"UPDATE knowledge_meta SET value=CAST(value AS INTEGER)+1 WHERE key='search_revision'"))
   error="storage_error";
 }
 json_object_put(doc);
 if(!finish_write(s,!error))return fail(error?error:"storage_error");
 return reply(1,NULL,find_node(s,principal,id));
}
static J *remove_node(dc_store *s,J *r,const char *principal){
 const char *id=str(r,"id");
 if(!ident(id))return fail("knowledge_not_found");
 if(!sql(s,"BEGIN IMMEDIATE"))return fail("storage_error");
 J *n=find_node(s,principal,id);
 const char *error=NULL;
 if(!n)error="knowledge_not_found";
 else if(eq(str(n,"kind"),"relationship"))error="trusted_graph_required";
 else if(json_object_get_int64(get(n,"revision"))!=json_object_get_int64(get(r,"revision")))
  error="revision_conflict";
 if(!error){
  sqlite3_stmt *q=document_statement(s,"DELETE FROM knowledge_fts"
      " WHERE node=?1 OR node IN(SELECT n.id" DOCUMENT_CHUNKS ")",n);
  if(!step(q))error="storage_error";
 }
 if(!error){
  sqlite3_stmt *q=document_statement(s,"UPDATE graph_nodes SET state='deleted',"
      "revision=revision+1,updated=unixepoch() WHERE owner=?2"
      " AND (id=?1 OR id IN(SELECT n.id" DOCUMENT_CHUNKS "))",n);
  if(!step(q))error="storage_error";
 }
 json_object_put(n);
 if(!finish_write(s,!error))return fail(error?error:"storage_error");
 return reply(1,NULL,json_object_new_object());
}
#undef DOCUMENT_CHUNKS
int dc_knowledge_drop_chat(dc_store *s,const char *chat){
 /* A quote can be shared by independently saved memories and source-bound
    memories. Preserve its provenance if any surviving memory still uses it. */
 const char *steps[]={
  ("UPDATE graph_nodes SET independent=1 WHERE source_chat=?1 AND kind='evidence' AND independent=0 "
  "AND EXISTS(SELECT 1 FROM graph_edges e JOIN graph_nodes m ON m.id=e.source "
  "WHERE e.target=graph_nodes.id AND e.type='derivedFrom' AND m.independent=1 AND m.state!='deleted')"),
  "DELETE FROM knowledge_fts WHERE node IN(SELECT id FROM graph_nodes WHERE source_chat=?1 AND independent=0)",
  "DELETE FROM graph_node_history WHERE node IN(SELECT id FROM graph_nodes WHERE source_chat=?1 AND independent=0)",
  ("DELETE FROM graph_edges WHERE source IN(SELECT id FROM graph_nodes WHERE source_chat=?1 AND independent=0) "
  "OR target IN(SELECT id FROM graph_nodes WHERE source_chat=?1 AND independent=0)"),
  "DELETE FROM graph_nodes WHERE source_chat=?1 AND independent=0",
  "DELETE FROM paused_memory_sources WHERE chat=?1"
 };
 for(size_t i=0;i<sizeof steps/sizeof steps[0];i++){
  sqlite3_stmt *q=prep(s,steps[i]);if(q)bind(q,1,chat);if(!step(q))return 0;
 }
 return 1;
}
/* The cursor is a position, not an authorization token. Scope and source
 * visibility are checked on every read, inside the page's read transaction. */
static int search_identity(dc_store *s,J *r,const char *principal,const char *project,char digest[65],uint64_t *generation){
 sqlite3_stmt *q=prep(s,"SELECT CAST(rev.value AS INTEGER),store.value"
     " FROM knowledge_meta rev,knowledge_meta store WHERE rev.key='search_revision'"
     " AND store.key='search_store'");
 int ok=q&&sqlite3_step(q)==SQLITE_ROW;
 if(ok){
  *generation=(uint64_t)sqlite3_column_int64(q,0);
  J *basis=json_object_new_array();
  if(basis){
   json_object_array_add(basis,json_object_new_string((const char*)sqlite3_column_text(q,1)));
   json_object_array_add(basis,json_object_new_string(principal));
   const char *fields[]={"scope","scopeID","query","kind","related"};
   for(size_t i=0;i<sizeof fields/sizeof *fields;i++)
    json_object_array_add(basis,json_object_get(get(r,fields[i])));
   if(project)json_object_array_add(basis,json_object_new_string(project));
   const char *raw=json_object_to_json_string_ext(basis,JSON_C_TO_STRING_PLAIN);
   dc_sha256(raw,strlen(raw),digest);
   json_object_put(basis);
  }else ok=0;
 }
 sqlite3_finalize(q);
 return ok;
}
static const char *search_position(J *value,const char *digest,uint64_t generation,int64_t *before){
 if(!value)return NULL;
 const char *raw=json_object_is_type(value,json_type_string)?json_object_get_string(value):NULL;
 if(!raw||json_object_get_string_len(value)!=98||strlen(raw)!=98||
    raw[64]!=':'||raw[81]!=':'||strncmp(raw,digest,64))
  return "invalid_search_cursor";
 const char *hex="0123456789abcdef";
 if(strspn(raw+65,hex)!=16||strspn(raw+82,hex)!=16)return "invalid_search_cursor";
 uint64_t issued=strtoull(raw+65,NULL,16),position=strtoull(raw+82,NULL,16);
 if(!position||position>INT64_MAX)return "invalid_search_cursor";
 if(issued!=generation)return "stale_search_cursor";
 *before=(int64_t)position;
 return NULL;
}

enum { SEARCH_PAGE_SIZE=20, SEARCH_PAGE_SCAN=80 };

static int search_query_valid(dc_store *s,J *r,int paged){
 const char *query=str(r,"query"),*scope=str(r,"scope"),*scope_id=str(r,"scopeID");
 J *related=get(r,"related");const char *kind=str(r,"kind");
 return text(query,4096,1)&&scope_valid(s,scope,scope_id)&&
     (!related||json_object_is_type(related,json_type_boolean))&&
     (!paged||eq(kind,"chunk")||eq(kind,"memory"));
}

static J *search(dc_store *s,J *r,const char *principal,int paged,int expand,const char *project,int hybrid){
 if(!search_query_valid(s,r,paged))return fail("invalid_knowledge_query");
 const char *query=str(r,"query"),*scope=str(r,"scope"),*scope_id=str(r,"scopeID");
 const char *kind=paged?str(r,"kind"):"";
 char digest[65];uint64_t generation=0;int64_t before=0;
 if(paged){
  if(!search_identity(s,r,principal,project,digest,&generation))return fail("storage_error");
  const char *problem=search_position(get(r,"cursor"),digest,generation,&before);
  if(problem)return fail(problem);
 }
 char *terms=hybrid?dl_index_hybrid_terms(query):dl_index_terms(query,1);
 if(!terms)return fail("invalid_query_text");
 char sqltext[2048];
 snprintf(sqltext,sizeof sqltext,"SELECT %s FROM graph_nodes WHERE id IN(SELECT node FROM knowledge_fts WHERE knowledge_fts MATCH ?)"
     " AND owner=? AND state='active' AND (scope='global' OR (scope=? AND scope_id=?)"
     " OR (?8<>'' AND scope='project' AND scope_id=?8))"
     " AND (kind='chunk' OR (kind='memory' AND NOT EXISTS(SELECT 1 FROM paused_memory_sources paused"
     " WHERE paused.chat=graph_nodes.source_chat) AND json_extract(body,'$.status')='confirmed'"
     " AND (COALESCE(json_extract(body,'$.expiresAt'),0)=0 OR json_extract(body,'$.expiresAt')>unixepoch())))"
     " AND (?5='' OR kind=?5) AND (?6=0 OR seq<?6) ORDER BY seq DESC LIMIT ?7",columns);
 sqlite3_stmt *q=NULL;
 if(*terms){
  q=prep(s,sqltext);
  if(!q){free(terms);return fail("storage_error");}
  bind(q,1,terms);bind(q,2,principal);bind(q,3,scope);bind(q,4,scope_id);bind(q,5,kind);
  sqlite3_bind_int64(q,6,before);sqlite3_bind_int(q,7,paged?SEARCH_PAGE_SCAN+1:SEARCH_PAGE_SIZE);bind(q,8,project?project:"");
 }
 free(terms);
 J *a=json_object_new_array();int rc=SQLITE_DONE,scanned=0,more=0;int64_t last=0;
 while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){
  if(paged&&(scanned==SEARCH_PAGE_SCAN||json_object_array_length(a)==SEARCH_PAGE_SIZE)){more=1;break;}
  scanned++;
  last=sqlite3_column_int64(q,0);
  J *hit=node(q),*location=NULL;
  if(eq(str(hit,"kind"),"chunk")&&!chunk_location(s,hit,&location)){
   json_object_put(hit);
   continue;
  }
  if(location)json_object_object_add(hit,"sourceLocation",location);
  json_object_array_add(a,hit);
 }
 sqlite3_finalize(q);
 if(!more&&rc!=SQLITE_DONE){json_object_put(a);return fail("storage_error");}
 J *neighbors=paged?json_object_new_array():a;
 if(expand&&json_object_get_boolean(get(r,"related"))){
  size_t seeds=json_object_array_length(a);
  for(size_t i=0;i<seeds&&(paged||json_object_array_length(a)<SEARCH_PAGE_SIZE);i++){
   J *neighbor=related_chunk(s,principal,json_object_array_get_idx(a,i),a);
   if(paged&&neighbor&&contains_reference(neighbors,str(neighbor,"id"))){
    json_object_put(neighbor);
    continue;
   }
   if(neighbor)json_object_array_add(neighbors,neighbor);
  }
 }
 if(!paged)return reply(1,NULL,a);
 J *data=json_object_new_object();
 json_object_object_add(data,"rows",a);
 json_object_object_add(data,"related",neighbors);
 if(more){
  char cursor[99];
  snprintf(cursor,sizeof cursor,"%s:%016" PRIx64 ":%016" PRIx64,digest,generation,(uint64_t)last);
  json_object_object_add(data,"next",json_object_new_string(cursor));
 }
 return reply(1,NULL,data);
}
J *dc_knowledge_request(dc_store *s,J *r){
 char *principal=owner(s);if(!principal)return fail("identity_not_bound");const char *op=str(r,"op");J *out=NULL;
 if(op&&!strncmp(op,"knowledge.index.",16))out=dc_knowledge_outbox_request(s->db,r);
 else if(eq(op,"memory.list"))out=list_nodes(s,r,principal,"memory");else if(eq(op,"knowledge.list"))out=list_nodes(s,r,principal,"document");
 else if(eq(op,"memory.source.policy"))out=source_policy(s,r);else if(eq(op,"memory.create"))out=memory_create(s,r,principal);else if(eq(op,"memory.update"))out=memory_update(s,r,principal);else if(eq(op,"knowledge.add"))out=document_create(s,r,principal);else if(eq(op,"knowledge.move")||eq(op,"knowledge.reindex"))out=document_maintain(s,r,principal,eq(op,"knowledge.move"));else if(eq(op,"knowledge.remove")||eq(op,"memory.remove"))out=remove_node(s,r,principal);else if(eq(op,"knowledge.search"))out=search(s,r,principal,0,1,NULL,0);
 else if(eq(op,"knowledge.search.page")){
  if(!sql(s,"BEGIN"))out=fail("storage_error");
  else{
   out=search(s,r,principal,1,1,NULL,0);
   if(!finish_write(s,1)){json_object_put(out);out=fail("storage_error");}
  }
 }
 else if(eq(op,"graph.get")){const char *id=str(r,"id");J *n=ident(id)?visible_node(s,principal,id):NULL;out=n?reply(1,NULL,n):fail("knowledge_not_found");}
 else if(eq(op,"knowledge.source"))out=resolve_source(s,r,principal);
 else if(eq(op,"memory.subjects")){sqlite3_stmt *q=prep(s,"SELECT id,name,kind FROM memory_subjects ORDER BY name,id");J *a=json_object_new_array();int rc=SQLITE_ERROR;while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){J *o=json_object_new_object();json_object_object_add(o,"id",json_object_new_string((const char*)sqlite3_column_text(q,0)));json_object_object_add(o,"name",json_object_new_string((const char*)sqlite3_column_text(q,1)));json_object_object_add(o,"kind",json_object_new_string((const char*)sqlite3_column_text(q,2)));json_object_array_add(a,o);}sqlite3_finalize(q);if(rc==SQLITE_DONE)out=reply(1,NULL,a);else{json_object_put(a);out=fail("storage_error");}}
 else if(eq(op,"memory.subject.add")){const char *id=str(r,"id"),*name=str(r,"name"),*kind=str(r,"kind");if(!kind)kind="person";if(!ident(id)||!text(name,128,0)||(!eq(kind,"person")&&!eq(kind,"shared")))out=fail("invalid_subject");else{sqlite3_stmt *q=prep(s,"INSERT INTO memory_subjects(id,name,kind) VALUES(?,?,?) ON CONFLICT(id) DO UPDATE SET name=excluded.name,kind=excluded.kind");if(q){bind(q,1,id);bind(q,2,name);bind(q,3,kind);}out=step(q)?reply(1,NULL,json_object_new_object()):fail("storage_error");}}
 else if(eq(op,"graph.neighbors")||eq(op,"graph.incoming")){
  const char *id=str(r,"id"),*type=str(r,"type");
  J *root=ident(id)?visible_node(s,principal,id):NULL;
  if(!root||!ident(type))out=fail("invalid_graph_root");
  else{
   /* 独立操作名让旧服务明确拒绝入边查询。反向查找也要同时约束边与来源的持有者。 */
   const int incoming=eq(op,"graph.incoming");
   const char *query=incoming?
    "SELECT source FROM graph_edges WHERE owner=? AND target=? AND type=? AND source IN"
    "(SELECT id FROM graph_nodes WHERE owner=? AND state='active' AND scope=? AND scope_id=?) ORDER BY source LIMIT 100":
    "SELECT target FROM graph_edges WHERE owner=? AND source=? AND type=? AND target IN"
    "(SELECT id FROM graph_nodes WHERE owner=? AND state='active') ORDER BY target LIMIT 100";
   sqlite3_stmt *q=prep(s,query);
   if(q){
    bind(q,1,principal);bind(q,2,id);bind(q,3,type);bind(q,4,principal);
    if(incoming){bind(q,5,str(root,"scope"));bind(q,6,str(root,"scopeID"));}
   }
   J *a=json_object_new_array();int rc=SQLITE_ERROR;
   while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){
    J *neighbor=visible_node(s,principal,(const char*)sqlite3_column_text(q,0));
    if(neighbor)json_object_array_add(a,neighbor);
   }
   sqlite3_finalize(q);
   if(rc==SQLITE_DONE)out=reply(1,NULL,a);
   else{json_object_put(a);out=fail("storage_error");}
  }
  json_object_put(root);
 }
 else out=fail("unsupported_knowledge_operation");free(principal);return out;
}
char *dc_knowledge_call(dc_store *s,const char *raw){if(!s||!raw||strlen(raw)>1048576)return NULL;J *r=dunlin_json_parse(raw,strlen(raw)),*out=json_object_is_type(r,json_type_object)?dc_knowledge_request(s,r):fail("invalid_knowledge_json");char *result=out?strdup(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN)):NULL;json_object_put(out);json_object_put(r);return result;}

typedef struct {dc_store *store;const char *principal;} VectorContext;

static int vector_scope(void *raw,const char *scope,const char *scope_id){
 VectorContext *context=raw;
 return scope_valid(context->store,scope,scope_id);
}

static J *vector_source(void *raw,const char *id){
 VectorContext *context=raw;
 dc_store *s=context->store;
 J *node=ident(id)?find_node(s,context->principal,id):NULL,*body=get(node,"body"),*location=NULL,*reference=NULL;
 const char *kind=str(node,"kind");
 if(!eq(str(node,"state"),"active")||!scope_valid(s,str(node,"scope"),str(node,"scopeID"))||
    !str(body,"text"))goto done;
 if(eq(kind,"chunk")){
  if(!chunk_location(s,node,&location))goto done;
 }else if(eq(kind,"memory")){
  int64_t expires=json_object_get_int64(get(body,"expiresAt"));
  if(!eq(str(body,"status"),"confirmed")||!source_enabled(s,str(node,"sourceChat"))||
     (expires&&expires<=(int64_t)time(NULL)))goto done;
 }else goto done;
 reference=json_object_new_object();
 if(reference){
  const char *fields[]={"id","owner","kind","revision","scope","scopeID","sourceHash","sourceChat","sourceSequence"};
  for(size_t i=0;i<sizeof fields/sizeof *fields;i++)
   json_object_object_add(reference,fields[i],json_object_get(get(node,fields[i])));
  json_object_object_add(reference,"text",json_object_get(get(body,"text")));
  if(location){json_object_object_add(reference,"sourceLocation",location);location=NULL;}
 }
done:
 json_object_put(location);
 json_object_put(node);
 return reference;
}

typedef struct {J *row;int score;int lexical;int semantic;} QueryHit;

static int compare_query_hits(const void *left,const void *right){
 const QueryHit *a=left,*b=right;
 if(a->score!=b->score)return b->score-a->score;
 return strcmp(str(a->row,"id"),str(b->row,"id"));
}

/* Reciprocal rank fusion gives the two lists equal weight without assuming
 * their underlying scores have comparable units. Rank is zero based here. */
static int rank_weight(size_t rank){
 return 1000000/(61+(int)rank);
}

static J *merge_query_rows(VectorContext *context,J *lexical,J *semantic,int *truncated){
 QueryHit hits[SEARCH_PAGE_SIZE*2];
 size_t count=0,semantic_count=semantic?json_object_array_length(semantic):0;
 for(size_t i=0;i<json_object_array_length(lexical);i++){
  J *row=json_object_array_get_idx(lexical,i);
  hits[count++]=(QueryHit){json_object_get(row),rank_weight(i),1,0};
 }
 for(size_t i=0;i<semantic_count;i++){
  J *source=json_object_array_get_idx(semantic,i);
  const char *id=str(source,"id");
  size_t j=0;
  while(j<count&&!eq(id,str(hits[j].row,"id")))j++;
  if(j==count){
   J *row=find_node(context->store,context->principal,id);
   if(!row)continue;
   J *location=get(source,"sourceLocation");
   if(location)json_object_object_add(row,"sourceLocation",json_object_get(location));
   hits[count++]=(QueryHit){row,0,0,0};
  }
  hits[j].semantic=1;
  hits[j].score+=rank_weight(i);
 }
 if(semantic_count)qsort(hits,count,sizeof hits[0],compare_query_hits);
 *truncated=count>SEARCH_PAGE_SIZE;
 J *rows=json_object_new_array();
 for(size_t i=0;i<count;i++){
  QueryHit hit=hits[i];
  if(i>=SEARCH_PAGE_SIZE){json_object_put(hit.row);continue;}
  const char *match=hit.semantic?(hit.lexical?"both":"semantic"):"lexical";
  json_object_object_add(hit.row,"match",json_object_new_string(match));
  json_object_array_add(rows,hit.row);
 }
 return rows;
}

static void query_binding(char binding[82],const char *digest,J *epoch){
 snprintf(binding,82,"%s:%016" PRIx64,digest,(uint64_t)json_object_get_int64(epoch));
}

static J *local_query_snapshot(VectorContext *context,J *request,int preparing,const char *project){
 dc_store *s=context->store;
 const char *principal=context->principal;
 if(!search_query_valid(s,request,1)||!*str(request,"query")||
    json_object_object_get_ex(request,"cursor",NULL)||json_object_object_get_ex(request,"limit",NULL))
  return fail("invalid_knowledge_query");
 char digest[65],binding[82];
 uint64_t generation;
 if(!search_identity(s,request,principal,project,digest,&generation))return fail("storage_error");
 if(preparing){
  J *result=dc_vector_local_query(s->db,NULL,NULL,NULL,NULL,NULL),*settings=get(result,"data");
  if(json_object_get_boolean(get(settings,"enabled"))){
   query_binding(binding,digest,get(settings,"epoch"));
   json_object_object_add(settings,"queryBinding",json_object_new_string(binding));
  }
  return result;
 }
 J *vectors=NULL;
 const char *status="not_requested";
 if(json_object_object_get_ex(request,"vector",NULL)){
  query_binding(binding,digest,get(request,"epoch"));
  status="stale";
  if(eq(binding,str(request,"queryBinding"))){
   vectors=dc_vector_local_query(s->db,request,vector_source,vector_scope,context,project);
   const char *error=str(vectors,"error");
   if(json_object_get_boolean(get(vectors,"ok")))status="used";
   else if(eq(error,"invalid_vector"))status="invalid";
   else if(!eq(error,"stale_vector_model"))return vectors;
  }
 }
 J *semantic=get(vectors,"data"),*semantic_rows=get(semantic,"rows");
 J *lexical=search(s,request,principal,1,0,project,semantic_rows&&json_object_array_length(semantic_rows)>0);
 if(!json_object_get_boolean(get(lexical,"ok"))){json_object_put(vectors);return lexical;}
 J *terms=get(lexical,"data");
 int truncated;
 J *rows=merge_query_rows(context,get(terms,"rows"),semantic_rows,&truncated);
 J *neighbors=json_object_new_array();
 if(json_object_get_boolean(get(request,"related"))){
  for(size_t i=0;i<json_object_array_length(rows);i++){
   J *neighbor=related_chunk(s,principal,json_object_array_get_idx(rows,i),rows);
   if(neighbor&&!contains_reference(neighbors,str(neighbor,"id")))
    json_object_array_add(neighbors,neighbor);
   else json_object_put(neighbor);
  }
 }
 J *result=json_object_new_object();
 json_object_object_add(result,"rows",rows);
 json_object_object_add(result,"related",neighbors);
 json_object_object_add(result,"semantic",json_object_new_string(status));
 json_object_object_add(result,"lexicalPartial",json_object_new_boolean(get(terms,"next")!=NULL));
 json_object_object_add(result,"vectorPartial",json_object_new_boolean(json_object_get_boolean(get(semantic,"partial"))));
 json_object_object_add(result,"resultPartial",
     json_object_new_boolean(truncated||json_object_get_boolean(get(semantic,"moreMatches"))));
 json_object_object_add(result,"indexing",json_object_new_boolean(json_object_get_boolean(get(semantic,"indexing"))));
 json_object_put(lexical);
 json_object_put(vectors);
 return reply(1,NULL,result);
}

static char *chat_project(dc_store *s,const char *chat){
 sqlite3_stmt *q=prep(s,"SELECT project FROM chat_properties WHERE chat=?");
 if(q)bind(q,1,chat);
 char *project=q&&sqlite3_step(q)==SQLITE_ROW?strdup((const char*)sqlite3_column_text(q,0)):NULL;
 sqlite3_finalize(q);
 return project;
}

/* Construct the scope from the admitted chat. Native preflight callers may
 * provide only the chat and prompt, and never select a project or source. */
static J *agent_query(const char *chat,const char *prompt){
 if(!text(prompt,4096,0))return NULL;
 J *request=json_object_new_object();
 if(!request)return NULL;
 json_object_object_add(request,"scope",json_object_new_string("chat"));
 json_object_object_add(request,"scopeID",json_object_new_string(chat));
 json_object_object_add(request,"query",json_object_new_string(prompt));
 json_object_object_add(request,"kind",json_object_new_string("chunk"));
 return request;
}

static J *agent_query_settings(VectorContext *context,J *raw){
 const char *chat=str(raw,"chat");
 if(!ident(chat)||!exists(context->store,"SELECT 1 FROM chat_properties WHERE chat=? AND active=0",chat))
  return fail("invalid_knowledge_query");
 J *request=agent_query(chat,str(raw,"query"));
 char *project=chat_project(context->store,chat);
 J *result=request&&project?local_query_snapshot(context,request,1,project):fail("invalid_knowledge_query");
 free(project);
 json_object_put(request);
 return result;
}

char *dc_knowledge_vector_call(dc_store *s,const char *raw){
 if(!s||!raw||strlen(raw)>1048576)return NULL;
 J *request=dunlin_json_parse(raw,strlen(raw)),*out=NULL;
 char *principal=owner(s);
 if(!principal)out=fail("identity_not_bound");
 else if(!json_object_is_type(request,json_type_object))out=fail("invalid_knowledge_json");
 else{
  VectorContext context={s,principal};
  const char *op=str(request,"op");
  int preparing=eq(op,"local.query.settings");
  if(preparing||eq(op,"local.query")||eq(op,"agent.query.settings")){
   if(!sql(s,"BEGIN"))out=fail("storage_error");
   else{
    out=eq(op,"agent.query.settings")?agent_query_settings(&context,request):
        local_query_snapshot(&context,request,preparing,NULL);
    if(!finish_write(s,1)){json_object_put(out);out=fail("storage_error");}
   }
  }else out=dc_vector_request(s->db,request,vector_source,vector_scope,&context);
 }
 char *result=out?strdup(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN)):NULL;
 free(principal);
 json_object_put(out);
 json_object_put(request);
 return result;
}
static int add_reference(dc_store *s,J *references,J *n,size_t *bytes){
 J *location=NULL;
 if(eq(str(n,"kind"),"chunk")&&!chunk_location(s,n,&location))return 0;
 J *body=get(n,"body"),*r=json_object_new_object();const char *keys[]={"id","revision","kind","sourceHash","sourceChat","sourceSequence","scope","scopeID","updated","relatedTo"};for(size_t i=0;i<sizeof keys/sizeof *keys;i++)if(get(n,keys[i]))json_object_object_add(r,keys[i],json_object_get(get(n,keys[i])));json_object_object_add(r,"text",json_object_get(get(body,"text")));if(eq(str(n,"kind"),"memory")){json_object_object_add(r,"subject",json_object_get(get(body,"subject")));json_object_object_add(r,"assertionKind",json_object_get(get(body,"kind")));json_object_object_add(r,"status",json_object_get(get(body,"status")));}
 if(location)json_object_object_add(r,"sourceLocation",location);
 const char *subject=str(r,"subject");if(subject){sqlite3_stmt *q=prep(s,"SELECT name FROM memory_subjects WHERE id=?");if(q)bind(q,1,subject);if(q&&sqlite3_step(q)==SQLITE_ROW)json_object_object_add(r,"subjectName",json_object_new_string((const char*)sqlite3_column_text(q,0)));sqlite3_finalize(q);}
 size_t nbytes=strlen(json_object_to_json_string_ext(r,JSON_C_TO_STRING_PLAIN));size_t separator=json_object_array_length(references)?1:0;if(nbytes+separator>8192-*bytes){json_object_put(r);return 0;}*bytes+=nbytes+separator;json_object_array_add(references,r);return 1;
}
static J *agent_fusion(dc_store *s,const char *principal,const char *chat,const char *project,
                       const char *prompt,J *prepared){
 if(!json_object_is_type(prepared,json_type_object)||!get(prepared,"vector"))return NULL;
 J *request=agent_query(chat,prompt);
 if(!request)return NULL;
 const char *fields[]={"queryBinding","epoch","model","generation","vector"};
 for(size_t i=0;i<sizeof fields/sizeof *fields;i++)
  json_object_object_add(request,fields[i],json_object_get(get(prepared,fields[i])));
 VectorContext context={s,principal};
 J *reply=local_query_snapshot(&context,request,0,project);
 J *data=get(reply,"data");
 J *fusion=eq(str(data,"semantic"),"used")?json_object_get(data):NULL;
 json_object_put(reply);
 json_object_put(request);
 return fusion;
}

static J *knowledge_snapshot(dc_store *s,const char *chat,const char *query,const char *semantic_prompt,J *options,J *prepared,const char **error){
 if(error)*error=NULL;if(!json_object_is_type(options,json_type_object)||!json_object_is_type(get(options,"memory"),json_type_boolean)||!json_object_is_type(get(options,"rag"),json_type_boolean)){if(error)*error="invalid_knowledge_policy";return NULL;}
 char *principal=owner(s);if(!principal){if(error)*error="identity_not_bound";return NULL;}sqlite3_stmt *q=NULL;char *project=chat_project(s,chat);if(!project){free(principal);if(error)*error="knowledge_chat_missing";return NULL;}
 J *references=json_object_new_array();size_t bytes=2;int partial=0,memory_count=0,chunk_count=0,ok=1;
 const char *scope_clause="owner=? AND state='active' AND (scope='global' OR (scope='project' AND scope_id=?) OR (scope='chat' AND scope_id=?))";char sqltext[2048];
 if(json_object_get_boolean(get(options,"memory"))){snprintf(sqltext,sizeof sqltext,"SELECT %s FROM graph_nodes WHERE %s AND kind='memory' AND NOT EXISTS(SELECT 1 FROM paused_memory_sources paused WHERE paused.chat=graph_nodes.source_chat) AND json_extract(body,'$.status')='confirmed' AND (COALESCE(json_extract(body,'$.expiresAt'),0)=0 OR json_extract(body,'$.expiresAt')>unixepoch()) ORDER BY updated DESC,seq DESC LIMIT 17",columns,scope_clause);q=prep(s,sqltext);if(q){bind(q,1,principal);bind(q,2,project);bind(q,3,chat);}int rc=SQLITE_ERROR;while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){J *n=node(q);if(memory_count<8&&add_reference(s,references,n,&bytes))memory_count++;else partial=1;json_object_put(n);}sqlite3_finalize(q);if(rc!=SQLITE_DONE)ok=0;}
 J *fusion=ok&&query&&json_object_get_boolean(get(options,"rag"))?
     agent_fusion(s,principal,chat,project,semantic_prompt?semantic_prompt:query,prepared):NULL;
 if(fusion){
  J *rows=get(fusion,"rows");
  for(size_t i=0;i<json_object_array_length(rows);i++){
   J *row=json_object_array_get_idx(rows,i);
   if(chunk_count<4&&add_reference(s,references,row,&bytes))chunk_count++;
   else partial=1;
  }
  partial=partial||json_object_get_boolean(get(fusion,"vectorPartial"))||
      json_object_get_boolean(get(fusion,"lexicalPartial"))||json_object_get_boolean(get(fusion,"resultPartial"));
  json_object_put(fusion);
 }else if(ok&&query&&json_object_get_boolean(get(options,"rag"))){char *terms=dl_index_terms(query,1);if(!terms)ok=0;else if(*terms){snprintf(sqltext,sizeof sqltext,"SELECT %s FROM graph_nodes WHERE %s AND kind='chunk' AND id IN(SELECT node FROM knowledge_fts WHERE knowledge_fts MATCH ?) ORDER BY seq DESC LIMIT 9",columns,scope_clause);q=prep(s,sqltext);if(q){bind(q,1,principal);bind(q,2,project);bind(q,3,chat);bind(q,4,terms);}int rc=SQLITE_ERROR;while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){J *n=node(q);if(chunk_count<4&&add_reference(s,references,n,&bytes))chunk_count++;else partial=1;json_object_put(n);}sqlite3_finalize(q);if(rc!=SQLITE_DONE)ok=0;}free(terms);}
 if(ok&&chunk_count){
  size_t seeds=json_object_array_length(references);
  for(size_t i=0;i<seeds&&chunk_count<4;i++){
   J *neighbor=related_chunk(s,principal,json_object_array_get_idx(references,i),references);
   if(!neighbor)continue;
   if(add_reference(s,references,neighbor,&bytes))chunk_count++;
   else partial=1;
   json_object_put(neighbor);
  }
 }
 free(project);if(!ok){free(principal);json_object_put(references);if(error)*error="knowledge_snapshot_failed";return NULL;}
 J *snapshot=json_object_new_object();json_object_object_add(snapshot,"owner",json_object_new_string(principal));free(principal);json_object_object_add(snapshot,"references",references);json_object_object_add(snapshot,"partial",json_object_new_boolean(partial));json_object_object_add(snapshot,"memoryCount",json_object_new_int(memory_count));json_object_object_add(snapshot,"chunkCount",json_object_new_int(chunk_count));const char *raw=json_object_to_json_string_ext(references,JSON_C_TO_STRING_PLAIN);char hash[65];dc_sha256(raw,strlen(raw),hash);json_object_object_add(snapshot,"hash",json_object_new_string(hash));return snapshot;
}
J *dc_knowledge_snapshot(dc_store *s,const char *chat,const char *query,const char *semantic_prompt,J *options,J *prepared,const char **error){
 if(!sql(s,"BEGIN")){if(error)*error="knowledge_snapshot_failed";return NULL;}
 J *snapshot=knowledge_snapshot(s,chat,query,semantic_prompt,options,prepared,error);
 if(!finish_write(s,snapshot!=NULL)&&snapshot){
  if(error)*error="knowledge_snapshot_failed";
  json_object_put(snapshot);
  return NULL;
 }
 return snapshot;
}
J *dc_knowledge_snapshot_read(dc_store *s,const char *chat,const char *query,J *options,const char **error){
 if(!s||sqlite3_get_autocommit(s->db)){
  if(error)*error="knowledge_read_snapshot_required";return NULL;
 }
 return knowledge_snapshot(s,chat,query,NULL,options,NULL,error);
}

static int snapshot_valid(dc_store *s,J *snapshot,const char *chat,const char *project){
 char *principal=owner(s);
 if(!principal)return 0;
 J *references=get(snapshot,"references");
 int valid=eq(principal,str(snapshot,"owner"))&&json_object_is_type(references,json_type_array)&&
     json_object_array_length(references)<=12;
 for(size_t i=0;valid&&i<json_object_array_length(references);i++){
  J *r=json_object_array_get_idx(references,i),*n=find_node(s,principal,str(r,"id"));
  valid=n&&eq(str(n,"state"),"active")&&json_object_equal(get(n,"revision"),get(r,"revision"))&&
      eq(str(n,"scope"),str(r,"scope"))&&eq(str(n,"scopeID"),str(r,"scopeID"))&&
      eq(str(n,"sourceHash"),str(r,"sourceHash"))&&eq(str(get(n,"body"),"text"),str(r,"text"))&&
      eq(str(n,"kind"),str(r,"kind"));
  if(valid&&chat){
   const char *scope=str(n,"scope"),*scope_id=str(n,"scopeID");
   valid=eq(scope,"global")||(eq(scope,"chat")&&eq(scope_id,chat))||
       (eq(scope,"project")&&*project&&eq(scope_id,project)&&scope_valid(s,scope,scope_id));
  }
  if(valid&&eq(str(n,"kind"),"memory")){
   J *body=get(n,"body");int64_t expires=json_object_get_int64(get(body,"expiresAt"));
   valid=source_enabled(s,str(n,"sourceChat"))&&eq(str(body,"status"),"confirmed")&&
       (!expires||expires>(int64_t)time(NULL));
  }
  if(valid&&eq(str(n,"kind"),"chunk")){
   J *observed=NULL,*expected=get(r,"sourceLocation");
   valid=chunk_location(s,n,expected?&observed:NULL)&&
       (!expected||json_object_equal(expected,observed))&&
       (!get(r,"relatedTo")||has_related_seed(r,references,i));
   json_object_put(observed);
  }
  json_object_put(n);
 }
 free(principal);
 return valid;
}

int dc_knowledge_snapshot_valid(dc_store *s,J *snapshot){
 return snapshot_valid(s,snapshot,NULL,NULL);
}

int dc_knowledge_snapshot_valid_for_chat(dc_store *s,const char *chat,J *snapshot){
 int own=sqlite3_get_autocommit(s->db);
 if(own&&!sql(s,"BEGIN"))return 0;
 char *project=chat_project(s,chat);
 int valid=project&&snapshot_valid(s,snapshot,chat,project);
 free(project);
 return own?finish_write(s,valid):valid;
}
