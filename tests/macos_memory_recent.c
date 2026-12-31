/* 仅供 macOS 独立测试宿主。测试驱动提供隔离会话的用户、助手原文和只读运行配置。
 * 工具提案经过真实记录管线。只调用 SDK 内的项目读取、检索、recent 投影与会话操作。 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "chat_workspace.h"
#include "project_files.h"
#include "tool_records.h"
#include "modules/context/memory_tools.h"
#include "modules/context/token_estimate.h"
#include "dunlin/compact/json.h"

typedef struct json_object J;
static J *field(J *v,const char *name){
 J *out=NULL;if(v)json_object_object_get_ex(v,name,&out);return out;
}
static const char *text(J *v,const char *key){return json_object_get_string(field(v,key));}
static const char *json(J *v){return json_object_to_json_string_ext(v,JSON_C_TO_STRING_PLAIN);}
static void string(J *v,const char *key,const char *s){assert(!json_object_object_add(v,key,json_object_new_string(s)));}
static void number(J *v,const char *key,int64_t n){assert(!json_object_object_add(v,key,json_object_new_int64(n)));}
static void append(J *v,J *value){assert(value&&!json_object_array_add(v,value));}
static sqlite3_stmt *query(dc_store *s,const char *sql){
 sqlite3_stmt *q=NULL;assert(sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)==SQLITE_OK);return q;
}
static void bind_text(sqlite3_stmt *q,int pos,const char *s){
 assert(s&&sqlite3_bind_text(q,pos,s,-1,SQLITE_TRANSIENT)==SQLITE_OK);
}
static void execute(sqlite3_stmt *q){
 assert(sqlite3_step(q)==SQLITE_DONE);sqlite3_finalize(q);
}
static void persist(dc_store *s,const char *chat,J *state){
 sqlite3_stmt *q=query(s,"UPDATE chats SET state=? WHERE id=?");
 bind_text(q,1,json(state));bind_text(q,2,chat);execute(q);assert(sqlite3_changes(s->db)==1);
}
static J *load(dc_store *s,const char *chat){
 sqlite3_stmt *q=query(s,"SELECT state FROM chats WHERE id=?");
 bind_text(q,1,chat);assert(sqlite3_step(q)==SQLITE_ROW);
 const char *raw=(const char *)sqlite3_column_text(q,0);
 J *state=raw?dunlin_json_parse(raw,strlen(raw)):json_tokener_parse(
   "{\"version\":1,\"messages\":[],\"active\":false,\"rounds\":0}");
 sqlite3_finalize(q);assert(state);return state;
}
static J *message(const char *role,const char *content){
 J *m=json_object_new_object();string(m,"role",role);
 if(content)string(m,"content",content);
 return m;
}
/* 合成运行的绑定来自当前真实的会话根，不能由输入任意指定设备或目录。 */
static J *inject(dc_store *s,const char *chat,ah_tool_service *files,J *request){
 J *state=load(s,chat),*messages=field(state,"messages"),*rows=field(request,"rows");
 J *snapshot=json_object_new_object(),*receipt=json_object_new_array();
 const char *run=text(request,"run");
 J *binding=dc_chat_workspace_view(s,chat);
 assert(binding&&json_object_get_boolean(field(binding,"available")));
 assert(!json_object_object_add(snapshot,"_workspace_binding",binding));
 string(snapshot,"_tool_policy","readOnly");
 sqlite3_stmt *q=query(s,"INSERT INTO run_records(id,chat,profile,snapshot) VALUES(?,?,'recent-host',?)");
 bind_text(q,1,run);bind_text(q,2,chat);bind_text(q,3,json(snapshot));execute(q);
 json_object_put(snapshot);
 dc_tool_record_run records={.store=s,.chat=chat,.run=run,.execution_limit=262144,.tools=files};
 ah_tool_pipeline_v1 pipeline=dc_tool_records_pipeline(&records);
 for(size_t i=0;i<json_object_array_length(rows);i++){
  J *row=json_object_array_get_idx(rows,i);
  const char *id=text(row,"id");
  if(!id){
   assert(!strcmp(text(row,"role"),"user")||!strcmp(text(row,"role"),"assistant"));
   append(messages,json_object_get(row));continue;
  }
  J *args=field(row,"read_file");
  assert(args&&!field(row,"role")&&!field(row,"content"));
  J *proposal=message("assistant",NULL),*calls=json_object_new_array();
  J *call=json_object_new_object(),*function=json_object_new_object();
  string(call,"id",id);string(call,"type","function");
  string(function,"name","read_file");string(function,"arguments",json(args));
  assert(!json_object_object_add(call,"function",function));append(calls,call);
  assert(!json_object_object_add(proposal,"tool_calls",calls));
  size_t before=json_object_array_length(messages);
  append(messages,proposal);persist(s,chat,state);
  assert(dc_tool_records_append(s,chat,run,state,before,&records));
  J *replacement=NULL;char error[512]={0};char *raw=NULL,*ctx=NULL;
  assert(pipeline.pre_execute(pipeline.ctx,id,"read_file",args,&replacement,error,sizeof error)==AH_DONE&&!replacement);
  int approval=-1,effect=-1;
  assert(files->check(files->ctx,"read_file",args,&approval,&effect,error,sizeof error)==AH_DONE&&!approval&&!effect);
  dc_tool_records_event(&records,"tool.start",id,strlen(id));
  ah_status status=files->call(files->ctx,"read_file",args,NULL,262144,5000,&raw);
  if(status!=AH_DONE)fprintf(stderr,"read %s failed: %d %s\n",id,status,raw?raw:"");
  assert(status==AH_DONE&&raw);
  assert(pipeline.post_execute(pipeline.ctx,id,"read_file",status,raw,&ctx)==AH_DONE&&!ctx);
  J *m=message("tool",raw);string(m,"tool_call_id",id);append(messages,m);
  J *page=dunlin_json_parse(raw,strlen(raw));assert(page&&field(page,"text"));
  json_object_object_del(page,"text");append(receipt,page);free(raw);
  assert(sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)==SQLITE_OK);
  persist(s,chat,state);assert(dc_tool_records_append(s,chat,run,state,before+1,&records));
  assert(sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK);
  pipeline.finalized(pipeline.ctx,id,"read_file",status);
 }
 dc_tool_records_finish(&records,AH_DONE,0);
 number(state,"rounds",json_object_get_int64(field(state,"rounds"))+1);
 persist(s,chat,state);
 q=query(s,"UPDATE run_records SET status='completed',finished=unixepoch() WHERE id=?");
 bind_text(q,1,run);execute(q);
 json_object_put(state);return receipt;
}
static void capture_event(void *user,const char *name,const char *detail){
 J *item=json_object_new_object();
 string(item,"event",name);
 if(detail)string(item,"detail",detail);
 append(user,item);
}
static int cancelled(void *user){(void)user;return 1;}
static J *project(dc_store *s,const char *chat,ah_tool_service *memory,J *request){
 J *policy=field(request,"settings");
 assert(!strcmp(text(policy,"strategy"),"recent"));
 J *state=load(s,chat),*messages=field(state,"messages");
 J *history=json_object_new_array(),*tools=memory->schema(memory->ctx),*out=NULL,*report=json_object_new_object();
 assert(tools&&json_object_array_length(tools));
 append(history,message("system","只允许本地只读核对。"));
 for(size_t i=0;i<json_object_array_length(messages);i++)
  append(history,json_object_get(json_object_array_get_idx(messages,i)));
 append(history,message("user","继续核对原始记录。"));
 number(report,"input",dc_context_text_tokens(history));number(report,"schema",dc_context_tool_tokens(tools));
 char error[512]={0};
 J *events=json_object_new_array();
 dc_hooks hooks={.user=events,.event=capture_event,
                 .cancelled=json_object_get_boolean(field(request,"cancel"))?cancelled:NULL};
 assert(!json_object_object_add(report,"events",events));
 /* 在同一个快照上独立比较预览、所选窗口的保留范围以及真实投影。
  * 调用预览前后校核写计数，避免把预览误当成一次持久化压缩。 */
 if(!strcmp(text(request,"op"),"preview")){
  int changes=sqlite3_total_changes(s->db);
  dc_compactor_views measured={0};
  J *plan=dc_compactor_preview_views(s,chat,policy,history,tools,&measured,error,sizeof error);
  if(plan){
   assert(json_object_equal(history,measured.full)&&!measured.lower_bound_only);
   assert(!json_object_object_add(report,"preview",plan));
   number(report,"preview_rows",json_object_array_length(measured.protected_view));
   number(report,"preview_history",dc_context_text_tokens(measured.protected_view));
   dc_compactor_views_release(&measured);
  }
  dc_compactor *c=dc_compactor_open(s,chat,policy,0,&hooks,error,sizeof error);
  if(c){
   dc_compactor_views live={0};
   int status=dc_compactor_request_views(c,history,&live,error,sizeof error);
   assert(status==DC_COMPACTOR_VIEW_READY&&json_object_equal(history,live.full)&&!live.lower_bound_only);
   number(report,"live_rows",json_object_array_length(live.protected_view));
   number(report,"live_history",dc_context_text_tokens(live.protected_view));
   dc_compactor_views_release(&live);
   dc_compactor_close(c);
  }
  assert(changes==sqlite3_total_changes(s->db));
  goto done;
 }
 dc_compactor *c=dc_compactor_open(s,chat,policy,0,&hooks,error,sizeof error);
 if(c){
  dc_compactor_journal(c,messages);
  /* recent 从本机直接摘选完整轮次。不给宿主传输或可用的模型端点。 */
  dunlin_model_config model={.model="reserved-no-inference",.base_url="offline"};
  dunlin_protocol_options options={.protocol=DUNLIN_PROTOCOL_CHAT};
  const dunlin_context_projector_v1 *svc=dc_compactor_service(c);
  dunlin_model_status status=svc->project(svc->user,&model,&options,history,tools,NULL,
                                           &out,error,sizeof error);
  number(report,"status",status);
  if(out){
   number(report,"after",dc_context_text_tokens(out));
   number(report,"unchanged",json_object_equal(history,out));
   if(!json_object_equal(history,out))assert(!json_object_object_add(report,"messages",json_object_get(out)));
  }
  dc_compactor_close(c);
 }
done:
 if(*error)string(report,"error",error);
 json_object_put(history);json_object_put(tools);json_object_put(state);json_object_put(out);return report;
}
static J *lookup(ah_tool_service *memory,J *args){
 char error[256]={0},*hit=NULL;
 int approval=-1,effect=-1;
 ah_status check=memory->check(memory->ctx,"context_search",args,&approval,&effect,error,sizeof error);
 J *reply=json_object_new_object();
 number(reply,"check",check);
 if(check==AH_DONE){
  assert(!approval&&!effect);
  ah_status status=memory->call(memory->ctx,"context_search",args,NULL,65536,5000,&hit);
  number(reply,"status",status);
  if(status==AH_DONE){
   assert(hit);
   J *results=dunlin_json_parse(hit,strlen(hit));
   assert(results&&!json_object_object_add(reply,"hits",results));
  }
 }
 free(hit);return reply;
}
/* 借用同一隔离连接；只接受测试函数列举的操作，返回值由驱动调用 dc_free。 */
char *recent_fixture(dc_store *s,const char *chat,const char *root,const char *input){
 J *req=dunlin_json_parse(input,strlen(input)),*out=NULL;
 assert(req);
 const char *op=text(req,"op");
 if(!strcmp(op,"fork")){
  out=dc_chat_fork(s,chat,text(req,"child"),NULL,json_object_get_int64(field(req,"through")),
     DC_FORK_EXTENSION,NULL,NULL);
 }else if(!strncmp(op,"context.",8)){
  assert(!strcmp(text(req,"chat"),chat));
  out=dc_compaction_request(s,req);
 }else{
  ah_tool_service files={0};
  assert(dc_project_tools_open(&files,root,"readOnly")&&dc_project_tools_bound_reads(&files,root));
  dc_memory_tools host={s,chat,&files,&files};
  ah_tool_service memory=dc_memory_adapter(&host);
  if(!strcmp(op,"inject"))out=inject(s,chat,&files,req);
  if(!strcmp(op,"project")||!strcmp(op,"preview"))out=project(s,chat,&memory,req);
  if(!strcmp(op,"lookup"))out=lookup(&memory,field(req,"args"));
  if(!strcmp(op,"schema"))out=memory.schema(memory.ctx);
  dc_project_tools_close(&files);
 }
 assert(out);char *raw=strdup(json(out));assert(raw);json_object_put(req);json_object_put(out);
 return raw;
}
