/* Registry adapter for the independent ModelCapabilities@1 facts contract.
 * Only the direct native probe entry establishes service origin. JSON config
 * requests may echo read-only views but cannot create an observation. */
static int capability_value(J *model,const char *key,J *value){
 if(!value)return 0;if(!json_object_object_add(model,key,value))return 1;json_object_put(value);return 0;
}
static int capability_text(J *model,const char *key,const char *value){
 return capability_value(model,key,json_object_new_string(value));
}
static int capability_schema(dc_store *s){
 if(!sql(s,"CREATE TABLE IF NOT EXISTS configuration_model_capabilities("
   "model TEXT PRIMARY KEY,record TEXT NOT NULL,fingerprint TEXT NOT NULL,"
   "invalidated INTEGER NOT NULL DEFAULT 0 CHECK(invalidated IN(0,1)))"))return 0;
 sqlite3_stmt *q=prep(s,"PRAGMA table_info(configuration_model_capabilities)");if(!q)return 0;
 int rc,found=0;
 while((rc=sqlite3_step(q))==SQLITE_ROW){const char *name=(const char*)sqlite3_column_text(q,1);if(eq(name,"invalidated"))found=1;}
 sqlite3_finalize(q);return rc==SQLITE_DONE&&(found||sql(s,"ALTER TABLE configuration_model_capabilities ADD COLUMN invalidated INTEGER NOT NULL DEFAULT 0 CHECK(invalidated IN(0,1))"));
}
static void capability_strip_view(J *model){
 if(!json_object_is_type(model,json_type_object))return;
 json_object_object_del(model,"capabilitiesRecord");
 json_object_object_del(model,"capabilitiesRevision");
 json_object_object_del(model,"capabilityIssue");
 json_object_object_del(model,"deploymentCapabilitiesRecord");
 json_object_object_del(model,"deploymentCapabilitiesRevision");
 json_object_object_del(model,"deploymentCapabilityIssue");
}
static int capability_binding(J *model,dc_model_capabilities_binding *binding,char deployment[65],char protocol_revision[96]){
 const char *wire=text(model,"protocolName"),*api_model=text(model,"model");
 if(!wire||!api_model)return 0;
 J *route=json_object_new_array();if(!route)return 0;
 const char *keys[]={"providerID","endpoint","model","protocolName","authentication","credentialID","credentialRevision","keyEnvironment"};
 for(size_t i=0;i<sizeof keys/sizeof *keys;i++){
  J *value=get(model,keys[i]);
  if(json_object_array_add(route,value?json_object_get(value):NULL)!=0){json_object_put(route);return 0;}
 }
 const char *encoded=json_object_to_json_string_ext(route,JSON_C_TO_STRING_PLAIN);
 if(!encoded){json_object_put(route);return 0;}
 dc_sha256(encoded,strlen(encoded),deployment);json_object_put(route);
 /* This versions our request projection, not an asserted provider tokenizer. */
 snprintf(protocol_revision,96,"dunlin-context-projection@1:%s",wire);
 *binding=(dc_model_capabilities_binding){text(model,"providerID")?text(model,"providerID"):"",api_model,deployment,protocol_revision};
 return 1;
}
static int capability_same_route(J *a,J *b){
 /* Comparing config fields is allocation-free: an OOM cannot look like a
  * changed route and silently erase otherwise unchanged declarations. */
 const char *keys[]={"providerID","endpoint","model","protocolName","authentication","credentialID","credentialRevision","keyEnvironment"};
 for(size_t i=0;i<sizeof keys/sizeof *keys;i++){
  J *x=get(a,keys[i]),*y=get(b,keys[i]);
  if((x&&!y)||(!x&&y)||(x&&y&&!json_object_equal(x,y)))return 0;
 }
 return 1;
}
static int capability_equal_field(J *a,J *b,const char *key){
 J *x=get(a,key),*y=get(b,key);return (!x&&!y)||(x&&y&&json_object_equal(x,y));
}
/* 保留本地约束的前提是同一条路线只换到下一代凭据。来源必须与旧快照一致。 */
static int capability_next_credential(J *old,J *model,J *old_providers,J *providers){
 const char *provider=text(old,"providerID"),*auth=text(old,"authentication");
 if(!ident(provider)||!auth||eq(auth,"none")||get(old,"deploymentCapabilitiesRecord")||
    !ident(text(old,"credentialID"))||!ident(text(model,"credentialID"))||
    eq(text(old,"credentialID"),text(model,"credentialID")))return 0;
 J *before=get(old,"credentialRevision"),*after=get(model,"credentialRevision");
 if(!integer(before,1,INT64_MAX-1)||!integer(after,1,INT64_MAX)||
    json_object_get_int64(after)!=json_object_get_int64(before)+1)return 0;
 const char *same[]={"providerID","endpoint","model","protocolName","authentication","keyEnvironment",
                     "contextSource","deploymentLimit","contextLimit","inputLimit"};
 for(size_t i=0;i<sizeof same/sizeof *same;i++)if(!capability_equal_field(old,model,same[i]))return 0;
 /* 校验新数组结构后才能查找。提供方与关联模型的认证一致性由随后整体验证保证。 */
 if(!json_object_is_type(providers,json_type_array))return 0;
 J *a=find(old_providers,provider),*b=find(providers,provider);
 return a&&b&&capability_equal_field(a,b,"routeID")&&capability_equal_field(a,b,"keyEnvironment");
}
/* 旧版只存一个窗口数值时，无法断定它来自服务还是用户。账号保存可显式
 * 回传原数值作为本地预算上界，不产生来源、部署确认、建议或能力记录。
 * 不接受同时编辑其他参数，也不能靠删掉旧来源或旧限制获得保留资格。 */
