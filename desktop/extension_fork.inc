#include "session_outcomes.h"
#include "goal.h"
#ifdef __APPLE__
#include "permissions.h"
#endif
static int active_fork_prefix(J *state,J *messages,size_t *cut){
 if(!json_object_get_boolean(get(state,"active")))return 0;
 /* The C source appends one turn-opening user message. Inbox step
  * admissions are separately marked and do not start another turn. */
 for(size_t i=*cut;i>0;i--){
  J *message=json_object_array_get_idx(messages,i-1);
  if(eq(str(message,"role"),"user")&&!get(message,AH_STEP_INPUT_MESSAGE_KEY)){
   *cut=i-1;
   return 1;
  }
 }
 return 0;
}
/* 父会话可能独立换过目录，也可能在项目目录中明确脱离项目。
 * 子会话有自己的绑定版本，路径、目录身份和项目版本都须与父会话一致。 */
static int closed_fork_matches(dc_store *s,const char *parent,const char *child,J *binding){
 J *current=dc_chat_workspace_view(s,parent);
 int ok=current&&json_object_equal(current,binding);
 json_object_put(current);
 if(!ok||!child)return ok;
 J *copy=dc_chat_workspace_view(s,child);
 const char *fields[]={"path","device","inode","project","projectRevision","available"};
 ok=copy&&(json_object_get_boolean(get(copy,"available"))||dc_chat_workspace_unbound(copy));
 for(size_t i=0;ok&&i<sizeof fields/sizeof *fields;i++)
  ok=json_object_equal(get(copy,fields[i]),get(binding,fields[i]));
 json_object_put(copy);
 return ok;
}
static J *fork_bound_chat(dc_store *s,const char *parent,const char *requested,const char *expected,int64_t through,
 dc_fork_mode mode,int (*publish)(dc_store *,void *),void *user,J *binding){
 sqlite3_stmt *q=prep(s,"SELECT state,title,workspace FROM chats WHERE id=?");if(q)bind(q,1,parent);J *original=NULL;int stored=0;char *title=NULL,*path=NULL;char observed[65]="";
 if(q&&sqlite3_step(q)==SQLITE_ROW){const char *raw=(const char*)sqlite3_column_text(q,0);stored=raw!=NULL;const char *snapshot=raw?raw:"{\"version\":1,\"messages\":[],\"active\":false,\"rounds\":0}";dc_sha256(snapshot,strlen(snapshot),observed);if(expected&&!eq(expected,observed)){sqlite3_finalize(q);return fail("native_fork_source_changed");}if(raw&&strlen(raw)<=8388608)original=dunlin_json_parse(raw,strlen(raw));title=strdup((const char*)sqlite3_column_text(q,1));path=strdup((const char*)sqlite3_column_text(q,2));}sqlite3_finalize(q);

 J *messages=get(original,"messages");if((stored&&!original)||(original&&(!json_object_is_type(messages,json_type_array)||(json_object_get_int(get(original,"version"))!=1&&json_object_get_int(get(original,"version"))!=2)||!json_object_is_type(get(original,"active"),json_type_boolean)||!json_object_is_type(get(original,"rounds"),json_type_int)||json_object_get_int64(get(original,"rounds"))<0||!json_object_is_type(get(original,"version"),json_type_int)))){json_object_put(original);free(title);free(path);return fail("native_fork_history_invalid");}
 int available=json_object_get_boolean(get(binding,"available"))||
     (mode!=DC_FORK_EXTENSION&&dc_chat_workspace_unbound(binding));
 if(!path||!title||!available){json_object_put(original);free(title);free(path);return fail("native_fork_workspace_unavailable");}
 size_t cut=messages?json_object_array_length(messages):0;
 if(mode==DC_FORK_CLOSED&&(!cut||get(original,"pending")||get(original,"sealed")||
    get(original,AH_PENDING_OPERATION_KEY)||get(original,"pending_arguments")||get(original,"parallel_reads")||
    json_object_get_boolean(get(original,"active")))){
  json_object_put(original);free(title);free(path);return fail("agent_fork_history_not_closed");
 }
 int active_prefix=mode==DC_FORK_ACTIVE_PREFIX||mode==DC_FORK_ACTIVE_ORDINARY;
 if(active_prefix&&!active_fork_prefix(original,messages,&cut)){
  json_object_put(original);free(title);free(path);return fail("agent_fork_active_boundary_missing");
 }
 size_t requested_cut=cut;
 if(through != -2){
  if(through < -1 || (through>=0 && (uint64_t)through>=cut)){json_object_put(original);free(title);free(path);return fail("native_replay_boundary_invalid");}
  size_t boundary=(size_t)(through+1);
  if((boundary<cut && boundary && (!eq(str(json_object_array_get_idx(messages,boundary),"role"),"user")||get(json_object_array_get_idx(messages,boundary),AH_STEP_INPUT_MESSAGE_KEY))) || (boundary==cut && cut && json_object_get_boolean(get(original,"active")))){json_object_put(original);free(title);free(path);return fail("native_replay_boundary_invalid");}
  cut=requested_cut=boundary;
 }
 for(size_t i=0;i<cut;i++){
  J *message=json_object_array_get_idx(messages,i),*calls=get(message,"tool_calls");
  if(!json_object_is_type(message,json_type_object)||!str(message,"role")){cut=0;available=0;break;}
  if(calls){if(!json_object_is_type(calls,json_type_array)){available=0;break;}size_t n=json_object_array_length(calls);for(size_t k=0;k<n;k++){J *result=i+1+k<cut?json_object_array_get_idx(messages,i+1+k):NULL;if(!eq(str(result,"role"),"tool")||!eq(str(result,"tool_call_id"),str(json_object_array_get_idx(calls,k),"id"))){if(!json_object_get_boolean(get(original,"active")))available=0;cut=i;break;}}}
 }
 if(!available || ((through != -2 || active_prefix) && cut != requested_cut)){json_object_put(original);free(title);free(path);return fail("native_fork_history_invalid");}
 J *next=json_object_new_object(),*prefix=json_object_new_array();json_object_object_add(next,"version",json_object_new_int(1));json_object_object_add(next,"messages",prefix);json_object_object_add(next,"active",json_object_new_boolean(0));json_object_object_add(next,"rounds",json_object_new_int(0));
 for(size_t i=0;i<cut;i++){
  J *message=json_object_array_get_idx(messages,i);
  J *copy=NULL;
  if(mode!=DC_FORK_EXTENSION){
   if(json_object_deep_copy(message,&copy,NULL)){json_object_put(next);json_object_put(original);free(title);free(path);return fail("native_fork_history_invalid");}
   /* A new scheduled branch starts its own provider request series. */
   json_object_object_del(copy,"_dunlin_provider");
   json_object_object_del(copy,DC_NATIVE_RESUME_DIGEST);
   json_object_object_del(copy,DC_NATIVE_PROJECTION_DIGEST);
   json_object_object_del(copy,"reasoning_content");
  }else copy=json_object_get(message);
  if(json_object_array_add(prefix,copy)){json_object_put(copy);json_object_put(next);json_object_put(original);free(title);free(path);return fail("native_fork_history_invalid");}
 }
 J *outcomes=dc_outcomes_copy(original,cut);if(!outcomes){json_object_put(original);json_object_put(next);free(title);free(path);return fail("native_fork_outcomes_invalid");}if(json_object_array_length(outcomes))json_object_object_add(next,"_dunlin_turn_outcomes",outcomes);else json_object_put(outcomes);
 char hash[65];const char *raw=json_object_to_json_string_ext(prefix,JSON_C_TO_STRING_PLAIN);dc_sha256(raw,strlen(raw),hash);
 char child[65]="";if(requested)snprintf(child,sizeof child,"%s",requested);else{q=prep(s,"SELECT lower(hex(randomblob(16)))");if(q&&sqlite3_step(q)==SQLITE_ROW)snprintf(child,sizeof child,"%s",sqlite3_column_text(q,0));sqlite3_finalize(q);}
 int full_prefix=through==-2&&cut==(messages?json_object_array_length(messages):0);
 char label[512];snprintf(label,sizeof label,"%s · 分支",title);free(title);json_object_put(original);
 /* An ordinary live fork reuses the already registered source root. Do not
  * wait for a tool snapshot held by a different run on the concurrent path. */
 char canonical[4096];struct root_lease *reservation=mode!=DC_FORK_ACTIVE_ORDINARY&&
     realpath(path,canonical)?dc_root_reserve(canonical):NULL;
 const char *error="native_fork_storage_failed";
 int began=*child&&sql(s,"BEGIN IMMEDIATE"),ok=began;
 if(ok){
  q=prep(s,"SELECT state,workspace FROM chats WHERE id=?");if(q)bind(q,1,parent);
  ok=q&&sqlite3_step(q)==SQLITE_ROW&&eq(path,(const char*)sqlite3_column_text(q,1));
  if(ok){
   const char *saved=(const char*)sqlite3_column_text(q,0);
   const char *snapshot=saved?saved:"{\"version\":1,\"messages\":[],\"active\":false,\"rounds\":0}";
   char verify[65];dc_sha256(snapshot,strlen(snapshot),verify);ok=eq(observed,verify);
  }
  sqlite3_finalize(q);
  if(!ok)error="native_fork_source_changed";
 }
 if(ok&&mode==DC_FORK_CLOSED){
  if(!closed_fork_matches(s,parent,NULL,binding)){
   ok=0;error="native_fork_source_changed";
  }else{
   /* 在插入聊天的默认归属触发器之前确定父归属。同一事务失败时一并撤销。
    * 只继承模型及归属，不带入父草稿、置顶、归档或执行状态。 */
   q=prep(s,"INSERT INTO chat_properties(chat,model,project,project_explicit) "
       "SELECT ?,model,project,project_explicit FROM chat_properties WHERE chat=? "
       "AND (project='' OR EXISTS(SELECT 1 FROM projects WHERE id=chat_properties.project))");
   if(q){bind(q,1,child);bind(q,2,parent);}
   ok=step(q)&&sqlite3_changes(s->db)==1;
  }
 }
 if(ok)ok=dc_insert_chat(s,child,label,reservation?canonical:path);
#ifdef __APPLE__
 if(ok){
  dunlin_permission_mode inherited;
  ok=dc_permissions_mode(s,parent,&inherited);
  if(ok){
   q=prep(s,"INSERT INTO chat_permission_modes(chat,mode) VALUES(?,?)");
   if(q){bind(q,1,child);bind(q,2,dunlin_permission_mode_name(inherited));}
   ok=step(q)&&sqlite3_changes(s->db)==1;
  }
 }
#endif
 free(path);
 if(ok){
  q=prep(s,"UPDATE chats SET state=? WHERE id=?");
  if(q){bind(q,1,json_object_to_json_string_ext(next,JSON_C_TO_STRING_PLAIN));bind(q,2,child);}
  ok=step(q)&&sqlite3_changes(s->db)==1;
 }
 if(ok){
  q=prep(s,"INSERT INTO extension_forks(chat,parent,through,source_hash) VALUES(?,?,?,?)");
  if(q){bind(q,1,child);bind(q,2,parent);sqlite3_bind_int64(q,3,(sqlite3_int64)cut-1);bind(q,4,hash);}
  ok=step(q)&&sqlite3_changes(s->db)==1;
 }
 if(ok&&mode!=DC_FORK_CLOSED){q=prep(s,"INSERT INTO chat_properties(chat,model) SELECT ?,COALESCE(model,'') FROM chat_properties WHERE chat=? ON CONFLICT(chat) DO UPDATE SET model=excluded.model");if(q){bind(q,1,child);bind(q,2,parent);}ok=step(q);}
 if(ok&&s->attachments){q=prep(s,"INSERT INTO attachment_messages(scope,owner,seq,id,sha,name,kind,source_hash) SELECT scope,?,seq,id,sha,name,kind,source_hash FROM attachment_messages WHERE scope=1 AND owner=? AND seq<?");if(q){bind(q,1,child);bind(q,2,parent);sqlite3_bind_int64(q,3,(sqlite3_int64)cut);}ok=step(q);}
 if(ok){
  char *display=dc_messages(s,child);J *rows=display?dunlin_json_parse(display,strlen(display)):NULL;free(display);if(!json_object_is_type(rows,json_type_array))ok=0;
  for(size_t i=0;ok&&i<json_object_array_length(rows);i++){J *m=json_object_array_get_idx(rows,i);const char *text=str(m,"content");if(!text)continue;q=prep(s,"INSERT INTO index_jobs(chat,seq,text) VALUES(?,?,?)");if(q){bind(q,1,child);sqlite3_bind_int64(q,2,json_object_get_int64(get(m,"sequence")));bind(q,3,text);}ok=step(q);}json_object_put(rows);
 }
 if(ok)ok=dc_plan_fork(s,parent,child,cut,full_prefix);
 if(ok)ok=dc_goal_fork(s,parent,child,cut);
 if(ok&&publish)ok=publish(s,user);
 if(ok&&mode==DC_FORK_CLOSED&&!closed_fork_matches(s,parent,child,binding)){
  ok=0;error="native_fork_source_changed";
 }
 if(ok)ok=dc_roots_commit_reserved(s,&reservation);else if(began)sql(s,"ROLLBACK");
 dc_root_unreserve(reservation);
 if(!ok){json_object_put(next);return fail(error);}json_object_put(next);
 J *out=json_object_new_object();json_object_object_add(out,"id",json_object_new_string(child));json_object_object_add(out,"parentId",json_object_new_string(parent));json_object_object_add(out,"through",json_object_new_int64((sqlite3_int64)cut-1));json_object_object_add(out,"sourceHash",json_object_new_string(hash));return reply(1,NULL,out);
}

/* 绑定快照跨越根目录等待和事务。原始消息只复制已提交的前缀，不继承执行租约。 */
J *dc_chat_fork(dc_store *s,const char *parent,const char *requested,const char *expected,int64_t through,
 dc_fork_mode mode,int (*publish)(dc_store *,void *),void *user){
 if(!id(parent)||(requested&&(!*requested||strlen(requested)>64||strspn(requested,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=strlen(requested))))return fail("invalid_native_parent");
 J *binding=dc_chat_workspace_view(s,parent);
 J *result=fork_bound_chat(s,parent,requested,expected,through,mode,publish,user,binding);
 json_object_put(binding);
 return result;
}

static J *client_fork_as(dc_store *s,J *r,const char *requested,const char *expected,int64_t through){
 J *args=get(r,"arguments");const char *parent=str(args,"sessionId");if(!parent)parent=str(args,"id");
 return dc_chat_fork(s,parent,requested,expected,through,DC_FORK_EXTENSION,NULL,NULL);
}
static J *client_fork(dc_store *s,J *r){return client_fork_as(s,r,NULL,NULL,-2);}
