#include "dunlin/mcp_server.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
struct dc_mcp_server_session { dc_mcp_server_host host; int phase; };
static J *get(J *v,const char *key){J *x=NULL;if(json_object_is_type(v,json_type_object))json_object_object_get_ex(v,key,&x);return x;}
static int is(J *v,enum json_type type){return json_object_is_type(v,type);}
static const char *str(J *v,const char *key){J *x=get(v,key);return is(x,json_type_string)?json_object_get_string(x):NULL;}
static int equal(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
static int small_string(J *v,size_t cap){return is(v,json_type_string)&&strlen(json_object_get_string(v))==(size_t)json_object_get_string_len(v)&&strlen(json_object_get_string(v))<=cap;}
static void string(J *v,const char *key,const char *text){json_object_object_add(v,key,json_object_new_string(text));}
static char *encoded(J *v){const char *text=json_object_to_json_string_ext(v,JSON_C_TO_STRING_PLAIN);size_t n=strlen(text);char *out=n<=1048576?malloc(n+1):NULL;if(out)memcpy(out,text,n+1);json_object_put(v);return out;}
static char *response(J *id,J *result,int code,const char *message){
    J *v=json_object_new_object();string(v,"jsonrpc","2.0");json_object_object_add(v,"id",json_object_get(id));
    if(code){J *error=json_object_new_object();json_object_object_add(error,"code",json_object_new_int(code));string(error,"message",message);json_object_object_add(v,"error",error);json_object_put(result);}
    else json_object_object_add(v,"result",result);
    return encoded(v);
}
dc_mcp_server_session *dc_mcp_server_session_open(const dc_mcp_server_host *host){
    if(!host||!host->tools||!host->call)return NULL;
    dc_mcp_server_session *s=calloc(1,sizeof *s);if(s)s->host=*host;return s;
}
void dc_mcp_server_session_close(dc_mcp_server_session *s){free(s);}
char *dc_mcp_server_handle(dc_mcp_server_session *s,const char *bytes,size_t n){
    if(!s||!bytes||!n||n>1048576)return response(NULL,NULL,-32700,"Invalid or oversized JSON-RPC message");
    J *q=dunlin_json_parse(bytes,n);
    if(!q)return response(NULL,NULL,-32700,"Invalid JSON-RPC JSON");
    J *id=NULL;int has_id=is(q,json_type_object)&&json_object_object_get_ex(q,"id",&id);
    const char *method=str(q,"method");J *params=NULL;int has_params=json_object_is_type(q,json_type_object)&&json_object_object_get_ex(q,"params",&params);char *out=NULL;
    if(!is(q,json_type_object)||!equal(str(q,"jsonrpc"),"2.0")||!method||strlen(method)>128||
       (has_id&&!is(id,json_type_int)&&!small_string(id,128))||
       (has_params&&!is(params,json_type_object))){out=response(NULL,NULL,-32600,"Invalid JSON-RPC request");goto done;}
    if(!has_id){
        if(equal(method,"notifications/initialized")&&s->phase==1)s->phase=2;
        /* Notifications never receive replies or create native tasks. */
        goto done;
    }
    if(equal(method,"initialize")){
        if(s->phase){out=response(id,NULL,-32600,"Already initialized");goto done;}
        J *info=get(params,"clientInfo");const char *version=str(params,"protocolVersion");
        if(!version||!small_string(get(params,"protocolVersion"),64)||!is(get(params,"capabilities"),json_type_object)||
           !small_string(get(info,"name"),128)||!small_string(get(info,"version"),128)){
            out=response(id,NULL,-32602,"Invalid initialization parameters");goto done;
        }
        J *result=json_object_new_object(),*capabilities=json_object_new_object(),*server=json_object_new_object();
        const char *selected=equal(version,"2025-03-26")||equal(version,"2025-06-18")?version:"2025-11-25";
        string(result,"protocolVersion",selected);json_object_object_add(capabilities,"tools",json_object_new_object());
        json_object_object_add(result,"capabilities",capabilities);string(server,"name","Dunlin Copilot");string(server,"version","0.3.1");
        json_object_object_add(result,"serverInfo",server);string(result,"instructions","Native tasks are asynchronous. Reuse request_id when retrying. Tool approval stays in the native GUI. A completed turn does not prove task effects or goal completion.");
        out=response(id,result,0,NULL);if(out)s->phase=1;goto done;
    }
    if(equal(method,"ping")&&s->phase){out=response(id,json_object_new_object(),0,NULL);goto done;}
    if(s->phase!=2){out=response(id,NULL,-32002,"Initialization is not complete");goto done;}
    if(equal(method,"tools/list")){
        if(get(params,"cursor")){out=response(id,NULL,-32602,"Unsupported cursor");goto done;}
        char *raw=s->host.tools(s->host.user);J *tools=raw&&strlen(raw)<=1048576?dunlin_json_parse(raw,strlen(raw)):NULL;free(raw);
        if(!is(tools,json_type_array)||json_object_array_length(tools)>64){json_object_put(tools);out=response(id,NULL,-32603,"Native tool catalog unavailable");goto done;}
        J *result=json_object_new_object();json_object_object_add(result,"tools",tools);out=response(id,result,0,NULL);goto done;
    }
    if(equal(method,"tools/call")){
        J *extension=NULL;if(is(params,json_type_object)&&json_object_object_get_ex(params,"task",&extension)){out=response(id,NULL,-32602,"MCP task extension is not supported");goto done;}
        const char *name=str(params,"name");J *args=NULL;
        if(is(params,json_type_object)&&!json_object_object_get_ex(params,"arguments",&args)){args=json_object_new_object();json_object_object_add(params,"arguments",args);}
        if(!name||!*name||!small_string(get(params,"name"),128)||!is(args,json_type_object)){
            out=response(id,NULL,-32602,"Tool name and object arguments required");goto done;
        }
        char *raw=s->host.call(s->host.user,name,json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN));
        J *result=raw&&strlen(raw)<=1048576?dunlin_json_parse(raw,strlen(raw)):NULL;free(raw);
        if(!is(result,json_type_object)||!is(get(result,"content"),json_type_array)||(get(result,"isError")&&!is(get(result,"isError"),json_type_boolean))){
            json_object_put(result);out=response(id,NULL,-32603,"Native tool response unavailable");goto done;
        }
        out=response(id,result,0,NULL);goto done;
    }
    out=response(id,NULL,-32601,"Method not found");
done:
    if(!out&&has_id)out=response(id,NULL,-32603,"Native response exceeds resource limit");
    json_object_put(q);return out;
}
