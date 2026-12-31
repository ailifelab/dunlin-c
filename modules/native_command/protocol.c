#include "local.h"
#include "dunlin/provider_catalog.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>
typedef struct json_object J;
static J *get(J *j,const char *key){J *v=NULL;if(json_object_is_type(j,json_type_object))json_object_object_get_ex(j,key,&v);return v;}
static const char *text(J *j,const char *key){J *v=get(j,key);if(!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static void put(J *j,const char *key,const char *s){json_object_object_add(j,key,json_object_new_string(s));}
static int valid(const char *s,size_t max){return s&&*s&&strlen(s)<=max;}
static int fields(J *j,const char *const *keys){if(!json_object_is_type(j,json_type_object))return 0;json_object_object_foreach(j,k,v){(void)v;size_t i=0;while(keys[i]&&strcmp(k,keys[i]))i++;if(!keys[i])return 0;}return 1;}
static J *call(const dc_command_host_v1 *host,const char *op,J *args){char *raw=host->call(host->user,op,json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN));if(!raw)return NULL;size_t n=strlen(raw);J *result=n<=DC_COMMAND_FRAME?dunlin_json_parse(raw,n):NULL;free(raw);return result;}
static char *reply(J *id,J *result,int error){J *j=json_object_new_object();put(j,"jsonrpc","2.0");json_object_object_add(j,"id",id?json_object_get(id):NULL);if(error){J *e=json_object_new_object();json_object_object_add(e,"code",json_object_new_int(error));put(e,"message",error==-32601?"Unknown native command":"Invalid native command parameters or unavailable public catalog");json_object_object_add(j,"error",e);json_object_put(result);}else json_object_object_add(j,"result",result);char *raw=strdup(json_object_to_json_string_ext(j,JSON_C_TO_STRING_PLAIN));json_object_put(j);return raw;}
int dc_command_request(const char *raw,size_t n){if(!raw||n>DC_COMMAND_FRAME)return 0;J *j=dunlin_json_parse(raw,n);const char *method=text(j,"method");int yes=method&&!strncmp(method,"dunlin/command/",15);json_object_put(j);return yes;}
static int catalog_params(J *args,int local){
 if(!json_object_object_length(args))return 1;
 static const char *const keys[]={"section","offset","limit","snapshot",NULL};
 const char *section=text(args,"section");
 J *offset=get(args,"offset"),*limit=get(args,"limit");
 return local&&fields(args,keys)&&section&&
        (!strcmp(section,"providers")||!strcmp(section,"models")||!strcmp(section,"projects"))&&
        json_object_is_type(offset,json_type_int)&&json_object_get_int64(offset)>=0&&
        json_object_is_type(limit,json_type_int)&&json_object_get_int64(limit)>=1&&json_object_get_int64(limit)<=100&&
        (!json_object_object_get_ex(args,"snapshot",NULL)||valid(text(args,"snapshot"),128));
}
static char *handle(const dc_command_host_v1 *host,const char *raw,size_t n,int local){
 if(!host||!host->call||!raw||n>DC_COMMAND_FRAME)return reply(NULL,NULL,-32602);
 J *j=dunlin_json_parse(raw,n),*id=get(j,"id"),*args=get(j,"params"),*result=NULL;const char *method=text(j,"method");int error=-32602;
 static const char *const envelope[]={"jsonrpc","id","method","params",NULL};
 if(!fields(j,envelope)||!text(j,"jsonrpc")||strcmp(text(j,"jsonrpc"),"2.0")||(!json_object_is_type(id,json_type_int)&&!json_object_is_type(id,json_type_string))||!method||!json_object_is_type(args,json_type_object))goto done;
 if(!strcmp(method,"dunlin/command/catalog")){
  if(!catalog_params(args,local))goto done;
  result=call(host,"catalog",args);
 }else if(!strcmp(method,"dunlin/command/start")){
  static const char *const keys[]={"provider","model","prompt","request_id","project_id","tools","approval","persistent_shell","ptc_only","turn_input",NULL};
  if(json_object_object_get_ex(args,"turn_input",NULL)&&(!local||!valid(text(args,"turn_input"),32768)))goto done;
  const char *provider=text(args,"provider"),*model=text(args,"model"),*prompt=text(args,"prompt"),*request=text(args,"request_id"),*tools=text(args,"tools"),*project=text(args,"project_id");
  if(!fields(args,keys)||!valid(provider,256)||!valid(model,512)||!valid(prompt,65536)||!valid(request,128)||(get(args,"tools")&&(!tools||(strcmp(tools,"ask")&&strcmp(tools,"none"))))||(get(args,"project_id")&&!valid(project,128)))goto done;
  J *start=json_object_new_object();
  if(local){
   put(start,"provider",provider);put(start,"model",model);
  }else{
   J *empty=json_object_new_object(),*catalog=call(host,"catalog",empty);json_object_put(empty);J *row=NULL,*data=get(catalog,"data");
   int found=dc_provider_catalog_find(get(data,"providers"),get(data,"models"),provider,model,&row);
   if(!json_object_get_boolean(get(catalog,"ok"))||found!=DC_CATALOG_MATCH||!valid(text(row,"id"),128)){json_object_put(catalog);json_object_put(start);goto done;}
   put(start,"model_id",text(row,"id"));json_object_put(catalog);
  }
  put(start,"prompt",prompt);put(start,"request_id",request);put(start,"tools",tools?tools:"ask");if(project)put(start,"project_id",project);
  J *approval=get(args,"approval");if(approval)json_object_object_add(start,"approval",json_object_get(approval));
  J *shell=NULL;if(json_object_object_get_ex(args,"persistent_shell",&shell))
      json_object_object_add(start,"persistent_shell",json_object_get(shell));
  J *ptc=NULL;if(json_object_object_get_ex(args,"ptc_only",&ptc))
      json_object_object_add(start,"ptc_only",json_object_get(ptc));
  if(get(args,"turn_input"))put(start,"turn_input",text(args,"turn_input"));
  result=call(host,"start",start);json_object_put(start);
 }else if(!strcmp(method,"dunlin/command/followup")){
  static const char *const keys[]={"chat_id","request_id","prompt","tools","approval","persistent_shell","ptc_only","delivery","turn_input",NULL};
  if(!fields(args,keys)||!valid(text(args,"chat_id"),64)||!valid(text(args,"request_id"),128)||
     !valid(text(args,"prompt"),65536)||
     (json_object_object_get_ex(args,"turn_input",NULL)&&(!local||!valid(text(args,"turn_input"),32768)))||
     (json_object_object_get_ex(args,"delivery",NULL)&&(!local||!valid(text(args,"delivery"),65))))goto done;
  result=call(host,"followup",args);
 }else if(local&&!strcmp(method,"dunlin/command/inbox")){
  static const char *const keys[]={"op","chat","id","text","run","receipt","version",NULL};
  static const char *const send[]={"op","project","sender","receiver","id","target","text",NULL};
  static const char *const edit[]={"op","project","sender","receiver","id","payloadSha256","text",NULL};
  static const char *const withdraw[]={"op","project","sender","receiver","id","payloadSha256",NULL};
  static const char *const stop[]={"op","project","id","generation",NULL};
  static const char *const fork_keys[]={"op","forkChat","id","model","revision","task",NULL};
  const char *op=text(args,"op");
  if(!op)goto done;
  const char *const *collab=!strcmp(op,"collab.send")?send:!strcmp(op,"collab.edit")?edit:
      !strcmp(op,"collab.withdraw")?withdraw:!strcmp(op,"collab.interrupt")?stop:!strcmp(op,"collab.fork")?fork_keys:NULL;
  if(!strcmp(op,"plan.setActive")){
   static const char *const plan[]={"op","chat","run","revision","enabled",NULL};
   const char *run=text(args,"run");
   J *rev=get(args,"revision");
   if(!fields(args,plan)||json_object_object_length(args)!=5||!valid(text(args,"chat"),64)||
      !run||strlen(run)!=64||strspn(run,"0123456789abcdef")!=64||
      !json_object_is_type(rev,json_type_int)||json_object_get_int64(rev)<0||
      json_object_get_uint64(rev)>=INT64_MAX||!json_object_is_type(get(args,"enabled"),json_type_boolean))goto done;
  }else if(collab){
   size_t n=0;
   while(collab[n])n++;
   if(!fields(args,collab)||(size_t)json_object_object_length(args)!=n)goto done;
  }else if(!fields(args,keys)||!valid(text(args,"chat"),64)||
     (strcmp(op,"queue.live")&&strcmp(op,"queue.post")&&strcmp(op,"queue.insert")&&
      strcmp(op,"queue.edit")&&strcmp(op,"queue.withdraw")))goto done;
  result=call(host,"inbox",args);
 }else if(local&&!strcmp(method,"dunlin/command/request")){
  static const char *const keys[]={"request_id",NULL};
  if(!fields(args,keys)||!valid(text(args,"request_id"),128))goto done;
  result=call(host,"request",args);
 }else if(!strcmp(method,"dunlin/command/review.get")||!strcmp(method,"dunlin/command/review.decide")){
  int decide=!strcmp(method,"dunlin/command/review.decide");
  static const char *const inspect_keys[]={"task_id",NULL};
  static const char *const decide_keys[]={"task_id","review_id","digest","allow",NULL};
  if(!fields(args,decide?decide_keys:inspect_keys)||!valid(text(args,"task_id"),128)||
     (decide&&(!valid(text(args,"review_id"),32)||!valid(text(args,"digest"),64)||
      !json_object_is_type(get(args,"allow"),json_type_boolean))))goto done;
  result=call(host,decide?"review.decide":"review.get",args);
 }else if(!strcmp(method,"dunlin/command/continue")){
  static const char *const keys[]={"task_id","request_id",NULL};
  if(!fields(args,keys)||!valid(text(args,"task_id"),128)||!valid(text(args,"request_id"),128))goto done;
  result=call(host,"continue",args);
 }else if(!strcmp(method,"dunlin/command/status")||!strcmp(method,"dunlin/command/cancel")){
  static const char *const keys[]={"task_id","offset","limit",NULL};const char *task=text(args,"task_id");
  if(!fields(args,keys)||!valid(task,128))goto done;
  if(get(args,"offset")&&(!json_object_is_type(get(args,"offset"),json_type_int)||json_object_get_int64(get(args,"offset"))<0))goto done;
  if(get(args,"limit")&&(!json_object_is_type(get(args,"limit"),json_type_int)||json_object_get_int64(get(args,"limit"))<1||json_object_get_int64(get(args,"limit"))>16384))goto done;
  result=call(host,strstr(method,"/status")?"status":"cancel",args);
 }else {error=-32601;goto done;}
 if(result)error=0;
 done:{
  char *out=reply(id,result,error);
  /* 请求 id 转义后也占用帧预算，换行必须留在同一帧内。 */
  if(local&&method&&!strcmp(method,"dunlin/command/catalog")&&out&&strlen(out)>=DC_COMMAND_FRAME){
   free(out);
   out=error?NULL:reply(id,dunlin_json_parse(DC_CATALOG_TOO_LARGE,sizeof DC_CATALOG_TOO_LARGE-1),0);
   if(!out||strlen(out)>=DC_COMMAND_FRAME){free(out);out=reply(NULL,NULL,-32602);}
  }
  json_object_put(j);return out;
 }
}
char *dc_command_handle(const dc_command_host_v1 *host,const char *raw,size_t n){
 return handle(host,raw,n,0);
}
char *dc_command_handle_local(const dc_command_host_v1 *host,const char *raw,size_t n){
 return handle(host,raw,n,1);
}
