#define _XOPEN_SOURCE 700
#include "extension_tools.h"
#include "extensions.h"
#ifdef __APPLE__
#include "agents.h"
#include "project_files.h"
#endif
#include "dunlin/tool_catalog.h"
#include "dunlin/content_hash.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <stdint.h>
typedef struct json_object J;
/* First member is the bound service context. */
typedef struct {dl_tool_binding_v1 binding;dc_store *store;char *chat;
 const dc_tool_record_run *records;void *attachment_context;dc_extension_attachment_sink attach;
 void *nested_context;dc_extension_attachment_sink nested_attach;
 const char *nested_name,*nested_child;
 const ah_tool_result_pipeline_v2 *inner;J *post_context;char post_call[257],post_hash[65];} tools;
#include "../modules/json_fields.h"
J *dc_extension_tools_owned_schemas(const ah_tool_service *service){
 return service&&service->ctx?dl_tool_catalog_append(((tools *)service->ctx)->binding.catalog,json_object_new_array()):NULL;
}
typedef struct {const ah_hooks *hooks;uint64_t deadline;ah_status stop;} call_control;
static uint64_t milliseconds(void){struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return UINT64_MAX;return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;}
static int cancelled(void *raw){
 call_control *c=raw;
 if(c->stop==AH_DONE){
  if(c->hooks&&c->hooks->cancelled&&c->hooks->cancelled(c->hooks->user))c->stop=AH_CANCELLED;
  else if(milliseconds()>=c->deadline)c->stop=AH_TIMEOUT;
 }
 return c->stop!=AH_DONE;
}
static void clear_post_context(tools *t){
 json_object_put(t->post_context);t->post_context=NULL;
}
/* Rebuild the caller-independent public shape used by Compact. The Worker
 * message's other fields are not part of the model's trusted provenance. */
