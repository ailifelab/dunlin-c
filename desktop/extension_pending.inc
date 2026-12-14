/* HTTP work can outlive a bridge call. Keep the original intent running until
 * an owner-bound terminal receipt or a confirmed disposal; never replay it. */
static int pending_finish_checked(dc_store *s,const char *handle,const char *status,const char *category,int running,char *original_out){
 if(!handle||!sqlite3_get_autocommit(s->db)||!sql(s,"BEGIN IMMEDIATE"))return 0;
 sqlite3_stmt *q=prep(s,"UPDATE extension_calls SET status=?1,finished=unixepoch(),failure_category=?3 WHERE status='running' AND id=(SELECT call FROM extension_requests WHERE id=?2 AND state='running')");
 if(q){bind(q,1,status);bind(q,2,handle);if(category)bind(q,3,category);else sqlite3_bind_null(q,3);}
 int ok=step(q),finished=ok&&sqlite3_changes(s->db)==1;
 ok=ok&&(!running||finished);
 if(ok){q=prep(s,"UPDATE extension_requests SET state=? WHERE id=? AND state='running'");if(q){bind(q,1,status);bind(q,2,handle);}ok=step(q)&&sqlite3_changes(s->db)==finished;}
 char original[65]="";
 if(ok){q=prep(s,"SELECT call FROM extension_requests WHERE id=?");if(q)bind(q,1,handle);int rc=q?sqlite3_step(q):SQLITE_ERROR;if(rc==SQLITE_ROW)snprintf(original,sizeof original,"%s",sqlite3_column_text(q,0));sqlite3_finalize(q);ok=rc==SQLITE_ROW&&dc_helpers_cancel_call(s,original);}
 if(!sql(s,ok?"COMMIT":"ROLLBACK")){sql(s,"ROLLBACK");ok=0;}
 if(ok&&finished&&original_out)memcpy(original_out,original,sizeof original);
 return ok;
}
static int pending_finish(dc_store *s,const char *handle,const char *status,const char *category,char original[65]){return pending_finish_checked(s,handle,status,category,0,original);}
static int pending_close(dc_store *s,const char *source,const char *package,const char *instance,const char *surface,const char *status){
 if(!instance||!*instance)return 1;
 sqlite3_stmt *q=prep(s,"SELECT id FROM extension_requests WHERE source=?1 AND package=?2 AND instance=?3 AND state='running' AND (?4 IS NULL OR surface=?4)");
 if(q){bind(q,1,source);bind(q,2,package);bind(q,3,instance);if(surface)bind(q,4,surface);else sqlite3_bind_null(q,4);}
 J *ids=json_object_new_array();int rc=SQLITE_ERROR;
 while(ids&&q&&(rc=sqlite3_step(q))==SQLITE_ROW)json_object_array_add(ids,json_object_new_string((const char*)sqlite3_column_text(q,0)));
 sqlite3_finalize(q);int ok=ids&&rc==SQLITE_DONE;
 for(size_t i=0;ok&&i<json_object_array_length(ids);i++)ok=pending_finish_checked(s,json_object_get_string(json_object_array_get_idx(ids,i)),status,NULL,1,NULL);
 json_object_put(ids);return ok;
}
static J *pending_worker_observe(dc_worker *worker,const char *identity,const char *handle,const char *surface){
 J *params=json_object_new_object();
 if(!params)return NULL;
 json_object_object_add(params,"plugin",json_object_new_string(identity));
 json_object_object_add(params,"id",json_object_new_string(handle));
 json_object_object_add(params,"_surface",json_object_new_string(surface));
 /* Private metadata only. Do not expose a callback context or read payloads. */
 char *raw=dc_worker_call(worker,"plugins.http.observe",json_object_to_json_string_ext(params,JSON_C_TO_STRING_PLAIN),NULL);
 J *result=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
 dc_free(raw);json_object_put(params);
 return result;
}
/* Settle the original store's known receipts before its active runtime is
 * disposed. Never publish response content or promote a job during teardown. */
