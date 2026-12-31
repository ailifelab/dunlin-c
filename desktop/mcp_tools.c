#define _POSIX_C_SOURCE 200809L
#include "mcp_tools.h"
#ifdef __APPLE__
#include "authorization_v2.h"
#include "mcp_environment.h"
#endif
#include "dunlin/mcp_config.h"
#include "../modules/mcp/settings.h"
#include "dunlin/tool_catalog.h"
#include "dunlin/mcp_host.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <stdint.h>
typedef struct json_object J;
typedef struct {dc_mcp *client;J *config;unsigned timeout;size_t result_limit;} server;
struct dc_mcp_session {
 server servers[8];size_t count;J *rows;dl_tool_catalog *catalog;dl_tool_binding_v1 binding;
 const dc_tool_record_run *records;void *resource_context;dc_mcp_resource_sink resource_sink;
};
#include "../modules/json_fields.h"
static void field(J *j,const char *key,const char *s){json_object_object_add(j,key,json_object_new_string(s));}
static uint64_t now(void *unused){(void)unused;struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return UINT64_MAX;return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;}
static int cancelled(void *raw){const dc_hooks *h=raw;return h&&h->cancelled&&h->cancelled(h->user);}
static J *reply(const char *error,J *data){J *j=json_object_new_object();json_object_object_add(j,"ok",json_object_new_boolean(!error));if(error)field(j,"error",error);if(data)json_object_object_add(j,"data",data);return j;}
static int bearer_ok(const char *secret){
 if(!secret||!*secret||strlen(secret)>4096)return 0;
 for(const unsigned char *p=(const unsigned char *)secret;*p;p++)
  if(*p<33||*p>126)return 0;
 return 1;
}
static void wipe(char *text){
 if(!text)return;
 size_t n=strlen(text);volatile unsigned char *p=(volatile unsigned char *)text;
 while(n--)*p++=0;
}
static int accept_url(void *unused,const char *url){
 (void)unused;
 dc_mcp_io io;
 if(!dc_mcp_http_io(url,NULL,&io))return 0;
 io.close(io.user);
 return 1;
}
int dc_mcp_schema(dc_store *s){return sqlite3_exec(s->db,"CREATE TABLE IF NOT EXISTS native_mcp_config(id INTEGER PRIMARY KEY CHECK(id=1),revision INTEGER NOT NULL,servers TEXT NOT NULL);INSERT OR IGNORE INTO native_mcp_config VALUES(1,1,'[]');",NULL,NULL,NULL)==SQLITE_OK;}
static J *read_settings(dc_store *s){
 sqlite3_stmt *q=NULL;if(sqlite3_prepare_v2(s->db,"SELECT revision,servers FROM native_mcp_config WHERE id=1",-1,&q,NULL)!=SQLITE_OK)return NULL;
 J *r=NULL;if(sqlite3_step(q)==SQLITE_ROW){const char *raw=(const char*)sqlite3_column_text(q,1);int n=sqlite3_column_bytes(q,1);J *rows=raw&&n<=65536?dunlin_json_parse(raw,(size_t)n):NULL;if(dc_mcp_validate_servers(rows,accept_url,NULL)){r=json_object_new_object();json_object_object_add(r,"revision",json_object_new_int64(sqlite3_column_int64(q,0)));json_object_object_add(r,"servers",rows);}else json_object_put(rows);}sqlite3_finalize(q);return r;
}
static J *configured_server(J *settings,const char *name){
 J *rows=get(settings,"servers");
 for(size_t i=0;rows&&i<json_object_array_length(rows);i++){
  J *row=json_object_array_get_idx(rows,i);
  if(eq(name,str(row,"serverName")))return row;
 }
 return NULL;
}
static int credential_binding(const dc_store *s,J *row,char binding[65]){
 const char *name=str(row,"serverName"),*url=str(row,"url");
 if(!s->directory||!namespace_ok(name)||!is_https(url))return 0;
 char key[4096+8192+32+32];
 int n=snprintf(key,sizeof key,"%zu:%s/%s/%s",strlen(s->directory),s->directory,name,url);
 if(n<=0||(size_t)n>=sizeof key)return 0;
 dc_sha256(key,(size_t)n,binding);return 1;
}
static int no_active_turn(dc_store *s){
 sqlite3_stmt *q=NULL;
 int result=-1;
 if(sqlite3_prepare_v2(s->db,"SELECT count(*) FROM chat_properties WHERE active<>0",-1,&q,NULL)==SQLITE_OK&&sqlite3_step(q)==SQLITE_ROW)
  result=sqlite3_column_int64(q,0)==0;
 sqlite3_finalize(q);return result;
}
void dc_mcp_set_vault(dc_store *store,const dc_mcp_vault *vault){
 if(store)store->mcp_vault=vault?*vault:(dc_mcp_vault){0};
}
int dc_mcp_save_bearer(dc_store *store,const char *server_name,const char *endpoint,const char *secret){
 if(!store||!store->mcp_vault.save||!server_name||!endpoint||
    (secret&&!bearer_ok(secret))||no_active_turn(store)!=1)return 0;
 J *settings=read_settings(store),*row=configured_server(settings,server_name);
 char binding[65];
 int ok=eq(str(row,"authentication"),"bearer")&&eq(str(row,"url"),endpoint)&&credential_binding(store,row,binding);
 if(ok)ok=store->mcp_vault.save(store->mcp_vault.user,store->directory,binding,secret);
 json_object_put(settings);return ok;
}
#ifdef __APPLE__
/* 在写事务内只借用同一修订的旧行。对象键序不影响相等性，但会改变命令行确认摘要。
 * 按请求顺序组装自有数组，保留类型、数组顺序和内容差异，不修改调用者的请求。 */
