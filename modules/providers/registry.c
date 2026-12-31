#include "dunlin/provider_catalog.h"
#include "dunlin/our_free_model.h"
#include "retry_policy.h"
#define _POSIX_C_SOURCE 200809L
#include "../../desktop/config_registry.h"
#ifdef __APPLE__
#include "../../desktop/credential_route.h"
#endif
#include "../../desktop/config_import.h"
#include "../../desktop/connection_test.h"
#include "../../desktop/model_identity.h"
#include "../../desktop/context_advice.h"
#include "dunlin/static_config.h"
#include "dunlin/compact/protocol.h"
#include "dunlin/content_hash.h"
#include "dunlin/deepseek_account.h"
#include "dunlin/context_budget.h"
#include "dunlin/model_capabilities.h"
#include "dunlin/compact/json.h"
#include "dunlin/compact/agent.h"
#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <limits.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>

typedef struct json_object J;
static J *get(J *o,const char *key){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,key,&v);return v;}
static const char *text(J *o,const char *key){J *v=get(o,key);if(!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static int eq(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
#include "our_free_model.inc"
static int valid_text(const char *s,size_t limit,int empty){return s&&(empty||*s)&&strlen(s)<=limit&&ah_utf8_text(s,strlen(s));}
static int ident(const char *s){return valid_text(s,64,0)&&strspn(s,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")==strlen(s);}
static void add(J *o,const char *k,const char *s){json_object_object_add(o,k,json_object_new_string(s?s:""));}
static const char *raw(J *o){return json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN);}
static J *reply(int ok,const char *error,J *data){J *v=json_object_new_object();json_object_object_add(v,"ok",json_object_new_boolean(ok));if(error)add(v,"error",error);if(data)json_object_object_add(v,"data",data);return v;}
static J *fail(const char *error){return reply(0,error,NULL);}
static sqlite3_stmt *prep(dc_store *s,const char *sql){sqlite3_stmt *q=NULL;return sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)==SQLITE_OK?q:NULL;}
static void bind_text(sqlite3_stmt *q,int n,const char *v){sqlite3_bind_text(q,n,v,-1,SQLITE_TRANSIENT);}
static int done(sqlite3_stmt *q){int ok=q&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);return ok;}
static int sql(dc_store *s,const char *v){return sqlite3_exec(s->db,v,NULL,NULL,NULL)==SQLITE_OK;}
static void nonce(char id[65]){unsigned char bytes[32];sqlite3_randomness(sizeof bytes,bytes);dc_sha256(bytes,sizeof bytes,id);}
static int protocol(const char *v){return eq(v,"chat")||eq(v,"responses")||eq(v,"anthropic")||eq(v,"ollama")||eq(v,"gemini");}
static int endpoint(const char *v){
 if(!valid_text(v,2048,0))return 0;
 CURLU *url=curl_url();if(!url)return 0;char *scheme=NULL,*host=NULL,*part=NULL;
 int ok=curl_url_set(url,CURLUPART_URL,v,0)==CURLUE_OK&&curl_url_get(url,CURLUPART_SCHEME,&scheme,0)==CURLUE_OK&&curl_url_get(url,CURLUPART_HOST,&host,0)==CURLUE_OK&&*host&&(eq(scheme,"http")||eq(scheme,"https"));
 CURLUPart forbidden[]={CURLUPART_USER,CURLUPART_PASSWORD,CURLUPART_QUERY,CURLUPART_FRAGMENT};
 for(size_t i=0;i<sizeof forbidden/sizeof *forbidden;i++){if(curl_url_get(url,forbidden[i],&part,0)==CURLUE_OK){ok=0;curl_free(part);part=NULL;}}
 curl_free(scheme);curl_free(host);curl_url_cleanup(url);return ok;
}
static int integer(J *v,int64_t min,int64_t max){return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>=min&&json_object_get_int64(v)<=max&&(json_object_get_int64(v)<0||json_object_get_uint64(v)<=INT64_MAX);}
static int fields(J *v,const char *const *keys){
 if(!json_object_is_type(v,json_type_object))return 0;
 json_object_object_foreach(v,k,value){(void)value;int found=0;for(int i=0;keys[i];i++)if(eq(k,keys[i]))found=1;if(!found)return 0;}return 1;
}
static J *find(J *a,const char *id){for(size_t i=0;i<json_object_array_length(a);i++){J *v=json_object_array_get_idx(a,i);if(eq(text(v,"id"),id))return v;}return NULL;}
static const char *const provider_keys[]={"id","name","routeID","keyEnvironment","endpoint","protocolName","authentication","credentialRevision","credentialID","testModel","retryPolicy",NULL};
static const char *const model_keys[]={"id","name","endpoint","model","protocolName","maxOutput","providerID","credentialID","keyEnvironment","enableThinking","reasoningSupported","thinkingToggleSupported","reasoningCapabilities","reasoningEffort","temperature","inputModalities","systemPrompt","chatTemplate","authentication","credentialRevision","contextLimit","inputLimit","deploymentLimit","outputLimit","advertisedOutputLimit","contextBudget","contextPlanningInputLimit","contextSource","contextReserve","compactionStrategy","chatVisible","maxRounds","taskTimeoutMs","requestTimeoutMs","toolTimeoutMs",NULL};
/* Optional per-model limits; absence leaves the runtime default intact. */
static const struct {const char *profile,*runtime;int64_t min,max;} model_limits[]={
 {"maxRounds","max_rounds",1,UINT_MAX},
 {"taskTimeoutMs","task_timeout_ms",0,3600000},
 {"requestTimeoutMs","timeout_ms",1,3600000},
 {"toolTimeoutMs","tool_timeout_ms",1,3600000}
};
static int capability_schema(dc_store *);
static int capability_views(dc_store *,J *models);
static void capability_strip_view(J *model);
static const char *capability_normalize_models(J *old_registry,J *models,J *providers);
static int capability_remove_orphans(dc_store *,J *models);
static int capability_stage_limits(J *,const dc_model_capabilities_facts *);
static int deployment_schema(dc_store *);
static int advice_schema(dc_store *);
static int advice_views(dc_store *,J *);
static void advice_strip(J *);
static int advice_remove_orphans(dc_store *,J *);
static int advice_application_store(dc_store *,J *,int64_t);
static int advice_application_current(dc_store *,J *);
static int deployment_views(dc_store *,J *);
static int deployment_remove_orphans(dc_store *,J *);
static int optional_text(J *o,const char *k,size_t cap){J *v=get(o,k);return !v||valid_text(text(o,k),cap,1);}
static int optional_int(J *o,const char *k,int64_t min,int64_t max){J *v=get(o,k);return !v||integer(v,min,max);}
static int connection(J *v){const char *mode=text(v,"authentication");if(dc_plan_account_mode(mode)&&(!dc_plan_account_target(mode,text(v,"endpoint"),1)||!ident(text(v,"credentialID"))||json_object_get_int64(get(v,"credentialRevision"))<1||(eq(mode,"chatgpt-account")&&!eq(text(v,"protocolName"),"responses"))))return 0;if(eq(text(v,"authentication"),"deepseek-account")&&(!dc_deepseek_account_target(text(v,"endpoint"))||!eq(text(v,"protocolName"),"anthropic")||!ident(text(v,"credentialID"))||json_object_get_int64(get(v,"credentialRevision"))<1))return 0;return ident(text(v,"id"))&&valid_text(text(v,"name"),256,0)&&endpoint(text(v,"endpoint"))&&protocol(text(v,"protocolName"))&&(!get(v,"credentialID")||ident(text(v,"credentialID")))&&(!get(v,"authentication")||eq(text(v,"authentication"),"auto")||eq(text(v,"authentication"),"bearer")||eq(text(v,"authentication"),"none")||eq(text(v,"authentication"),"deepseek-account")||dc_plan_account_mode(text(v,"authentication")))&&optional_int(v,"credentialRevision",0,INT64_MAX);}
int dc_config_provider_valid(J *v){
 J *retry=get(v,"retryPolicy");
 dl_provider_retry_policy resolved;
 return fields(v,provider_keys)&&connection(v)&&(!get(v,"routeID")||ident(text(v,"routeID")))&&optional_text(v,"keyEnvironment",256)&&(!get(v,"testModel")||valid_text(text(v,"testModel"),512,0))&&
     (!retry||dl_provider_retry_resolve(retry,&resolved));
}
/* 编辑器、批量修改和最终注册校验必须共享协议映射。 */
#ifndef __APPLE__
static
#endif
int dc_model_effort_available(const char *wire,const char *effort,unsigned capabilities){
 if(!wire||!protocol(wire)||!effort)return 0;
 const char *names[]={"default","none","low","medium","high","xhigh","max","minimal","ultra"};
 dunlin_protocol protocol=eq(wire,"responses")?DUNLIN_PROTOCOL_RESPONSES:eq(wire,"anthropic")?DUNLIN_PROTOCOL_ANTHROPIC:eq(wire,"ollama")?DUNLIN_PROTOCOL_OLLAMA:eq(wire,"gemini")?DUNLIN_PROTOCOL_GEMINI:DUNLIN_PROTOCOL_CHAT;
 for(unsigned i=0;i<9;i++)if(eq(effort,names[i]))return dunlin_reasoning_available((dunlin_reasoning_level)i,capabilities,protocol);
 return 0;
}
static int request_options(J *v){
 const char *wire=text(v,"protocolName");J *temperature=get(v,"temperature");
 if(temperature){double value=json_object_get_double(temperature);if((!json_object_is_type(temperature,json_type_int)&&!json_object_is_type(temperature,json_type_double))||!(value>=0&&value<=2)||eq(wire,"anthropic"))return 0;}
 if((get(v,"enableThinking")||get(v,"chatTemplate"))&&!eq(wire,"chat"))return 0;
 if(get(v,"chatTemplate")&&!valid_text(text(v,"chatTemplate"),4096,0))return 0;
 unsigned capabilities=0;J *array=get(v,"reasoningCapabilities");
 if(array){if(!json_object_is_type(array,json_type_array)||json_object_array_length(array)>9)return 0;for(size_t i=0;i<json_object_array_length(array);i++){J *item=json_object_array_get_idx(array,i);const char *name=json_object_is_type(item,json_type_string)?json_object_get_string(item):NULL;unsigned bit=dunlin_reasoning_capability(name);if(!bit||strlen(name)!=(size_t)json_object_get_string_len(item)||(capabilities&bit))return 0;capabilities|=bit;}}
 const char *effort=text(v,"reasoningEffort");if(!get(v,"reasoningEffort")||eq(effort,"default"))return 1;
 return dc_model_effort_available(wire,effort,capabilities);
}
int dc_config_stage_thinking_control(J *model,const char *control){
 if(!control||!*control||strlen(control)>sizeof "thinking-off"-1)return -1;
 J *toggle=get(model,"thinkingToggleSupported");
 int has_toggle=eq(text(model,"protocolName"),"chat")&&
     json_object_is_type(toggle,json_type_boolean)&&json_object_get_boolean(toggle);
 int is_toggle=eq(control,"thinking-on")||eq(control,"thinking-off");
 if(is_toggle&&!has_toggle)return -1;

 J *original=NULL;
 if(json_object_deep_copy(model,&original,NULL)!=0||!original){json_object_put(original);return -2;}
 int is_default=eq(control,"default");
 if(is_toggle||is_default)json_object_object_del(model,"reasoningEffort");
 else{
  J *effort=json_object_new_string(control);
  if(!effort||json_object_object_add(model,"reasoningEffort",effort)){
   json_object_put(effort);json_object_put(original);return -2;
  }
 }
 if(has_toggle){
  if(is_default)json_object_object_del(model,"enableThinking");
  else{
   J *enabled=json_object_new_boolean(!eq(control,"thinking-off"));
   if(!enabled||json_object_object_add(model,"enableThinking",enabled)){
    json_object_put(enabled);json_object_put(original);return -2;
   }
  }
 }
 int result=request_options(model)?!json_object_equal(model,original):-1;
 json_object_put(original);return result;
}
static int legacy_options(J *v){
 J *copy=NULL;if(json_object_deep_copy(v,&copy,NULL))return 0;
 if(!eq(text(copy,"protocolName"),"chat")){json_object_object_del(copy,"enableThinking");json_object_object_del(copy,"chatTemplate");}
 else if(eq(text(copy,"chatTemplate"),""))json_object_object_del(copy,"chatTemplate");
 int valid=request_options(copy);json_object_put(copy);return valid;
}
static int validate_mode(J *models,J *providers,int legacy){
 if(!json_object_is_type(models,json_type_array)||!json_object_is_type(providers,json_type_array)||json_object_array_length(models)>1000||json_object_array_length(providers)>256)return 0;
 for(size_t i=0;i<json_object_array_length(providers);i++){
  J *v=json_object_array_get_idx(providers,i);if(!dc_config_provider_valid(v))return 0;
  for(size_t j=0;j<i;j++){J *old=json_object_array_get_idx(providers,j);if(eq(text(v,"id"),text(old,"id"))||eq(text(v,"routeID"),text(old,"routeID"))||eq(text(v,"routeID"),text(old,"id"))||eq(text(v,"id"),text(old,"routeID")))return 0;}
 }
 for(size_t i=0;i<json_object_array_length(models);i++){
  J *v=json_object_array_get_idx(models,i);if(!fields(v,model_keys)||!connection(v)||!valid_text(text(v,"model"),512,0)||!integer(get(v,"maxOutput"),DUNLIN_OUTPUT_TOKENS_MIN,DUNLIN_OUTPUT_TOKENS_MAX))return 0;
  if(eq(text(v,"protocolName"),"anthropic")&&!json_object_get_int64(get(v,"maxOutput")))return 0;
  for(size_t j=0;j<i;j++)if(eq(text(v,"id"),text(json_object_array_get_idx(models,j),"id")))return 0;
  if(!optional_text(v,"providerID",64)||!optional_text(v,"keyEnvironment",256)||!optional_text(v,"systemPrompt",65536)||!optional_text(v,"chatTemplate",4096)||!optional_text(v,"contextSource",512))return 0;
  const char *ints[]={"contextLimit","deploymentLimit","outputLimit","advertisedOutputLimit","contextBudget","contextPlanningInputLimit",NULL};for(int j=0;ints[j];j++)if(!optional_int(v,ints[j],1,INT32_MAX))return 0;
  for(size_t j=0;j<sizeof model_limits/sizeof *model_limits;j++){
   J *limit=NULL;
   if(json_object_object_get_ex(v,model_limits[j].profile,&limit)&&
      !integer(limit,model_limits[j].min,model_limits[j].max))return 0;
  }
  if(!optional_int(v,"inputLimit",1,4194304))return 0;
  if(!optional_int(v,"contextReserve",0,INT32_MAX)||(get(v,"enableThinking")&&!json_object_is_type(get(v,"enableThinking"),json_type_boolean)))return 0;
  if(get(v,"chatVisible")&&!json_object_is_type(get(v,"chatVisible"),json_type_boolean))return 0;
  if(get(v,"thinkingToggleSupported")&&!json_object_is_type(get(v,"thinkingToggleSupported"),json_type_boolean))return 0;
  if(get(v,"reasoningSupported")&&!json_object_is_type(get(v,"reasoningSupported"),json_type_boolean))return 0;
  J *input=get(v,"inputModalities");if(input){int has_text=0;if(!json_object_is_type(input,json_type_array)||!json_object_array_length(input)||json_object_array_length(input)>2)return 0;for(size_t j=0;j<json_object_array_length(input);j++){J *modality=json_object_array_get_idx(input,j);const char *name=json_object_is_type(modality,json_type_string)?json_object_get_string(modality):NULL;if(!name||strlen(name)!=(size_t)json_object_get_string_len(modality)||(!eq(name,"text")&&!eq(name,"image")))return 0;if(eq(name,"text"))has_text=1;for(size_t k=0;k<j;k++)if(json_object_equal(modality,json_object_array_get_idx(input,k)))return 0;}if(!has_text)return 0;}
  if((!request_options(v)&&(!legacy||!legacy_options(v)))||(get(v,"compactionStrategy")&&!eq(text(v,"compactionStrategy"),"recent")&&!eq(text(v,"compactionStrategy"),"semantic")))return 0;
  dc_context_capabilities cap={.model_limit=(uint64_t)json_object_get_int64(get(v,"contextLimit")),.deployment_limit=(uint64_t)json_object_get_int64(get(v,"deploymentLimit")),.selected_limit=(uint64_t)json_object_get_int64(get(v,"contextBudget")),.client_limit=4194304,.output_limit=DUNLIN_OUTPUT_TOKENS_MAX,.requested_output=(uint64_t)json_object_get_int64(get(v,"maxOutput")),.overhead_reserve=get(v,"contextReserve")?(uint64_t)json_object_get_int64(get(v,"contextReserve")):512};
  const char *out_keys[]={"outputLimit","advertisedOutputLimit",NULL};for(int j=0;out_keys[j];j++)if(get(v,out_keys[j])&&(uint64_t)json_object_get_int64(get(v,out_keys[j]))<cap.output_limit)cap.output_limit=(uint64_t)json_object_get_int64(get(v,out_keys[j]));
  uint64_t input_limit=(uint64_t)json_object_get_int64(get(v,"inputLimit"));
  dc_context_range range;if(cap.requested_output>cap.output_limit||dc_context_budget_with_input_limit(&cap,input_limit,&range)==DC_CONTEXT_INVALID)return 0;
  const char *provider=text(v,"providerID");if(provider&&*provider){J *p=find(providers,provider);if(!p||!eq(text(p,"endpoint"),text(v,"endpoint"))||!eq(text(p,"protocolName"),text(v,"protocolName")))return 0;const char *a=text(p,"authentication"),*b=text(v,"authentication"),*c=text(p,"credentialID"),*d=text(v,"credentialID");if(!eq(a?a:"auto",b?b:"auto")||!eq(c?c:"",d?d:"")||json_object_get_int64(get(p,"credentialRevision"))!=json_object_get_int64(get(v,"credentialRevision")))return 0;}
 }
 return strlen(raw(models))+strlen(raw(providers))<=1048576;
}
static int validate(J *models,J *providers){return validate_mode(models,providers,0);}
int dc_config_schema(dc_store *s){return sql(s,
 "CREATE TABLE IF NOT EXISTS configuration_registry(singleton INTEGER PRIMARY KEY CHECK(singleton=1),revision INTEGER NOT NULL,models TEXT NOT NULL,providers TEXT NOT NULL);"
 "INSERT OR IGNORE INTO configuration_registry VALUES(1,0,'[]','[]');"
 "CREATE TABLE IF NOT EXISTS configuration_model_visibility(model TEXT PRIMARY KEY,visible INTEGER NOT NULL CHECK(visible IN(0,1)));"
 "CREATE TABLE IF NOT EXISTS configuration_model_input_limits(id TEXT PRIMARY KEY,endpoint TEXT NOT NULL,wire_model TEXT NOT NULL,protocol TEXT NOT NULL,limit_tokens INTEGER NOT NULL CHECK(limit_tokens BETWEEN 1 AND 4194304));"
 "CREATE TABLE IF NOT EXISTS configuration_imports(id TEXT PRIMARY KEY,revision INTEGER NOT NULL,models TEXT NOT NULL,providers TEXT NOT NULL,warnings TEXT NOT NULL,expires INTEGER NOT NULL,consumed INTEGER NOT NULL DEFAULT 0);")&&dc_connection_test_schema(s)&&capability_schema(s)&&deployment_schema(s)&&advice_schema(s);}
/* UI presentation stays outside the strict model JSON understood by older
 * frozen clients. Their existing routes/history remain readable on rollback. */
static int presentation(dc_store *s,J *models){
 sqlite3_stmt *q=prep(s,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='configuration_model_visibility'");
 if(!q)return 0;int rc=sqlite3_step(q);sqlite3_finalize(q);if(rc==SQLITE_DONE)return 1;if(rc!=SQLITE_ROW)return 0;
 q=prep(s,"SELECT model,visible FROM configuration_model_visibility");if(!q)return 0;
 int ok=1;while((rc=sqlite3_step(q))==SQLITE_ROW){
  const char *id=(const char*)sqlite3_column_text(q,0);int visible=sqlite3_column_int(q,1);
  if(!id||sqlite3_column_type(q,1)!=SQLITE_INTEGER||(visible!=0&&visible!=1)){ok=0;break;}
  J *model=find(models,id);if(model)json_object_object_add(model,"chatVisible",json_object_new_boolean(visible));
 }sqlite3_finalize(q);return ok&&rc==SQLITE_DONE;
}
/* The old registry stays readable after a rollback. Reattach a bound only to
 * the same route, since an older writer may have changed the model in place. */
int dc_config_model_input_limit(dc_store *s,J *model,int64_t *limit){
 *limit=0;
 sqlite3_stmt *q=prep(s,"SELECT limit_tokens FROM configuration_model_input_limits WHERE id=? AND endpoint=? AND wire_model=? AND protocol=?");
 if(!q)return 0;
 bind_text(q,1,text(model,"id"));bind_text(q,2,text(model,"endpoint"));
 bind_text(q,3,text(model,"model"));bind_text(q,4,text(model,"protocolName"));
 int rc=sqlite3_step(q),ok=rc==SQLITE_DONE;
 if(rc==SQLITE_ROW){
  *limit=sqlite3_column_int64(q,0);
  ok=sqlite3_column_type(q,0)==SQLITE_INTEGER&&*limit>0&&*limit<=4194304;
 }
 sqlite3_finalize(q);return ok;
}
static int input_limits(dc_store *s,J *models){
 for(size_t i=0;i<json_object_array_length(models);i++){
  J *model=json_object_array_get_idx(models,i);int64_t limit;
  if(!dc_config_model_input_limit(s,model,&limit))return 0;
  if(limit)json_object_object_add(model,"inputLimit",json_object_new_int64(limit));
 }
 return 1;
}
/* 空闲轮询只需要变更号。完整目录还会读每个模型的能力记录，不应在每帧重复组装。 */
static J *registry_revision(dc_store *s){
 sqlite3_stmt *q=prep(s,"SELECT revision FROM configuration_registry WHERE singleton=1");
 int64_t version=q&&sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_type(q,0)==SQLITE_INTEGER?
     sqlite3_column_int64(q,0):-1;
 sqlite3_finalize(q);
 if(version<0)return fail("configuration_storage_error");
 J *data=json_object_new_object(),*value=json_object_new_int64(version);
 if(!data||!value||json_object_object_add(data,"revision",value)){
  json_object_put(value);json_object_put(data);return fail("configuration_storage_error");
 }
 return reply(1,NULL,data);
}
static J *list(dc_store *s){
 sqlite3_stmt *q=prep(s,"SELECT revision,models,providers FROM configuration_registry WHERE singleton=1");J *v=NULL;
 if(q&&sqlite3_step(q)==SQLITE_ROW){J *m=dunlin_json_parse((const char*)sqlite3_column_text(q,1),(size_t)sqlite3_column_bytes(q,1)),*p=dunlin_json_parse((const char*)sqlite3_column_text(q,2),(size_t)sqlite3_column_bytes(q,2));if(validate_mode(m,p,1)&&presentation(s,m)&&input_limits(s,m)&&capability_views(s,m)&&deployment_views(s,m)&&advice_views(s,m)){v=json_object_new_object();json_object_object_add(v,"revision",json_object_new_int64(sqlite3_column_int64(q,0)));json_object_object_add(v,"models",m);json_object_object_add(v,"providers",p);J *issues=json_object_new_array();for(size_t i=0;i<json_object_array_length(m);i++){J *model=json_object_array_get_idx(m,i);if(!request_options(model)){J *issue=json_object_new_object();add(issue,"id",text(model,"id"));add(issue,"error","unsupported_request_options");json_object_array_add(issues,issue);}}json_object_object_add(v,"modelIssues",issues);J *tests=dc_connection_tests(s,p);if(tests)json_object_object_add(v,"connectionTests",tests);else{json_object_put(v);v=NULL;}}else{json_object_put(m);json_object_put(p);}}sqlite3_finalize(q);return v;
}
#ifdef __APPLE__
static const char *const credential_fields[]={"authentication","credentialID","credentialRevision","keyEnvironment"};
#endif
static int same_runtime_options(J *a,J *b,int rotate_credential){
 if(!a||!b)return 0;J *x=NULL,*y=NULL;if(json_object_deep_copy(a,&x,NULL)||json_object_deep_copy(b,&y,NULL)){json_object_put(x);json_object_put(y);return 0;}
#ifdef __APPLE__
 if(rotate_credential)for(size_t i=0;i<sizeof credential_fields/sizeof *credential_fields;i++){
  json_object_object_del(x,credential_fields[i]);json_object_object_del(y,credential_fields[i]);
 }
#else
 (void)rotate_credential;
#endif
 json_object_object_del(x,"contextPlanningInputLimit");json_object_object_del(y,"contextPlanningInputLimit");
 json_object_object_del(x,"name");json_object_object_del(y,"name");json_object_object_del(x,"chatVisible");json_object_object_del(y,"chatVisible");capability_strip_view(x);capability_strip_view(y);advice_strip(x);advice_strip(y);int equal=json_object_equal(x,y);json_object_put(x);json_object_put(y);return equal;
}
static int same_runtime(J *a,J *b){return same_runtime_options(a,b,0);}
static int valid_update(J *models,J *providers,J *old_models){
 if(!validate_mode(models,providers,1))return 0;
 for(size_t i=0;i<json_object_array_length(models);i++){J *model=json_object_array_get_idx(models,i);if(!request_options(model)&&!same_runtime(model,find(old_models,text(model,"id"))))return 0;}return 1;
}
#ifdef __APPLE__
static int same_recovery_credential(J *before,J *after){
 if(!after||!json_object_equal(get(before,"providerID"),get(after,"providerID")))return 0;
 for(size_t i=0;i<sizeof credential_fields/sizeof *credential_fields;i++)
  if(!json_object_equal(get(before,credential_fields[i]),get(after,credential_fields[i])))return 0;
 return 1;
}
#endif
static int active_guard_with_live_edits(dc_store *s,J *old,J *models,int live_edits){
 sqlite3_stmt *q=prep(s,"SELECT DISTINCT " DC_CHAT_MODEL_ID
#ifdef __APPLE__
  ",CASE WHEN json_valid(r.snapshot)"
  " THEN json_type(r.snapshot,'$._public_settings.desktop_profile_id')='text'"
  " AND length(json_extract(r.snapshot,'$._public_settings.desktop_profile_id'))>0"
  " AND json_type(r.snapshot,'$._public_settings_raw')='text' ELSE 0 END"
  ",(r.status='running' AND r.finished IS NULL)"
  ",CASE WHEN json_valid(r.snapshot)"
  " THEN json_type(r.snapshot,'$._public_settings.desktop_auth')='text'"
  " AND json_type(r.snapshot,'$._public_settings.desktop_credential_revision')='integer'"
  " AND json_type(r.snapshot,'$._public_settings.base_url')='text'"
  " AND json_type(r.snapshot,'$._public_settings.model')='text'"
  " AND json_type(r.snapshot,'$._public_settings.protocol')='text' ELSE 0 END"
#endif
  " FROM chat_properties m JOIN chats c ON c.id=m.chat " DC_ACTIVE_RUN_JOIN " WHERE " DC_MODEL_CONFIGURATION_LOCKED);
 if(!q)return 0;int rc,ok=1;
#ifndef __APPLE__
 (void)live_edits;
#endif
 while((rc=sqlite3_step(q))==SQLITE_ROW){const char *id=(const char*)sqlite3_column_text(q,0);
  if(id){
   J *before=find(get(old,"models"),id),*after=find(models,id);
#ifdef __APPLE__
   if(live_edits&&before&&after&&sqlite3_column_int(q,1)){
    int pinned=sqlite3_column_int(q,3)&&json_object_equal(get(before,"providerID"),get(after,"providerID"));
    if(sqlite3_column_int(q,2)&&(pinned||same_recovery_credential(before,after)))continue;
    if(pinned&&same_runtime_options(before,after,1))continue;
   }
#endif
   if(before&&!same_runtime(before,after))ok=0;
  }
  else for(size_t i=0;i<json_object_array_length(get(old,"models"));i++){J *before=json_object_array_get_idx(get(old,"models"),i);if(!same_runtime(before,find(models,text(before,"id"))))ok=0;}
 }
 sqlite3_finalize(q);return ok&&rc==SQLITE_DONE;
}
static int active_guard(dc_store *s,J *old,J *models){
 return active_guard_with_live_edits(s,old,models,0);
}
static int publish(dc_store *s,J *models,J *providers,int64_t revision){
 J *stored=NULL;if(json_object_deep_copy(models,&stored,NULL)||!stored)return 0;
 for(size_t i=0;i<json_object_array_length(stored);i++){
  J *model=json_object_array_get_idx(stored,i);
  json_object_object_del(model,"chatVisible");json_object_object_del(model,"inputLimit");capability_strip_view(model);advice_strip(model);
 }
 if(!sql(s,"SAVEPOINT configuration_presentation_publish")){json_object_put(stored);return 0;}
 sqlite3_stmt *q=prep(s,"UPDATE configuration_registry SET models=?,providers=?,revision=revision+1 WHERE singleton=1 AND revision=? AND revision<9223372036854775807");
 if(q){bind_text(q,1,raw(stored));bind_text(q,2,raw(providers));sqlite3_bind_int64(q,3,revision);}int ok=done(q)&&sqlite3_changes(s->db)==1;json_object_put(stored);
 if(ok)ok=sql(s,"DELETE FROM configuration_model_visibility");
 for(size_t i=0;ok&&i<json_object_array_length(models);i++){
  J *model=json_object_array_get_idx(models,i),*visible=get(model,"chatVisible");if(!visible)continue;
  q=prep(s,"INSERT INTO configuration_model_visibility(model,visible) VALUES(?,?)");if(q){bind_text(q,1,text(model,"id"));sqlite3_bind_int(q,2,json_object_get_boolean(visible));}ok=done(q);
 }
 if(ok)ok=sql(s,"DELETE FROM configuration_model_input_limits");
 for(size_t i=0;ok&&i<json_object_array_length(models);i++){
  J *model=json_object_array_get_idx(models,i),*input=get(model,"inputLimit");if(!input)continue;
  q=prep(s,"INSERT INTO configuration_model_input_limits(id,endpoint,wire_model,protocol,limit_tokens) VALUES(?,?,?,?,?)");
  if(q){bind_text(q,1,text(model,"id"));bind_text(q,2,text(model,"endpoint"));bind_text(q,3,text(model,"model"));bind_text(q,4,text(model,"protocolName"));sqlite3_bind_int64(q,5,json_object_get_int64(input));}
  ok=done(q);
 }
 if(ok)ok=capability_remove_orphans(s,models)&&deployment_remove_orphans(s,models)&&advice_remove_orphans(s,models);
 if(ok)ok=sql(s,"RELEASE configuration_presentation_publish");
 if(!ok){sql(s,"ROLLBACK TO configuration_presentation_publish");sql(s,"RELEASE configuration_presentation_publish");}return ok;
}

static J *save_registry(dc_store *s,J *r,int live_edits){
 J *models=NULL,*providers=get(r,"providers"),*old=list(s);if(!old)return fail("configuration_storage_error");
 if(json_object_deep_copy(get(r,"models"),&models,NULL)||!json_object_is_type(models,json_type_array)){json_object_put(old);json_object_put(models);return fail("configuration_invalid");}
 int64_t rev=json_object_get_int64(get(old,"revision"));
 if(!integer(get(r,"revision"),0,INT64_MAX)||json_object_get_int64(get(r,"revision"))!=rev){json_object_put(models);json_object_put(old);return fail("configuration_revision_conflict");}
 for(size_t i=0;i<json_object_array_length(models);i++)advice_strip(json_object_array_get_idx(models,i));
 const char *normalization=capability_normalize_models(old,models,providers);
 if(normalization){json_object_put(models);json_object_put(old);return fail(normalization);}
 if(!valid_update(models,providers,get(old,"models"))){json_object_put(models);json_object_put(old);return fail("configuration_invalid");}
 J *application=get(r,"contextAdviceApplication"),*receipt=NULL;const char *advice_error_code=NULL;
 if(application){
  receipt=dc_reference_advice_application(s,application,get(old,"models"),models,&advice_error_code);
  if(!receipt){json_object_put(models);json_object_put(old);return fail(advice_error_code?advice_error_code:"configuration_advice_invalid");}
 }
 int started=receipt?sql(s,"SAVEPOINT configuration_advice_application"):0;
 int ok=(!receipt||started)&&(!receipt||advice_application_current(s,receipt));
 /* Check the active route in the same snapshot that publishes the models. */
 int blocked=ok&&!active_guard_with_live_edits(s,old,models,live_edits);
#ifdef __APPLE__
 /* 仅接受宿主本次暂存的新引用。保留旧快照直到发布结果可核对，失败不生成清理依据。 */
 J *rotation=get(r,"credentialRotation");
 J *previous=rotation&&ok&&!blocked?json_object_get(old):NULL;
#endif
 json_object_put(old);
 if(blocked)ok=0;
 if(ok)ok=publish(s,models,providers,rev);
 if(ok&&receipt)ok=advice_application_store(s,receipt,rev+1)&&advice_application_current(s,receipt);
 if(started){
  if(ok)ok=sql(s,"RELEASE configuration_advice_application");
  if(!ok){sql(s,"ROLLBACK TO configuration_advice_application");sql(s,"RELEASE configuration_advice_application");}
 }
 json_object_put(receipt);json_object_put(models);
 if(blocked)return fail("configuration_active_route");
 J *saved=ok?list(s):NULL;
#ifdef __APPLE__
 if(previous&&saved){
  const char *ref=dc_credential_rotation_source(previous,saved,text(rotation,"section"),text(rotation,"id"),
                                                text(rotation,"replacement"));
  if(ref)add(saved,"retiredCredential",ref);
 }
 json_object_put(previous);
#endif
 if(!ok)return fail(application?"configuration_advice_stale":"configuration_revision_or_storage_error");
 return reply(1,NULL,saved);
}
static J *save(dc_store *s,J *r,int live_edits){
#ifdef __APPLE__
 /* Switching already owns its transaction. Advice requires an autocommit
    read-only preview, then owns a savepoint covering both writes. */
 if(!sqlite3_get_autocommit(s->db)||get(r,"contextAdviceApplication"))return save_registry(s,r,live_edits);
 if(!sql(s,"BEGIN IMMEDIATE"))return fail("configuration_storage_error");
 J *result=save_registry(s,r,live_edits);
 if(json_object_get_boolean(get(result,"ok"))&&get(result,"data")&&sql(s,"COMMIT"))return result;
 sql(s,"ROLLBACK");
 if(!json_object_get_boolean(get(result,"ok")))return result;
 json_object_put(result);
 return fail("configuration_storage_error");
#else
 return save_registry(s,r,live_edits);
#endif
}
static void warning(J *a,const char *v){json_object_array_add(a,json_object_new_string(v));}
static int copy_key(J *to,J *from,const char *source,const char *target){J *v=get(from,source);if(v)json_object_object_add(to,target,json_object_get(v));return v!=NULL;}
static J *model_settings(dc_store *s,J *r){
 const char *id=text(r,"id");if(!ident(id)||!integer(get(r,"revision"),0,INT64_MAX))return fail("configuration_invalid");J *registry=list(s);if(!registry)return fail("configuration_storage_error");
 if(json_object_get_int64(get(registry,"revision"))!=json_object_get_int64(get(r,"revision"))){json_object_put(registry);return fail("configuration_revision_conflict");}
 J *model=find(get(registry,"models"),id);if(!model){json_object_put(registry);return fail("configuration_model_missing");}if(!request_options(model)){json_object_put(registry);return fail("configuration_model_options_unsupported");}J *cfg=json_object_new_object();if(!cfg){json_object_put(registry);return fail("configuration_storage_error");}
 const char *mapping[][2]={{"endpoint","base_url"},{"model","model"},{"protocolName","protocol"},{"maxOutput","max_tokens"},{"temperature","temperature"},{"reasoningCapabilities","reasoning_capabilities"},{"reasoningEffort","reasoning_effort"},{"enableThinking","enable_thinking"},{"chatTemplate","omlx_chat_template"}};
 for(size_t i=0;i<sizeof mapping/sizeof *mapping;i++)copy_key(cfg,model,mapping[i][0],mapping[i][1]);
#ifdef __APPLE__
 J *output_limit=get(model,"maxOutput");
 if(output_limit&&!json_object_get_int64(output_limit))
  json_object_object_add(cfg,"max_response_bytes",json_object_new_int(0));
#endif
 for(size_t i=0;i<sizeof model_limits/sizeof *model_limits;i++)copy_key(cfg,model,model_limits[i].profile,model_limits[i].runtime);
 copy_key(cfg,model,"inputModalities","desktop_input_modalities");
 if(eq(text(model,"reasoningEffort"),"default"))json_object_object_del(cfg,"reasoning_effort");
 J *caps=get(cfg,"reasoning_capabilities");if(caps&&!json_object_array_length(caps))json_object_object_del(cfg,"reasoning_capabilities");
 const char *prompt=text(model,"systemPrompt");
#ifdef __APPLE__
 /* 绝对路径用于宿主文件。隔离写入要指向工作副本，不能误导模型直接改原文件。 */
 #define DC_MACOS_RESULT_GUIDE \
  "Never claim execution without evidence. " \
  "Use absolute file paths for host file tools. For isolated shell or exec edits, use project-relative file operands inside the command. Follow the active tool schema for workspace-relative identifiers. " \
  "Use only tools offered in this turn. Before editing, read the current file and pass expected_sha256 in the form required by the tool. " \
  "Use complete results directly. Poll only pending jobs with a returned job_id."
 if(!prompt)prompt=eq(text(model,"protocolName"),"chat")?
  "Answer chat directly. When a tool is needed, send a native function call and wait for its result. "
  "Do not reply with the function name and arguments as text. " DC_MACOS_RESULT_GUIDE:
  "Answer chat directly. Use tools for requested actions. " DC_MACOS_RESULT_GUIDE;
 #undef DC_MACOS_RESULT_GUIDE
#else
 if(!prompt)prompt="You are a coding assistant. Reply to ordinary chat directly. For project changes use provided tools and rely on results. Read existing files first and pass their expected_sha256 to write_file or patch_file. Paths are project-relative and may include subdirectories. Never claim execution without tool evidence.";
#endif
 add(cfg,"system_prompt",prompt);
 add(cfg,"desktop_auth",text(model,"authentication")?text(model,"authentication"):"auto");add(cfg,"desktop_tools","noTools");add(cfg,"desktop_profile_id",id);json_object_object_add(cfg,"desktop_credential_revision",json_object_new_int64(json_object_get_int64(get(model,"credentialRevision"))));
 if(eq(text(model,"authentication"),"chatgpt-account"))json_object_object_add(cfg,"stream",json_object_new_boolean(1));
 const char *provider=text(model,"providerID"),*credential=text(model,"credentialID");if(provider&&*provider)add(cfg,"desktop_provider_id",provider);if(credential||(provider&&*provider))add(cfg,"desktop_credential_id",credential?credential:provider);
 J *route=provider&&*provider?find(get(registry,"providers"),provider):NULL;
#ifdef __APPLE__
 if(route)copy_key(cfg,route,"retryPolicy","desktop_retry_policy");
#else
 if(route&&!eq(text(route,"retryPolicy"),"off"))copy_key(cfg,route,"retryPolicy","desktop_retry_policy");
#endif
 J *historical=get(model,"contextAdviceReceipt");
 if(historical)json_object_object_add(cfg,"desktop_context_advice",json_object_get(historical));
 json_object_put(registry);return reply(1,NULL,cfg);
}
J *dc_config_workflow_route(dc_store *s,const char *code,const char *name){
 if(!code||(*code&&!ident(code))||!valid_text(name,512,0))return fail("configuration_invalid");
 J *registry=list(s);if(!registry)return fail("configuration_storage_error");
 J *models=get(registry,"models"),*model=NULL;
 int selected;
 if(*code)selected=dc_provider_catalog_find(get(registry,"providers"),models,code,name,&model);
 else {
  selected=DC_CATALOG_MODEL_MISSING;
  for(size_t i=0;i<json_object_array_length(models);i++){
   J *candidate=json_object_array_get_idx(models,i);
   const char *provider=text(candidate,"providerID");
   if(provider&&*provider)continue;
   if(!eq(name,text(candidate,"id"))&&!eq(name,text(candidate,"model"))&&!eq(name,text(candidate,"name")))continue;
   if(model){selected=DC_CATALOG_AMBIGUOUS;break;}
   model=candidate;selected=DC_CATALOG_MATCH;
  }
 }
 if(selected!=DC_CATALOG_MATCH){json_object_put(registry);return fail(selected==DC_CATALOG_PROVIDER_MISSING?"configuration_provider_missing":selected==DC_CATALOG_MODEL_MISSING?"configuration_model_missing":selected==DC_CATALOG_AMBIGUOUS?"configuration_model_ambiguous":"configuration_invalid");}
 J *query=json_object_new_object();add(query,"id",text(model,"id"));json_object_object_add(query,"revision",json_object_get(get(registry,"revision")));
 J *result=model_settings(s,query);json_object_put(query);
 if(json_object_get_boolean(get(result,"ok"))){
  J *data=json_object_new_object();json_object_object_add(data,"settings",json_object_get(get(result,"data")));json_object_object_add(data,"profile",json_object_get(model));json_object_object_add(data,"revision",json_object_get(get(registry,"revision")));json_object_object_add(result,"data",data);
 }
 json_object_put(registry);return result;
}
/* The public lookup still requires a named provider. */
static J *resolve_model(dc_store *s,J *r){
 const char *code=text(r,"provider");
 return code&&*code?dc_config_workflow_route(s,code,text(r,"model")):fail("configuration_invalid");
}
static J *apply_capabilities(dc_store *s,J *r){
 const char *id=text(r,"id"),*source=text(r,"source");
 if(!ident(id)||!integer(get(r,"revision"),0,INT64_MAX)||!integer(get(r,"contextLimit"),0,INT32_MAX)||!integer(get(r,"outputLimit"),0,INT32_MAX)||!optional_int(r,"inputLimit",0,4194304)||(!eq(source,"provider-model-inventory")&&!eq(source,"provider-input-limit-conservative")))return fail("configuration_invalid");
 J *registry=list(s);if(!registry)return fail("configuration_storage_error");
 if(json_object_get_int64(get(registry,"revision"))!=json_object_get_int64(get(r,"revision"))){json_object_put(registry);return fail("configuration_revision_conflict");}
 J *model=find(get(registry,"models"),id);if(!model){json_object_put(registry);return fail("configuration_model_missing");}
 if(!request_options(model)){json_object_put(registry);return fail("configuration_model_options_unsupported");}
 uint64_t window=(uint64_t)json_object_get_int64(get(r,"contextLimit")),output=(uint64_t)json_object_get_int64(get(r,"outputLimit"));
 J *reported_input=get(r,"inputLimit");
 if(reported_input){
  uint64_t input=(uint64_t)json_object_get_int64(reported_input);
  json_object_object_del(model,"inputLimit");
  if(input)json_object_object_add(model,"inputLimit",json_object_new_int64((int64_t)input));
 }
 json_object_object_del(model,"contextLimit");json_object_object_del(model,"contextSource");json_object_object_del(model,"advertisedOutputLimit");
 if(window){json_object_object_add(model,"contextLimit",json_object_new_int64((int64_t)window));add(model,"contextSource",!reported_input&&eq(source,"provider-input-limit-conservative")?"服务返回输入上限，作为保守总窗口使用":"服务模型目录声明");}
 else if(get(model,"inputLimit"))add(model,"contextSource","服务模型目录仅声明输入上限");
 if(output)json_object_object_add(model,"advertisedOutputLimit",json_object_new_int64((int64_t)output));
 uint64_t deployment=(uint64_t)json_object_get_int64(get(model,"deploymentLimit"));if(!window||(deployment&&deployment<window))window=deployment;if(window>4194304)window=4194304;
 uint64_t requested=(uint64_t)json_object_get_int64(get(model,"maxOutput")),reserve=get(model,"contextReserve")?(uint64_t)json_object_get_int64(get(model,"contextReserve")):512;
 if(output&&requested>output)requested=output;uint64_t manual=(uint64_t)json_object_get_int64(get(model,"outputLimit"));if(manual&&requested>manual)requested=manual;
 if(window){if(reserve+1>=window){json_object_put(registry);return fail("configuration_capability_conflict");}uint64_t recommended=window/4;if(!recommended)recommended=1;if(requested>recommended)requested=recommended;if(requested>window-reserve-1)requested=window-reserve-1;}
 json_object_object_add(model,"maxOutput",json_object_new_int64((int64_t)requested));uint64_t selected=(uint64_t)json_object_get_int64(get(model,"contextBudget"));if(!window||selected>window||(selected&&selected<requested+reserve+1))json_object_object_del(model,"contextBudget");
 J *request=json_object_new_object();json_object_object_add(request,"revision",json_object_get(get(r,"revision")));json_object_object_add(request,"models",json_object_get(get(registry,"models")));json_object_object_add(request,"providers",json_object_get(get(registry,"providers")));J *result=save(s,request,0);json_object_put(request);json_object_put(registry);return result;
}
static int runtime_fields(J *v,int top){
 static const char *const keys[]={"base_url","model","protocol","max_tokens","key_env","enable_thinking","system_prompt","omlx_chat_template","api_key","key","reasoning_effort","reasoning_capabilities","temperature",NULL};
 static const char *const extras[]={"models","active_model","workspace","session_dir","stream","show_reasoning",NULL};
 if(!json_object_is_type(v,json_type_object))return 0;
 json_object_object_foreach(v,k,value){(void)value;int found=0;for(int i=0;keys[i];i++)if(eq(k,keys[i]))found=1;if(top)for(int i=0;extras[i];i++)if(eq(k,extras[i]))found=1;
  for(size_t i=0;i<sizeof model_limits/sizeof *model_limits;i++)if(eq(k,model_limits[i].runtime)){
   if(!integer(value,model_limits[i].min,model_limits[i].max))return 0;
   found=1;
  }
  if(!found)return 0;
 }return 1;
}
static J *runtime_model(J *defaults,J *v,const char *name,J *warnings){
 if(!runtime_fields(v,v==defaults))return NULL;J *p=json_object_new_object();char id[65];nonce(id);add(p,"id",id);add(p,"name",name);add(p,"protocolName","chat");json_object_object_add(p,"maxOutput",json_object_new_int(4096));
 J *layers[]={defaults,v};const char *mapping[][2]={{"base_url","endpoint"},{"model","model"},{"protocol","protocolName"},{"max_tokens","maxOutput"},{"key_env","keyEnvironment"},{"enable_thinking","enableThinking"},{"system_prompt","systemPrompt"},{"omlx_chat_template","chatTemplate"},{"temperature","temperature"},{"reasoning_effort","reasoningEffort"},{"reasoning_capabilities","reasoningCapabilities"}};
 for(int i=0;i<(v==defaults?1:2);i++){for(size_t j=0;j<sizeof mapping/sizeof *mapping;j++)copy_key(p,layers[i],mapping[j][0],mapping[j][1]);for(size_t j=0;j<sizeof model_limits/sizeof *model_limits;j++)copy_key(p,layers[i],model_limits[j].runtime,model_limits[j].profile);
  if(get(layers[i],"api_key")||get(layers[i],"key"))warning(warnings,"Credential value omitted; enter it separately in Keychain.");
 }
 return p;
}
static J *preview(dc_store *s,J *r){
 const char *source=text(r,"source");if(!valid_text(source,1048576,0))return fail("configuration_source_invalid");dc_static_config_error parse_error;
 J *parsed=dc_static_config_parse(source,strlen(source),&parse_error);if(!parsed){
  static const char *const codes[]={"ok","static_syntax","static_limit","static_tag","static_alias","static_duplicate","static_key","static_document","static_root","static_encoding","static_memory"};
  J *out=fail("configuration_source_invalid"),*diagnostic=json_object_new_object();add(diagnostic,"code",parse_error.code<=DC_STATIC_MEMORY?codes[parse_error.code]:"static_syntax");json_object_object_add(diagnostic,"line",json_object_new_int64((int64_t)parse_error.line));json_object_object_add(diagnostic,"column",json_object_new_int64((int64_t)parse_error.column));json_object_object_add(out,"diagnostic",diagnostic);return out;
 }
 J *old=list(s);if(!old){json_object_put(parsed);return fail("configuration_storage_error");}
 J *models=json_object_new_array(),*providers=json_object_new_array(),*warnings=json_object_new_array(),*diagnostic=NULL,*source_providers=json_object_new_object();int ok=1;
 if(eq(text(parsed,"format"),"dunlin.config")){
  /* Portable declarations may contain a prior read-only UI projection. Import
   * drops that origin claim; only a fresh host observation can establish it. */
  J *declared=get(parsed,"models");
  if(json_object_is_type(declared,json_type_array))for(size_t i=0;i<json_object_array_length(declared);i++)
   capability_strip_view(json_object_array_get_idx(declared,i));
  const char *const keys[]={"format","version","models","providers",NULL};ok=fields(parsed,keys)&&integer(get(parsed,"version"),1,1)&&validate(get(parsed,"models"),get(parsed,"providers"));
  J *mapping=json_object_new_object();
  if(ok)for(size_t i=0;i<json_object_array_length(get(parsed,"providers"));i++){J *v=NULL;json_object_deep_copy(json_object_array_get_idx(get(parsed,"providers"),i),&v,NULL);if(!v){ok=0;break;}char id[65];nonce(id);add(mapping,text(v,"id"),id);add(v,"id",id);json_object_object_del(v,"credentialID");json_object_object_add(v,"credentialRevision",json_object_new_int(0));dc_config_import_fresh_alias(v,get(old,"providers"),providers,warnings);json_object_array_add(providers,v);}
  if(ok)for(size_t i=0;i<json_object_array_length(get(parsed,"models"));i++){J *v=NULL;json_object_deep_copy(json_object_array_get_idx(get(parsed,"models"),i),&v,NULL);if(!v){ok=0;break;}char id[65];nonce(id);add(v,"id",id);const char *p=text(v,"providerID");if(p&&*p)add(v,"providerID",text(mapping,p));json_object_object_del(v,"credentialID");json_object_object_add(v,"credentialRevision",json_object_new_int(0));if(get(v,"contextLimit")||get(v,"inputLimit")||get(v,"advertisedOutputLimit"))add(v,"contextSource","导入配置声明（尚未联调核验）");json_object_array_add(models,v);}
  json_object_put(mapping);warning(warnings,"imported_routes_are_new");
 }else{
  int dsh=dc_config_import_dsh(parsed,get(old,"providers"),models,providers,warnings,source_providers,&diagnostic);
  if(dsh<0)ok=0;
  else if(!dsh){
  ok=runtime_fields(parsed,1);J *routes=get(parsed,"models");if(routes&&!json_object_is_type(routes,json_type_object))ok=0;
  if(ok&&routes){json_object_object_foreach(routes,name,v){J *p=runtime_model(parsed,v,name,warnings);if(!p){ok=0;break;}json_object_array_add(models,p);}}
  else if(ok){J *p=runtime_model(parsed,parsed,"Imported model",warnings);if(p)json_object_array_add(models,p);else ok=0;}
  warning(warnings,"static_runtime_subset_only");
  }
 }
 json_object_put(parsed);if(!ok||!json_object_array_length(models)||!validate(models,providers)){json_object_put(source_providers);json_object_put(old);json_object_put(models);json_object_put(providers);json_object_put(warnings);J *out=fail("configuration_unsupported_or_invalid");if(diagnostic)json_object_object_add(out,"diagnostic",diagnostic);return out;}json_object_put(diagnostic);
 int64_t revision=json_object_get_int64(get(old,"revision"));json_object_put(old);char id[65];nonce(id);
 if(!sql(s,"DELETE FROM configuration_imports WHERE consumed<>0 OR expires<unixepoch()")){json_object_put(source_providers);json_object_put(models);json_object_put(providers);json_object_put(warnings);return fail("configuration_storage_error");}
 sqlite3_stmt *q=prep(s,"INSERT INTO configuration_imports(id,revision,models,providers,warnings,expires) VALUES(?,?,?,?,?,unixepoch()+600)");if(q){bind_text(q,1,id);sqlite3_bind_int64(q,2,revision);bind_text(q,3,raw(models));bind_text(q,4,raw(providers));bind_text(q,5,raw(warnings));}ok=done(q);
 J *data=json_object_new_object();json_object_object_add(data,"sourceProviders",source_providers);add(data,"plan",id);json_object_object_add(data,"revision",json_object_new_int64(revision));json_object_object_add(data,"models",models);json_object_object_add(data,"providers",providers);json_object_object_add(data,"warnings",warnings);json_object_object_add(data,"lifetimeSeconds",json_object_new_int(600));if(!ok){json_object_put(data);return fail("configuration_storage_error");}return reply(1,NULL,data);
}
static J *apply(dc_store *s,J *r){
 const char *id=text(r,"plan");if(!ident(id)||!json_object_is_type(get(r,"confirmed"),json_type_boolean)||!json_object_get_boolean(get(r,"confirmed")))return fail("configuration_confirmation_required");
 if(!sql(s,"BEGIN IMMEDIATE"))return fail("configuration_storage_error");
 sqlite3_stmt *q=prep(s,"SELECT revision,models,providers FROM configuration_imports WHERE id=? AND consumed=0 AND expires>=unixepoch()");if(q)bind_text(q,1,id);int found=q&&sqlite3_step(q)==SQLITE_ROW;int64_t revision=found?sqlite3_column_int64(q,0):-1;J *m=found?dunlin_json_parse((const char*)sqlite3_column_text(q,1),(size_t)sqlite3_column_bytes(q,1)):NULL,*p=found?dunlin_json_parse((const char*)sqlite3_column_text(q,2),(size_t)sqlite3_column_bytes(q,2)):NULL;sqlite3_finalize(q);
 J *current=list(s);int ok=current&&json_object_get_int64(get(current,"revision"))==revision&&validate(m,p);
 if(ok){for(size_t i=0;i<json_object_array_length(m);i++){J *v=json_object_array_get_idx(m,i);if(find(get(current,"models"),text(v,"id")))ok=0;json_object_array_add(get(current,"models"),json_object_get(v));}for(size_t i=0;i<json_object_array_length(p);i++){J *v=json_object_array_get_idx(p,i);if(find(get(current,"providers"),text(v,"id")))ok=0;json_object_array_add(get(current,"providers"),json_object_get(v));}}
 if(ok)for(size_t i=0;i<json_object_array_length(get(current,"models"));i++)
  capability_strip_view(json_object_array_get_idx(get(current,"models"),i));
 ok=ok&&validate_mode(get(current,"models"),get(current,"providers"),1)&&publish(s,get(current,"models"),get(current,"providers"),revision);
 if(ok){q=prep(s,"UPDATE configuration_imports SET consumed=1 WHERE id=? AND consumed=0");if(q)bind_text(q,1,id);ok=done(q)&&sqlite3_changes(s->db)==1;}
 if(!ok||!sql(s,"COMMIT")){sql(s,"ROLLBACK");ok=0;}json_object_put(m);json_object_put(p);json_object_put(current);return ok?reply(1,NULL,list(s)):fail("configuration_plan_stale_or_storage_error");
}
#include "capability_records.inc"
#include "deployment_records.inc"
#include "advice_records.inc"
J *dc_config_request(dc_store *s,J *r){
 const char *op=text(r,"op");if(eq(op,"config.list")){J *v=list(s);return v?reply(1,NULL,v):fail("configuration_storage_error");}
 if(eq(op,"config.revision")&&json_object_object_length(r)==1)return registry_revision(s);
 if(eq(op,"config.model"))return model_settings(s,r);
 if(eq(op,"config.resolve"))return resolve_model(s,r);
 if(eq(op,"config.capabilities"))return apply_capabilities(s,r);
 if(eq(op,"config.save"))return save(s,r,1);
 if(eq(op,"config.preview"))return preview(s,r);
 if(eq(op,"config.apply"))return apply(s,r);
 return fail("configuration_operation_unknown");
}
