#define _XOPEN_SOURCE 700
#include "budget_preview.h"
#include "context_usage.h"
#include "recovery.h"
#include "permissions.h"
#include "plan_review.h"
#include "goal.h"
#include "schedules.h"
#include "config_registry.h"
#ifdef __APPLE__
#include "credential_route.h"
#endif
#include "model_helpers.h"
#include "tool_records.h"
#include "trajectory.h"
#include "file_history.h"
#include "knowledge.h"
#include "extensions.h"
#include "mcp_tools.h"
#include "catalog.h"
#include "internal.h"
#include "chat_followups.h"
#include "turn_feedback.h"
#include "task_progress.h"
#include "media_records.h"
#include "agents.h"
#include "project_files.h"
#ifdef __APPLE__
#include "workspace_commands.h"
#include "remote_hosts.h"
#include "chat_cleanup_macos.h"
#endif
#include "project_context.h"
#include "model_identity.h"
#include "model_switch.h"
#include "chat_workspace.h"
#include "attachments.h"
#include "skills.h"
#include "grants.h"
#include "compaction.h"
#include "index_control.h"
#include "dunlin/compact/agent.h"
#include "dunlin/compact/json.h"
#include "dunlin/content_hash.h"
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(o)json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);if(!json_object_is_type(v,json_type_string))return NULL;const char *p=json_object_get_string(v);return strlen(p)==(size_t)json_object_get_string_len(v)?p:NULL;}
static int text(const char *p,size_t cap,int empty){return p&&(empty||*p)&&strlen(p)<=cap&&ah_utf8_text(p,strlen(p));}
static int ident(const char *p){return p&&*p&&strlen(p)<=64&&strspn(p,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")==strlen(p);}
static sqlite3_stmt *prep(dc_store *s,const char *sql){sqlite3_stmt *q=NULL;return sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)==SQLITE_OK?q:NULL;}
static void bind(sqlite3_stmt *q,int n,const char *v){sqlite3_bind_text(q,n,v?v:"",-1,SQLITE_TRANSIENT);}
static int sql(dc_store *s,const char *v){return sqlite3_exec(s->db,v,NULL,NULL,NULL)==SQLITE_OK;}
static J *reply(int ok,const char *error,J *data){J *o=json_object_new_object();json_object_object_add(o,"ok",json_object_new_boolean(ok));if(error)json_object_object_add(o,"error",json_object_new_string(error));if(data)json_object_object_add(o,"data",data);return o;}
static J *fail(const char *error){return reply(0,error,NULL);}
static J *done(void){return reply(1,NULL,NULL);}
static int step(sqlite3_stmt *q){int ok=q&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);return ok;}
static int add_column(dc_store *s,const char *name,const char *definition){
 sqlite3_stmt *q=prep(s,"PRAGMA table_info(chat_properties)");if(!q)return 0;int found=0,rc;
 while((rc=sqlite3_step(q))==SQLITE_ROW)if(!strcmp((const char*)sqlite3_column_text(q,1),name))found=1;
 sqlite3_finalize(q);if(rc!=SQLITE_DONE)return 0;if(found)return 1;char query[256];snprintf(query,sizeof query,"ALTER TABLE chat_properties ADD COLUMN %s %s",name,definition);return sql(s,query);
}
int dc_workspace_schema(dc_store *s){
 if(!dc_permissions_schema(s))return 0;
 if(!sql(s,
 "CREATE TABLE IF NOT EXISTS projects(id TEXT PRIMARY KEY,name TEXT NOT NULL COLLATE NOCASE UNIQUE,path TEXT NOT NULL UNIQUE,instructions TEXT NOT NULL DEFAULT '',model TEXT NOT NULL DEFAULT '',policy TEXT NOT NULL DEFAULT 'ask',context TEXT NOT NULL DEFAULT '[]',expanded INTEGER NOT NULL DEFAULT 1,revision INTEGER NOT NULL DEFAULT 1,device TEXT NOT NULL DEFAULT '',inode TEXT NOT NULL DEFAULT '',bookmark TEXT NOT NULL DEFAULT '');"
 "CREATE TABLE IF NOT EXISTS chat_properties(chat TEXT PRIMARY KEY,project TEXT NOT NULL DEFAULT '',archived INTEGER NOT NULL DEFAULT 0,pinned INTEGER NOT NULL DEFAULT 0,draft TEXT NOT NULL DEFAULT '',model TEXT NOT NULL DEFAULT '',active INTEGER NOT NULL DEFAULT 0,last_profile TEXT NOT NULL DEFAULT '',project_explicit INTEGER NOT NULL DEFAULT 0);"
 "CREATE INDEX IF NOT EXISTS chat_project ON chat_properties(project,archived);"
 "CREATE INDEX IF NOT EXISTS chat_updated ON chats(updated DESC);"
 "CREATE UNIQUE INDEX IF NOT EXISTS project_directory_identity ON projects(device,inode) WHERE device<>'' AND inode<>'';"))return 0;
 if(!add_column(s,"active","INTEGER NOT NULL DEFAULT 0")||!add_column(s,"last_profile","TEXT NOT NULL DEFAULT ''")||!add_column(s,"project_explicit","INTEGER NOT NULL DEFAULT 0")||!dc_project_reference_schema(s)||!dc_goal_schema(s))return 0;
 return dc_chat_followups_schema(s)&&sql(s,
 "CREATE TRIGGER IF NOT EXISTS dunlin_chat_insert AFTER INSERT ON chats BEGIN INSERT OR IGNORE INTO chat_properties(chat,project) VALUES(NEW.id,COALESCE((SELECT id FROM projects WHERE path=NEW.workspace),''));END;"
 "CREATE TRIGGER IF NOT EXISTS dunlin_chat_state AFTER UPDATE OF state ON chats BEGIN INSERT OR IGNORE INTO chat_properties(chat) VALUES(NEW.id);UPDATE chat_properties SET active=CASE WHEN NEW.state IS NULL THEN 0 WHEN json_valid(NEW.state) THEN CASE WHEN json_type(NEW.state,'$.active')='false' THEN 0 ELSE 1 END ELSE 1 END,last_profile=CASE WHEN json_valid(NEW.state) THEN COALESCE(json_extract(NEW.state,'$._dunlin_profile'),'') ELSE '' END WHERE chat=NEW.id;END;"
 "INSERT OR IGNORE INTO chat_properties(chat,project) SELECT c.id,COALESCE((SELECT p.id FROM projects p WHERE p.path=c.workspace),'') FROM chats c;"
 "UPDATE chat_properties SET active=(SELECT CASE WHEN c.state IS NULL THEN 0 WHEN json_valid(c.state) THEN CASE WHEN json_type(c.state,'$.active')='false' THEN 0 ELSE 1 END ELSE 1 END FROM chats c WHERE c.id=chat),last_profile=(SELECT CASE WHEN json_valid(c.state) THEN COALESCE(json_extract(c.state,'$._dunlin_profile'),'') ELSE '' END FROM chats c WHERE c.id=chat) WHERE EXISTS(SELECT 1 FROM chats c WHERE c.id=chat);"
 "DELETE FROM chat_properties WHERE NOT EXISTS(SELECT 1 FROM chats c WHERE c.id=chat);"
 );
}
static int prefix(const char *a,const char *b){size_t n=strlen(a);return !strncmp(a,b,n)&&(n==1||!b[n]||b[n]=='/');}
int dc_workspace_root(dc_store *s,const char *path,char *out,char device[32],char inode[32]){
 struct stat st;char store[PATH_MAX];
 if(!path||!realpath(path,out)||stat(out,&st)||!S_ISDIR(st.st_mode)||access(out,R_OK|X_OK))return 0;
 if(!realpath(s->directory,store)||prefix(store,out)||prefix(out,store))return 0;
 snprintf(device,32,"%llu",(unsigned long long)st.st_dev);snprintf(inode,32,"%llu",(unsigned long long)st.st_ino);return 1;
}
static int exists(dc_store *s,const char *table,const char *id){
 const char *query=!strcmp(table,"projects")?"SELECT 1 FROM projects WHERE id=?":"SELECT 1 FROM chats WHERE id=?";
 sqlite3_stmt *q=prep(s,query);if(!q)return 0;bind(q,1,id);int ok=sqlite3_step(q)==SQLITE_ROW;sqlite3_finalize(q);return ok;
}
static int active(dc_store *s,const char *project,const char *chat){
 sqlite3_stmt *q=prep(s,chat?"SELECT 1 FROM chats WHERE id=? AND COALESCE(json_extract(state,'$.active'),0)!=0":"SELECT 1 FROM chats c JOIN chat_properties m ON m.chat=c.id WHERE m.project=? AND COALESCE(json_extract(c.state,'$.active'),0)!=0 LIMIT 1");
 if(!q)return 1;bind(q,1,chat?chat:project);int a=sqlite3_step(q)!=SQLITE_DONE;sqlite3_finalize(q);return a;
}
static J *project_row(sqlite3_stmt *q){
 const char *keys[]={"id","name","path","instructions","model","policy","context","expanded","revision","device","inode","bookmark","chatCount"};
 J *o=json_object_new_object();
 for(int i=0;i<13;i++){
  J *v=NULL;const char *p=(const char*)sqlite3_column_text(q,i);
  if(i==6)v=p?json_tokener_parse(p):NULL;
  else if(i==7)v=json_object_new_boolean(sqlite3_column_int(q,i));
  else if(i==8||i==12)v=json_object_new_int64(sqlite3_column_int64(q,i));
  else v=json_object_new_string(p?p:"");
  json_object_object_add(o,keys[i],v);
 }
 struct stat st;const char *path=str(o,"path");char dev[32],ino[32];
 int available=path&&!stat(path,&st)&&S_ISDIR(st.st_mode)&&!access(path,R_OK|X_OK);
 snprintf(dev,32,"%llu",available?(unsigned long long)st.st_dev:0);snprintf(ino,32,"%llu",available?(unsigned long long)st.st_ino:0);
 const char *d=str(o,"device"),*i=str(o,"inode");int same=available&&*d&&!strcmp(d,dev)&&!strcmp(i,ino);
 json_object_object_add(o,"available",json_object_new_boolean(same));
 json_object_object_add(o,"availability",json_object_new_string(!available?"目录不存在或无法访问":!same?"目录身份已变化，请重新关联":"可用"));return o;
}
static const char *select_projects="SELECT p.id,p.name,p.path,p.instructions,p.model,p.policy,p.context,p.expanded,p.revision,p.device,p.inode,p.bookmark,(SELECT count(*) FROM chat_properties m JOIN chats c ON c.id=m.chat WHERE m.project=p.id AND m.archived=0) FROM projects p ";
static J *project(dc_store *s,const char *id){
 char query[768];snprintf(query,sizeof query,"%s WHERE p.id=?",select_projects);sqlite3_stmt *q=prep(s,query);if(!q)return NULL;bind(q,1,id);J *p=sqlite3_step(q)==SQLITE_ROW?project_row(q):NULL;sqlite3_finalize(q);return p;
}
J *dc_chat_project(dc_store *s,const char *id){
 sqlite3_stmt *q=prep(s,"SELECT project FROM chat_properties WHERE chat=?");if(!q)return NULL;bind(q,1,id);
 char *p=sqlite3_step(q)==SQLITE_ROW?strdup((const char*)sqlite3_column_text(q,0)):NULL;sqlite3_finalize(q);
 J *r=p&&*p?project(s,p):NULL;free(p);if(!r)return NULL;
 J *binding=dc_chat_workspace_view(s,id);
 if(!binding){json_object_object_add(r,"available",json_object_new_boolean(0));json_object_object_add(r,"availability",json_object_new_string("聊天工作区绑定不可读"));return r;}
 int same=str(r,"device")&&str(r,"inode")&&str(binding,"device")&&str(binding,"inode")&&
  !strcmp(str(r,"device"),str(binding,"device"))&&!strcmp(str(r,"inode"),str(binding,"inode"));
 const char *fields[]={"path","device","inode","available","availability"};
 for(size_t i=0;i<sizeof fields/sizeof *fields;i++)json_object_object_add(r,fields[i],json_object_get(get(binding,fields[i])));
 json_object_object_add(r,"referenceBaselineApplicable",json_object_new_boolean(same));
 json_object_object_add(r,"workspaceRevision",json_object_get(get(binding,"revision")));
 json_object_put(binding);return r;
}
J *dc_workspace_projects(dc_store *s){
 char query[768];snprintf(query,sizeof query,"%s ORDER BY p.name COLLATE NOCASE,p.id",select_projects);sqlite3_stmt *q=prep(s,query);if(!q)return fail("storage_error");J *a=json_object_new_array();int rc;while((rc=sqlite3_step(q))==SQLITE_ROW)json_object_array_add(a,project_row(q));sqlite3_finalize(q);if(rc!=SQLITE_DONE){json_object_put(a);return fail("storage_error");}return reply(1,NULL,a);
}
static int relative(const char *p){
 if(!text(p,1024,0)||p[0]=='/'||strchr(p,'\\'))return 0;
 const char *c=p;while(*c){const char *e=strchr(c,'/');size_t n=e?(size_t)(e-c):strlen(c);if(!n||n>NAME_MAX||(n==1&&*c=='.')||(n==2&&!memcmp(c,"..",2))||!strncmp(c,".dunlin-",8))return 0;if(!e)break;c=e+1;if(!*c)return 0;}return 1;
}
static int contexts(J *a){if(!json_object_is_type(a,json_type_array)||json_object_array_length(a)>24)return 0;for(size_t i=0;i<json_object_array_length(a);i++){J *v=json_object_array_get_idx(a,i);if(!json_object_is_type(v,json_type_string)||strlen(json_object_get_string(v))!=(size_t)json_object_get_string_len(v)||!relative(json_object_get_string(v)))return 0;}return 1;}
/* 预览后目录可能被替换，取得写事务及发布绑定前均须重新解析原路径。 */
static int project_directory_matches(dc_store *s,const char *path,const char *normalized,const char *dev,const char *ino){
 char current[PATH_MAX],device[32],inode[32];
 return dc_workspace_root(s,path,current,device,inode)&&!strcmp(current,normalized)&&
     !strcmp(device,dev)&&!strcmp(inode,ino);
}
static J *save_project(dc_store *s,J *r,int create){
 const char *id=str(r,"id"),*name=str(r,"name"),*path=str(r,"path"),*instructions=str(r,"instructions"),*model=str(r,"model"),*policy=str(r,"policy"),*bookmark=str(r,"bookmark");
 if(!ident(id)||!text(name,256,0)||!text(path,PATH_MAX-1,0)||!text(instructions,16384,1)||!text(model,128,1)||!policy||(strcmp(policy,"ask")&&strcmp(policy,"readOnly")&&strcmp(policy,"noTools"))||!contexts(get(r,"context"))||(bookmark&&!text(bookmark,65536,1)))return fail("invalid_project");
 J *relink_value=NULL;int has_relink=json_object_object_get_ex(r,"relink",&relink_value);
 if(has_relink&&!json_object_is_type(relink_value,json_type_boolean))return fail("invalid_project");
 int relink=json_object_get_boolean(relink_value);
 int guarded=json_object_object_get_ex(r,"expectedDevice",NULL)||json_object_object_get_ex(r,"expectedInode",NULL);
 const char *expected_dev=str(r,"expectedDevice"),*expected_ino=str(r,"expectedInode");
 if(guarded&&(create||!relink||!text(expected_dev,31,0)||!text(expected_ino,31,0)))return fail("invalid_project");
 J *revision=get(r,"revision");
 if(!create&&(!json_object_is_type(revision,json_type_int)||json_object_get_int64(revision)<1||json_object_get_uint64(revision)>INT64_MAX))return fail("invalid_project");
 int nonspace=0;for(const unsigned char *c=(const unsigned char*)name;*c;c++)if(*c>32)nonspace=1;if(!nonspace)return fail("invalid_name");
 J *old=create?NULL:project(s,id);if(!create&&!old)return fail("project_not_found");
 if(old&&json_object_get_int64(get(old,"revision"))!=json_object_get_int64(get(r,"revision"))){json_object_put(old);return fail("revision_conflict");}
 int changed=old&&strcmp(path,str(old,"path"));
 if(old&&active(s,id,NULL)){json_object_put(old);return fail("active_checkpoint");}
 char normalized[PATH_MAX],dev[32],ino[32];
 if(!dc_workspace_root(s,path,normalized,dev,ino)){
  if(create||changed||relink){json_object_put(old);return fail("unavailable_or_overlapping_directory");}
  snprintf(normalized,sizeof normalized,"%s",path);snprintf(dev,32,"%s",str(old,"device"));snprintf(ino,32,"%s",str(old,"inode"));
 }else{
  /* Saving a name/default model must not silently adopt a replacement mount
   * or same-path symlink target. A textual alias of the original canonical
   * path is not a different-directory selection either. */
  if((guarded&&(strcmp(path,normalized)||strcmp(dev,expected_dev)||strcmp(ino,expected_ino)))||
     (old&&!relink&&(!changed||!strcmp(normalized,str(old,"path")))&&
     (strcmp(dev,str(old,"device"))||strcmp(ino,str(old,"inode"))))){
   json_object_put(old);return fail("directory_identity_changed");
  }
  changed=old&&strcmp(normalized,str(old,"path"));
 }
 J *versions=NULL;int has_versions=json_object_object_get_ex(r,"contextVersions",&versions);
 if(has_versions&&(!versions||!dc_project_reference_versions(normalized,get(r,"context"),versions))){json_object_put(old);return fail("reference_version_conflict");}
 const char *c=json_object_to_json_string_ext(get(r,"context"),JSON_C_TO_STRING_PLAIN);
 struct root_lease *reservation=(create||changed||relink)?dc_root_reserve(normalized):NULL;
 if((create||changed||relink)&&!reservation){json_object_put(old);return fail("project_unavailable");}
 if(!sql(s,"BEGIN IMMEDIATE")){dc_root_unreserve(reservation);json_object_put(old);return fail("storage_error");}
 const char *error=NULL;
 if(old&&active(s,id,NULL))error="active_checkpoint";
 else if(reservation&&!project_directory_matches(s,path,normalized,dev,ino))error="directory_identity_changed";
 else if(has_versions&&!dc_project_reference_versions(normalized,get(r,"context"),versions))error="reference_version_conflict";
 sqlite3_stmt *q=error?NULL:prep(s,create?"INSERT INTO projects(name,path,instructions,model,policy,context,device,inode,bookmark,id) VALUES(?,?,?,?,?,?,?,?,?,?)":"UPDATE projects SET name=?,path=?,instructions=?,model=?,policy=?,context=?,device=?,inode=?,bookmark=?,revision=revision+1 WHERE id=? AND revision=? AND revision<9223372036854775807");
 int ok=q!=NULL;
 if(q){const char *v[]={name,normalized,instructions,model,policy,c,dev,ino,bookmark?bookmark:old?str(old,"bookmark"):"",id};for(int i=0;i<10;i++)bind(q,i+1,v[i]);if(!create)sqlite3_bind_int64(q,11,json_object_get_int64(get(r,"revision")));ok=step(q)&&sqlite3_changes(s->db)==1;}
 if(ok&&(changed||relink))ok=dc_chat_workspaces_relocate(s,id,normalized,dev,ino);
 if(ok)ok=dc_project_reference_sync(s,id,get(r,"context"),versions,changed||relink);
 if(!ok&&!error)error="duplicate_name_or_directory_or_revision_conflict";
 if(ok&&reservation&&!project_directory_matches(s,path,normalized,dev,ino)){ok=0;error="directory_identity_changed";}
 if(ok)ok=dc_roots_commit_reserved(s,&reservation);else sql(s,"ROLLBACK");
 dc_root_unreserve(reservation);json_object_put(old);
 return ok?reply(1,NULL,project(s,id)):fail(error?error:"storage_error");
}
#ifdef __APPLE__
#include "chat_cleanup_macos.inc"
#endif
static J *chat_update(dc_store *s,J *r){
 const char *id=str(r,"id"),*field=str(r,"field");if(!ident(id)||!field)return fail("chat_not_found");
 int draft=!strcmp(field,"draft");
 if(!draft&&!exists(s,"chats",id))return fail("chat_not_found");
 const char *query=NULL,*value=NULL,*destination=NULL;int flag=0;
 if(!strcmp(field,"archived")||!strcmp(field,"pinned")){
  if(!json_object_is_type(get(r,"value"),json_type_boolean))return fail("invalid_value");flag=json_object_get_boolean(get(r,"value"));
  query=!strcmp(field,"archived")?"UPDATE chat_properties SET archived=? WHERE chat=?":"UPDATE chat_properties SET pinned=? WHERE chat=?";
 }else if(!strcmp(field,"project")){
  value=str(r,"value");if(!value||(*value&&(!ident(value)||!exists(s,"projects",value))))return fail("project_not_found");
  if(active(s,NULL,id))return fail("active_checkpoint");
  destination=value;
  query="UPDATE chat_properties SET project=?,project_explicit=1 WHERE chat=?";
 }else if(!strcmp(field,"draft")||!strcmp(field,"model")){
  value=str(r,"value");if(!text(value,!strcmp(field,"draft")?65536:128,1))return fail("invalid_value");if(!strcmp(field,"model")&&active(s,NULL,id))return fail("active_checkpoint");query=!strcmp(field,"draft")?"UPDATE chat_properties SET draft=? WHERE chat=?":"UPDATE chat_properties SET model=? WHERE chat=?";
 }else return fail("unsupported_field");
 if(!sql(s,"BEGIN IMMEDIATE"))return fail("storage_error");
 if(!exists(s,"chats",id)){
  sql(s,"ROLLBACK");
  return fail("chat_not_found");
 }
#ifdef __APPLE__
 if(flag&&!strcmp(field,"archived")&&cleanup_policy(s,id)!=CLEANUP_IDLE){
  sql(s,"ROLLBACK");return fail("active_checkpoint");
 }
#endif
 if(destination){
  if(*destination&&!exists(s,"projects",destination)){sql(s,"ROLLBACK");return fail("project_not_found");}
  if(active(s,NULL,id)){sql(s,"ROLLBACK");return fail("active_checkpoint");}
 }
 sqlite3_stmt *q=prep(s,"INSERT OR IGNORE INTO chat_properties(chat) VALUES(?)");if(q)bind(q,1,id);int ok=step(q);
 q=prep(s,query);if(q){if(value)bind(q,1,value);else sqlite3_bind_int(q,1,flag);bind(q,2,id);}ok=step(q)&&ok;
 if(ok&&destination){
  ok=sqlite3_changes(s->db)==1;
  if(ok&&*destination){
   J *p=project(s,destination);
   q=p?prep(s,"UPDATE chats SET workspace=? WHERE id=?"):NULL;
   if(q){bind(q,1,str(p,"path"));bind(q,2,id);}
   ok=step(q)&&sqlite3_changes(s->db)==1&&dc_chat_workspace_capture(s,id,str(p,"path"));
   json_object_put(p);
  }
 }
 if(!ok){sql(s,"ROLLBACK");return fail("storage_error");}
 ok=destination?dc_roots_commit(s):sql(s,"COMMIT");
 return ok?done():fail("storage_error");
}
J *dc_chat_draft_update(dc_store *s,J *r){
 const char *op=str(r,"op"),*field=str(r,"field");
 if(op&&(!strcmp(op,"plan.status")||!strcmp(op,"plan.setActive")))return dc_plan_review_request(s,r);
 if(op&&(!strcmp(op,"chat.followups.list")||!strcmp(op,"chat.followups.enqueue")||
         !strcmp(op,"chat.followups.withdraw")||!strcmp(op,"chat.followups.edit")))return dc_chat_followups_request(s,r);
 if(!op||strcmp(op,"chats.update")||!field||strcmp(field,"draft"))return fail("unsupported_operation");
 return chat_update(s,r);
}

