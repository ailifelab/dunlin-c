/* 工作台菜单与 Command 共用声明和参数检查。只交回公开名称、参数摘要和校验值，
 * 不能借用设置页的脚本、模型工具审批或其他实例的菜单。 */
#include "extension_client_views.inc"
static J *request_unlocked(dc_store *,J *,const dc_hooks *);

/* 只在独立只读连接和同一事务内投影。本地会话、项目及任务不用加载插件，
 * 无法报告 SDK 内存中的工作区，也不能沿此路径申请取消任务。 */
static J *workbench_read(dc_store *s,J *request){
 const char *method=str(request,"method"),*chat=str(request,"chat");
 int snapshot=eq(method,"workbench"),messages=eq(method,"session.read"),restore=eq(method,"session.canRestore");
 if(!snapshot&&!messages&&!restore&&!eq(method,"jobs.list")&&!eq(method,"jobs.observe"))
  return fail("unsupported_read_view");
 if((!snapshot||json_object_object_get_ex(request,"chat",NULL))&&!client_view_session(chat))
  return fail("invalid_native_session");
 J *summary=client_saved_summary(s,request);
 if(!dc_public_bool(summary,"ok",1))return summary;
 int allowed=dc_public_slot(get(summary,"data"),"dunlin.workbench");
 json_object_put(summary);
 if(!allowed)return fail("extension_client_unavailable");
 if(chat){
  J *binding=dc_chat_workspace_view(s,chat);
  if(!binding)return fail("invalid_native_session");
  json_object_put(binding);
 }
 J *response=NULL,*out=json_object_new_object();
 int ok=0;
 if(snapshot){
  response=client_context(s,chat);
  ok=dc_public_bool(response,"ok",1)&&client_view_context(out,get(response,"data"));
 }else if(restore){
  /* 常规计划视图只接受未归档聊天。恢复前只读归档位和阻止操作的状态，
   * 不开放已归档的会话内容，也不先改位再查询。 */
  sqlite3_stmt *q=prep(s,"SELECT p.archived=1 AND p.active=0 AND COALESCE(m.active,0)=0 AND COALESCE(m.wanted,0)=0 "
    "AND NOT EXISTS(SELECT 1 FROM run_records WHERE chat=p.chat AND finished IS NULL) "
    "AND NOT EXISTS(SELECT 1 FROM agent_jobs WHERE chat=p.chat AND state IN('queued','running','waiting','cancel_requested')) "
    "FROM chat_properties p LEFT JOIN chat_plan_modes m ON m.chat=p.chat WHERE p.chat=?");
  if(q)bind(q,1,chat);
  ok=q&&sqlite3_step(q)==SQLITE_ROW&&dc_public_add_bool(out,"canRestore",sqlite3_column_int(q,0)==1);
  sqlite3_finalize(q);
 }else if(messages){
  char *raw=dc_messages(s,chat);
  response=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
  free(raw);
  ok=client_view_messages(out,response);
 }else{
  J *args=get(request,"arguments");
  if(eq(str(args,"sessionId"),chat)){
   response=client_jobs(s,request);
   ok=dc_public_bool(response,"ok",1)&&
      client_view_jobs(out,get(get(response,"data"),"value"),method,chat,str(args,"id"));
  }
 }
 json_object_put(response);
 if(!ok){json_object_put(out);return fail("workbench_view_unavailable");}
 return reply(1,NULL,out);
}

static int workbench_chat_ready(dc_store *s,const char *chat){
 if(!id(chat))return 0;
 J *binding=dc_chat_workspace_view(s,chat),*request=json_object_new_object();
 J *ready=NULL,*plan=NULL,*projects=NULL;
 int ok=0;
 const char *pid=str(binding,"project");
 if(!pid||!dc_public_bool(binding,"available",1)||!public_add_text(request,"op","chats.draft")||
    !public_add_text(request,"id",chat)||!dc_public_add_bool(request,"checkSave",1))goto done;
 /* 和命令行共用只读的忙碌及待办判定，不转交或改写草稿。 */
 char *raw=dc_read_view(s->directory,json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN));
 ready=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
 free(raw);
 if(!dc_public_bool(get(ready,"data"),"canSave",1))goto done;
 json_object_object_del(request,"id");json_object_object_del(request,"checkSave");
 if(!public_add_text(request,"op","plan.status")||!public_add_text(request,"chat",chat))goto done;
 plan=dc_plan_review_request(s,request);
 if(!dc_public_bool(get(plan,"data"),"active",0)||!dc_public_bool(get(plan,"data"),"wanted",0))goto done;
 ok=1;
 if(*pid){
  projects=dc_workspace_projects(s);
  J *p=dc_public_find(get(projects,"data"),"id",pid,NULL,NULL);
  ok=dc_public_bool(p,"available",1)&&eq(str(p,"policy"),"ask")&&
     eq(str(p,"device"),str(binding,"device"))&&eq(str(p,"inode"),str(binding,"inode"))&&
     json_object_equal(get(p,"revision"),get(binding,"projectRevision"));
 }
