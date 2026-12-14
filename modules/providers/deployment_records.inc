/* User-reviewed declarations and observed service facts have separate authority.
 * This adapter has no RPC operation that can establish a confirmation. */
static int deployment_schema(dc_store *s){
 return sql(s,"CREATE TABLE IF NOT EXISTS configuration_model_deployments("
  "model TEXT PRIMARY KEY,record TEXT NOT NULL,fingerprint TEXT NOT NULL,"
  "invalidated INTEGER NOT NULL DEFAULT 0 CHECK(invalidated IN(0,1)))");
}
static int deployment_table(dc_store *s,const char *name,int *exists){
 sqlite3_stmt *q=prep(s,"SELECT 1 FROM sqlite_master WHERE type='table' AND name=?");
 if(!q)return 0;bind_text(q,1,name);int rc=sqlite3_step(q);sqlite3_finalize(q);
 *exists=rc==SQLITE_ROW;return rc==SQLITE_ROW||rc==SQLITE_DONE;
}
static int deployment_same_revision(const char *a,const char *b){return !strcmp(a?a:"",b?b:"");}
/* Keep borrowed version strings alive through *record. Missing/invalidated or
 * differently bound service facts mean unknown, never a guessed revision. */
static int deployment_service(dc_store *s,J *model,J **record,dc_model_capabilities_facts *facts){
 *record=NULL;*facts=(dc_model_capabilities_facts){0};int exists;
 if(!deployment_table(s,"configuration_model_capabilities",&exists))return 0;if(!exists)return 1;
 sqlite3_stmt *q=prep(s,"SELECT record,fingerprint,invalidated FROM configuration_model_capabilities WHERE model=?");
 if(!q)return 0;bind_text(q,1,text(model,"id"));int rc=sqlite3_step(q),ok=rc==SQLITE_DONE;
 if(rc==SQLITE_ROW){
  int flag=sqlite3_column_int(q,2);
  if(sqlite3_column_type(q,2)!=SQLITE_INTEGER||(flag!=0&&flag!=1))ok=0;
  else if(flag)ok=1;
  else{
   const char *encoded=(const char*)sqlite3_column_text(q,0),*stamp=(const char*)sqlite3_column_text(q,1);
   J *value=encoded?dunlin_json_parse(encoded,(size_t)sqlite3_column_bytes(q,0)):NULL;
   char route[65],protocol[96],fingerprint[65];dc_model_capabilities_binding binding;
   if(value&&capability_binding(model,&binding,route,protocol)){
    dc_model_capabilities_facts read;
    if(!dc_model_capabilities_decode(value,&binding,&read))ok=1;
    else if(read.source.kind==DC_MODEL_CAPABILITIES_SERVICE_REPORTED&&
      dc_model_capabilities_fingerprint(value,&binding,fingerprint)&&stamp&&
      sqlite3_column_type(q,1)==SQLITE_TEXT&&sqlite3_column_bytes(q,1)==64&&strlen(stamp)==64&&!strcmp(stamp,fingerprint)){
     *record=value;value=NULL;*facts=read;ok=1;
    }
   }
   json_object_put(value);
  }
 }
 sqlite3_finalize(q);return ok;
}
static int deployment_matches(dc_store *s,J *model,J *record,dc_model_capabilities_facts *facts,int *matches){
 *matches=0;char route[65],protocol[96];dc_model_capabilities_binding binding;
 if(!capability_binding(model,&binding,route,protocol))return 0;
 if(!dc_model_capabilities_decode(record,&binding,facts)||facts->source.kind!=DC_MODEL_CAPABILITIES_DEPLOYMENT_CONFIRMED)return 1;
 if(facts->input_limit||facts->input_modalities||
    facts->context_limit!=(uint64_t)json_object_get_int64(get(model,"deploymentLimit"))||
    facts->output_limit!=(uint64_t)json_object_get_int64(get(model,"outputLimit")))return 1;
 J *service=NULL;dc_model_capabilities_facts current;
 if(!deployment_service(s,model,&service,&current))return 0;
 *matches=deployment_same_revision(facts->model_revision,current.model_revision)&&
  deployment_same_revision(facts->tokenizer_revision,current.tokenizer_revision);
 json_object_put(service);return 1;
}
static int deployment_views(dc_store *s,J *models){
 int exists;if(!deployment_table(s,"configuration_model_deployments",&exists))return 0;if(!exists)return 1;
 sqlite3_stmt *q=prep(s,"SELECT record,fingerprint,invalidated FROM configuration_model_deployments WHERE model=?");if(!q)return 0;
 int ok=1;
 for(size_t i=0;ok&&i<json_object_array_length(models);i++){
  J *model=json_object_array_get_idx(models,i);sqlite3_reset(q);sqlite3_clear_bindings(q);bind_text(q,1,text(model,"id"));
  int rc=sqlite3_step(q);if(rc==SQLITE_DONE)continue;if(rc!=SQLITE_ROW){ok=0;break;}
  int flag=sqlite3_column_int(q,2);if(sqlite3_column_type(q,2)!=SQLITE_INTEGER||(flag!=0&&flag!=1)){ok=0;break;}
  if(flag){ok=capability_text(model,"deploymentCapabilityIssue","deployment_confirmation_invalidated");continue;}
  const char *encoded=(const char*)sqlite3_column_text(q,0),*stamp=(const char*)sqlite3_column_text(q,1);
  J *record=encoded?dunlin_json_parse(encoded,(size_t)sqlite3_column_bytes(q,0)):NULL;
  if(!record){ok=0;break;}
  dc_model_capabilities_facts facts;int matches;
  if(!deployment_matches(s,model,record,&facts,&matches)){json_object_put(record);ok=0;break;}
  if(matches){
   char route[65],protocol[96],fingerprint[65];dc_model_capabilities_binding binding;
   if(!capability_binding(model,&binding,route,protocol)||!dc_model_capabilities_fingerprint(record,&binding,fingerprint)){
    json_object_put(record);ok=0;break;
   }
   matches=stamp&&sqlite3_column_type(q,1)==SQLITE_TEXT&&sqlite3_column_bytes(q,1)==64&&strlen(stamp)==64&&!strcmp(stamp,fingerprint);
   if(matches){ok=capability_value(model,"deploymentCapabilitiesRecord",record)&&capability_text(model,"deploymentCapabilitiesRevision",fingerprint);record=NULL;}
  }
  json_object_put(record);
  if(ok&&!matches)ok=capability_text(model,"deploymentCapabilityIssue","deployment_confirmation_changed");
 }
 sqlite3_finalize(q);return ok;
}
static int deployment_remove_orphans(dc_store *s,J *models){
 sqlite3_stmt *q=prep(s,"DELETE FROM configuration_model_deployments WHERE model NOT IN(SELECT json_extract(value,'$.id') FROM json_each(?))");
 if(q)bind_text(q,1,raw(models));if(!done(q))return 0;
 q=prep(s,"SELECT model,record FROM configuration_model_deployments WHERE invalidated=0");if(!q)return 0;
 int rc,ok=1;
 while(ok&&(rc=sqlite3_step(q))==SQLITE_ROW){
  const char *id=(const char*)sqlite3_column_text(q,0),*encoded=(const char*)sqlite3_column_text(q,1);
  J *record=encoded?dunlin_json_parse(encoded,(size_t)sqlite3_column_bytes(q,1)):NULL,*model=id?find(models,id):NULL;
  dc_model_capabilities_facts facts;int matches;
  if(!record||!model||!deployment_matches(s,model,record,&facts,&matches)){json_object_put(record);ok=0;break;}
  if(!matches){sqlite3_stmt *u=prep(s,"UPDATE configuration_model_deployments SET invalidated=1 WHERE model=?");if(u)bind_text(u,1,id);ok=done(u);}
  json_object_put(record);
 }
 sqlite3_finalize(q);return ok&&rc==SQLITE_DONE;
}
static char *deployment_error(const char *error){
 char message[160];snprintf(message,sizeof message,"{\"ok\":false,\"error\":\"%s\"}",error);return strdup(message);
}
static int deployment_idle(dc_store *s,const char *id,int *idle){
 sqlite3_stmt *q=prep(s,"SELECT DISTINCT " DC_CHAT_MODEL_ID " FROM chat_properties m JOIN chats c ON c.id=m.chat " DC_ACTIVE_RUN_JOIN " WHERE " DC_MODEL_CONFIGURATION_LOCKED);
 if(!q)return 0;*idle=1;int rc;
 while((rc=sqlite3_step(q))==SQLITE_ROW){const char *active=(const char*)sqlite3_column_text(q,0);if(!active||!strcmp(active,id))*idle=0;}
 sqlite3_finalize(q);return rc==SQLITE_DONE;
}
char *dc_confirm_model_deployment(dc_store *s,const char *id,int64_t revision,const char *declaration_json){
 if(!s||!ident(id)||revision<0||!declaration_json||strlen(declaration_json)>4096||!sqlite3_get_autocommit(s->db))return deployment_error("configuration_invalid");
 J *decl=dunlin_json_parse(declaration_json,strlen(declaration_json));const char *const keys[]={"contextLimit","outputLimit",NULL};
 if(!fields(decl,keys)||!integer(get(decl,"contextLimit"),0,INT32_MAX)||!integer(get(decl,"outputLimit"),0,INT32_MAX)||
  (!json_object_get_int64(get(decl,"contextLimit"))&&!json_object_get_int64(get(decl,"outputLimit")))){
  json_object_put(decl);return deployment_error("configuration_invalid");
 }
 J *registry=list(s),*model=registry?find(get(registry,"models"),id):NULL;
 const char *error=NULL;
 if(!registry)error="configuration_storage_error";
 else if(!model||json_object_get_int64(get(registry,"revision"))!=revision)error="configuration_revision_conflict";
 else if(json_object_get_int64(get(decl,"contextLimit"))!=json_object_get_int64(get(model,"deploymentLimit"))||
         json_object_get_int64(get(decl,"outputLimit"))!=json_object_get_int64(get(model,"outputLimit")))error="configuration_deployment_declaration_changed";
 int idle=0;if(!error&&!deployment_idle(s,id,&idle))error="configuration_storage_error";
 if(!error&&!idle)error="configuration_active_route";
 J *models=NULL,*service=NULL,*record=NULL;char route[65],protocol[96],stamp[65],source_revision[65];dc_model_capabilities_binding binding;dc_model_capabilities_facts known;
 if(!error&&(!deployment_service(s,model,&service,&known)||json_object_deep_copy(get(registry,"models"),&models,NULL)||!models))error="configuration_storage_error";
 if(!error){
  dc_sha256(raw(decl),strlen(raw(decl)),source_revision);
  dc_model_capabilities_facts facts={.context_limit=(uint64_t)json_object_get_int64(get(decl,"contextLimit")),.output_limit=(uint64_t)json_object_get_int64(get(decl,"outputLimit")),
   .model_revision=known.model_revision,.tokenizer_revision=known.tokenizer_revision,
   .source={DC_MODEL_CAPABILITIES_DEPLOYMENT_CONFIRMED,source_revision,(int64_t)time(NULL)}};
  if(!capability_binding(model,&binding,route,protocol)||!(record=dc_model_capabilities_encode(&binding,&facts))||!dc_model_capabilities_fingerprint(record,&binding,stamp))error="configuration_storage_error";
 }
 if(!error){
  for(size_t i=0;i<json_object_array_length(models);i++)capability_strip_view(json_object_array_get_idx(models,i));
  if(!valid_update(models,get(registry,"providers"),get(registry,"models"))||!active_guard(s,registry,models))error="configuration_active_route";
 }
 char *result=NULL;
 if(!error){
  int started=sql(s,"SAVEPOINT configuration_deployment_confirm"),ok=started;
  if(ok){
   sqlite3_stmt *q=prep(s,"INSERT INTO configuration_model_deployments(model,record,fingerprint) VALUES(?,?,?) ON CONFLICT(model) DO UPDATE SET record=excluded.record,fingerprint=excluded.fingerprint,invalidated=0");
   if(q){bind_text(q,1,id);bind_text(q,2,raw(record));bind_text(q,3,stamp);}ok=done(q);
  }
  if(ok)ok=publish(s,models,get(registry,"providers"),revision);
  if(ok){J *after=list(s),*reply=NULL;
   if(after){reply=json_object_new_object();if(!reply||!capability_value(reply,"ok",json_object_new_boolean(1))){json_object_put(after);ok=0;}
    else {ok=capability_value(reply,"data",after);if(ok){const char *encoded=raw(reply);result=encoded?strdup(encoded):NULL;ok=result!=NULL;}}}
   else ok=0;json_object_put(reply);
  }
  if(ok)ok=sql(s,"RELEASE configuration_deployment_confirm");
  if(!ok){if(started){sql(s,"ROLLBACK TO configuration_deployment_confirm");sql(s,"RELEASE configuration_deployment_confirm");}free(result);result=NULL;error="configuration_revision_or_storage_error";}
 }
 json_object_put(record);json_object_put(service);json_object_put(models);json_object_put(registry);json_object_put(decl);
 return result?result:deployment_error(error?error:"configuration_storage_error");
}