struct edited_turn { const char *chat; const char *draft; };

static int save_edited_turn_draft(dc_store *s,void *user){
 const struct edited_turn *edit=user;
 sqlite3_stmt *statement=prep(s,
     "INSERT INTO chat_properties(chat,draft) VALUES(?,?) "
     "ON CONFLICT(chat) DO UPDATE SET draft=excluded.draft");
 if(statement){bind(statement,1,edit->chat);bind(statement,2,edit->draft);}
 return step(statement)&&sqlite3_changes(s->db)==1;
}

static J *edit_latest_message(dc_store *s,J *r){
 const char *parent=str(r,"chat"),*child=str(r,"child"),*expected=str(r,"sourceHash");
 J *sequence=get(r,"sequence");
 int64_t index=json_object_get_int64(sequence);
 if(!ident(parent)||!ident(child)||!expected||strlen(expected)!=64||
    !json_object_is_type(sequence,json_type_int)||index<0)return fail("invalid_request");
 sqlite3_stmt *query=prep(s,"SELECT state FROM chats WHERE id=?");
 if(query)bind(query,1,parent);
 const char *raw=query&&sqlite3_step(query)==SQLITE_ROW?(const char *)sqlite3_column_text(query,0):NULL;
 char snapshot_hash[65];
 J *snapshot=NULL;
 if(raw&&strlen(raw)<=8388608){
  dc_sha256(raw,strlen(raw),snapshot_hash);
  snapshot=dunlin_json_parse(raw,strlen(raw));
 }
 sqlite3_finalize(query);
 J *messages=get(snapshot,"messages"),*message=NULL;
 size_t cursor=json_object_is_type(messages,json_type_array)?json_object_array_length(messages):0;
 while(cursor){
  J *candidate=json_object_array_get_idx(messages,--cursor);
  const char *role=str(candidate,"role");
  if(role&&!strcmp(role,"user")&&!get(candidate,AH_STEP_INPUT_MESSAGE_KEY)){message=candidate;break;}
 }
 const char *draft=str(message,"_dunlin_display");
 if(!draft)draft=str(message,"content");
 char actual[65];
 if(!message||cursor!=(uint64_t)index||get(message,"_dunlin_reference")||
    get(message,"_dunlin_schedule")||get(message,"_dunlin_goal_round")||
    !text(draft,65536,0)){
  json_object_put(snapshot);
  return fail("edit_source_changed");
 }
 dc_sha256(draft,strlen(draft),actual);
 if(strcmp(actual,expected)){
  json_object_put(snapshot);
  return fail("edit_source_changed");
 }
 struct edited_turn edit={child,draft};
 J *result=dc_chat_fork(s,parent,child,snapshot_hash,index-1,DC_FORK_CLOSED,save_edited_turn_draft,&edit);
 json_object_put(snapshot);
 return result;
}
#if defined(__APPLE__) || defined(__linux__)
/* 归属、归档、重新绑定及同名会话重建都不会增加项目版本。
 * 等待事务期间不得把新增成员或已替换的会话纳入删除。 */