static int capability_local_limit(J *old,J *model,J *old_providers,J *providers,J *limit){
 if(!old||!integer(limit,1,4194304)||!json_object_equal(limit,get(old,"contextLimit")))return 0;
 const char *auth=text(old,"authentication");
 if((!dc_plan_account_mode(auth)&&!eq(auth,"deepseek-account"))||!eq(auth,text(old,"providerID"))||
    !capability_next_credential(old,model,old_providers,providers)||get(find(old_providers,auth),"keyEnvironment"))return 0;
 const char *bound[]={"contextSource","inputLimit","advertisedOutputLimit","deploymentLimit","outputLimit",
                      "inputModalities","contextBudget","contextAdviceReceipt","capabilitiesRecord",
                      "capabilityIssue","deploymentCapabilityIssue","keyEnvironment"};
 for(size_t i=0;i<sizeof bound/sizeof *bound;i++)if(json_object_object_get_ex(old,bound[i],NULL))return 0;
 /* 除一次性保留请求外不允许增减字段。 */
 if(json_object_object_length(model)!=json_object_object_length(old)+1)return 0;
 json_object_object_foreach(old,key,value){
  if(eq(key,"credentialID")||eq(key,"credentialRevision"))continue;
  J *next=NULL;
  if(!json_object_object_get_ex(model,key,&next)||!json_object_equal(value,next))return 0;
 }
 return 1;
}
static const char *capability_normalize_models(J *old_registry,J *models,J *providers){
 J *old_models=get(old_registry,"models");
 if(!json_object_is_type(models,json_type_array))return "configuration_invalid";
 for(size_t i=0;i<json_object_array_length(models);i++){
  J *model=json_object_array_get_idx(models,i);
  if(!json_object_is_type(model,json_type_object))return "configuration_invalid";
  const char *id=text(model,"id");J *old=id?find(old_models,id):NULL;
  capability_strip_view(model);
  J *limit=NULL;
  if(json_object_object_get_ex(model,"retainLocalContextLimit",&limit)){
   /* 只在这次保存时消费意图。旧写者不认识此字段，会拒绝整次更新。 */
   if(!capability_local_limit(old,model,get(old_registry,"providers"),providers,limit))return "configuration_invalid";
   json_object_object_del(model,"retainLocalContextLimit");
   continue;
  }
  if(!old)continue;
  if(capability_same_route(old,model)){
   if(get(old,"capabilitiesRecord")){
    const char *immutable[]={"contextLimit","inputLimit","advertisedOutputLimit","inputModalities"};
    for(size_t k=0;k<sizeof immutable/sizeof *immutable;k++)
     if(!capability_equal_field(old,model,immutable[k]))return "configuration_capabilities_readonly";
   }
   continue;
  }
  /* Preserve deliberately NEW manual values as unverified declarations, but
   * never attach unchanged old service/deployment facts to a different route. */
  /* 只有旧快照已有的明确手填部署上限才能连同手填预算保留。 */
  int manual=eq(text(old,"contextSource"),"explicit-deployment")&&get(old,"deploymentLimit")&&
             capability_next_credential(old,model,get(old_registry,"providers"),providers);
  const char *bound[]={"contextLimit","inputLimit","advertisedOutputLimit","deploymentLimit","outputLimit","inputModalities","contextBudget"};
  for(size_t k=0;k<sizeof bound/sizeof *bound;k++){
   if(manual&&(eq(bound[k],"deploymentLimit")||(eq(bound[k],"contextBudget")&&!get(old,"contextAdviceReceipt"))))continue;
   if(capability_equal_field(old,model,bound[k]))json_object_object_del(model,bound[k]);
  }
  if(manual)continue;
  json_object_object_del(model,"contextSource");
  if((get(model,"contextLimit")||get(model,"inputLimit")||get(model,"deploymentLimit"))&&
     !capability_text(model,"contextSource","手动部署声明（未经服务核验）"))return "configuration_storage_error";
 }
 return NULL;
}
static int capability_stale(J *model,const char *issue){
 const char *keys[]={"contextLimit","inputLimit","advertisedOutputLimit","inputModalities","contextBudget"};
 for(size_t i=0;i<sizeof keys/sizeof *keys;i++)json_object_object_del(model,keys[i]);
 capability_strip_view(model);return capability_text(model,"capabilityIssue",issue)&&
  capability_text(model,"contextSource","旧服务能力已失效，请重新检查");
}
static int capability_views(dc_store *s,J *models){
 /* Read-only views can open an older store before a writer migrates it. */
 sqlite3_stmt *exists=prep(s,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='configuration_model_capabilities'");
 int status=exists?sqlite3_step(exists):SQLITE_ERROR;sqlite3_finalize(exists);
 if(status==SQLITE_DONE)return 1;if(status!=SQLITE_ROW)return 0;
 sqlite3_stmt *q=prep(s,"SELECT record,fingerprint,invalidated FROM configuration_model_capabilities WHERE model=?");if(!q)return 0;
 for(size_t i=0;i<json_object_array_length(models);i++){
  J *model=json_object_array_get_idx(models,i);sqlite3_reset(q);sqlite3_clear_bindings(q);bind_text(q,1,text(model,"id"));
  int rc=sqlite3_step(q);if(rc==SQLITE_DONE)continue;if(rc!=SQLITE_ROW){sqlite3_finalize(q);return 0;}
  if(sqlite3_column_int(q,2)){
   /* The writer already removed values echoed from the prior route. New
    * declarations remain unverified; returning to a route cannot revive facts. */
   capability_strip_view(model);
   if(!capability_text(model,"capabilityIssue","capability_binding_changed")||
      !capability_text(model,"contextSource","连接已变更；保留的限额仅为未经核验的手动声明")){sqlite3_finalize(q);return 0;}continue;
  }
  const char *stored=(const char*)sqlite3_column_text(q,0),*stamp=(const char*)sqlite3_column_text(q,1);
  J *record=stored?dunlin_json_parse(stored,(size_t)sqlite3_column_bytes(q,0)):NULL;
  char deployment[65],protocol_revision[96],fingerprint[65];dc_model_capabilities_binding binding;dc_model_capabilities_facts facts;
  if(!record||!capability_binding(model,&binding,deployment,protocol_revision)){json_object_put(record);sqlite3_finalize(q);return 0;}
  int valid=dc_model_capabilities_decode(record,&binding,&facts);
  /* Decode is allocation-free. Once valid, fingerprint failure is a read/OOM
   * failure, never evidence that user choices should be cleared and published. */
  if(valid&&!dc_model_capabilities_fingerprint(record,&binding,fingerprint)){json_object_put(record);sqlite3_finalize(q);return 0;}
  valid=valid&&stamp&&sqlite3_column_type(q,1)==SQLITE_TEXT&&
    sqlite3_column_bytes(q,1)==64&&strlen(stamp)==64&&!strcmp(stamp,fingerprint);
  if(valid){
   if(!capability_stage_limits(model,&facts)){json_object_put(record);sqlite3_finalize(q);return 0;}
   if(!capability_value(model,"capabilitiesRecord",record)||!capability_text(model,"capabilitiesRevision",fingerprint)){sqlite3_finalize(q);return 0;}
  }else{json_object_put(record);if(!capability_stale(model,"capability_binding_or_record_changed")){sqlite3_finalize(q);return 0;}}
 }
 sqlite3_finalize(q);return 1;
}
static int capability_remove_orphans(dc_store *s,J *models){
 sqlite3_stmt *q=prep(s,"DELETE FROM configuration_model_capabilities WHERE model NOT IN(SELECT json_extract(value,'$.id') FROM json_each(?))");
 if(q)bind_text(q,1,raw(models));if(!done(q))return 0;
 q=prep(s,"SELECT model,record FROM configuration_model_capabilities WHERE invalidated=0");if(!q)return 0;
 int rc,ok=1;
 while(ok&&(rc=sqlite3_step(q))==SQLITE_ROW){
  const char *id=(const char*)sqlite3_column_text(q,0),*encoded=(const char*)sqlite3_column_text(q,1);
  J *record=encoded?dunlin_json_parse(encoded,(size_t)sqlite3_column_bytes(q,1)):NULL;
  if(!record){ok=0;break;}
  J *model=id?find(models,id):NULL;char deployment[65],protocol[96];dc_model_capabilities_binding binding;dc_model_capabilities_facts facts;
  if(!model||!capability_binding(model,&binding,deployment,protocol)){json_object_put(record);ok=0;break;}
  if(!dc_model_capabilities_decode(record,&binding,&facts)){
   sqlite3_stmt *update=prep(s,"UPDATE configuration_model_capabilities SET invalidated=1 WHERE model=?");
   if(update)bind_text(update,1,id);ok=done(update);
  }
  json_object_put(record);
 }
 sqlite3_finalize(q);return ok&&rc==SQLITE_DONE;
}
static int capability_stage_limits(J *model,const dc_model_capabilities_facts *facts){
 if(facts->context_limit>INT32_MAX||facts->input_limit>4194304||facts->output_limit>INT32_MAX)return 0;
 const char *keys[]={"contextLimit","inputLimit","advertisedOutputLimit"};
 uint64_t limits[]={facts->context_limit,facts->input_limit,facts->output_limit};
 for(size_t i=0;i<3;i++){
  json_object_object_del(model,keys[i]);
  if(limits[i]&&!capability_value(model,keys[i],json_object_new_int64((int64_t)limits[i])))return 0;
 }
 if(!capability_text(model,"contextSource","服务模型目录声明（已绑定观察）"))return 0;
 json_object_object_del(model,"inputModalities");
 if(facts->input_modalities){
  J *array=json_object_new_array();if(!array)return 0;
  /* Client text/image support is separate from the full provider facts. */
  for(unsigned i=0;i<2;i++)if(facts->input_modalities&(1u<<i)){
   J *item=json_object_new_string(i?"image":"text");
   if(!item||json_object_array_add(array,item)){json_object_put(item);json_object_put(array);return 0;}
  }
  if(!(facts->input_modalities&DC_MODEL_CAPABILITIES_TEXT)){json_object_put(array);return 0;}
  if(!capability_value(model,"inputModalities",array))return 0;
 }
 uint64_t output=(uint64_t)json_object_get_int64(get(model,"maxOutput"));
 uint64_t manual=(uint64_t)json_object_get_int64(get(model,"outputLimit"));
 if(facts->output_limit&&output>facts->output_limit)output=facts->output_limit;
 if(manual&&output>manual)output=manual;if(output>DUNLIN_OUTPUT_TOKENS_MAX)output=DUNLIN_OUTPUT_TOKENS_MAX;
 if(!capability_value(model,"maxOutput",json_object_new_int64((int64_t)output)))return 0;
 uint64_t window=facts->context_limit,deployment=(uint64_t)json_object_get_int64(get(model,"deploymentLimit"));
 if(!window||(deployment&&deployment<window))window=deployment;if(window>4194304)window=4194304;
 uint64_t reserve=get(model,"contextReserve")?(uint64_t)json_object_get_int64(get(model,"contextReserve")):512;
 uint64_t selected=(uint64_t)json_object_get_int64(get(model,"contextBudget"));
 if(!window||selected>window||(selected&&selected<output+reserve+1))json_object_object_del(model,"contextBudget");
 return 1;
}

char *dc_probe_model_capabilities(dc_store *s,const char *id,int64_t revision,const char *secret,const dc_hooks *hooks){
 if(!s||!ident(id)||revision<0||!sqlite3_get_autocommit(s->db))return strdup("{\"ok\":false,\"error\":\"configuration_invalid\"}");
 J *before=list(s),*model=before?find(get(before,"models"),id):NULL,*configuration=json_object_new_object();
 if(!before||!model||json_object_get_int64(get(before,"revision"))!=revision||!configuration){
  const char *error=(!before||!configuration)?"{\"ok\":false,\"error\":\"configuration_storage_error\"}":"{\"ok\":false,\"error\":\"configuration_revision_conflict\"}";
  json_object_put(configuration);json_object_put(before);return strdup(error);
 }
 add(configuration,"base_url",text(model,"endpoint"));add(configuration,"model",text(model,"model"));
 add(configuration,"protocol",text(model,"protocolName"));add(configuration,"desktop_auth",text(model,"authentication")?text(model,"authentication"):"auto");
 char *response=dc_probe_model(raw(configuration),secret,hooks);json_object_put(configuration);
 J *probe=response?dunlin_json_parse(response,strlen(response)):NULL;free(response);
 if(!probe){json_object_put(before);return strdup("{\"ok\":false,\"error\":\"model_inventory_invalid\"}");}
 json_object_object_add(probe,"capabilitiesStored",json_object_new_boolean(0));
 if(!json_object_get_boolean(get(probe,"ok"))||!json_object_get_boolean(get(probe,"modelFound")))goto finish;
 if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user)){add(probe,"capabilityError","cancelled");goto finish;}
 J *current=list(s),*fresh=current?find(get(current,"models"),id):NULL;
 if(!current){add(probe,"capabilityError","configuration_storage_error");goto finish;}
 if(!current||!fresh||json_object_get_int64(get(current,"revision"))!=revision||!capability_same_route(model,fresh)){
  json_object_put(current);add(probe,"capabilityError","configuration_revision_conflict");goto finish;
 }
 char deployment[65],protocol_revision[96],record_revision[65],observation_revision[65];dc_model_capabilities_binding binding;
 dc_model_capabilities_facts facts={.source={.kind=DC_MODEL_CAPABILITIES_SERVICE_REPORTED,.observed_at=(int64_t)time(NULL)}};
 dc_sha256(raw(probe),strlen(raw(probe)),observation_revision);facts.source.revision=observation_revision;
 facts.context_limit=(uint64_t)json_object_get_int64(get(probe,"contextLimit"));facts.input_limit=(uint64_t)json_object_get_int64(get(probe,"inputLimit"));facts.output_limit=(uint64_t)json_object_get_int64(get(probe,"outputLimit"));
 facts.model_revision=text(probe,"modelRevision");facts.tokenizer_revision=text(probe,"tokenizerRevision");
 J *modalities=get(probe,"inputModalities");
 if(json_object_is_type(modalities,json_type_array))for(size_t i=0;i<json_object_array_length(modalities);i++){
  const char *name=json_object_get_string(json_object_array_get_idx(modalities,i));
  if(eq(name,"text"))facts.input_modalities|=DC_MODEL_CAPABILITIES_TEXT;
  else if(eq(name,"image"))facts.input_modalities|=DC_MODEL_CAPABILITIES_IMAGE;
  else if(eq(name,"audio"))facts.input_modalities|=DC_MODEL_CAPABILITIES_AUDIO;
  else if(eq(name,"video"))facts.input_modalities|=DC_MODEL_CAPABILITIES_VIDEO;
 }
 J *record=NULL,*models=NULL;
 if(!capability_binding(fresh,&binding,deployment,protocol_revision)||
    !(record=dc_model_capabilities_encode(&binding,&facts))||!dc_model_capabilities_fingerprint(record,&binding,record_revision)||
    json_object_deep_copy(get(current,"models"),&models,NULL)||!models){
  json_object_put(record);json_object_put(models);json_object_put(current);add(probe,"capabilityError","configuration_storage_error");goto finish;
 }
 J *target=find(models,id);
 for(size_t i=0;i<json_object_array_length(models);i++)capability_strip_view(json_object_array_get_idx(models,i));
 if(!capability_stage_limits(target,&facts)||!valid_update(models,get(current,"providers"),get(current,"models"))||!active_guard(s,current,models)){
  json_object_put(models);json_object_put(record);json_object_put(current);add(probe,"capabilityError","configuration_capability_conflict");goto finish;
 }
 int ok=sql(s,"SAVEPOINT configuration_capability_observe");
 if(ok){
  sqlite3_stmt *q=prep(s,"INSERT INTO configuration_model_capabilities(model,record,fingerprint) VALUES(?,?,?) ON CONFLICT(model) DO UPDATE SET record=excluded.record,fingerprint=excluded.fingerprint,invalidated=0");
  if(q){bind_text(q,1,id);bind_text(q,2,raw(record));bind_text(q,3,record_revision);}ok=done(q);
  if(ok)ok=publish(s,models,get(current,"providers"),revision);
  if(ok)ok=sql(s,"RELEASE configuration_capability_observe");
  if(!ok){sql(s,"ROLLBACK TO configuration_capability_observe");sql(s,"RELEASE configuration_capability_observe");}
 }
 json_object_put(models);json_object_put(record);json_object_put(current);
 if(ok){J *registry=list(s);if(registry){json_object_object_add(probe,"registry",registry);json_object_object_add(probe,"capabilitiesStored",json_object_new_boolean(1));}else add(probe,"capabilityError","configuration_storage_error");}
 else add(probe,"capabilityError","configuration_revision_or_storage_error");
finish:
 json_object_put(before);char *encoded=strdup(raw(probe));json_object_put(probe);return encoded;
}
