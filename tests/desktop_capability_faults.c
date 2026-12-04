/* Actual canonical registry + SDK/SQLite with callee faults. Synthetic facts
 * and transport seam; no real service/model/user-state acceptance claim. */
#include "dunlin/desktop.h"
#include "dunlin/model_capabilities.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int fingerprint_b,fail_b,fail_array;
static int fault_fingerprint(struct json_object *,const dc_model_capabilities_binding *,char[65]);
static struct json_object *fault_array(void);
static char *fault_probe(const char *,const char *,const dc_hooks *);
#define dc_model_capabilities_fingerprint fault_fingerprint
#define json_object_new_array fault_array
#define dc_probe_model fault_probe
#include "../modules/providers/registry.c"
#undef dc_model_capabilities_fingerprint
#undef json_object_new_array
#undef dc_probe_model
static int fault_fingerprint(J *record,const dc_model_capabilities_binding *binding,char out[65]){
 if(!strcmp(binding->model_id,"model-B")&&++fingerprint_b==fail_b)return 0;
 return dc_model_capabilities_fingerprint(record,binding,out);
}
static J *fault_array(void){if(fail_array){fail_array=0;return NULL;}return json_object_new_array();}
static char *fault_probe(const char *configuration,const char *secret,const dc_hooks *hooks){
 (void)configuration;(void)secret;(void)hooks;
 return strdup("{\"ok\":true,\"modelFound\":true,\"contextLimit\":8192,\"inputLimit\":4096,\"outputLimit\":2048,\"inputModalities\":[\"text\"]}");
}
static char *snapshot(dc_store *s){
 sqlite3_stmt *q=prep(s,"SELECT json_array(revision,models,providers,(SELECT json_group_array(json_array(model,record,fingerprint,invalidated)) FROM configuration_model_capabilities)) FROM configuration_registry");
 assert(q&&sqlite3_step(q)==SQLITE_ROW);char *out=strdup((const char*)sqlite3_column_text(q,0));sqlite3_finalize(q);assert(out);return out;
}
int main(int argc,char **argv){
 assert(argc==2);dc_store *s=dc_open(argv[1]);assert(s);
 const char *fixture="{\"op\":\"config.save\",\"revision\":0,\"providers\":[],\"models\":[{\"id\":\"A\",\"name\":\"A\",\"endpoint\":\"http://127.0.0.1:9/v1\",\"model\":\"model-A\",\"protocolName\":\"chat\",\"authentication\":\"none\",\"maxOutput\":128,\"contextLimit\":8192,\"contextBudget\":4096},{\"id\":\"B\",\"name\":\"B\",\"endpoint\":\"http://127.0.0.1:9/v1\",\"model\":\"model-B\",\"protocolName\":\"chat\",\"authentication\":\"none\",\"maxOutput\":128,\"contextLimit\":8192,\"contextBudget\":4096}]}";
 J *request=dunlin_json_parse(fixture,strlen(fixture));
 if(!request){fputs("request parse failed\n",stderr);return 2;}
 J *reply=dc_config_request(s,request);assert(json_object_get_boolean(get(reply,"ok")));json_object_put(reply);json_object_put(request);
 J *config=list(s);assert(config);
 for(size_t i=0;i<2;i++){
  J *model=json_object_array_get_idx(get(config,"models"),i);char deployment[65],protocol_revision[96],stamp[65];dc_model_capabilities_binding binding;
  assert(capability_binding(model,&binding,deployment,protocol_revision));
  dc_model_capabilities_facts facts={.context_limit=8192,.input_limit=4096,.output_limit=2048,.input_modalities=DC_MODEL_CAPABILITIES_TEXT,.source={DC_MODEL_CAPABILITIES_SERVICE_REPORTED,"synthetic-receipt",1}};
  J *record=dc_model_capabilities_encode(&binding,&facts);assert(record&&dc_model_capabilities_fingerprint(record,&binding,stamp));
  sqlite3_stmt *q=prep(s,"INSERT INTO configuration_model_capabilities(model,record,fingerprint) VALUES(?,?,?)");assert(q);bind_text(q,1,text(model,"id"));bind_text(q,2,raw(record));bind_text(q,3,stamp);assert(done(q));json_object_put(record);
 }
 json_object_put(config);char *before=snapshot(s);
 /* B fingerprint fails after A's transport completes, in the second list(). */
 fingerprint_b=0;fail_b=2;char *result=dc_probe_model_capabilities(s,"A",1,NULL,NULL);assert(result);J *observed=dunlin_json_parse(result,strlen(result));free(result);
 assert(observed&&!json_object_get_boolean(get(observed,"capabilitiesStored"))&&eq(text(observed,"capabilityError"),"configuration_storage_error"));json_object_put(observed);
 char *after=snapshot(s);assert(!strcmp(before,after));free(after);fail_b=0;
 /* A transient binding-array allocation failure must abort a rename save. */
 config=list(s);assert(config);J *models=get(config,"models");add(json_object_array_get_idx(models,1),"name","Renamed B");
 J *save_request=json_object_new_object();add(save_request,"op","config.save");json_object_object_add(save_request,"revision",json_object_new_int(1));json_object_object_add(save_request,"models",json_object_get(models));json_object_object_add(save_request,"providers",json_object_new_array());
 fail_array=1;reply=dc_config_request(s,save_request);assert(reply&&!json_object_get_boolean(get(reply,"ok")));assert(!fail_array);json_object_put(reply);json_object_put(save_request);json_object_put(config);
 after=snapshot(s);assert(!strcmp(before,after));free(after);free(before);
 config=list(s);assert(config&&json_object_get_int64(get(find(get(config,"models"),"B"),"contextBudget"))==4096);json_object_put(config);dc_close(s);
 puts("PASS actual registry two-model callee failure: post-transport fingerprint and binding-array OOM abort publication; all persisted limits/choices/receipts unchanged");return 0;
}