static J *project_removal_members(dc_store *s,const char *id){
 sqlite3_stmt *q=prep(s,
     "SELECT m.chat,json_array(m.archived,b.revision,c.updated,t.epoch) FROM chat_properties m "
     "LEFT JOIN chats c ON c.id=m.chat LEFT JOIN chat_workspace_bindings b ON b.chat=m.chat "
     "LEFT JOIN trace_chat_epochs t ON t.chat=m.chat WHERE m.project=? ORDER BY m.chat");
 if(!q)return NULL;
 bind(q,1,id);
 J *members=json_object_new_object();
 int rc=SQLITE_ERROR;
 while(members&&(rc=sqlite3_step(q))==SQLITE_ROW){
  const char *chat=(const char *)sqlite3_column_text(q,0),*version=(const char *)sqlite3_column_text(q,1);
  if(!ident(chat)||strlen(chat)!=(size_t)sqlite3_column_bytes(q,0)||!version)break;
  J *value=json_object_new_string(version);
  if(!value||json_object_object_add(members,chat,value)){json_object_put(value);break;}
 }
 sqlite3_finalize(q);
 if(rc!=SQLITE_DONE){json_object_put(members);return NULL;}
 return members;
}
static int project_work_pending(dc_store *s,const char *id){
 sqlite3_stmt *q=prep(s,
     "SELECT 1 FROM chat_properties m JOIN chats c ON m.chat=c.id WHERE m.project=?1 AND "
     "(m.active<>0 OR json_type(c.state,'$.pending') IS NOT NULL OR json_type(c.state,'$.sealed') IS NOT NULL "
     "OR json_type(c.state,'$." AH_PENDING_OPERATION_KEY "') IS NOT NULL OR json_type(c.state,'$.pending_arguments') IS NOT NULL "
     "OR json_type(c.state,'$.parallel_reads') IS NOT NULL) UNION ALL "
     "SELECT 1 FROM run_records r JOIN chat_properties m ON m.chat=r.chat "
     "WHERE m.project=?1 AND r.finished IS NULL UNION ALL "
     "SELECT 1 FROM grant_records g JOIN chat_properties m ON m.chat=g.chat "
     "WHERE m.project=?1 AND g.status IN('awaiting','issued_once') UNION ALL "
     "SELECT 1 FROM capability_leases l JOIN chat_properties m ON m.chat=l.chat "
     "WHERE m.project=?1 AND l.state IN('active','revoking') UNION ALL "
     "SELECT 1 FROM agent_jobs j JOIN chat_properties m ON m.chat=j.chat "
     "WHERE m.project=?1 AND j.state IN('queued','running','waiting','cancel_requested') LIMIT 1");
 if(!q)return 1;
 bind(q,1,id);
 int busy=sqlite3_step(q)!=SQLITE_DONE;
 sqlite3_finalize(q);
 return busy;
}
/* SQLite 触发器可以静默跳过个别删除。必须在提交前确认原成员已全部清除，
 * 否则连同引用、索引队列和归属一起回滚，禁止执行提交后的缓存清理。 */