static J *text_contexts(J *messages,size_t limit){
 if(!json_object_is_type(messages,json_type_array)||json_object_array_length(messages)>63)return NULL;
 J *result=json_object_new_array();if(!result)return NULL;
 for(size_t i=0;i<json_object_array_length(messages);i++){
  J *content=get(json_object_array_get_idx(messages,i),"content");
  size_t length=json_object_is_type(content,json_type_array)?json_object_array_length(content):0;
  if(!length||length>63)goto invalid;
  J *blocks=json_object_new_array();
  if(!blocks||json_object_array_add(result,blocks)){json_object_put(blocks);goto invalid;}
  for(size_t j=0;j<length;j++){
   J *block=json_object_array_get_idx(content,j);
   const char *type=str(block,"type"),*text=str(block,"text");
   if(!type||strcmp(type,"text")||!text||!*text||!ah_utf8_text(text,strlen(text)))goto invalid;
   J *clean=json_object_new_object();if(!clean)goto invalid;
   J *kind=json_object_get(get(block,"type")),*body=json_object_get(get(block,"text"));
   if(json_object_object_add(clean,"type",kind)){json_object_put(kind);json_object_put(body);json_object_put(clean);goto invalid;}
   if(json_object_object_add(clean,"text",body)){json_object_put(body);json_object_put(clean);goto invalid;}
   if(json_object_array_add(blocks,clean)){json_object_put(clean);goto invalid;}
  }
 }
 const char *serialized=json_object_to_json_string_ext(result,JSON_C_TO_STRING_PLAIN);
 if(serialized&&strlen(serialized)<=limit)return result;
invalid:
 json_object_put(result);return NULL;
}
static ah_status completed_status(ah_status status,int concludes,const char *output){
 if(!output)return AH_UNKNOWN;
 return status==AH_DONE&&concludes?AH_TOOL_CONCLUDE_BATCH:status;
}
static ah_status invoke_extension(void *raw,J *row,const char *operation,const char *name,J *args,
                      const ah_hooks *hooks,size_t limit,unsigned timeout,char **out){
 (void)operation;
 tools *t=raw;
 clear_post_context(t);
 J *request=json_object_new_object();json_object_object_add(request,"op",json_object_new_string("extensions.command"));json_object_object_add(request,"chat",json_object_new_string(t->chat));
 const char *keys[]={"source","package","version","command","configurationHash"};for(size_t i=0;i<5;i++)json_object_object_add(request,keys[i],json_object_get(get(row,keys[i])));json_object_object_add(request,"arguments",json_object_get(args));
 const char *call_id=t->attach?dc_tool_records_serial_id(t->records,name):NULL;
 dc_extension_attachment_sink attach=t->attach;
 void *attachment_context=t->attachment_context;
 int nested=t->nested_attach&&t->nested_child&&t->nested_name&&!strcmp(t->nested_name,name);
 if(nested){
  call_id=t->nested_child;attach=t->nested_attach;attachment_context=t->nested_context;
  t->nested_name=NULL;t->nested_child=NULL;
 }
 call_control control={.hooks=hooks,.deadline=milliseconds()+(timeout?timeout:15000)};
 dc_hooks bridge={.user=&control,.cancelled=cancelled};
 J *response=dc_extensions_tool_invoke(t->store,request,&bridge,call_id!=NULL);
 json_object_put(request);
 ah_status status=AH_EXEC_FAILED;J *receipt=get(response,"data"),*value=get(receipt,"data");
 const char *effect=str(response,"effectState"),*worker_error=str(receipt,"error");
 int reported=json_object_get_boolean(get(response,"ok"));
 int reported_failure=reported&&json_object_get_boolean(get(value,"isError"));
 int direct_failure=reported_failure&&call_id&&!nested;
 int corrective_context=reported_failure&&call_id;
 J *marker=get(value,"concludesTurn");
 int concludes=call_id&&reported&&!reported_failure&&json_object_is_type(marker,json_type_boolean)&&
    json_object_get_boolean(marker);
 if(reported)status=direct_failure?AH_TOOL_REPORTED_FAILURE:reported_failure?AH_EXEC_FAILED:AH_DONE;
 else if(effect&&!strcmp(effect,"unknown"))status=AH_UNKNOWN;
 else if(effect&&!strcmp(effect,"not_started")&&worker_error&&!strcmp(worker_error,"cancelled")&&control.stop!=AH_DONE)
  status=control.stop;
 J *attachments=json_object_get(get(value,"nativeAttachments"));
 if(attachments){
  json_object_object_del(value,"nativeAttachments");
  if(call_id&&(status==AH_DONE||corrective_context)){
   ah_status staged=attach(attachment_context,call_id,value,attachments,limit,out);
   if(staged!=AH_DONE)status=staged;
  }else{
   status=status==AH_UNKNOWN?AH_UNKNOWN:AH_EXEC_FAILED;
   *out=strdup("{\"error\":\"extension_attachment_not_admitted\"}");
  }
  json_object_put(attachments);
  json_object_put(response);
  return completed_status(status,concludes,*out);
 }
 J *post=call_id?get(value,"additionalContexts"):NULL,*contexts=NULL;
 if(nested&&(status==AH_DONE||corrective_context)&&post&&
    (!json_object_is_type(post,json_type_array)||json_object_array_length(post))){
  ah_status staged=attach(attachment_context,call_id,value,NULL,limit,out);
  if(staged!=AH_DONE)status=staged;
  json_object_put(response);
  return completed_status(status,concludes,*out);
 }
 if(nested)post=NULL;
 if(post&&(!json_object_is_type(post,json_type_array)||json_object_array_length(post))){
  if(status==AH_DONE||corrective_context)contexts=text_contexts(post,limit);
  json_object_object_del(value,"additionalContexts");
  if((status==AH_DONE||corrective_context)&&!contexts){
   json_object_put(response);*out=strdup("{\"error\":\"extension_post_context_invalid_or_limit\"}");
   return *out?AH_EXEC_FAILED:AH_UNKNOWN;
  }
 }
 const char *text=json_object_to_json_string_ext(value?value:response,JSON_C_TO_STRING_PLAIN);
 if(text&&strlen(text)<=limit){
  *out=strdup(text);
  if(*out&&contexts){
   t->post_context=contexts;contexts=NULL;
   snprintf(t->post_call,sizeof t->post_call,"%s",call_id);
   dc_sha256(*out,strlen(*out),t->post_hash);
  }
 }
 else{*out=strdup("{\"error\":\"extension_result_exceeds_limit\",\"effectsMayHaveOccurred\":true}");if(status==AH_DONE)status=AH_EXEC_FAILED;}
 json_object_put(contexts);
 json_object_put(response);
 return completed_status(status,concludes,*out);
}
#ifdef __APPLE__
typedef struct {
    tools *owner;
    J *row;
    const char *operation,*name;
    J *args;
    const ah_hooks *hooks;
    size_t limit;
    char **out;
} parallel_extension;
static ah_status invoke_parallel_extension(void *raw,unsigned timeout){
    parallel_extension *c=raw;
    return invoke_extension(c->owner,c->row,c->operation,c->name,c->args,c->hooks,c->limit,timeout,c->out);
}
#endif

