#include "dunlin/mcp.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
typedef struct json_object J;
struct dc_mcp {dc_mcp_io io;dc_mcp_limits limit;char *buffer;J *tools;int ready,dead,stale,has_tools,has_resources;unsigned generation,resource_generation;int64_t id;char version[16];dc_mcp_status cause;};
static J *get(J *j,const char *k){J *v=NULL;if(json_object_is_type(j,json_type_object))json_object_object_get_ex(j,k,&v);return v;}
static const char *str(J *j,const char *k){J *v=get(j,k);if(!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static int eq(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
static char *duplicate(const char *s){size_t n=strlen(s)+1;char *p=malloc(n);if(p)memcpy(p,s,n);return p;}
static void field(J *j,const char *k,const char *v){json_object_object_add(j,k,json_object_new_string(v));}
static dc_mcp_status control(const dc_mcp_control *c){if(!c||!c->now_ms||!c->deadline_ms)return DC_MCP_INVALID;if(c->cancelled&&c->cancelled(c->user))return DC_MCP_CANCELLED;return c->now_ms(c->user)>=c->deadline_ms?DC_MCP_TIMEOUT:DC_MCP_OK;}
static int send_json(dc_mcp *m,J *j,const dc_mcp_control *c){const char *s=json_object_to_json_string_ext(j,JSON_C_TO_STRING_PLAIN);return s&&strlen(s)<=m->limit.message_bytes&&m->io.send(m->io.user,s,strlen(s),c)==1;}
static void disconnect(dc_mcp *m){if(!m->dead){m->dead=1;m->io.close(m->io.user);}}
static J *message(const char *method,int64_t id,J *params){J *j=json_object_new_object();field(j,"jsonrpc","2.0");if(id)json_object_object_add(j,"id",json_object_new_int64(id));field(j,"method",method);if(params)json_object_object_add(j,"params",json_object_get(params));return j;}
static void notify_cancel(dc_mcp *m,int64_t id,const dc_mcp_control *c){
 /* The stopped request's control cannot transmit its own cleanup notice. */
 uint64_t now=c->now_ms(c->user);
 if(now>UINT64_MAX-200)return;
 dc_mcp_control notice={c->user,c->now_ms,NULL,now+200};
 J *p=json_object_new_object();json_object_object_add(p,"requestId",json_object_new_int64(id));field(p,"reason","Client stopped waiting for the request");
 J *j=message("notifications/cancelled",0,p);send_json(m,j,&notice);json_object_put(j);json_object_put(p);
}
static dc_mcp_status failure(dc_mcp *m,dc_mcp_status cause,int effect){m->cause=cause;return effect?DC_MCP_UNKNOWN:cause;}
static dc_mcp_status rpc(dc_mcp *m,const char *method,J *params,const dc_mcp_control *c,int effect,J **out){
 *out=NULL;if(!m||m->dead)return DC_MCP_DISCONNECTED;m->cause=DC_MCP_OK;dc_mcp_status rc=control(c);if(rc)return failure(m,rc,0);
 if(m->id==INT64_MAX){disconnect(m);return DC_MCP_LIMIT;}int64_t id=++m->id;J *q=message(method,id,params);int sent=send_json(m,q,c);json_object_put(q);
 if(!sent){disconnect(m);return failure(m,DC_MCP_DISCONNECTED,effect);}
 /* Bounded unrelated notifications prevent an adversarial peer spinning forever. */
 for(unsigned count=0;count<1024;count++){
  rc=control(c);if(rc){notify_cancel(m,id,c);disconnect(m);return failure(m,rc,effect);}
  size_t n=0;int read=m->io.receive(m->io.user,m->buffer,m->limit.message_bytes,&n,c);
  if(read!=1){
   switch(read){
    case -1:rc=DC_MCP_TIMEOUT;break;
    case -2:rc=DC_MCP_CANCELLED;break;
    case -3:rc=DC_MCP_LIMIT;break;
    case -4:rc=DC_MCP_AUTH_REQUIRED;break;
    case -5:rc=DC_MCP_TLS_VERIFICATION_FAILED;break;
    default:rc=DC_MCP_DISCONNECTED;break;
   }
   if(rc==DC_MCP_TIMEOUT||rc==DC_MCP_CANCELLED)notify_cancel(m,id,c);
   disconnect(m);return failure(m,rc,effect);
  }
  J *j=n&&n<=m->limit.message_bytes&&!memchr(m->buffer,0,n)?dunlin_json_parse(m->buffer,n):NULL;
  if(!j||!eq(str(j,"jsonrpc"),"2.0")){json_object_put(j);disconnect(m);return failure(m,DC_MCP_PROTOCOL,effect);}
  J *rid=NULL,*member=NULL,*result=NULL,*error=NULL;
  int has_id=json_object_object_get_ex(j,"id",&rid);
  int has_method=json_object_object_get_ex(j,"method",&member);
  int has_result=json_object_object_get_ex(j,"result",&result);
  int has_error=json_object_object_get_ex(j,"error",&error);
  if(has_method){
   const char *operation=str(j,"method");
   if(!operation||!*operation||has_result||has_error||
      (has_id&&!json_object_is_type(rid,json_type_int)&&!json_object_is_type(rid,json_type_string))){
    json_object_put(j);disconnect(m);return failure(m,DC_MCP_PROTOCOL,effect);
   }
   if(has_id){
    J *reply=json_object_new_object();field(reply,"jsonrpc","2.0");json_object_object_add(reply,"id",json_object_get(rid));
    if(eq(operation,"ping"))json_object_object_add(reply,"result",json_object_new_object());
    else{J *error=json_object_new_object();json_object_object_add(error,"code",json_object_new_int(-32601));field(error,"message","Client capability not offered");json_object_object_add(reply,"error",error);}
    int ok=send_json(m,reply,c);json_object_put(reply);json_object_put(j);if(!ok){disconnect(m);return failure(m,DC_MCP_DISCONNECTED,effect);}continue;
   }
   if(eq(operation,"notifications/tools/list_changed")){m->stale=1;m->generation++;}
   if(eq(operation,"notifications/resources/list_changed"))m->resource_generation++;
   json_object_put(j);continue;
  }
  if(!json_object_is_type(rid,json_type_int)||json_object_get_int64(rid)!=id||
     has_result==has_error||
     (has_error&&(!json_object_is_type(get(error,"code"),json_type_int)||
                  !json_object_is_type(get(error,"message"),json_type_string)))){
   json_object_put(j);disconnect(m);return failure(m,DC_MCP_PROTOCOL,effect);
  }
  if(has_error){json_object_put(j);return DC_MCP_REMOTE;}
  *out=json_object_get(result);json_object_put(j);return DC_MCP_OK;
 }
 disconnect(m);return failure(m,DC_MCP_LIMIT,effect);
}
dc_mcp *dc_mcp_open(const dc_mcp_io *io,const dc_mcp_limits *limits){
 dc_mcp_limits l=limits?*limits:(dc_mcp_limits){1048576,2097152,256,32};
 if(!io||!io->send||!io->receive||!io->close||l.message_bytes<256||l.message_bytes>4194304||l.total_tools_bytes<256||l.total_tools_bytes>8388608||!l.max_tools||l.max_tools>4096||!l.max_pages||l.max_pages>256)return NULL;
 dc_mcp *m=calloc(1,sizeof *m);if(!m)return NULL;m->buffer=malloc(l.message_bytes+1);if(!m->buffer){free(m);return NULL;}m->io=*io;m->limit=l;m->stale=1;return m;
}
void dc_mcp_close(dc_mcp *m){if(!m)return;disconnect(m);json_object_put(m->tools);free(m->buffer);free(m);}
dc_mcp_status dc_mcp_last_cause(const dc_mcp *m){return m?m->cause:DC_MCP_INVALID;}
const char *dc_mcp_version(const dc_mcp *m){return m&&m->ready?m->version:NULL;}
int dc_mcp_stale(const dc_mcp *m){return !m||m->stale||m->dead;}
dc_mcp_status dc_mcp_initialize(dc_mcp *m,const dc_mcp_control *c){
 if(!m||m->ready)return DC_MCP_INVALID;J *p=json_object_new_object(),*info=json_object_new_object(),*out=NULL;
 field(p,"protocolVersion","2025-11-25");json_object_object_add(p,"capabilities",json_object_new_object());field(info,"name","dunlin-copilot");field(info,"version","0.3.1-dev");json_object_object_add(p,"clientInfo",info);
 dc_mcp_status rc=rpc(m,"initialize",p,c,0,&out);json_object_put(p);if(rc)return rc;
 const char *v=str(out,"protocolVersion");
 if((!eq(v,"2025-11-25")&&!eq(v,"2025-06-18")&&!eq(v,"2025-03-26"))||!json_object_is_type(get(out,"capabilities"),json_type_object)||!json_object_is_type(get(out,"serverInfo"),json_type_object)){json_object_put(out);disconnect(m);return DC_MCP_PROTOCOL;}
 snprintf(m->version,sizeof m->version,"%s",v);J *capabilities=get(out,"capabilities");
 m->has_tools=json_object_is_type(get(capabilities,"tools"),json_type_object);
 m->has_resources=json_object_is_type(get(capabilities,"resources"),json_type_object);
 json_object_put(out);
 if(!m->has_tools&&!m->has_resources){disconnect(m);return DC_MCP_PROTOCOL;}
 J *q=message("notifications/initialized",0,NULL);int ok=send_json(m,q,c);json_object_put(q);
 if(!ok){rc=control(c);disconnect(m);return failure(m,rc?rc:DC_MCP_DISCONNECTED,0);}
 m->ready=1;return DC_MCP_OK;
}
int dc_mcp_has_tools(const dc_mcp *m){
 return m&&m->ready&&!m->dead&&m->has_tools;
}
int dc_mcp_has_resources(const dc_mcp *m){
 return m&&m->ready&&!m->dead&&m->has_resources;
}
static int resource_uri(const char *uri){
 if(!uri||!*uri||strlen(uri)>4096)return 0;
 const char *scheme="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
 if(!strchr(scheme,*uri))return 0;
 size_t n=strspn(uri,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+.-");
 if(uri[n]!=':')return 0;
 for(const unsigned char *p=(const unsigned char *)uri;*p;p++)
  if(*p<=32||*p==127)return 0;
 return 1;
}
static dc_mcp_status list(dc_mcp *m,const char *method,const char *key,const char *identity,
                         int tools,const dc_mcp_control *c,char **out){
 unsigned generation=tools?m->generation:m->resource_generation;
 J *all=json_object_new_array(),*cursors=json_object_new_array();
 char *cursor=NULL;
 dc_mcp_status rc=DC_MCP_OK;
 for(size_t page=0;page<m->limit.max_pages;page++){
  J *params=json_object_new_object(),*result=NULL;
  if(cursor)field(params,"cursor",cursor);
  free(cursor);cursor=NULL;
  rc=rpc(m,method,params,c,0,&result);json_object_put(params);
  if(rc){json_object_put(result);break;}
  J *rows=get(result,key);
  if(!json_object_is_type(rows,json_type_array))rc=DC_MCP_PROTOCOL;
  for(size_t i=0;!rc&&i<json_object_array_length(rows);i++){
   J *row=json_object_array_get_idx(rows,i);
   const char *id=str(row,identity),*name=str(row,"name");
   J *schema=get(row,"inputSchema");
   if(!id||!*id||!name||!*name||
      (tools&&(strlen(id)>128||!json_object_is_type(schema,json_type_object)||!eq(str(schema,"type"),"object")))||
      (!tools&&(strlen(id)>4096||(eq(identity,"uri")&&!resource_uri(id))))){
    rc=DC_MCP_PROTOCOL;break;
   }
   for(size_t j=0;j<json_object_array_length(all);j++)
    if(eq(id,str(json_object_array_get_idx(all,j),identity)))rc=DC_MCP_PROTOCOL;
   if(rc)break;
   if(json_object_array_length(all)>=m->limit.max_tools){rc=DC_MCP_LIMIT;break;}
   json_object_array_add(all,json_object_get(row));
   if(strlen(json_object_to_json_string_ext(all,JSON_C_TO_STRING_PLAIN))>m->limit.total_tools_bytes)rc=DC_MCP_LIMIT;
  }
  J *next=NULL;
  const char *value=str(result,"nextCursor");
  if(!rc&&json_object_object_get_ex(result,"nextCursor",&next)&&(!value||!*value||strlen(value)>4096))rc=DC_MCP_PROTOCOL;
  if(!rc&&value){
   for(size_t i=0;i<json_object_array_length(cursors);i++)
    if(eq(value,json_object_get_string(json_object_array_get_idx(cursors,i))))rc=DC_MCP_PROTOCOL;
   if(!rc){
    cursor=duplicate(value);
    if(!cursor)rc=DC_MCP_LIMIT;
    else json_object_array_add(cursors,json_object_new_string(value));
   }
  }
  json_object_put(result);
  if(rc||!cursor)break;
  if(page+1==m->limit.max_pages)rc=DC_MCP_LIMIT;
 }
 free(cursor);json_object_put(cursors);
 if(!rc&&generation!=(tools?m->generation:m->resource_generation))rc=DC_MCP_STALE;
 if(!rc){
  *out=duplicate(json_object_to_json_string_ext(all,JSON_C_TO_STRING_PLAIN));
  if(!*out)rc=DC_MCP_LIMIT;
  else if(tools){json_object_put(m->tools);m->tools=json_object_get(all);m->stale=0;}
 }
 if(rc&&tools)m->stale=1;
 json_object_put(all);return rc;
}
dc_mcp_status dc_mcp_tools(dc_mcp *m,const dc_mcp_control *c,char **out){
 if(out)*out=NULL;
 if(!out||!dc_mcp_has_tools(m))return DC_MCP_INVALID;
 return list(m,"tools/list","tools","name",1,c,out);
}
dc_mcp_status dc_mcp_resources(dc_mcp *m,const dc_mcp_control *c,char **out){
 if(out)*out=NULL;
 if(!out||!dc_mcp_has_resources(m))return DC_MCP_INVALID;
 return list(m,"resources/list","resources","uri",0,c,out);
}
dc_mcp_status dc_mcp_resource_templates(dc_mcp *m,const dc_mcp_control *c,char **out){
 if(out)*out=NULL;
 if(!out||!dc_mcp_has_resources(m))return DC_MCP_INVALID;
 return list(m,"resources/templates/list","resourceTemplates","uriTemplate",0,c,out);
}
static int base64(const char *value){
 if(!value)return 0;
 size_t n=strspn(value,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/");
 size_t padding=strlen(value)-n;
 return (n+padding)%4==0&&padding<=2&&strspn(value+n,"=")==padding;
}
dc_mcp_status dc_mcp_read_resource(dc_mcp *m,const char *uri,const dc_mcp_control *c,char **out){
 if(out)*out=NULL;
 if(!out||!dc_mcp_has_resources(m)||!resource_uri(uri))return DC_MCP_INVALID;
 J *params=json_object_new_object(),*result=NULL;
 field(params,"uri",uri);
 if(strlen(json_object_to_json_string_ext(params,JSON_C_TO_STRING_PLAIN))>m->limit.message_bytes-96){
  json_object_put(params);return DC_MCP_LIMIT;
 }
 dc_mcp_status rc=rpc(m,"resources/read",params,c,0,&result);
 json_object_put(params);
 J *contents=get(result,"contents");
 if(!rc&&!json_object_is_type(contents,json_type_array))rc=DC_MCP_PROTOCOL;
 if(!rc&&json_object_array_length(contents)>m->limit.max_tools)rc=DC_MCP_LIMIT;
 for(size_t i=0;!rc&&i<json_object_array_length(contents);i++){
  J *item=json_object_array_get_idx(contents,i),*text=NULL,*blob=NULL,*mime=NULL;
  int has_text=json_object_is_type(item,json_type_object)&&json_object_object_get_ex(item,"text",&text);
  int has_blob=json_object_is_type(item,json_type_object)&&json_object_object_get_ex(item,"blob",&blob);
  if(!resource_uri(str(item,"uri"))||has_text==has_blob||
     (has_text&&!json_object_is_type(text,json_type_string))||
     (has_blob&&!base64(str(item,"blob")))||
     (json_object_is_type(item,json_type_object)&&json_object_object_get_ex(item,"mimeType",&mime)&&!str(item,"mimeType")))
   rc=DC_MCP_PROTOCOL;
 }
 if(!rc){
  const char *wire=json_object_to_json_string_ext(contents,JSON_C_TO_STRING_PLAIN);
  if(strlen(wire)>m->limit.total_tools_bytes||!(*out=duplicate(wire)))rc=DC_MCP_LIMIT;
 }
 json_object_put(result);return rc;
}
dc_mcp_status dc_mcp_call(dc_mcp *m,const char *name,const char *arguments,const dc_mcp_control *c,char **out){
 if(out)*out=NULL;if(!out||!dc_mcp_has_tools(m))return DC_MCP_INVALID;if(m->stale)return DC_MCP_STALE;
 int found=0;for(size_t i=0;i<json_object_array_length(m->tools);i++)if(eq(name,str(json_object_array_get_idx(m->tools,i),"name")))found=1;
 if(!found||!arguments||strlen(arguments)>m->limit.message_bytes/2)return DC_MCP_INVALID;
 J *args=dunlin_json_parse(arguments,strlen(arguments));if(!json_object_is_type(args,json_type_object)){json_object_put(args);return DC_MCP_INVALID;}
 /* An ordered round trip consumes already queued listChanged notifications
  * before sending an approved call. A live server may change later as well;
  * its metadata is never permission to bypass the host's exact approval. */
 J *pong=NULL;dc_mcp_status preflight=rpc(m,"ping",NULL,c,0,&pong);
 if(preflight||!json_object_is_type(pong,json_type_object)||m->stale){int stale=m->stale;json_object_put(pong);json_object_put(args);if(preflight)return preflight;if(stale)return DC_MCP_STALE;disconnect(m);return DC_MCP_PROTOCOL;}
 json_object_put(pong);
 J *p=json_object_new_object(),*result=NULL;field(p,"name",name);json_object_object_add(p,"arguments",args);dc_mcp_status rc=rpc(m,"tools/call",p,c,1,&result);json_object_put(p);
 if(!rc){J *content=get(result,"content"),*error=get(result,"isError");if(!json_object_is_type(content,json_type_array)||(error&&!json_object_is_type(error,json_type_boolean))){m->cause=DC_MCP_PROTOCOL;rc=DC_MCP_UNKNOWN;}else{*out=duplicate(json_object_to_json_string_ext(result,JSON_C_TO_STRING_PLAIN));if(!*out){m->cause=DC_MCP_LIMIT;rc=DC_MCP_UNKNOWN;}}}
 if(rc==DC_MCP_UNKNOWN)disconnect(m);
 json_object_put(result);return rc;
}