static int project_removal_complete(dc_store *s,const char *id,J *members){
 sqlite3_stmt *q=prep(s,
     "SELECT 1 FROM json_each(?1) AS member WHERE "
     "EXISTS(SELECT 1 FROM chats WHERE id=member.key) OR "
     "EXISTS(SELECT 1 FROM chat_properties WHERE chat=member.key) OR "
     "EXISTS(SELECT 1 FROM chat_workspace_bindings WHERE chat=member.key) OR "
     "EXISTS(SELECT 1 FROM trace_chat_epochs WHERE chat=member.key) UNION ALL "
     "SELECT 1 FROM chat_properties WHERE project=?2 UNION ALL "
     "SELECT 1 FROM skill_bindings WHERE scope='project' AND scope_id=?2 UNION ALL "
     "SELECT 1 FROM project_reference_baselines WHERE project=?2 LIMIT 1");
 if(!q)return 0;
 const char *input=json_object_to_json_string_ext(members,JSON_C_TO_STRING_PLAIN);
 int ok=input&&sqlite3_bind_text(q,1,input,-1,SQLITE_STATIC)==SQLITE_OK&&
     sqlite3_bind_text(q,2,id,-1,SQLITE_STATIC)==SQLITE_OK&&sqlite3_step(q)==SQLITE_DONE;
 sqlite3_finalize(q);
 return ok;
}
#endif
static J *remove_project(dc_store *s,J *r){
 J *revision=get(r,"revision");
 if(!json_object_is_type(revision,json_type_int)||json_object_get_int64(revision)<1||
    json_object_get_uint64(revision)>INT64_MAX)return fail("invalid_remove_mode");
#if defined(__APPLE__) || defined(__linux__)
 const char *remove_mode=str(r,"mode");
 if(remove_mode&&!strcmp(remove_mode,"delete")){
  const char *id=str(r,"id"),*error="storage_error";
  if(!ident(id)||!json_object_get_boolean(get(r,"confirmed"))||
     !json_object_is_type(get(r,"confirmed"),json_type_boolean))return fail("invalid_remove_mode");
  J *members=project_removal_members(s,id);
  if(!members)return fail(error);
  void *scope=dc_extensions_scope_enter(s);
  if(!scope){json_object_put(members);return fail(error);}
#ifdef __APPLE__
  dc_chat_operation *claims=NULL;
  size_t claimed=0;
#endif
  J *deleted=NULL,*data=NULL,*ids=NULL;int committed=0;
  if(!dc_attachments_initialize(s,0)||!sql(s,"BEGIN IMMEDIATE"))goto cleanup;
  J *current=project(s,id);
  if(!current){error="project_not_found";goto rollback;}
  int matches=json_object_get_int64(get(current,"revision"))==json_object_get_int64(get(r,"revision"));
  json_object_put(current);
  if(!matches){error="revision_conflict";goto rollback;}
  if(active(s,id,NULL)||project_work_pending(s,id)){error="active_checkpoint";goto rollback;}
  J *checked=project_removal_members(s,id);
  if(!checked)goto rollback;
  matches=json_object_equal(members,checked);
  json_object_put(checked);
  if(!matches){error="revision_conflict";goto rollback;}
#ifdef __APPLE__
  /* 先占用全部成员再删第一行。占用失败立即回滚，不等待正在执行的会话。
   * 操作记录借用 members 的键，必须在释放成员快照之前全部归还。 */
  if(json_object_object_length(members)){
   claims=calloc((size_t)json_object_object_length(members),sizeof *claims);
   if(!claims)goto rollback;
   json_object_object_foreach(members,member,version){
    (void)version;
    if(!dc_chat_operation_begin(s,member,&claims[claimed])){error="active_checkpoint";goto rollback;}
    claimed++;
   }
  }
#endif
  deleted=dc_project_delete_chat_rows(s,id);
  if(!deleted)goto rollback;
  data=json_object_new_object();ids=json_object_new_array();
  if(!data||!ids)goto rollback;
  json_object_object_foreach(deleted,chat,trace){
   (void)trace;
   J *value=json_object_new_string(chat);
   if(!value||json_object_array_add(ids,value)){json_object_put(value);goto rollback;}
  }
  if(json_object_object_add(data,"deletedChats",ids))goto rollback;
  ids=NULL;
  const char *statements[]={"DELETE FROM skill_bindings WHERE scope='project' AND scope_id=?",
   "DELETE FROM project_reference_baselines WHERE project=?","DELETE FROM projects WHERE id=? AND revision=?"};
  for(size_t i=0;i<sizeof statements/sizeof *statements;i++){
   sqlite3_stmt *q=prep(s,statements[i]);
   if(q){bind(q,1,id);if(i==2)sqlite3_bind_int64(q,2,json_object_get_int64(get(r,"revision")));}
   if(!step(q)||(i==2&&sqlite3_changes(s->db)!=1))goto rollback;
  }
  if(!project_removal_complete(s,id,members))goto rollback;
  committed=dc_roots_commit(s);
  if(committed)dc_project_finish_chat_deletion(s,deleted);
  goto cleanup;
rollback:
  sql(s,"ROLLBACK");
cleanup:
#ifdef __APPLE__
  while(claimed)dc_chat_operation_end(s,&claims[--claimed]);
  free(claims);
#endif
  json_object_put(members);
  json_object_put(deleted);json_object_put(ids);
  dc_extensions_scope_leave(scope);
  if(committed)return reply(1,NULL,data);
  json_object_put(data);return fail(error);
 }
#endif
 const char *id=str(r,"id"),*mode=str(r,"mode");if(!ident(id)||!mode||(strcmp(mode,"keep")&&strcmp(mode,"archive")))return fail("invalid_remove_mode");
 if(!sql(s,"BEGIN IMMEDIATE"))return fail("storage_error");
 J *p=project(s,id);
 if(!p){sql(s,"ROLLBACK");return fail("project_not_found");}
 int matches=json_object_get_int64(get(p,"revision"))==json_object_get_int64(revision);
 json_object_put(p);
 if(!matches||active(s,id,NULL)){sql(s,"ROLLBACK");return fail(matches?"active_checkpoint":"revision_conflict");}
 sqlite3_stmt *q=prep(s,!strcmp(mode,"archive")?"UPDATE chat_properties SET project='',archived=1,project_explicit=1 WHERE project=?":"UPDATE chat_properties SET project='',project_explicit=1 WHERE project=?");if(q)bind(q,1,id);int ok=step(q);
 q=prep(s,"DELETE FROM skill_bindings WHERE scope='project' AND scope_id=?");if(q)bind(q,1,id);ok=step(q)&&ok;
 q=prep(s,"DELETE FROM project_reference_baselines WHERE project=?");if(q)bind(q,1,id);ok=step(q)&&ok;
 q=prep(s,"DELETE FROM projects WHERE id=?1 AND revision=?2 AND NOT EXISTS(SELECT 1 FROM chat_properties WHERE project=?1)");
 if(q){bind(q,1,id);sqlite3_bind_int64(q,2,json_object_get_int64(revision));}
 ok=step(q)&&ok&&sqlite3_changes(s->db)==1;
 if(!ok){sql(s,"ROLLBACK");return fail("storage_error");}return dc_roots_commit(s)?done():fail("storage_error");
}
static J *scoped_project(dc_store *s,J *r,const char **error){
 const char *id=str(r,"project");if(!ident(id)){*error="project_not_found";return NULL;}
 J *chat=NULL;int has_chat=json_object_object_get_ex(r,"chat",&chat);
 const char *chat_id=has_chat?str(r,"chat"):NULL;
 if(has_chat&&!ident(chat_id)){*error="invalid_chat_scope";return NULL;}
 J *p=has_chat?dc_chat_project(s,chat_id):project(s,id);
 if(!p||!str(p,"id")||strcmp(str(p,"id"),id)){json_object_put(p);*error=has_chat?"chat_project_mismatch":"project_not_found";return NULL;}
 return p;
}
J *dc_chat_metadata(dc_store *s,J *r){
 const char *id=str(r,"id");if(!ident(id)||!exists(s,"chats",id))return fail("chat_not_found");sqlite3_stmt *q=prep(s,"SELECT COALESCE(m.draft,''),COALESCE(" DC_CHAT_MODEL_ID ",'') FROM chats c LEFT JOIN chat_properties m ON m.chat=c.id " DC_ACTIVE_RUN_JOIN " WHERE c.id=?");if(!q)return fail("storage_error");bind(q,1,id);int row=sqlite3_step(q);if(row!=SQLITE_ROW){sqlite3_finalize(q);return fail("storage_error");}J *o=json_object_new_object();json_object_object_add(o,"draft",json_object_new_string((const char*)sqlite3_column_text(q,0)));json_object_object_add(o,"model",json_object_new_string((const char*)sqlite3_column_text(q,1)));sqlite3_finalize(q);return reply(1,NULL,o);
}
/* The inbox accepts an ID, not a model or workspace override. The owner
 * resolves the current binding and the executor checks it again before use. */