static ah_status call(void *raw,J *row,const char *operation,const char *name,J *args,
                      const ah_hooks *hooks,size_t limit,unsigned timeout,char **out){
#ifdef __APPLE__
    /* 只调度已通过冻结目录核对的插件调用。交给基础服务的文件工具继续按路径排队。 */
    dc_project_pair *pair=dc_agents_managed_pair(((tools *)raw)->store);
    if(pair){
        *out=NULL;
        parallel_extension c={raw,row,operation,name,args,hooks,limit,out};
        return dc_project_pair_exclusive(pair,hooks,timeout,invoke_parallel_extension,&c);
    }
#endif
    return invoke_extension(raw,row,operation,name,args,hooks,limit,timeout,out);
}
void dc_extension_tools_attachment_sink(ah_tool_service *service,const dc_tool_record_run *records,void *ctx,dc_extension_attachment_sink attach){
 if(!service||!service->ctx)return;
 tools *t=service->ctx;t->records=records;t->attachment_context=ctx;t->attach=attach;
}
void dc_extension_tools_nested_attachment_sink(ah_tool_service *service,void *ctx,dc_extension_attachment_sink attach){
 if(!service||!service->ctx)return;
 tools *t=service->ctx;t->nested_context=ctx;t->nested_attach=attach;
}
void dc_extension_tools_nested_binding(const ah_tool_service *service,const char *name,const char *child){
 if(!service||!service->ctx)return;
 tools *t=service->ctx;t->nested_name=name;t->nested_child=child;
}
static ah_status project_result(void *raw,const char *id,const char *name,const ah_tool_result_view *view,char **replacement){
 const ah_tool_result_pipeline_v2 *inner=((tools*)raw)->inner;
 return inner&&inner->project?inner->project(inner->user,id,name,view,replacement):AH_DONE;
}
static ah_status post_result(void *raw,const char *id,const char *name,const ah_tool_result_view *view,char **replacement,J **contexts){
 tools *t=raw;const ah_tool_result_pipeline_v2 *inner=t->inner;
 ah_status status=inner&&inner->post?inner->post(inner->user,id,name,view,replacement,contexts):AH_DONE;
 if(!t->post_context||strcmp(id,t->post_call))return status;
 J *native=t->post_context;t->post_context=NULL;
 char hash[65]="";
 if(view->execution_output)dc_sha256(view->execution_output,strlen(view->execution_output),hash);
 if(status!=AH_DONE||strcmp(hash,t->post_hash)){json_object_put(native);return status;}
 if(*contexts&&!json_object_is_type(*contexts,json_type_array)){json_object_put(native);return AH_FAILED;}
 for(size_t i=0;*contexts&&i<json_object_array_length(*contexts);i++){
  J *entry=json_object_get(json_object_array_get_idx(*contexts,i));
  if(json_object_array_add(native,entry)){json_object_put(entry);json_object_put(native);return AH_FAILED;}
 }
 json_object_put(*contexts);*contexts=native;return AH_DONE;
}
static ah_status finalize_result(void *raw,const char *id,const char *name,const ah_tool_result_view *view,char **replacement){
 const ah_tool_result_pipeline_v2 *inner=((tools*)raw)->inner;
 return inner&&inner->finalize_content?inner->finalize_content(inner->user,id,name,view,replacement):AH_DONE;
}
static void committed_result(void *raw,const char *id,const char *name,const ah_tool_result_view *view){
 const ah_tool_result_pipeline_v2 *inner=((tools*)raw)->inner;
 if(inner&&inner->committed)inner->committed(inner->user,id,name,view);
}
int dc_extension_tools_result_pipeline(const ah_tool_service *service,const ah_tool_result_pipeline_v2 *inner,ah_tool_result_pipeline_v2 *out){
 tools *t=service?service->ctx:NULL;
 if(!t||!t->attach||!out)return 0;
 t->inner=inner;
 *out=(ah_tool_result_pipeline_v2){t,project_result,post_result,finalize_result,committed_result};
 return 1;
}
typedef struct { J *row; const char *wire; } snapshot_entry;
static int compare_entries(const void *a,const void *b)
{
    const snapshot_entry *left=a,*right=b;
    return strcmp(left->wire,right->wire);
}

