#include "dunlin/mcp_config.h"
#include "settings.h"
#include "../json_fields.h"

typedef struct json_object J;
static int single_line(const char *s){return s&&!strpbrk(s,"\r\n");}
static int bounded(J *row,const char *key,int64_t fallback,int64_t min,int64_t max,int64_t *out){J *v=get(row,key);*out=v?json_object_get_int64(v):fallback;return (!v||json_object_is_type(v,json_type_int))&&*out>=min&&*out<=max;}
int dc_mcp_server_limits(J *row,dc_mcp_limits *io,unsigned *timeout_ms,
                         size_t *exposed_bytes,size_t *result_bytes){
 int64_t message,catalog,timeout,exposed,result;
 if(!io||!timeout_ms||!exposed_bytes||!result_bytes||!json_object_is_type(row,json_type_object)||
    !bounded(row,"toolCallTimeoutMs",15000,100,300000,&timeout)||
    !bounded(row,"messageBytes",1048576,256,4194304,&message)||
    !bounded(row,"catalogBytes",2097152,256,8388608,&catalog)||catalog<message||
    !bounded(row,"exposedBytes",131072,256,1048576,&exposed)||
    !bounded(row,"toolResultBytes",DC_MCP_DEFAULT_RESULT_BYTES,256,DC_MCP_MAX_RESULT_BYTES,&result))return 0;
 *io=(dc_mcp_limits){(size_t)message,(size_t)catalog,256,32};
 *timeout_ms=(unsigned)timeout;
 *exposed_bytes=(size_t)exposed;
 *result_bytes=(size_t)result;
 return 1;
}
int dc_mcp_validate_servers(J *rows,int (*accept_url)(void *,const char *),void *user){
 if(!json_object_is_type(rows,json_type_array)||json_object_array_length(rows)>8)return 0;
 const char *wire=json_object_to_json_string_ext(rows,JSON_C_TO_STRING_PLAIN);
 if(!wire||strlen(wire)>65536)return 0;
 for(size_t i=0;i<json_object_array_length(rows);i++){
  J *row=json_object_array_get_idx(rows,i);const char *name=str(row,"serverName"),*kind=str(row,"transport");if(!namespace_ok(name)||!json_object_is_type(get(row,"enabled"),json_type_boolean))return 0;
  for(size_t j=0;j<i;j++)if(eq(name,str(json_object_array_get_idx(rows,j),"serverName")))return 0;
  dc_mcp_limits io;unsigned timeout;size_t exposed,result;
  if(!dc_mcp_server_limits(row,&io,&timeout,&exposed,&result))return 0;
  J *allowed; if(!dc_mcp_allowlist(row,&allowed))return 0;
  if(eq(kind,"stdio")){
   const char *exe=json_text(get(row,"command"),4096);
   const char *cwd=json_text(get(row,"cwd"),4096);
   J *args=get(row,"args"),*env=get(row,"env");
   if(!single_line(exe)||*exe!='/'||!single_line(cwd)||*cwd!='/'||
      !json_object_is_type(args,json_type_array)||json_object_array_length(args)>128||!json_object_is_type(env,json_type_object))return 0;
   for(size_t n=0;n<json_object_array_length(args);n++)
    if(!single_line(json_text(json_object_array_get_idx(args,n),8192)))return 0;
   json_object_object_foreach(env,key,value){
    if(!eq(key,"ELECTRON_RUN_AS_NODE")&&!eq(key,"PATH")&&!eq(key,"LANG")&&!eq(key,"LC_ALL")&&!eq(key,"HOME")&&!eq(key,"DSH_HOME")&&!eq(key,"TMPDIR"))return 0;
    if(!single_line(json_text(value,4096)))return 0;
   }
  }else if(eq(kind,"streamable-http")){
   const char *url=json_text(get(row,"url"),8192),*auth=str(row,"authentication");
   if((get(row,"authentication")&&!eq(auth,"none")&&!(eq(auth,"bearer")&&is_https(url)))||
      !single_line(url)||!accept_url||!accept_url(user,url))return 0;
  }
  else return 0;
  json_object_object_foreach(row,key,value){(void)value;if(!eq(key,"serverName")&&!eq(key,"transport")&&!eq(key,"enabled")&&!eq(key,"toolCallTimeoutMs")&&!eq(key,"messageBytes")&&!eq(key,"catalogBytes")&&!eq(key,"exposedBytes")&&!eq(key,"allowedTools")&&!eq(key,"toolResultBytes")&&!(eq(kind,"stdio")&&(eq(key,"command")||eq(key,"args")||eq(key,"cwd")||eq(key,"env")))&&!(eq(kind,"streamable-http")&&(eq(key,"url")||eq(key,"authentication"))))return 0;}
 }
 return 1;
}