J *dc_native_followup_basis(dc_store *s,const char *id){
 if(!ident(id))return fail("chat_not_found");
 sqlite3_stmt *q=prep(s,"SELECT c.state,COALESCE(m.model,''),COALESCE(m.archived,0) FROM chats c LEFT JOIN chat_properties m ON m.chat=c.id WHERE c.id=?");
 if(!q)return fail("storage_error");
 bind(q,1,id);
 int row=sqlite3_step(q);
 if(row!=SQLITE_ROW){sqlite3_finalize(q);return fail(row==SQLITE_DONE?"chat_not_found":"storage_error");}
 const char *raw=(const char *)sqlite3_column_text(q,0),*model=(const char *)sqlite3_column_text(q,1);
 int n=sqlite3_column_bytes(q,0);
 J *checkpoint=raw&&n>0&&n<=4194304?dunlin_json_parse(raw,(size_t)n):NULL;
 J *cursor=get(checkpoint,"active"),*version=get(checkpoint,"version");
 int blocked=raw&&(!json_object_is_type(cursor,json_type_boolean)||json_object_get_boolean(cursor)||
     !json_object_is_type(version,json_type_int)||(json_object_get_int(version)!=1&&json_object_get_int(version)!=2)||
     get(checkpoint,"pending")||get(checkpoint,"sealed")||
     (json_object_get_int(get(checkpoint,"status"))==AH_UNKNOWN&&!json_object_get_boolean(get(checkpoint,"_dunlin_abandoned"))));
 json_object_put(checkpoint);
 if(blocked||sqlite3_column_int(q,2)||!ident(model)){sqlite3_finalize(q);return fail("chat_not_ready_for_followup");}
 char hash[65];dc_sha256(raw?raw:"null",raw?(size_t)n:4,hash);
 J *basis=json_object_new_object();
 json_object_object_add(basis,"model",json_object_new_string(model));
 sqlite3_finalize(q);
 J *workspace=dc_chat_workspace_view(s,id);
 if(!json_object_get_boolean(get(workspace,"available"))&&!dc_chat_workspace_unbound(workspace)){json_object_put(workspace);json_object_put(basis);return fail("chat_workspace_unavailable");}
 const char *project_id=str(workspace,"project");
 J *project=project_id&&*project_id?dc_chat_project(s,id):NULL;
 if(project_id&&*project_id&&!json_object_get_boolean(get(project,"available"))){
  json_object_put(project);json_object_put(workspace);json_object_put(basis);return fail("chat_project_unavailable");
 }
 json_object_object_add(basis,"project",json_object_new_string(project_id?project_id:""));
 json_object_object_add(basis,"state",json_object_new_string(hash));
 json_object_object_add(basis,"workspace",workspace);
 json_object_object_add(basis,"projectRevision",json_object_get(get(project,"revision")));
 json_object_put(project);
 const char *encoded=json_object_to_json_string_ext(basis,JSON_C_TO_STRING_PLAIN);
 dc_sha256(encoded,strlen(encoded),hash);
 json_object_object_del(basis,"state");
 json_object_object_del(basis,"workspace");
 json_object_object_del(basis,"projectRevision");
 json_object_object_add(basis,"basis",json_object_new_string(hash));
 return reply(1,NULL,basis);
}
/* Count exclusive payload bytes. SQLite pages, the search index and other shared
   stores cannot promise a corresponding reduction in the file's physical size. */