J *dc_extension_tools_snapshot(dc_store *store)
{
    J *request=json_tokener_parse("{\"op\":\"extensions.tools\"}");
    if(!request)return NULL;
    J *response=dc_extensions_request(store,request,NULL);
    json_object_put(request);
    J *rows=get(response,"data"),*out=NULL;
    snapshot_entry *items=NULL;
    if(!json_object_get_boolean(get(response,"ok"))||!json_object_is_type(rows,json_type_array))
        goto done;
    size_t n=json_object_array_length(rows);
    if(n<2){
        out=json_object_get(rows);
        goto done;
    }
    items=calloc(n,sizeof *items);
    if(!items)goto done;
    /* Each row comes from a distinct JSON object in model_tools. Keep it
     * immutable through the sort so json-c's encoded bytes stay valid. */
    for(size_t i=0;i<n;i++){
        items[i].row=json_object_array_get_idx(rows,i);
        items[i].wire=json_object_to_json_string_ext(items[i].row,JSON_C_TO_STRING_PLAIN);
        if(!items[i].wire)goto done;
    }
    qsort(items,n,sizeof *items,compare_entries);
    out=json_object_new_array_ext((int)n);
    if(!out)goto done;
    for(size_t i=0;i<n;i++){
        if(json_object_array_add(out,json_object_get(items[i].row))){
            json_object_put(items[i].row);
            json_object_put(out);
            out=NULL;
            break;
        }
    }
done:
    free(items);
    json_object_put(response);
    return out;
}
int dc_extension_tools_open(dc_store *store,const char *chat,const ah_tool_service *base,J *snapshot,ah_tool_service *out){
 if(!store||!chat||!base||!base->ctx||!out||!json_object_is_type(snapshot,json_type_array))return 0;*out=(ah_tool_service){0};
 tools *t=calloc(1,sizeof *t);if(!t)return 0;t->store=store;t->chat=strdup(chat);
 t->binding=(dl_tool_binding_v1){.abi_version=DL_TOOL_BINDING_ABI,.struct_size=sizeof t->binding,
    .catalog=dl_tool_catalog_open(DL_TOOL_EXTENSION,snapshot),.base=base,.user=t,.invoke=call};
 if(!t->chat||!dl_tool_catalog_bind(&t->binding,out)){dc_extension_tools_close(&(ah_tool_service){.ctx=t});return 0;}
 return 1;
}
void dc_extension_tools_close(ah_tool_service *service){if(!service||!service->ctx)return;tools *t=service->ctx;clear_post_context(t);dl_tool_catalog_close(t->binding.catalog);free(t->chat);free(t);*service=(ah_tool_service){0};}
