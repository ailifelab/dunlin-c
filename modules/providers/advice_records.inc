/* Public reference observations and historical applications. Native HOST entry
 * only; no RPC/import can create either table's authoritative row. */
static const char reference_scenario[]="catalog-input-capacity-reference-v1";
static int advice_schema(dc_store *s){
 return sql(s,"CREATE TABLE IF NOT EXISTS configuration_reference_serial("
  "singleton INTEGER PRIMARY KEY CHECK(singleton=1),revision INTEGER NOT NULL);"
  "INSERT OR IGNORE INTO configuration_reference_serial VALUES(1,0);"
  "CREATE TABLE IF NOT EXISTS configuration_reference_quotes(model TEXT PRIMARY KEY,"
  "record TEXT NOT NULL,binding TEXT NOT NULL,route TEXT NOT NULL,revision INTEGER NOT NULL,invalidated INTEGER NOT NULL DEFAULT 0);"
  "CREATE TABLE IF NOT EXISTS configuration_context_advice(model TEXT PRIMARY KEY,"
  "record TEXT NOT NULL,route TEXT NOT NULL,budget INTEGER NOT NULL)");
}
static int advice_hex(const char *s){return s&&strlen(s)==64&&strspn(s,"0123456789abcdef")==64;}
static int advice_put(J *o,const char *key,J *value){
 if(!value)return 0;if(!json_object_object_add(o,key,value))return 1;
 json_object_put(value);return 0;
}
/* Bounded exact decimal. Normalize before multiplication so trailing zeros do
 * not turn an otherwise representable rational into a spurious overflow. */
