#include "dunlin/mcp.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
typedef struct json_object J;
struct dc_mcp {dc_mcp_io io;dc_mcp_limits limit;char *buffer;size_t received;J *tool_names;int ready,dead,stale,has_tools,has_resources;unsigned generation,resource_generation;int64_t id;char version[16];dc_mcp_status cause;};
#include "../json_fields.h"
static char *copy_string(const char *s,size_t limit){
 if(!s)return NULL;
 size_t n=strlen(s);
 if(n>limit)return NULL;
 char *p=malloc(n+1);
 if(p)memcpy(p,s,n+1);
 return p;
}
static void field(J *j,const char *k,const char *v){json_object_object_add(j,k,json_object_new_string(v));}
static dc_mcp_status control(const dc_mcp_control *c){if(!c||!c->now_ms||!c->deadline_ms)return DC_MCP_INVALID;if(c->cancelled&&c->cancelled(c->user))return DC_MCP_CANCELLED;return c->now_ms(c->user)>=c->deadline_ms?DC_MCP_TIMEOUT:DC_MCP_OK;}
static dc_mcp_status send_json(dc_mcp *m,J *j,const dc_mcp_control *c){
 const char *s=j?json_object_to_json_string_ext(j,JSON_C_TO_STRING_PLAIN):NULL;
 if(!s)return DC_MCP_LIMIT;
 size_t bytes=strlen(s);
 if(bytes>m->limit.message_bytes)return DC_MCP_LIMIT;
 return m->io.send(m->io.user,s,bytes,c)==1?DC_MCP_OK:DC_MCP_DISCONNECTED;
}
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
static dc_mcp_status receive_frame(dc_mcp *m,const dc_mcp_control *c,size_t *n){
 dc_mcp_status rc=control(c);
 if(rc)return rc;
 switch(m->io.receive(m->io.user,m->buffer,m->limit.message_bytes,n,c)){
  /* The owner can revoke the run while the transport copies a complete
   * frame. Check again before parsing or acting on any peer message. */
  case 1:return control(c);
  case -1:return DC_MCP_TIMEOUT;
  case -2:return DC_MCP_CANCELLED;
  case -3:return DC_MCP_LIMIT;
  case -4:return DC_MCP_AUTH_REQUIRED;
  case -5:return DC_MCP_TLS_VERIFICATION_FAILED;
  default:return DC_MCP_DISCONNECTED;
 }
}
static dc_mcp_status rpc(dc_mcp *m,const char *method,J *params,const dc_mcp_control *c,int effect,J **out){
 *out=NULL;if(!m||m->dead)return DC_MCP_DISCONNECTED;m->cause=DC_MCP_OK;dc_mcp_status rc=control(c);if(rc)return failure(m,rc,0);
 /* Allocate before sending. Local memory pressure must not turn a
  * definitely unsent operation into an unknown remote effect. */
 if(!m->buffer){
  m->buffer=malloc(m->limit.message_bytes+1);
  if(!m->buffer)return failure(m,DC_MCP_LIMIT,0);
 }
 if(m->id==INT64_MAX){disconnect(m);return DC_MCP_LIMIT;}
 int64_t id=++m->id;
 J *q=message(method,id,params);
 rc=send_json(m,q,c);
 json_object_put(q);
 /* A local limit cannot leave a pending effect. Once send was entered even
  * a short write can have reached the peer, so preserve UNKNOWN there. */
 if(rc==DC_MCP_LIMIT)return failure(m,rc,0);
 if(rc){disconnect(m);return failure(m,rc,effect);}
 /* Bounded unrelated notifications prevent an adversarial peer spinning forever. */
 for(unsigned count=0;count<1024;count++){
  size_t n=0;
  rc=receive_frame(m,c,&n);
  if(rc){
   if(rc==DC_MCP_TIMEOUT||rc==DC_MCP_CANCELLED)notify_cancel(m,id,c);
   disconnect(m);return failure(m,rc,effect);
  }
  /* Compact checks the complete byte range, including embedded and trailing NUL. */
  J *j=n<=m->limit.message_bytes?dunlin_json_parse(m->buffer,n):NULL;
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
    rc=send_json(m,reply,c);json_object_put(reply);json_object_put(j);
    if(rc){disconnect(m);return failure(m,rc,effect);}
    continue;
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
  m->received=n;
  *out=json_object_get(result);json_object_put(j);return DC_MCP_OK;
 }
 disconnect(m);return failure(m,DC_MCP_LIMIT,effect);
}
dc_mcp *dc_mcp_open(const dc_mcp_io *io,const dc_mcp_limits *limits){
 dc_mcp_limits l=limits?*limits:(dc_mcp_limits){1048576,2097152,256,32};
 if(!io||!io->send||!io->receive||!io->close||l.message_bytes<256||l.message_bytes>4194304||l.total_tools_bytes<256||l.total_tools_bytes>8388608||!l.max_tools||l.max_tools>4096||!l.max_pages||l.max_pages>256)return NULL;
 dc_mcp *m=calloc(1,sizeof *m);if(!m)return NULL;m->buffer=malloc(l.message_bytes+1);if(!m->buffer){free(m);return NULL;}m->io=*io;m->limit=l;m->stale=1;return m;
}
void dc_mcp_close(dc_mcp *m){if(!m)return;disconnect(m);json_object_put(m->tool_names);free(m->buffer);free(m);}
dc_mcp_status dc_mcp_last_cause(const dc_mcp *m){return m?m->cause:DC_MCP_INVALID;}
const char *dc_mcp_version(const dc_mcp *m){return m&&m->ready?m->version:NULL;}
int dc_mcp_stale(const dc_mcp *m){return !m||m->stale||m->dead;}
dc_mcp_status dc_mcp_initialize(dc_mcp *m,const dc_mcp_control *c){
 if(!m||m->ready)return DC_MCP_INVALID;
 J *p=json_object_new_object(),*info=json_object_new_object(),*out=NULL;
 field(p,"protocolVersion","2025-11-25");json_object_object_add(p,"capabilities",json_object_new_object());field(info,"name","dunlin-copilot");field(info,"version","0.4.1");json_object_object_add(p,"clientInfo",info);
 dc_mcp_status rc=rpc(m,"initialize",p,c,0,&out);json_object_put(p);if(rc)return rc;
 const char *v=str(out,"protocolVersion");
 if((!eq(v,"2025-11-25")&&!eq(v,"2025-06-18")&&!eq(v,"2025-03-26"))||!json_object_is_type(get(out,"capabilities"),json_type_object)||!json_object_is_type(get(out,"serverInfo"),json_type_object)){json_object_put(out);disconnect(m);return DC_MCP_PROTOCOL;}
 snprintf(m->version,sizeof m->version,"%s",v);J *capabilities=get(out,"capabilities");
 m->has_tools=json_object_is_type(get(capabilities,"tools"),json_type_object);
 m->has_resources=json_object_is_type(get(capabilities,"resources"),json_type_object);
 json_object_put(out);
 if(!m->has_tools&&!m->has_resources){disconnect(m);return DC_MCP_PROTOCOL;}
 J *q=message("notifications/initialized",0,NULL);rc=send_json(m,q,c);json_object_put(q);
 if(rc){dc_mcp_status stopped=control(c);disconnect(m);return failure(m,stopped?stopped:rc,0);}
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
/* Include both delimiters in the wire budget. Keep only the name index
 * across calls, never a second copy of all descriptions and schemas. */
typedef struct { char *wire; size_t used, capacity; } catalog_buffer;

static int append_row(catalog_buffer *out, const char *row, size_t limit)
{
    if (!row) return 0;
    size_t length = strlen(row);
    /* One leading bracket or comma, one closing bracket and a trailing NUL. */
    if (out->used > limit - 2 || length > limit - 2 - out->used) return 0;
    size_t required = out->used + length + 3;
    if (required > out->capacity) {
        size_t capacity = out->capacity ? out->capacity * 2 : 256;
        if (capacity < required) capacity = required;
        if (capacity > limit + 1) capacity = limit + 1;
        char *wire = realloc(out->wire, capacity);
        if (!wire) return 0;
        out->wire = wire;
        out->capacity = capacity;
    }
    out->wire[out->used] = out->used ? ',' : '[';
    memcpy(out->wire + out->used + 1, row, length);
    out->used += length + 1;
    return 1;
}

static dc_mcp_status list(dc_mcp *m,const char *method,const char *key,const char *identity,
                         int tools,const dc_mcp_control *c,char **out){
 unsigned generation=tools?m->generation:m->resource_generation;
 J *names=json_object_new_object(),*cursors=json_object_new_array();
 catalog_buffer buffer={0};
 char *cursor=NULL;
 dc_mcp_status rc=names&&cursors?DC_MCP_OK:DC_MCP_LIMIT;
 for(size_t page=0;!rc&&page<m->limit.max_pages;page++){
  J *params=json_object_new_object(),*result=NULL;
  if(cursor)field(params,"cursor",cursor);
  free(cursor);cursor=NULL;
  rc=rpc(m,method,params,c,0,&result);json_object_put(params);
  if(rc){json_object_put(result);break;}
  J *rows=get(result,key);
  if(!json_object_is_type(rows,json_type_array))rc=DC_MCP_PROTOCOL;
  /* JSON-C owns the parsed strings. Move a mostly occupied receive
   * buffer to the caller instead of growing a second large allocation.
   * Only a single page can do this without overlapping the next read. */
  if(!rc&&!page&&json_object_array_length(rows)&&!get(result,"nextCursor")&&
     m->received>m->limit.message_bytes/2){
   buffer.wire=m->buffer;
   buffer.capacity=m->limit.message_bytes+1;
   m->buffer=NULL;
  }
  for(size_t i=0;!rc&&i<json_object_array_length(rows);i++){
   J *row=json_object_array_get_idx(rows,i);
   const char *id=str(row,identity),*name=str(row,"name");
   J *schema=get(row,"inputSchema");
   if(!id||!*id||!name||!*name||
      (tools&&(strlen(id)>128||!json_object_is_type(schema,json_type_object)||!eq(str(schema,"type"),"object")))||
      (!tools&&(strlen(id)>4096||(eq(identity,"uri")&&!resource_uri(id))))){
    rc=DC_MCP_PROTOCOL;break;
   }
   if(json_object_object_get_ex(names,id,NULL)){rc=DC_MCP_PROTOCOL;break;}
   if((size_t)json_object_object_length(names)>=m->limit.max_tools||
      json_object_object_add(names,id,NULL)||
      !append_row(&buffer,json_object_to_json_string_ext(row,JSON_C_TO_STRING_PLAIN),
                  m->limit.total_tools_bytes))rc=DC_MCP_LIMIT;
   /* This RPC owns the page. Drop the parsed row and its serialization cache
    * as soon as the index has copied the key and the buffer owns the bytes. */
   json_object_array_put_idx(rows,i,NULL);
  }
  J *next=NULL;
  const char *value=str(result,"nextCursor");
  if(!rc&&json_object_object_get_ex(result,"nextCursor",&next)&&(!value||!*value||strlen(value)>4096))rc=DC_MCP_PROTOCOL;
  if(!rc&&value){
   for(size_t i=0;i<json_object_array_length(cursors);i++)
    if(eq(value,json_object_get_string(json_object_array_get_idx(cursors,i))))rc=DC_MCP_PROTOCOL;
   if(!rc){
    cursor=copy_string(value,SIZE_MAX);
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
  if(buffer.used){
   buffer.wire[buffer.used++]=']';
   buffer.wire[buffer.used]=0;
   /* Never return trailing bytes of this or a previous RPC to the caller. */
   if(!m->buffer)memset(buffer.wire+buffer.used,0,buffer.capacity-buffer.used);
   *out=buffer.wire;
   buffer.wire=NULL;
  }else *out=copy_string("[]",SIZE_MAX);
  if(!*out)rc=DC_MCP_LIMIT;
  else if(tools){
   json_object_put(m->tool_names);
   m->tool_names=names;
   names=NULL;
   m->stale=0;
  }
 }
 if(rc&&tools)m->stale=1;
 free(buffer.wire);
 json_object_put(names);
 return rc;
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

/* JSON-C owns the parsed strings. Return a nearly full frame to the
 * allocator before serialization so its pages can be reused while the
 * caller holds earlier replies. Keep the buffer for small frames. */
static char *owned_result(dc_mcp *m,J *value,size_t limit){
 size_t capacity=m->limit.message_bytes;
 if(m->received>=capacity-capacity/4){
  free(m->buffer);
  m->buffer=NULL;
 }
 return copy_string(json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN),limit);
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
 if(!rc&&!(*out=owned_result(m,contents,m->limit.total_tools_bytes)))rc=DC_MCP_LIMIT;
 json_object_put(result);return rc;
}
dc_mcp_status dc_mcp_call(dc_mcp *m,const char *name,const char *arguments,const dc_mcp_control *c,char **out){
 if(out)*out=NULL;
 if(!out||!dc_mcp_has_tools(m))return DC_MCP_INVALID;
 if(m->stale)return DC_MCP_STALE;
 if(!name||!json_object_object_get_ex(m->tool_names,name,NULL)||!arguments)return DC_MCP_INVALID;
 size_t length=strlen(arguments);
 if(length>m->limit.message_bytes/2)return DC_MCP_INVALID;
 J *args=dunlin_json_parse(arguments,length);if(!json_object_is_type(args,json_type_object)){json_object_put(args);return DC_MCP_INVALID;}
 /* An ordered round trip consumes already queued listChanged notifications
  * before sending an approved call. A live server may change later as well;
  * its metadata is never permission to bypass the host's exact approval. */
 J *pong=NULL;dc_mcp_status preflight=rpc(m,"ping",NULL,c,0,&pong);
 if(preflight||!json_object_is_type(pong,json_type_object)||m->stale){int stale=m->stale;json_object_put(pong);json_object_put(args);if(preflight)return preflight;if(stale)return DC_MCP_STALE;disconnect(m);return DC_MCP_PROTOCOL;}
 json_object_put(pong);
 J *p=json_object_new_object(),*result=NULL;field(p,"name",name);json_object_object_add(p,"arguments",args);dc_mcp_status rc=rpc(m,"tools/call",p,c,1,&result);json_object_put(p);
 if(!rc){
  J *content=get(result,"content"),*error=get(result,"isError");
  if(!json_object_is_type(content,json_type_array)||(error&&!json_object_is_type(error,json_type_boolean)))
   rc=failure(m,DC_MCP_PROTOCOL,1);
  else if(!(*out=owned_result(m,result,SIZE_MAX)))rc=failure(m,DC_MCP_LIMIT,1);
 }
 if(rc==DC_MCP_UNKNOWN)disconnect(m);
 json_object_put(result);return rc;
}