static J *chat_cleanup_preview(dc_store *s,const char *id){
 if(!ident(id))return fail("invalid_chat_id");
 sqlite3_stmt *q=prep(s,
  "SELECT length(CAST(COALESCE(c.state,'') AS BLOB))+length(CAST(p.draft AS BLOB)),"
  "(SELECT COALESCE(sum(b.bytes),0) FROM file_history_blobs b WHERE b.hash IN "
  "(SELECT before_hash FROM file_operations WHERE chat=?1 UNION SELECT after_hash FROM file_operations WHERE chat=?1) "
  "AND NOT EXISTS(SELECT 1 FROM file_operations o WHERE o.chat<>?1 AND (o.before_hash=b.hash OR o.after_hash=b.hash)) "
  "AND NOT EXISTS(SELECT 1 FROM file_stage_cleanup st WHERE st.after_hash=b.hash)),"
  "(SELECT count(*) FROM graph_nodes WHERE kind='memory' AND source_chat=?1 AND independent=0 AND state!='deleted'),"
  "(SELECT count(*) FROM graph_nodes WHERE kind='memory' AND source_chat=?1 AND independent=0 AND scope!='chat' AND state!='deleted'),"
  "CASE WHEN json_valid(c.state) THEN json_array_length(c.state,'$.messages') ELSE 0 END "
  "FROM chats c JOIN chat_properties p ON p.chat=c.id WHERE c.id=?1");
 if(q)bind(q,1,id);
 if(!q||sqlite3_step(q)!=SQLITE_ROW){sqlite3_finalize(q);return fail("chat_cleanup_preview_unavailable");}
 int64_t bytes=sqlite3_column_int64(q,0)+sqlite3_column_int64(q,1);
 J *data=json_object_new_object();
 json_object_object_add(data,"memories",json_object_new_int64(sqlite3_column_int64(q,2)));
 json_object_object_add(data,"preservable",json_object_new_int64(sqlite3_column_int64(q,3)));
 json_object_object_add(data,"messages",json_object_new_int64(sqlite3_column_int64(q,4)));
 sqlite3_finalize(q);
 if(s->attachments){
  q=prep(s,"WITH refs AS (SELECT sha,scope,owner FROM attachment_drafts UNION ALL SELECT sha,scope,owner FROM attachment_messages) "
    "SELECT COALESCE(sum(length(data)),0) FROM attachment_resources r WHERE sha IN(SELECT sha FROM refs WHERE scope=?2 AND owner=?1) "
    "AND NOT EXISTS(SELECT 1 FROM refs WHERE refs.sha=r.sha AND (refs.scope!=?2 OR refs.owner!=?1))");
  if(q){bind(q,1,id);sqlite3_bind_int(q,2,DL_ATTACHMENT_CHAT);}
  if(!q||sqlite3_step(q)!=SQLITE_ROW){sqlite3_finalize(q);json_object_put(data);return fail("attachment_storage_error");}
  bytes+=sqlite3_column_int64(q,0);sqlite3_finalize(q);
 }
 json_object_object_add(data,"exclusiveBytes",json_object_new_int64(bytes));return reply(1,NULL,data);
}
#ifdef __APPLE__
static J *review_cleanup(dc_store *s,const char *id){
 J *result=chat_cleanup_preview(s,id),*data=get(result,"data");
 if(!data)return result;
 cleanup_state policy=cleanup_policy(s,id);
 json_object_object_add(data,"canDelete",json_object_new_boolean(policy==CLEANUP_IDLE));
 json_object_object_add(data,"stoppedSchedule",json_object_new_boolean(policy==CLEANUP_STOPPED));
 if(policy==CLEANUP_STOPPED_TURN)json_object_object_add(data,"stoppedTurn",json_object_new_boolean(1));
 char stamp[65];
 if(!cleanup_stamp(s,id,data,stamp)){json_object_put(result);return fail("chat_cleanup_preview_unavailable");}
 json_object_object_add(data,"review",json_object_new_string(stamp));
 return result;
}
int dc_macos_cleanup_matches(dc_store *s,const char *id,const char *review,int stopped){
 if(!review)return !stopped&&cleanup_policy(s,id)==CLEANUP_IDLE;
 J *result=review_cleanup(s,id),*data=get(result,"data");
 const char *current=str(data,"review");
 int ok=current&&!strcmp(current,review)&&json_object_get_boolean(get(data,stopped==2?"stoppedTurn":stopped?"stoppedSchedule":"canDelete"));
 json_object_put(result);
 return ok;
}
#endif
/* 只读入口不能转发到可写分派。搜索索引由宿主按连接类型打开，
 * 不在预览期间创建、修复或补建索引。 */