static int advice_decimal(const char *input,uint64_t *num,uint64_t *den,char canonical[65]){
 if(!input||!*input||strlen(input)>64)return 0;
 const char *dot=strchr(input,'.');size_t whole=dot?(size_t)(dot-input):strlen(input),fraction=dot?strlen(dot+1):0;
 if(!whole||(dot&&!fraction)||fraction>18)return 0;
 for(size_t i=0;input[i];i++)if(input+i!=dot&&(input[i]<'0'||input[i]>'9'))return 0;
 size_t first=0;while(first+1<whole&&input[first]=='0')first++;
 while(fraction&&dot[1+fraction-1]=='0')fraction--;
 size_t n=whole-first;memcpy(canonical,input+first,n);
 if(fraction){canonical[n++]='.';memcpy(canonical+n,dot+1,fraction);n+=fraction;}canonical[n]=0;
 uint64_t a=0,b=1;
 for(size_t i=0;canonical[i];i++)if(canonical[i]!='.'){
  unsigned digit=(unsigned)(canonical[i]-'0');if(a>(UINT64_MAX-digit)/10)return 0;a=a*10+digit;
 }
 for(size_t i=0;i<fraction;i++)b*=10;
 uint64_t x=a,y=b;while(y){uint64_t rem=x%y;x=y;y=rem;}
 *num=a/(x?x:1);*den=b/(x?x:1);return 1;
}
static int advice_route(J *model,char digest[65]){
 /* This grant covers only the reviewed official signed-in DeepSeek route.
  * A public origin alone is not proof of arbitrary reseller billing. */
 if(!eq(text(model,"providerID"),"deepseek-account")||
    !eq(text(model,"authentication"),"deepseek-account")||
    !eq(text(model,"protocolName"),"anthropic"))return 0;
 const char *endpoint_text=text(model,"endpoint");if(!endpoint_text)return 0;
 CURLU *url=curl_url();if(!url)return -1;
 char *scheme=NULL,*host=NULL,*port=NULL,*path=NULL,*part=NULL;
 int valid=curl_url_set(url,CURLUPART_URL,endpoint_text,0)==CURLUE_OK&&
  curl_url_get(url,CURLUPART_SCHEME,&scheme,0)==CURLUE_OK&&eq(scheme,"https")&&
  curl_url_get(url,CURLUPART_HOST,&host,0)==CURLUE_OK&&eq(host,"api.deepseek.com")&&
  curl_url_get(url,CURLUPART_PATH,&path,0)==CURLUE_OK&&(eq(path,"/anthropic")||eq(path,"/anthropic/"));
 if(curl_url_get(url,CURLUPART_PORT,&port,0)==CURLUE_OK&&!eq(port,"443"))valid=0;
 CURLUPart forbidden[]={CURLUPART_USER,CURLUPART_PASSWORD,CURLUPART_QUERY,CURLUPART_FRAGMENT};
 for(unsigned i=0;i<sizeof forbidden/sizeof *forbidden;i++){
  if(curl_url_get(url,forbidden[i],&part,0)==CURLUE_OK){valid=0;curl_free(part);part=NULL;}
 }
 curl_free(scheme);curl_free(host);curl_free(port);curl_free(path);curl_url_cleanup(url);
 if(!valid)return 0;
 char protocol_revision[96];dc_model_capabilities_binding binding;
 return capability_binding(model,&binding,digest,protocol_revision)?1:-1;
}
static void advice_strip(J *model){json_object_object_del(model,"contextAdviceReceipt");}
static int advice_table(dc_store *s,const char *name){
 sqlite3_stmt *q=prep(s,"SELECT 1 FROM sqlite_master WHERE type='table' AND name=?");
 if(!q)return -1;bind_text(q,1,name);int rc=sqlite3_step(q);sqlite3_finalize(q);
 return rc==SQLITE_ROW?1:rc==SQLITE_DONE?0:-1;
}
static int advice_views(dc_store *s,J *models){
 int exists=advice_table(s,"configuration_context_advice");if(exists<1)return exists==0;
 sqlite3_stmt *q=prep(s,"SELECT record,route,budget FROM configuration_context_advice WHERE model=?");if(!q)return 0;
 int ok=1;
 for(size_t i=0;ok&&i<json_object_array_length(models);i++){
  J *model=json_object_array_get_idx(models,i);advice_strip(model);
  sqlite3_reset(q);sqlite3_clear_bindings(q);bind_text(q,1,text(model,"id"));int rc=sqlite3_step(q);
  if(rc==SQLITE_DONE)continue;if(rc!=SQLITE_ROW){ok=0;break;}
  char route[65];int applicable=advice_route(model,route);if(applicable<0){ok=0;break;}
  const char *stored=(const char*)sqlite3_column_text(q,1);
  if(!applicable||!stored||strcmp(route,stored)||sqlite3_column_int64(q,2)!=json_object_get_int64(get(model,"contextBudget")))continue;
  const char *encoded=(const char*)sqlite3_column_text(q,0);J *record=encoded?dunlin_json_parse(encoded,(size_t)sqlite3_column_bytes(q,0)):NULL;
  if(!record||!advice_put(model,"contextAdviceReceipt",record)){ok=0;break;}
 }
 sqlite3_finalize(q);return ok;
}
static int advice_remove_orphans(dc_store *s,J *models){
 sqlite3_stmt *q=prep(s,"SELECT model,route FROM configuration_reference_quotes WHERE invalidated=0");if(!q)return 0;
 int rc,ok=1;
 while(ok&&(rc=sqlite3_step(q))==SQLITE_ROW){
  const char *id=(const char*)sqlite3_column_text(q,0),*stored=(const char*)sqlite3_column_text(q,1);
  J *model=id?find(models,id):NULL;char route[65];int applicable=model?advice_route(model,route):0;
  if(applicable<0){ok=0;break;}
  if(!applicable||!stored||strcmp(stored,route)){
   sqlite3_stmt *u=prep(s,"UPDATE configuration_reference_quotes SET invalidated=1 WHERE model=?");if(u)bind_text(u,1,id);ok=done(u);
  }
 }
 if(rc!=SQLITE_DONE)ok=0;sqlite3_finalize(q);if(!ok)return 0;
 q=prep(s,"SELECT model,route,budget FROM configuration_context_advice");if(!q)return 0;
 while(ok&&(rc=sqlite3_step(q))==SQLITE_ROW){
  const char *id=(const char*)sqlite3_column_text(q,0),*stored=(const char*)sqlite3_column_text(q,1);
  J *model=id?find(models,id):NULL;char route[65];int applicable=model?advice_route(model,route):0;
  if(applicable<0){ok=0;break;}
  if(!applicable||!stored||strcmp(stored,route)||sqlite3_column_int64(q,2)!=json_object_get_int64(get(model,"contextBudget"))){
   sqlite3_stmt *u=prep(s,"DELETE FROM configuration_context_advice WHERE model=?");if(u)bind_text(u,1,id);ok=done(u);
  }
 }
 if(rc!=SQLITE_DONE)ok=0;sqlite3_finalize(q);return ok;
}
static char *advice_error(const char *error){char encoded[192];int n=snprintf(encoded,sizeof encoded,"{\"ok\":false,\"error\":\"%s\"}",error);return n>0&&n<(int)sizeof encoded?strdup(encoded):NULL;}
char *dc_observe_model_reference_price(dc_store *s,const char *id,int64_t revision,const char *observation_json){
 if(!s||!ident(id)||revision<0||!observation_json||strlen(observation_json)>4096)return advice_error("reference_price_invalid");
 if(!sqlite3_get_autocommit(s->db))return advice_error("configuration_busy");
 J *observation=dunlin_json_parse(observation_json,strlen(observation_json)),*registry=NULL,*record=NULL,*response=NULL,*observed_binding=NULL;
 const char *const keys[]={"schemaVersion","sourceURL","provider","api","model","inputRate","catalogSHA256",NULL};
 uint64_t numerator,denominator;char rate[65],route[65];const char *error=NULL;char *result=NULL;
 if(!fields(observation,keys)||!integer(get(observation,"schemaVersion"),1,1)||
  !eq(text(observation,"sourceURL"),"https://models.dev/api.json")||!eq(text(observation,"provider"),"deepseek")||
  !eq(text(observation,"api"),"https://api.deepseek.com")||!advice_hex(text(observation,"catalogSHA256"))||
  !advice_decimal(text(observation,"inputRate"),&numerator,&denominator,rate))error="reference_price_invalid";
 if(!error&&!(registry=list(s)))error="configuration_storage_error";
 J *model=registry?find(get(registry,"models"),id):NULL;
 if(!error&&json_object_get_int64(get(registry,"revision"))!=revision)error="configuration_revision_conflict";
 if(!error&&!model)error="configuration_model_missing";
 if(!error&&(!eq(text(observation,"model"),text(model,"model"))||!eq(text(model,"model"),"deepseek-flash")))error="reference_price_route_unavailable";
 if(!error){int valid=advice_route(model,route);if(valid<0)error="configuration_storage_error";else if(!valid)error="reference_price_route_unavailable";}
 int idle=0;if(!error&&!deployment_idle(s,id,&idle))error="configuration_storage_error";
 if(!error&&!idle)error="configuration_busy";
 int started=0;int64_t serial=0,now=(int64_t)time(NULL);
 if(!error&&(now<=0||now>INT64_MAX-21600))error="configuration_storage_error";
 if(!error&&!(started=sql(s,"SAVEPOINT configuration_reference_observe")))error="configuration_storage_error";
 if(!error){
  sqlite3_stmt *q=prep(s,"SELECT revision FROM configuration_reference_serial WHERE singleton=1");
  if(q&&sqlite3_step(q)==SQLITE_ROW)serial=sqlite3_column_int64(q,0);else error="configuration_storage_error";sqlite3_finalize(q);
  if(serial<0||serial==INT64_MAX)error="configuration_storage_error";else serial++;
 }
 if(!error){
  record=json_object_new_object();J *identity=json_object_new_object();int ok=record&&identity;
  if(ok)ok=advice_put(identity,"schemaVersion",json_object_new_int(1))&&
   advice_put(identity,"sourceURL",json_object_new_string("https://models.dev/api.json"))&&
   advice_put(identity,"provider",json_object_new_string("deepseek"))&&
   advice_put(identity,"catalogAPI",json_object_new_string("https://api.deepseek.com"))&&
   advice_put(identity,"model",json_object_new_string(text(model,"model")))&&
   advice_put(identity,"inputRate",json_object_new_string(rate))&&
   advice_put(identity,"catalogSHA256",json_object_new_string(text(observation,"catalogSHA256")))&&
   advice_put(identity,"route",json_object_new_string(route))&&
   advice_put(identity,"observedAt",json_object_new_int64(now))&&
   advice_put(identity,"validUntil",json_object_new_int64(now+21600))&&
   advice_put(identity,"quoteRevision",json_object_new_int64(serial))&&
   advice_put(identity,"scenario",json_object_new_string(reference_scenario));
  char digest[65];const char *encoded=ok?raw(identity):NULL;if(encoded)dc_sha256(encoded,strlen(encoded),digest);else ok=0;
  if(ok)ok=advice_put(record,"id",json_object_new_string(digest))&&advice_put(record,"provider",json_object_new_string("deepseek"))&&
   advice_put(record,"model",json_object_new_string(text(model,"model")))&&advice_put(record,"sourceURL",json_object_new_string("https://models.dev/api.json"))&&
   advice_put(record,"scenario",json_object_new_string(reference_scenario))&&advice_put(record,"currency",json_object_new_string("USD"))&&
   advice_put(record,"inputRate",json_object_new_string(rate))&&advice_put(record,"observedAt",json_object_new_int64(now))&&
   advice_put(record,"validUntil",json_object_new_int64(now+21600))&&advice_put(record,"sourceHash",json_object_new_string(digest))&&
   advice_put(record,"catalogAPI",json_object_new_string("https://api.deepseek.com"));
  if(ok){observed_binding=identity;identity=NULL;}
  json_object_put(identity);if(!ok)error="configuration_storage_error";
 }
 if(!error){
  J *current=list(s),*actual=current?find(get(current,"models"),id):NULL;char current_route[65];
  if(!current||!actual||json_object_get_int64(get(current,"revision"))!=revision||advice_route(actual,current_route)!=1||strcmp(route,current_route))error="configuration_revision_conflict";
  json_object_put(current);
 }
 if(!error){
  sqlite3_stmt *q=prep(s,"UPDATE configuration_reference_serial SET revision=? WHERE singleton=1 AND revision=?");
  if(q){sqlite3_bind_int64(q,1,serial);sqlite3_bind_int64(q,2,serial-1);}if(!done(q)||sqlite3_changes(s->db)!=1)error="configuration_storage_error";
 }
 if(!error){
  const char *encoded=raw(record),*binding=raw(observed_binding);sqlite3_stmt *q=encoded&&binding?prep(s,"INSERT INTO configuration_reference_quotes(model,record,binding,route,revision,invalidated) VALUES(?,?,?,?,?,0) ON CONFLICT(model) DO UPDATE SET record=excluded.record,binding=excluded.binding,route=excluded.route,revision=excluded.revision,invalidated=0"):NULL;
  if(q){bind_text(q,1,id);bind_text(q,2,encoded);bind_text(q,3,binding);bind_text(q,4,route);sqlite3_bind_int64(q,5,serial);}if(!done(q))error="configuration_storage_error";
 }
 if(!error){response=json_object_new_object();int ok=response&&advice_put(response,"ok",json_object_new_boolean(1))&&advice_put(response,"data",json_object_get(record));const char *encoded=ok?raw(response):NULL;result=encoded?strdup(encoded):NULL;if(!result)error="configuration_storage_error";}
 if(started){if(!error&&!sql(s,"RELEASE configuration_reference_observe"))error="configuration_storage_error";
  if(error){sql(s,"ROLLBACK TO configuration_reference_observe");sql(s,"RELEASE configuration_reference_observe");free(result);result=NULL;}}
 json_object_put(response);json_object_put(record);json_object_put(observed_binding);json_object_put(registry);json_object_put(observation);
 return result?result:advice_error(error?error:"configuration_storage_error");
}
int dc_config_reference_quote(dc_store *s,const char *id,const char *quote_id,
 dc_context_input_quote *quote,J **public_quote,int64_t *quote_revision){
 if(!quote||!public_quote||!quote_revision)return -1;
 *quote=(dc_context_input_quote){0};*public_quote=NULL;*quote_revision=0;
 if(!s||!ident(id)||(quote_id&&!advice_hex(quote_id)))return 0;
 int exists=advice_table(s,"configuration_reference_quotes");if(exists<1)return exists;
 J *registry=list(s);if(!registry)return -1;J *model=find(get(registry,"models"),id);char route[65];
 int applicable=model?advice_route(model,route):0;
 if(applicable!=1){json_object_put(registry);return applicable;}
 sqlite3_stmt *q=prep(s,"SELECT record,binding,route,revision,invalidated FROM configuration_reference_quotes WHERE model=?");
 if(!q){json_object_put(registry);return -1;}bind_text(q,1,id);int rc=sqlite3_step(q),answer=0;
 J *record=NULL,*binding=NULL;
 if(rc==SQLITE_ROW&&!sqlite3_column_int(q,4)){
  const char *encoded=(const char*)sqlite3_column_text(q,0),*saved_binding=(const char*)sqlite3_column_text(q,1),*saved_route=(const char*)sqlite3_column_text(q,2);
  record=encoded?dunlin_json_parse(encoded,(size_t)sqlite3_column_bytes(q,0)):NULL;
  binding=saved_binding?dunlin_json_parse(saved_binding,(size_t)sqlite3_column_bytes(q,1)):NULL;
  int64_t serial=sqlite3_column_int64(q,3);uint64_t numerator=0,denominator=0;char rate[65],digest[65];
  const char *normalized=binding?raw(binding):NULL;if(normalized)dc_sha256(normalized,strlen(normalized),digest);
  if(normalized&&record&&saved_route&&!strcmp(saved_route,route)&&
   eq(text(binding,"route"),route)&&eq(text(record,"id"),digest)&&eq(text(record,"sourceHash"),digest)&&
   (!quote_id||eq(quote_id,digest))&&integer(get(binding,"quoteRevision"),serial,serial)&&serial>0&&
   eq(text(record,"provider"),"deepseek")&&eq(text(record,"model"),text(model,"model"))&&
   eq(text(binding,"model"),text(model,"model"))&&eq(text(record,"inputRate"),text(binding,"inputRate"))&&
   eq(text(record,"sourceURL"),"https://models.dev/api.json")&&eq(text(record,"catalogAPI"),"https://api.deepseek.com")&&
   eq(text(record,"scenario"),reference_scenario)&&eq(text(record,"currency"),"USD")&&
   integer(get(record,"observedAt"),1,INT64_MAX-21600)&&
   integer(get(record,"validUntil"),json_object_get_int64(get(record,"observedAt"))+21600,json_object_get_int64(get(record,"observedAt"))+21600)&&
   json_object_equal(get(record,"observedAt"),get(binding,"observedAt"))&&json_object_equal(get(record,"validUntil"),get(binding,"validUntil"))&&
   advice_decimal(text(record,"inputRate"),&numerator,&denominator,rate)){
   *quote=(dc_context_input_quote){.known=1,.numerator=numerator,.denominator=denominator,.scenario_revision=reference_scenario,
    .valid_from=(uint64_t)json_object_get_int64(get(record,"observedAt")),.valid_until=(uint64_t)json_object_get_int64(get(record,"validUntil"))};
   memcpy(quote->route,route,65);memcpy(quote->source,digest,65);memcpy(quote->currency,"USD",4);
   *quote_revision=serial;*public_quote=record;record=NULL;answer=1;
  }
 }else if(rc!=SQLITE_DONE&&rc!=SQLITE_ROW)answer=-1;
 sqlite3_finalize(q);json_object_put(record);json_object_put(binding);json_object_put(registry);return answer;
}
char *dc_read_model_reference_price(dc_store *s,const char *id,int64_t revision){
 if(!s||!ident(id)||revision<0)return advice_error("reference_price_invalid");
 if(!sqlite3_get_autocommit(s->db))return advice_error("configuration_busy");
 if(!sql(s,"SAVEPOINT configuration_reference_read"))return advice_error("configuration_storage_error");
 J *registry=list(s),*public_quote=NULL;
 const char *error=registry?NULL:"configuration_storage_error";
 if(!error&&json_object_get_int64(get(registry,"revision"))!=revision)error="configuration_revision_conflict";
 if(!error){
  dc_context_input_quote quote;int64_t serial=0,now=(int64_t)time(NULL);
  int found=dc_config_reference_quote(s,id,NULL,&quote,&public_quote,&serial);
  if(found<0||now<=0)error="configuration_storage_error";
  else if(!found||(uint64_t)now<quote.valid_from||(uint64_t)now>=quote.valid_until)error="reference_price_unavailable";
 }
 json_object_put(registry);
 if(!sql(s,"RELEASE configuration_reference_read")){
  sql(s,"ROLLBACK TO configuration_reference_read");sql(s,"RELEASE configuration_reference_read");
  error="configuration_storage_error";
 }
 if(error){json_object_put(public_quote);return advice_error(error);}
 J *out=json_object_new_object();
 if(!out){json_object_put(public_quote);return NULL;}
 int ok=advice_put(out,"ok",json_object_new_boolean(1))&&advice_put(out,"data",json_object_get(public_quote));
 const char *encoded=ok?raw(out):NULL;
 char *result=encoded?strdup(encoded):NULL;
 json_object_put(out);json_object_put(public_quote);
 return result;
}
static uint64_t advice_minimum(uint64_t a,uint64_t b){return !a?b:!b?a:a<b?a:b;}
int dc_config_reference_policy(dc_store *s,const char *id,int64_t revision,J *draft,
 dc_context_capabilities *caps,uint64_t *input_limit,J **bindings,char route[65]){
 if(!s||!caps||!input_limit||!bindings)return -1;*caps=(dc_context_capabilities){0};*input_limit=0;*bindings=NULL;
 J *registry=list(s);if(!registry)return -1;J *model=find(get(registry,"models"),id);
 if(!model||revision!=json_object_get_int64(get(registry,"revision"))){json_object_put(registry);return 0;}
 if(advice_route(model,route)!=1){json_object_put(registry);return 0;}
 J *service=NULL,*deployment=get(model,"deploymentCapabilitiesRecord");dc_model_capabilities_facts known={0},confirmed={0};int matches=0;
 int ok=deployment_service(s,model,&service,&known);
 if(ok&&deployment)ok=deployment_matches(s,model,deployment,&confirmed,&matches);
 if(!ok){json_object_put(service);json_object_put(registry);return -1;}
 if(!matches)confirmed=(dc_model_capabilities_facts){0};
 if(!known.context_limit&&!confirmed.context_limit){json_object_put(service);json_object_put(registry);return 0;}
 const char *keys[]={"modelLimit","deploymentLimit","selectedLimit","outputLimit","requestedOutput","reserve"};
 for(unsigned i=0;i<sizeof keys/sizeof *keys;i++)if(!integer(get(draft,keys[i]),0,INT64_MAX))ok=0;
 if(get(draft,"inputLimit")&&!integer(get(draft,"inputLimit"),0,INT64_MAX))ok=0;
 if(!ok){json_object_put(service);json_object_put(registry);return 0;}
 *caps=(dc_context_capabilities){.model_limit=known.context_limit,.deployment_limit=confirmed.context_limit,
  .client_limit=4194304,.selected_limit=(uint64_t)json_object_get_int64(get(draft,"selectedLimit")),
  .output_limit=advice_minimum(known.output_limit,confirmed.output_limit),
  .requested_output=(uint64_t)json_object_get_int64(get(draft,"requestedOutput")),
  .overhead_reserve=(uint64_t)json_object_get_int64(get(draft,"reserve"))};
 caps->client_limit=advice_minimum(caps->client_limit,(uint64_t)json_object_get_int64(get(draft,"modelLimit")));
 caps->client_limit=advice_minimum(caps->client_limit,(uint64_t)json_object_get_int64(get(draft,"deploymentLimit")));
 caps->output_limit=advice_minimum(caps->output_limit,(uint64_t)json_object_get_int64(get(draft,"outputLimit")));
 uint64_t draft_output=(uint64_t)json_object_get_int64(get(draft,"outputLimit"));
 if(draft_output&&caps->requested_output>draft_output)caps->requested_output=draft_output;
 if(caps->output_limit&&caps->requested_output>caps->output_limit){json_object_put(service);json_object_put(registry);return 0;}
 uint64_t saved_input=(uint64_t)json_object_get_int64(get(model,"inputLimit"));
 *input_limit=advice_minimum(advice_minimum(known.input_limit,saved_input),
  (uint64_t)json_object_get_int64(get(draft,"inputLimit")));
 J *view=json_object_new_object();ok=view&&advice_put(view,"routeHash",json_object_new_string(route))&&
  advice_put(view,"capabilitiesHash",json_object_new_string(text(model,"capabilitiesRevision")?text(model,"capabilitiesRevision"):""))&&
  advice_put(view,"deploymentHash",json_object_new_string(matches&&text(model,"deploymentCapabilitiesRevision")?text(model,"deploymentCapabilitiesRevision"):""));
 json_object_put(service);json_object_put(registry);if(!ok){json_object_put(view);return -1;}*bindings=view;return 1;
}
static int advice_application_current(dc_store *s,J *receipt){
 J *version=get(receipt,"_dataVersion");if(!integer(version,0,INT64_MAX))return 0;
 sqlite3_stmt *q=prep(s,"PRAGMA data_version");int stable=q&&sqlite3_step(q)==SQLITE_ROW&&
  sqlite3_column_int64(q,0)==json_object_get_int64(version);sqlite3_finalize(q);if(!stable)return 0;
 dc_context_input_quote quote;J *public_quote=NULL;int64_t revision=0;
 int valid=dc_config_reference_quote(s,text(receipt,"model"),text(receipt,"quoteID"),&quote,&public_quote,&revision);
 int64_t now=(int64_t)time(NULL);
 int ok=valid==1&&integer(get(receipt,"quoteRevision"),revision,revision)&&
  eq(text(receipt,"quoteSourceHash"),quote.source)&&eq(text(receipt,"routeHash"),quote.route)&&
  now>=0&&(uint64_t)now>=quote.valid_from&&(uint64_t)now<quote.valid_until;
 json_object_put(public_quote);return ok;
}
static int advice_application_store(dc_store *s,J *receipt,int64_t registry_revision){
 J *stored=NULL;if(json_object_deep_copy(receipt,&stored,NULL)||!stored)return 0;
 json_object_object_del(stored,"_dataVersion");
 int64_t now=(int64_t)time(NULL);int ok=now>0&&advice_put(stored,"appliedAt",json_object_new_int64(now))&&
  advice_put(stored,"appliedRegistryRevision",json_object_new_int64(registry_revision));
 const char *encoded=ok?raw(stored):NULL;
 sqlite3_stmt *q=encoded?prep(s,"INSERT INTO configuration_context_advice(model,record,route,budget) VALUES(?,?,?,?) ON CONFLICT(model) DO UPDATE SET record=excluded.record,route=excluded.route,budget=excluded.budget"):NULL;
 if(q){bind_text(q,1,text(receipt,"model"));bind_text(q,2,encoded);bind_text(q,3,text(receipt,"routeHash"));sqlite3_bind_int64(q,4,json_object_get_int64(get(receipt,"selectedWindow")));}
 ok=done(q);json_object_put(stored);return ok;
}