static int pending_harvest(dc_store *s,dc_worker *worker,J *active,const char *surface){
 if(!eq(str(active,"host"),"node-dsh")||!dc_worker_alive(worker))return 1;
 const char *source=str(active,"source"),*package=str(active,"package"),*version=str(active,"version"),*instance=str(active,"instance");
 if(!source||!package||!version||!instance||!*instance||!sqlite3_get_autocommit(s->db))return 0;
 sqlite3_stmt *q=prep(s,
  "SELECT r.id,r.surface FROM extension_requests r JOIN extension_calls c ON c.id=r.call "
  "JOIN extension_native_scopes n ON n.call=c.id AND n.instance=r.instance AND n.chat=r.chat AND n.surface=r.surface "
  "WHERE r.source=?1 AND r.package=?2 AND r.version=?3 AND r.instance=?4 AND (?5 IS NULL OR r.surface=?5) "
  "AND r.state='running' AND c.status='running' AND c.source=r.source AND c.package=r.package AND c.version=r.version "
  "AND c.method IN('http','http.upload.commit') AND length(c.args_hash)=64 AND c.args_hash NOT GLOB '*[^0-9a-f]*' ORDER BY r.id");
 if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);bind(q,4,instance);if(surface)bind(q,5,surface);else sqlite3_bind_null(q,5);}
 J *rows=json_object_new_array();int rc=SQLITE_ERROR;
 while(rows&&q&&(rc=sqlite3_step(q))==SQLITE_ROW){
  J *row=json_object_new_object();
  if(!row){rc=SQLITE_NOMEM;break;}
  json_object_object_add(row,"id",json_object_new_string((const char*)sqlite3_column_text(q,0)));
  json_object_object_add(row,"surface",json_object_new_string((const char*)sqlite3_column_text(q,1)));
  json_object_array_add(rows,row);
 }
 sqlite3_finalize(q);
 int ok=rows&&rc==SQLITE_DONE;
 char identity[65];package_identity(source,package,identity);
 for(size_t i=0;ok&&i<json_object_array_length(rows);i++){
  J *row=json_object_array_get_idx(rows,i);
  const char *handle=str(row,"id"),*owner_surface=str(row,"surface"),*status="unknown";
  if(!id(handle)||!owner_surface||strlen(owner_surface)>128){ok=0;break;}
  J *result=pending_worker_observe(worker,identity,handle,owner_surface);
  J *data=get(result,"data");
  const char *observed=str(data,"state"),*category=NULL;
  if(json_object_get_boolean(get(result,"ok"))&&
     (eq(observed,"reported")||eq(observed,"reported_failure")||eq(observed,"cancelled_effects_possible"))){
   status=observed;
   if(eq(status,"cancelled_effects_possible"))category="cancelled";
   else category=ordinary_failure_category(str(data,"failureCategory"));
  }
  ok=pending_finish_checked(s,handle,status,category,1,NULL);
  json_object_put(result);
 }
 json_object_put(rows);
 return ok;
}
static int pending_begin(dc_store *s,J *r,J *active,const char *version,const char *call,const char *handle){
 J *args=get(r,"arguments");const char *surface=str(args,"_surface");
 if(!id(handle)||(surface&&strlen(surface)>128))return 0;
 const char *url=str(args,"url"),*cid=NULL;
 if(eq(str(r,"package"),"dsh-project-manager")&&(eq(url,"/_dsh/dsh-project-manager/api/session/bind")||eq(url,"/_dsh/dsh-project-manager/session/bind")))cid=str(get(args,"body"),"sessionId");
 sqlite3_stmt *q=prep(s,"INSERT INTO extension_requests(id,call,source,package,version,instance,surface,chat,native_session) VALUES(?,?,?,?,?,?,?,?,?)");
 if(q){const char *values[]={handle,call,str(r,"source"),str(r,"package"),version,str(active,"instance"),surface,str(r,"chat"),cid};for(int i=0;i<9;i++)bind(q,i+1,values[i]);}return step(q);
}
static int pending_receipt(dc_store *s,const char *handle,J *response){
 sqlite3_stmt *receipt=prep(s,"SELECT call FROM extension_requests WHERE id=?");if(receipt)bind(receipt,1,handle);char original[65]="";int row=receipt?sqlite3_step(receipt):SQLITE_ERROR;if(row==SQLITE_ROW)snprintf(original,sizeof original,"%s",sqlite3_column_text(receipt,0));sqlite3_finalize(receipt);if(row!=SQLITE_ROW||!native_jobs_receipt(s,original,response))return 0;
 const char *title=str(get(response,"body"),"title");if(!title||!json_object_get_boolean(get(get(response,"body"),"ok")))return 1;
 sqlite3_stmt *q=prep(s,"SELECT native_session FROM extension_requests WHERE id=? AND state='running'");if(q)bind(q,1,handle);char cid[257]="";int rc=q?sqlite3_step(q):SQLITE_ERROR;if(rc==SQLITE_ROW)snprintf(cid,sizeof cid,"%s",sqlite3_column_text(q,0));sqlite3_finalize(q);return rc==SQLITE_DONE||(rc==SQLITE_ROW&&(!*cid||dc_rename_chat(s,cid,title)));
}
static int pending_owned(dc_store *s,J *r,J *active){
 J *args=get(r,"arguments");if(!id(str(args,"id")))return 0;
 sqlite3_stmt *q=prep(s,"SELECT 1 FROM extension_requests WHERE id=? AND source=? AND package=? AND version=? AND instance=? AND surface=? AND chat=? AND state<>'unknown'");
 if(q){const char *v[]={str(args,"id"),str(r,"source"),str(r,"package"),str(active,"version"),str(active,"instance"),str(args,"_surface"),str(r,"chat")};for(int i=0;i<7;i++)bind(q,i+1,v[i]);}
 int ok=q&&sqlite3_step(q)==SQLITE_ROW;sqlite3_finalize(q);return ok;
}
static int chat_busy_unlocked(dc_store *s,const char *chat){
 extension_state *e=s->extensions;if(e&&dl_terminal_chat_busy(e->terminals,chat))return 1;
 sqlite3_stmt *q=prep(s,e?"SELECT 1 FROM extension_requests WHERE chat=?1 AND state='running' LIMIT 1":"SELECT 1 FROM extension_requests WHERE chat=?1 AND state='running' UNION ALL SELECT 1 FROM extension_terminal_owners WHERE chat=?1 AND state='running' LIMIT 1");if(q)bind(q,1,chat);int rc=q?sqlite3_step(q):SQLITE_ERROR;sqlite3_finalize(q);return rc!=SQLITE_DONE;
}

static int chat_busy_with_helpers(dc_store *s,const char *chat){
 return dc_helpers_chat_busy(s,chat)||chat_busy_unlocked(s,chat);
}

int dc_extensions_chat_busy(dc_store *s,const char *chat){if(s&&s->lock<0)return chat_busy_with_helpers(s,chat);void *scope=dc_extensions_scope_enter(s);if(!scope)return 1;int out=chat_busy_with_helpers(s,chat);dc_extensions_scope_leave(scope);return out;}
#ifdef __APPLE__
/* Called only under the deletion transaction and extension scope. */
int dc_extensions_chat_executing(dc_store *s,const char *chat){
 return dc_helpers_chat_executing(s,chat)||chat_busy_unlocked(s,chat);
}
#endif

int dc_extensions_forget_chat(dc_store *s,const char *chat){void *scope=dc_extensions_scope_enter(s);if(!scope)return 0;extension_state *e=scope;int ok=dl_terminal_forget_chat(e->terminals,chat);dc_extensions_scope_leave(scope);return ok;}