static int workspace_preview_op(const char *op){
 return op&&(!strcmp(op,"files.references")||!strcmp(op,"files.list")||!strcmp(op,"files.read")||
     !strcmp(op,"chats.cleanup.preview")||!strcmp(op,"chats.search"));
}
J *dc_workspace_preview(dc_store *s,J *r){
 const char *op=json_object_is_type(r,json_type_object)?str(r,"op"):NULL;
 if(!s||!s->db||!workspace_preview_op(op))return fail("unsupported_read_view");
#ifdef __APPLE__
 if(!strcmp(op,"chats.cleanup.preview")&&json_object_get_boolean(get(r,"review")))return review_cleanup(s,str(r,"id"));
#endif
 if(!strcmp(op,"chats.cleanup.preview"))return chat_cleanup_preview(s,str(r,"id"));
 if(!strcmp(op,"chats.search")){
  const char *query=str(r,"query"),*project_id=str(r,"project");
  J *since=NULL;
  int scoped=json_object_object_get_ex(r,"project",NULL),dated=json_object_object_get_ex(r,"since",&since);
  if(json_object_object_length(r)!=2+scoped+dated||!text(query,512,0)||
     (scoped&&(!project_id||(*project_id&&!ident(project_id))))||
     (dated&&(!json_object_is_type(since,json_type_int)||json_object_get_int64(since)<0||
              json_object_get_uint64(since)>INT64_MAX)))return fail("invalid_request");
  char *raw=s->index?dc_search_filtered(s,query,project_id,dated?json_object_get_int64(since):0):NULL;
  J *hits=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
  dc_free(raw);
  if(!json_object_is_type(hits,json_type_array)){json_object_put(hits);return fail("search_unavailable");}
  return reply(1,NULL,hits);
 }
 const char *error=NULL;
 J *p=scoped_project(s,r,&error);
 if(!p)return fail(error);
 if(!strcmp(op,"files.references")){
  J *data=dc_project_reference_list(s,p);json_object_put(p);return data?reply(1,NULL,data):fail("storage_error");
 }
 if(!json_object_get_boolean(get(p,"available"))){json_object_put(p);return fail("project_unavailable");}
 J *value=dc_project_file_query_bound(str(p,"path"),str(p,"device"),str(p,"inode"),r);
 json_object_put(p);
 return value?reply(1,NULL,value):fail("unsafe_or_unreadable_path");
}
#ifdef __APPLE__
/* 仅核对刚确认的配置和待恢复回合。此回执不能代替用户确认，也不具备访问凭据库的能力。 */
static J *credential_maintenance(dc_store *s,J *r){
 const char *section=str(r,"section"),*id=str(r,"id"),*ref=str(r,"reference");
 J *revision=get(r,"revision");
 if(!ident(id)||!ident(ref)||!json_object_is_type(revision,json_type_int))
  return fail("configuration_invalid");
 const char *error=dc_identity_access_error(s,str(r,"principal"));
 if(error)return fail(error);
 J *query=json_object_new_object();
 if(!query)return fail("configuration_storage_error");
 json_object_object_add(query,"op",json_object_new_string("config.list"));
 J *listed=dc_config_request(s,query),*config=get(listed,"data"),*current=get(config,"revision");
 int owned=json_object_get_boolean(get(listed,"ok"))&&json_object_is_type(current,json_type_int)&&
  json_object_get_int64(current)==json_object_get_int64(revision)&&dc_credential_route_managed(config,section,id,ref);
 json_object_put(query);json_object_put(listed);
 if(!owned)return fail("credential_route_changed");
 J *pinned=dc_turn_credential_retained(s,r),*value=get(pinned,"data");
 int available=json_object_get_boolean(get(pinned,"ok"))&&json_object_is_type(value,json_type_boolean)&&
  !json_object_get_boolean(value);
 json_object_put(pinned);
 return available?done():fail("credential_retained_or_unavailable");
}
#endif
static J *request(dc_store *s,J *r){
 const char *op=str(r,"op");if(!op)return fail("invalid_request");
#ifdef __APPLE__
 if(!strcmp(op,"command.environment.status")){
  if(json_object_object_length(r)!=1)return fail("invalid_request");
  J *status=dc_workspace_command_environment_status(s);
  return status?reply(1,NULL,status):fail("command_environment_status_unavailable");
 }
#endif
 if(!strncmp(op,"plan.",5))return dc_plan_review_request(s,r);
 if(!strncmp(op,"goal.",5))return dc_goal_request(s,r,0);
 if(!strncmp(op,"schedule.",9))return dc_schedule_request(s,r);
 if(!strncmp(op,"permissions.",12))return dc_permissions_request(s,r);
 if(!strncmp(op,"agents.",7))return dc_agents_request(s,r);
 if(!strncmp(op,"recovery.",9))return dc_recovery_request(s,r);
 if(!strcmp(op,"helpers.pending"))return dc_helpers_pending(s);
#ifdef __APPLE__
 if(!strncmp(op,"remote_hosts.",13))return dc_remote_hosts_request(s,r);
 if(!strcmp(op,"config.turnCredential"))return dc_turn_credential_request(s,r);
 if(!strcmp(op,"config.credentialMaintenance"))return credential_maintenance(s,r);
#endif
#if defined(__APPLE__) || defined(__linux__)
 if(!strcmp(op,"config.credentialRetained"))return dc_turn_credential_retained(s,r);
#endif
 if(!strncmp(op,"config.",7))return dc_config_request(s,r);
 if(!strncmp(op,"mcp.",4))return dc_mcp_settings(s,r);
 if(!strncmp(op,"tools.",6))return dc_tool_records_request(s,r);
 if(!strncmp(op,"trace.",6))return dc_trajectory_request(s,r);
 if(!strncmp(op,"receipts.",9))return dc_file_history_request(s,r);
 if(!strncmp(op,"knowledge.",10)||!strncmp(op,"memory.",7)||!strncmp(op,"graph.",6))return dc_knowledge_request(s,r);
 if(!strncmp(op,"extensions.",11)||!strncmp(op,"compat.",7)||!strncmp(op,"python.",7))return dc_extensions_request(s,r,NULL);
 if(!strncmp(op,"catalog.",8))return dc_catalog_request(s,r,NULL);
 if(!strncmp(op,"skills.",7))return dc_skills_request(s,r);
 if(!strncmp(op,"grants.",7))return dc_grants_request(s,r);
 if(!strcmp(op,"context.preview"))return dc_budget_preview_request(s,r);
 if(!strncmp(op,"context.",8))return dc_compaction_request(s,r);
 if(!strncmp(op,"index.",6))return dc_index_request(s,r);
 if(!strcmp(op,"projects.list"))return dc_workspace_projects(s);
 if(!strcmp(op,"projects.create"))return save_project(s,r,1);
 if(!strcmp(op,"projects.update"))return save_project(s,r,0);
 if(!strcmp(op,"projects.remove"))return remove_project(s,r);
 if(workspace_preview_op(op))return dc_workspace_preview(s,r);
 if(!strcmp(op,"projects.expanded")){
  const char *id=str(r,"id");if(!ident(id)||!json_object_is_type(get(r,"value"),json_type_boolean))return fail("invalid_request");sqlite3_stmt *q=prep(s,"UPDATE projects SET expanded=? WHERE id=?");if(q){sqlite3_bind_int(q,1,json_object_get_boolean(get(r,"value")));bind(q,2,id);}return step(q)&&sqlite3_changes(s->db)==1?done():fail("project_not_found");
 }
 if(!strcmp(op,"chats.model.preview")||!strcmp(op,"chats.model.apply"))return dc_model_switch_request(s,r);
 if(!strncmp(op,"media.",6))return dc_media_request(s,r);
 if(!strncmp(op,"attachments.",12))return dc_attachments_request(s,r);
 if(!strncmp(op,"chats.workspace.",16))return dc_chat_workspace_request(s,r);
 if(!strcmp(op,"chats.update")){
#ifdef __APPLE__
  const char *field=str(r,"field"),*id=str(r,"id");
  if(field&&!strcmp(field,"archived")&&json_object_get_boolean(get(r,"value"))&&ident(id)){
   dc_chat_operation operation;
   if(!dc_chat_operation_begin(s,id,&operation))return fail("active_checkpoint");
   J *result=chat_update(s,r);
   dc_chat_operation_end(s,&operation);
   return result;
  }
#endif
  return chat_update(s,r);
 }
 if(!strcmp(op,"chat.editLatest"))return edit_latest_message(s,r);
 if(!strcmp(op,"chats.metadata"))return dc_chat_metadata(s,r);
 if(!strcmp(op,"context.usage"))return dc_context_usage_request(s,r);
 if(!strcmp(op,"native.followup.basis"))return dc_native_followup_basis(s,str(r,"chat"));
 if(!strcmp(op,"chat.outcomes")){J *v=dc_turn_feedback_request(s,r);return v?v:fail("invalid_request");}
 if(!strcmp(op,"chat.progress")){J *v=dc_task_progress_request(s,r);return v?v:fail("invalid_request");}
 return fail("unsupported_operation");
}
char *dc_workspace_request(dc_store *s,const char *raw){
 if(!s||!raw||strlen(raw)>8388608)return NULL;
 J *r=dunlin_json_parse(raw,strlen(raw));const char *op=str(r,"op");
 if(strlen(raw)>131072&&(!op||(strcmp(op,"config.preview")&&strcmp(op,"config.save")&&strcmp(op,"context.preview")))){json_object_put(r);return NULL;}
 J *out=json_object_is_type(r,json_type_object)?request(s,r):fail("invalid_json");
 char *text=out?strdup(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN)):NULL;json_object_put(out);json_object_put(r);return text;
}
