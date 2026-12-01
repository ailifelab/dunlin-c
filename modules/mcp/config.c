#define _POSIX_C_SOURCE 200809L
#include "dunlin/mcp_config.h"
#include "dunlin/static_config.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>
typedef struct json_object J;
static J *get(J *j,const char *k){J *v=NULL;if(json_object_is_type(j,json_type_object))json_object_object_get_ex(j,k,&v);return v;}
static const char *str(J *j,const char *k){J *v=get(j,k);if(!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static int eq(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
static void field(J *j,const char *k,const char *v){json_object_object_add(j,k,json_object_new_string(v));}
static char *result(const char *error,J *data){J *j=json_object_new_object();json_object_object_add(j,"ok",json_object_new_boolean(!error));if(error)field(j,"error",error);if(data)json_object_object_add(j,"data",data);char *out=strdup(json_object_to_json_string_ext(j,JSON_C_TO_STRING_PLAIN));json_object_put(j);return out;}
static int path(const char *p){return p&&p[0]=='/'&&strlen(p)<=4096&&!strpbrk(p,"\r\n");}
static int add(J *out,J *row,J *bindings){
 if(!eq(str(row,"name"),"@deepseek-ai/dsh-mcp-client"))return 1;
 J *config=get(row,"config");const char *kind=str(config,"transport"),*name=str(config,"serverName");
 if(!name||!*name||strlen(name)>32||strspn(name,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")!=strlen(name)||json_object_array_length(out)>=8)return 0;
 for(size_t i=0;i<json_object_array_length(out);i++)if(eq(name,str(json_object_array_get_idx(out,i),"serverName")))return 0;
 J *copy=json_object_new_object();field(copy,"serverName",name);json_object_object_add(copy,"enabled",json_object_new_boolean(0));
 const char *keys[]={"transport","command","args","env","cwd","url","toolCallTimeoutMs","messageBytes","catalogBytes","exposedBytes","allowedTools","toolResultBytes"};for(size_t i=0;i<sizeof keys/sizeof *keys;i++){J *v=get(config,keys[i]);if(v)json_object_object_add(copy,keys[i],json_object_get(v));}
 if(eq(kind,"stdio")){
  if(!path(str(copy,"command"))){json_object_put(copy);return 0;}
  if(!get(copy,"cwd")&&path(str(bindings,"cwd")))field(copy,"cwd",str(bindings,"cwd"));
  if(!path(str(copy,"cwd"))){json_object_put(copy);return 0;}
  if(!get(copy,"args"))json_object_object_add(copy,"args",json_object_new_array());
  if(!get(copy,"env"))json_object_object_add(copy,"env",json_object_new_object());
  if(!json_object_is_type(get(copy,"args"),json_type_array)||!json_object_is_type(get(copy,"env"),json_type_object)){json_object_put(copy);return 0;}
 }else if(!eq(kind,"streamable-http")||!str(copy,"url")){json_object_put(copy);return 0;}
 if(!get(copy,"toolCallTimeoutMs"))json_object_object_add(copy,"toolCallTimeoutMs",json_object_new_int(15000));json_object_array_add(out,copy);return 1;
}
char *dc_mcp_import_patch(const char *manifest_json,const char *patch,const char *bindings_json){
 if(!manifest_json||!patch||!bindings_json||strlen(manifest_json)>65536||strlen(patch)>1048576||strlen(bindings_json)>32768)return result("invalid_mcp_bundle",NULL);
 J *manifest=dunlin_json_parse(manifest_json,strlen(manifest_json)),*bindings=dunlin_json_parse(bindings_json,strlen(bindings_json));
 const char *ref=str(get(get(manifest,"dsh"),"bundle"),"patch");if(!eq(ref,"./cordis.patch.yml")&&!eq(ref,"cordis.patch.yml")){json_object_put(manifest);json_object_put(bindings);return result("unsupported_mcp_bundle_patch_path",NULL);}
 J *out=json_object_new_array();const char *error=NULL;
 {
  dc_static_config_error parse_error;J *rows=dc_static_config_parse(patch,strlen(patch),&parse_error);
  if(!rows)error=parse_error.code==DC_STATIC_TAG?"mcp_bundle_expressions_not_supported":"invalid_mcp_bundle_patch";
  else if(!json_object_is_type(rows,json_type_array))error="mcp_bundle_requires_insert_rows";
  else for(size_t i=0;!error&&i<json_object_array_length(rows);i++){
   J *row=json_object_array_get_idx(rows,i),*insert=get(row,"insert");
   if(insert){if(!json_object_is_type(insert,json_type_array))error="invalid_mcp_bundle_patch";else for(size_t j=0;!error&&j<json_object_array_length(insert);j++)if(!add(out,json_object_array_get_idx(insert,j),bindings))error="invalid_mcp_server_configuration";}
   else if(str(row,"name")){if(!add(out,row,bindings))error="invalid_mcp_server_configuration";}
   else error="mcp_bundle_patch_operation_not_supported";
  }
  json_object_put(rows);
 }
 json_object_put(manifest);json_object_put(bindings);if(!error&&!json_object_array_length(out))error="mcp_bundle_contains_no_servers";
 if(error){json_object_put(out);return result(error,NULL);}return result(NULL,out);
}