done:
 json_object_put(projects);json_object_put(plan);json_object_put(ready);
 json_object_put(request);json_object_put(binding);
 return ok;
}

static J *workbench_command(dc_store *s,J *r,const dc_hooks *hooks,int execute){
 const char *source=str(r,"source"),*package=str(r,"package"),*version=str(r,"version");
 const char *digest=str(r,"digest"),*instance=str(r,"instance");
 if(!id(source)||!id(package)||!id(version)||!client_data_digest(digest)||!id(instance))
  return fail("invalid_extension_reference");
 J *list=clients(s,hooks),*client=dc_public_find(get(list,"data"),"source",source,"package",package);
 J *config=NULL,*lookup=NULL,*contributions=NULL,*tools=NULL,*index=NULL,*result=NULL,*out=NULL;
 const char *error="stale_workbench_owner";
 if(!dc_public_slot(client,"dunlin.workbench")||!eq(str(client,"version"),version)||
    !eq(str(client,"digest"),digest)||!eq(str(client,"instance"),instance))goto done;
 config=configuration_request(s,r);
 J *values=get(config,"data");
 const char *hash=str(values,"hash"),*runtime=str(client,"runtimeID");
 if(!dc_public_bool(values,"active",1)||!client_data_digest(hash)||!client_data_digest(runtime))goto done;
 error="workbench_menu_unavailable";
 lookup=json_object_new_object();
 if(!public_add_text(lookup,"op","extensions.contributions"))goto done;
 contributions=request_unlocked(s,lookup,hooks);
 tools=model_tools(s,hooks);
 if(!dc_public_bool(contributions,"ok",1)||!dc_public_bool(tools,"ok",1))goto done;
 dc_public_owner owner={source,package,version,digest,runtime,hash};
 index=dc_public_index(&owner,get(contributions,"data"),get(tools,"data"));
 if(!index)goto done;
 char declaration[65];
 if(!execute){
  out=json_object_new_object();
  if(!public_add_text(out,"configurationHash",hash)||!dc_public_describe(out,index))goto done;
  J *commands=get(out,"commands");
  for(size_t i=0;i<json_object_array_length(commands);i++){
   J *row=json_object_array_get_idx(commands,i);
   if(!client_value_hash(get(index,str(row,"command")),declaration)||
      !public_add_text(row,"declarationHash",declaration))goto done;
  }
  result=reply(1,NULL,out);out=NULL;goto done;
 }
 const char *name=str(r,"command"),*chat=str(r,"chat");
 J *args=get(r,"arguments"),*schema=name?get(index,name):NULL;
 error="workbench_command_changed";
 if(!schema||dc_public_bool(index,name,0)||!client_value_hash(schema,declaration)||
    !eq(declaration,str(r,"declarationHash"))||!eq(hash,str(r,"configurationHash")))goto done;
 error="invalid_workbench_arguments";
 if(!json_object_is_type(args,json_type_object)||!dc_public_nonsecret(args,1)||
    strlen(json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN))>131072||
    !dc_public_matches(schema,name,args))goto done;
 int slash=!strncmp(name,"slash:",6);
 if(slash&&(!chat||json_object_object_length(args)!=1||!json_text(get(args,"input"),16384)))goto done;
 if(json_object_object_get_ex(r,"chat",NULL)&&!workbench_chat_ready(s,chat)){
  error="workbench_chat_unavailable";goto done;
 }
 /* 只转发人工选择的动作。执行仍走原有调用记录、用户确认与取消路径。 */
 out=json_object_new_object();
 const char *keys[]={"source","package","version","instance","configurationHash","command","arguments"};
 for(size_t i=0;i<sizeof keys/sizeof keys[0];i++)
  if(!put(out,keys[i],json_object_get(get(r,keys[i]))))goto done;
 if(chat&&!public_add_text(out,"chat",chat))goto done;
 result=command(s,out,hooks);
 J *receipt=get(result,"data"),*data=get(receipt,"data");
 if(dc_public_bool(result,"ok",1)){
  if(!dc_public_bool(receipt,"ok",1)||!eq(str(receipt,"effectState"),"reported")||
     dc_public_bool(data,"isError",1)||dc_public_bool(data,"ok",0)||
     (slash&&!eq(str(get(data,"result"),"kind"),"success"))){
   json_object_put(result);result=fail("workbench_command_unconfirmed");
  }else if(!dc_public_nonsecret(get(values,"config"),1)||!dc_public_nonsecret(data,1)||
           (data&&strlen(json_object_to_json_string_ext(data,JSON_C_TO_STRING_PLAIN))>131072)){
   json_object_object_del(receipt,"data");
   json_object_object_add(receipt,"hidden",json_object_new_boolean(1));
  }
 }
done:
 json_object_put(out);json_object_put(index);json_object_put(tools);json_object_put(contributions);
 json_object_put(lookup);json_object_put(config);json_object_put(list);
 return result?result:fail(error);
}