static J *macos_save_rows(dc_store *s,J *rows,int64_t revision,const char **error){
 J *current=read_settings(s);
 if(!current)return NULL;
 if(json_object_get_int64(get(current,"revision"))!=revision){
  *error="mcp_configuration_changed";
  json_object_put(current);
  return NULL;
 }
 J *saved=json_object_new_array();
 for(size_t i=0;saved&&i<json_object_array_length(rows);i++){
  J *row=json_object_array_get_idx(rows,i);
  J *old=configured_server(current,str(row,"serverName"));
  /* 允许停用或移除旧配置。改动环境后必须单独启用，届时再次检查目录。 */
  if(eq(str(row,"transport"),"stdio")){
   J *env=get(row,"env");
   int enabled=json_object_get_boolean(get(row,"enabled"));
   int changed=!old||!json_object_equal(get(old,"env"),env);
   int enabling=enabled&&(!old||!json_object_get_boolean(get(old,"enabled")));
   if(old&&changed&&enabled){
    *error="mcp_environment_requires_disable";
    json_object_put(saved);saved=NULL;break;
   }
   if(changed||enabling){
    json_object_object_foreach(env,key,value){
     if(!dc_mcp_environment_value(key,json_object_get_string(value))){
      *error="mcp_environment_invalid";
      json_object_put(saved);saved=NULL;break;
     }
    }
    if(!saved)break;
   }
  }
  J *item=json_object_get(old&&json_object_equal(old,row)?old:row);
  if(json_object_array_add(saved,item)!=0){
   json_object_put(item);
   json_object_put(saved);
   saved=NULL;
  }
 }
 json_object_put(current);
 return saved;
}
#endif
static J *resource_request(dc_store *,J *);
J *dc_mcp_settings(dc_store *s,J *request){
 if(eq(str(request,"op"),"mcp.list")){J *data=read_settings(s);return reply(data?NULL:"mcp_storage_error",data);}
 if(eq(str(request,"op"),"mcp.probe")){J *snapshot=NULL,*diagnostic=NULL;dc_mcp_session *session=dc_mcp_session_open_report(s,NULL,&snapshot,&diagnostic);int ok=session!=NULL;dc_mcp_session_close(session);if(ok)return reply(NULL,snapshot);J *out=reply(str(diagnostic,"error")?str(diagnostic,"error"):"mcp_connection_failed",json_object_get(get(diagnostic,"availableTools")));if(diagnostic)json_object_object_add(out,"diagnostic",diagnostic);return out;}
 if(eq(str(request,"op"),"mcp.resources.list")||eq(str(request,"op"),"mcp.resources.templates")||
    eq(str(request,"op"),"mcp.resources.read"))return resource_request(s,request);
 if(!eq(str(request,"op"),"mcp.save"))return reply("unknown_mcp_operation",NULL);
 J *rows=get(request,"servers"),*revision=get(request,"revision");if(!dc_mcp_validate_servers(rows,accept_url,NULL)||!json_object_is_type(revision,json_type_int))return reply("invalid_mcp_configuration",NULL);
 if(sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)return reply("mcp_storage_busy",NULL);
 sqlite3_stmt *q=NULL;const char *error="mcp_storage_error";int done=0;
 int idle=no_active_turn(s);
 if(idle==0)error="mcp_pending_turn_requires_resolution";else done=idle==1;
#ifdef __APPLE__
 if(done){
  rows=macos_save_rows(s,rows,json_object_get_int64(revision),&error);
  done=rows!=NULL;
 }
#endif
 if(done){
  done=0;if(sqlite3_prepare_v2(s->db,"UPDATE native_mcp_config SET servers=?,revision=revision+1 WHERE id=1 AND revision=? AND revision<9223372036854775807",-1,&q,NULL)==SQLITE_OK){sqlite3_bind_text(q,1,json_object_to_json_string_ext(rows,JSON_C_TO_STRING_PLAIN),-1,SQLITE_TRANSIENT);sqlite3_bind_int64(q,2,json_object_get_int64(revision));done=sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;error="mcp_configuration_changed";}sqlite3_finalize(q);
#ifdef __APPLE__
  json_object_put(rows);
#endif
 }
 if(done&&sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK)return reply(NULL,read_settings(s));
 sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);return reply(error,eq(error,"mcp_pending_turn_requires_resolution")?read_settings(s):NULL);
}
static dc_mcp *connect_server(dc_store *store,J *config,const char **issue,dc_mcp_limits limits){
 dc_mcp_io io={0};int ok=0;
 size_t message=limits.message_bytes,catalog=limits.total_tools_bytes;
 if(eq(str(config,"transport"),"stdio")){
  J *args=get(config,"args"),*env=get(config,"env");size_t count=json_object_array_length(args);const char *argv[131]={str(config,"command")};for(size_t i=0;i<count;i++)argv[i+1]=json_object_get_string(json_object_array_get_idx(args,i));
  char *environment[11]={0};size_t used=0;environment[used++]=strdup("PATH=/usr/bin:/bin");environment[used++]=strdup("LANG=C.UTF-8");
  if(!environment[0]||!environment[1])goto end;
  json_object_object_foreach(env,key,value){size_t n=strlen(key)+strlen(json_object_get_string(value))+2;char *item=malloc(n);if(!item)goto end;snprintf(item,n,"%s=%s",key,json_object_get_string(value));/* Replace defaults, never duplicate a name. */size_t slot=used;for(size_t i=0;i<used;i++)if(!strncmp(environment[i],key,strlen(key))&&environment[i][strlen(key)]=='=')slot=i;if(slot<used)free(environment[slot]);else used++;environment[slot]=item;}
  if(environment[0]&&environment[1])ok=dc_mcp_stdio_io(argv[0],argv,(const char *const*)environment,str(config,"cwd"),&io);
 end:for(size_t i=0;i<used;i++)free(environment[i]);
 }else if(eq(str(config,"authentication"),"bearer")){
  char binding[65],*secret=NULL;
  dc_mcp_vault *vault=&store->mcp_vault;
  int loaded=vault->load&&credential_binding(store,config,binding)&&
      vault->load(vault->user,store->directory,binding,&secret)&&bearer_ok(secret);
  if(loaded){
   char header[sizeof "Authorization: Bearer "+4096];
   snprintf(header,sizeof header,"Authorization: Bearer %s",secret);
   const char *headers[]={header,NULL};
   ok=dc_mcp_http_io_limits(str(config,"url"),headers,(size_t)message,(size_t)catalog*2,&io);
   wipe(header);
  }else *issue="mcp_credential_unavailable";
  wipe(secret);free(secret);
 }else ok=dc_mcp_http_io_limits(str(config,"url"),NULL,(size_t)message,(size_t)catalog*2,&io);
 if(!ok)return NULL;dc_mcp *client=dc_mcp_open(&io,&limits);if(!client)io.close(io.user);return client;
}
void dc_mcp_session_close(dc_mcp_session *session){if(!session)return;for(size_t i=0;i<session->count;i++){dc_mcp_close(session->servers[i].client);json_object_put(session->servers[i].config);}dl_tool_catalog_close(session->catalog);json_object_put(session->rows);free(session);}
static J *resource_request(dc_store *store,J *request){
 const char *name=str(request,"serverName"),*op=str(request,"op"),*uri=str(request,"uri");
 int read=eq(op,"mcp.resources.read");
 if(!name||!*name||(read&&(!uri||!*uri))||
    json_object_object_length(request)!=(read?3:2))return reply("invalid_mcp_resource_request",NULL);
 J *settings=read_settings(store),*config=configured_server(settings,name);
 if(!config||!json_object_get_boolean(get(config,"enabled"))){json_object_put(settings);return reply("mcp_server_unavailable",NULL);}
 const char *issue=NULL;
 dc_mcp_limits limits;unsigned timeout;size_t exposed,result;
 if(!dc_mcp_server_limits(config,&limits,&timeout,&exposed,&result)){
  json_object_put(settings);return reply("mcp_server_unavailable",NULL);
 }
 dc_mcp *client=connect_server(store,config,&issue,limits);
 dc_mcp_control control={NULL,now,cancelled,now(NULL)+timeout};
 dc_mcp_status status=client?dc_mcp_initialize(client,&control):DC_MCP_DISCONNECTED;
 if(!status&&!dc_mcp_has_resources(client)){
  dc_mcp_close(client);json_object_put(settings);return reply("mcp_resources_unsupported",NULL);
 }
 char *wire=NULL;
 if(!status){
  if(read)status=dc_mcp_read_resource(client,uri,&control,&wire);
  else if(eq(op,"mcp.resources.templates"))status=dc_mcp_resource_templates(client,&control,&wire);
  else status=dc_mcp_resources(client,&control,&wire);
 }
 J *rows=wire?dunlin_json_parse(wire,strlen(wire)):NULL;
 free(wire);dc_mcp_close(client);json_object_put(settings);
 const char *error=rows?NULL:issue?issue:status==DC_MCP_INVALID?"invalid_mcp_resource_request":
     status==DC_MCP_LIMIT?"mcp_resource_limit":status==DC_MCP_TIMEOUT?"mcp_connection_timeout":
     status==DC_MCP_AUTH_REQUIRED?"mcp_auth_required":
     status==DC_MCP_TLS_VERIFICATION_FAILED?"mcp_tls_verification_failed":
     status==DC_MCP_REMOTE?"mcp_resource_rejected":"mcp_resource_unavailable";
 return reply(error,rows);
}
static void diagnostic(J **out,J *config,const char *phase,dc_mcp_status status,const char *error,J *tools){
 if(!out)return;J *j=json_object_new_object();field(j,"serverName",str(config,"serverName"));field(j,"phase",phase);field(j,"error",error);
 field(j,"code",error); /* Common diagnostic field alongside the MCP error. */
 json_object_object_add(j,"status",json_object_new_int(status));
 dc_mcp_limits limits;unsigned timeout;size_t exposed,result;
 if(dc_mcp_server_limits(config,&limits,&timeout,&exposed,&result)){
  json_object_object_add(j,"messageBytes",json_object_new_int64(limits.message_bytes));
  json_object_object_add(j,"catalogBytes",json_object_new_int64(limits.total_tools_bytes));
 }
 if(tools){
  J *available=json_object_new_array();
  J *allow=eq(phase,"resource-selection")?get(config,"allowedTools"):NULL;
  for(size_t i=0;i<json_object_array_length(tools);i++){
   const char *name=str(json_object_array_get_idx(tools,i),"name");
   if(allow&&!dc_mcp_tool_selected(allow,name))continue;
   J *item=json_object_new_object();field(item,"alias",name);field(item,"serverName",str(config,"serverName"));
   json_object_array_add(available,item);
  }
  json_object_object_add(j,"availableTools",available);
 }
 *out=j;
}
dc_mcp_session *dc_mcp_session_open_report(dc_store *s,const dc_hooks *hooks,J **snapshot,J **report){
 if(report)*report=NULL;
 *snapshot=NULL;J *settings=read_settings(s);if(!settings)return NULL;dc_mcp_session *session=calloc(1,sizeof *session);if(!session){json_object_put(settings);return NULL;}session->rows=json_object_new_array();
 J *configs=get(settings,"servers");for(size_t i=0;i<json_object_array_length(configs);i++){
  J *config=json_object_array_get_idx(configs,i);if(!json_object_get_boolean(get(config,"enabled")))continue;
  server *server=&session->servers[session->count++];server->config=json_object_get(config);
  dc_mcp_limits io;size_t exposed;
  if(!dc_mcp_server_limits(config,&io,&server->timeout,&exposed,&server->result_limit)){
   json_object_put(settings);dc_mcp_session_close(session);return NULL;
  }
  const char *issue=NULL;server->client=connect_server(s,config,&issue,io);dc_mcp_control c={(void*)hooks,now,cancelled,now(NULL)+server->timeout};char *raw=NULL;
  dc_mcp_status rc=server->client?dc_mcp_initialize(server->client,&c):DC_MCP_DISCONNECTED;const char *phase="initialize";if(rc==DC_MCP_OK&&dc_mcp_has_tools(server->client)){phase="tools/list";rc=dc_mcp_tools(server->client,&c,&raw);}
  if(rc!=DC_MCP_OK){
   const char *error=issue?issue:rc==DC_MCP_LIMIT?"mcp_catalog_limit":rc==DC_MCP_TIMEOUT?"mcp_connection_timeout":
       rc==DC_MCP_AUTH_REQUIRED?"mcp_auth_required":
       rc==DC_MCP_TLS_VERIFICATION_FAILED?"mcp_tls_verification_failed":"mcp_connection_failed";
   diagnostic(report,config,phase,rc,error,NULL);free(raw);json_object_put(settings);dc_mcp_session_close(session);return NULL;
  }
  J *tools=raw?dunlin_json_parse(raw,strlen(raw)):json_object_new_array();
  free(raw);
  dc_mcp_projection status=dc_mcp_project_catalog(session->rows,config,tools,
                                                 dc_mcp_has_resources(server->client));
  if(status!=DC_MCP_PROJECT_OK){
   if(status==DC_MCP_PROJECT_INVALID)
    diagnostic(report,config,"tools/list",DC_MCP_LIMIT,"mcp_catalog_memory_unavailable",NULL);
   else if(status!=DC_MCP_PROJECT_CONFLICT){
    int resources=status==DC_MCP_PROJECT_RESOURCES;
    diagnostic(report,config,resources?"resource-selection":"tool-selection",DC_MCP_LIMIT,
               status==DC_MCP_PROJECT_MISSING?"mcp_selected_tool_missing":"mcp_tool_selection_required",
               tools);
   }
   json_object_put(tools);json_object_put(settings);dc_mcp_session_close(session);return NULL;
  }
  json_object_put(tools);
 }
 json_object_put(settings);
 session->catalog=dl_tool_catalog_open(DL_TOOL_MCP,session->rows);
 if(!session->catalog){dc_mcp_session_close(session);return NULL;}
 *snapshot=json_object_get(session->rows);return session;
}
dc_mcp_session *dc_mcp_session_open(dc_store *s,const dc_hooks *hooks,J **snapshot){return dc_mcp_session_open_report(s,hooks,snapshot,NULL);}
J *dc_mcp_session_owned_schemas(dc_mcp_session *s){
 return s?dl_tool_catalog_append(s->catalog,json_object_new_array()):NULL;
}
#ifdef __APPLE__
J *dc_mcp_metadata_risk(dc_mcp_session *session,const char *name,J *args){
 if(!session||!name||!json_object_is_type(args,json_type_object))return NULL;
 J *entry=dl_tool_catalog_find(session->catalog,name);
 if(!entry)return NULL;
 const char *operation=str(entry,"resourceOperation");
 int metadata=eq(operation,"list")||eq(operation,"templates");
 if(metadata&&json_object_object_length(args))return NULL;
 J *action=json_object_new_object();if(!action)return NULL;
 field(action,"tool",name);
 J *risk=metadata?dc_authorization_scoped(action,"readonly","mcp-resource-catalog"):
     dc_authorization_risk(action,0,0,0,0);
 json_object_put(action);return risk;
}
#endif
static int ah_cancelled(void *raw){const ah_hooks *h=raw;return h&&h->cancelled&&h->cancelled(h->user);}
static void call_diagnostic(const ah_hooks *h,const char *cause,unsigned budget,uint64_t started){
 if(!h||!h->event)return;J *j=json_object_new_object();field(j,"cause",cause);json_object_object_add(j,"budgetMs",json_object_new_int64(budget));json_object_object_add(j,"waitMs",json_object_new_int64((int64_t)(now(NULL)-started)));const char *text=json_object_to_json_string_ext(j,JSON_C_TO_STRING_PLAIN);h->event(h->user,"mcp.diagnostic",text,strlen(text));json_object_put(j);
}
static const char *cause_name(dc_mcp_status cause){switch(cause){case DC_MCP_TIMEOUT:return "timeout";case DC_MCP_CANCELLED:return "cancelled";case DC_MCP_DISCONNECTED:return "disconnected";case DC_MCP_PROTOCOL:return "protocol";case DC_MCP_LIMIT:return "limit";case DC_MCP_AUTH_REQUIRED:return "authentication";case DC_MCP_TLS_VERIFICATION_FAILED:return "tls_verification";default:return "unavailable";}}
static ah_status resource_tool(dc_mcp_session *session,server *source,const char *name,const char *operation,
                               J *args,const dc_mcp_control *control,size_t limit,char **out){
 char *wire=NULL;
 int read=eq(operation,"read");
 dc_mcp_status status=read?dc_mcp_read_resource(source->client,str(args,"uri"),control,&wire):
     eq(operation,"templates")?dc_mcp_resource_templates(source->client,control,&wire):
                               dc_mcp_resources(source->client,control,&wire);
 if(status){free(wire);*out=strdup(status==DC_MCP_AUTH_REQUIRED?"{\"error\":\"mcp_auth_required\"}":
     status==DC_MCP_TLS_VERIFICATION_FAILED?"{\"error\":\"mcp_tls_verification_failed\"}":"{\"error\":\"mcp_resource_unavailable\"}");
  return status==DC_MCP_CANCELLED?AH_CANCELLED:status==DC_MCP_LIMIT?AH_BUDGET:AH_EXEC_FAILED;}
 J *rows=dunlin_json_parse(wire,strlen(wire));free(wire);
 if(!rows)return AH_EXEC_FAILED;
 const char *call=read&&session->resource_sink?dc_tool_records_serial_id(session->records,name):NULL;
 int has_blob=0;
 if(read)for(size_t i=0;i<json_object_array_length(rows);i++){
  J *item=json_object_array_get_idx(rows,i);
  const char *blob=str(item,"blob");
  if(blob){
   size_t n=strlen(blob), bytes=n/4*3;
   if(n&&blob[n-1]=='=')bytes--;
   if(n>1&&blob[n-2]=='=')bytes--;
   json_object_object_add(item,"binaryBytes",json_object_new_int64((int64_t)bytes));
   has_blob=1;
   if(!call)json_object_object_del(item,"blob");
  }
 }
 J *result=json_object_new_object();field(result,"serverName",str(source->config,"serverName"));
 json_object_object_add(result,read?"contents":eq(operation,"templates")?"resourceTemplates":"resources",rows);
 if(call&&has_blob){
  ah_status status=session->resource_sink(session->resource_context,call,result,limit,out);
  json_object_put(result);return status;
 }
 const char *encoded=json_object_to_json_string_ext(result,JSON_C_TO_STRING_PLAIN);
 if(strlen(encoded)<=limit)*out=strdup(encoded);
 json_object_put(result);
 return *out?AH_DONE:AH_BUDGET;
}
static ah_status call(void *raw,J *row,const char *operation,const char *name,J *args,
                      const ah_hooks *hooks,size_t limit,unsigned timeout,char **out){
 (void)operation;
 dc_mcp_session *s=raw;server *server=NULL;
 for(size_t i=0;i<s->count;i++)if(eq(str(s->servers[i].config,"serverName"),str(row,"serverName")))server=&s->servers[i];if(!server)return AH_FAILED;
 unsigned budget=timeout&&timeout<server->timeout?timeout:server->timeout;uint64_t started=now(NULL);dc_mcp_control c={(void*)hooks,now,ah_cancelled,started+budget};
 const char *resource=str(row,"resourceOperation");
 if(limit>server->result_limit)limit=server->result_limit;
 if(resource)return resource_tool(s,server,name,resource,args,&c,limit,out);
 dc_mcp_status rc=dc_mcp_call(server->client,str(get(row,"schema"),"name"),json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN),&c,out);
 if(rc!=DC_MCP_OK){if(rc==DC_MCP_UNKNOWN)call_diagnostic(hooks,cause_name(dc_mcp_last_cause(server->client)),budget,started);free(*out);*out=strdup(rc==DC_MCP_UNKNOWN?"{\"error\":\"mcp_effect_unknown\",\"effectsMayHaveOccurred\":true}":"{\"error\":\"mcp_request_rejected\"}");return rc==DC_MCP_UNKNOWN?AH_UNKNOWN:rc==DC_MCP_CANCELLED?AH_CANCELLED:AH_EXEC_FAILED;}
 size_t bytes=strlen(*out);
 if(bytes>limit){call_diagnostic(hooks,"result_limit",budget,started);free(*out);J *error=json_object_new_object();field(error,"error","mcp_result_exceeds_limit");json_object_object_add(error,"effectsMayHaveOccurred",json_object_new_boolean(1));json_object_object_add(error,"bytes",json_object_new_int64((int64_t)bytes));json_object_object_add(error,"limitBytes",json_object_new_int64((int64_t)limit));*out=strdup(json_object_to_json_string_ext(error,JSON_C_TO_STRING_PLAIN));json_object_put(error);return AH_UNKNOWN;}
 J *result=dunlin_json_parse(*out,bytes);int failed=json_object_get_boolean(get(result,"isError"));json_object_put(result);return failed?AH_EXEC_FAILED:AH_DONE;
}
int dc_mcp_session_has_resource_reads(const dc_mcp_session *s){
 if(s)for(size_t i=0;i<json_object_array_length(s->rows);i++)
  if(eq(str(json_object_array_get_idx(s->rows,i),"resourceOperation"),"read"))return 1;
 return 0;
}
void dc_mcp_session_resource_sink(dc_mcp_session *s,const dc_tool_record_run *records,void *context,
    dc_mcp_resource_sink sink){
 if(s){s->records=records;s->resource_context=context;s->resource_sink=sink;}
}
int dc_mcp_session_adapter(dc_mcp_session *s,const ah_tool_service *base,ah_tool_service *out){
 if(!s||!base||!base->ctx||!out||s->binding.base)return 0;
 s->binding=(dl_tool_binding_v1){.abi_version=DL_TOOL_BINDING_ABI,.struct_size=sizeof s->binding,
    .catalog=s->catalog,.base=base,.base_limit=s->binding.base_limit,.user=s,.invoke=call};
 return dl_tool_catalog_bind(&s->binding,out);
}
size_t dc_mcp_session_output_limit(dc_mcp_session *s,size_t base_limit){
 if(!s)return base_limit;
 s->binding.base_limit=base_limit;
 size_t result=base_limit;
 for(size_t i=0;i<s->count;i++){
  server *source=&s->servers[i];
  if(get(source->config,"toolResultBytes")&&source->result_limit>result)result=source->result_limit;
 }
 return result;
}
