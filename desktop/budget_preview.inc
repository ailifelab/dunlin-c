/* Native draft preparation. This file is included after the production runner
 * so it uses its exact prompt/plan builders and facade schema implementations. */
#include "context_advice.h"
#ifdef __APPLE__
#include "../dunlin-compact/runtime/request_tools.h"
#endif
static const char *budget_preview_string(J *o,const char *key){
 J *v=get(o,key);
 if(!json_object_is_type(v,json_type_string))return NULL;
 const char *s=json_object_get_string(v);
 return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;
}
static J *budget_preview_reply(J *data,const char *reason){
 if(!data){
  data=json_object_new_object();if(!data)return NULL;
  json_object_object_add(data,"available",json_object_new_boolean(0));
  json_object_object_add(data,"measure",json_object_new_string("heuristic-token-estimate"));
  json_object_object_add(data,"reason",json_object_new_string(reason?reason:"当前请求暂不可计量，请刷新预览。"));
 }
 J *out=json_object_new_object();
 if(!out){json_object_put(data);return NULL;}
 json_object_object_add(out,"ok",json_object_new_boolean(1));
 json_object_object_add(out,"data",data);return out;
}
static int budget_preview_integer(dc_store *s,const char *sql,const char *chat,int *value){
 sqlite3_stmt *q=prepare(s,sql);if(!q)return 0;
 if(chat)bind(q,1,chat);
 int ok=sqlite3_step(q)==SQLITE_ROW;
 if(ok)*value=sqlite3_column_int(q,0);
 sqlite3_finalize(q);return ok;
}
/* Attachment schema is lazy. Read its committed presence, then use the generic
 * metadata reader; never initialize/upgrade the writer during a preview. The
 * desktop queue maps private draft owners to a chat and must also be checked. */
static int budget_preview_attachments(dc_store *s,const char *chat,int *pending){
 sqlite3_stmt *q=prepare(s,"SELECT name,type FROM sqlite_master WHERE name IN("
  "'attachment_resources','attachment_drafts','attachment_messages','chat_attachment_queue')");
 if(!q)return 0;
 unsigned tables=0;int rc,ok=1,found=0;
 const char *names[]={"attachment_resources","attachment_drafts","attachment_messages","chat_attachment_queue"};
 while((rc=sqlite3_step(q))==SQLITE_ROW){
  const char *name=(const char*)sqlite3_column_text(q,0),*type=(const char*)sqlite3_column_text(q,1);
  if(!name||!type||strcmp(type,"table")){ok=0;break;}
  for(unsigned i=0;i<4;i++)if(!strcmp(name,names[i]))tables|=1u<<i;
 }
 if(rc!=SQLITE_DONE)ok=0;
 if(sqlite3_finalize(q)!=SQLITE_OK)ok=0;
 if(!ok)return 0;
 if(!tables){*pending=0;return 1;}
 if((tables&7u)!=7u)return 0; /* A partial schema is not an empty draft set. */
 dl_attachment_store *reader=dl_attachments_reader(s->db);if(!reader)return 0;
 dl_attachment_draft draft;
 dl_attachment_status status=dl_attachments_draft(reader,DL_ATTACHMENT_CHAT,chat,&draft);
 if(status==DL_ATTACHMENT_OK)found=1;
 else if(status!=DL_ATTACHMENT_NOT_FOUND)ok=0;
 if(ok&&(tables&8u)){
  /* Normal chat queues admit at most 64 members. Inspect one extra row so a
   * broken over-limit queue fails closed instead of being silently truncated. */
  unsigned queued=0;
  q=prepare(s,"SELECT owner,id FROM chat_attachment_queue WHERE chat=? ORDER BY position LIMIT 65");
  if(q)bind(q,1,chat);else ok=0;
  while(ok&&(rc=sqlite3_step(q))==SQLITE_ROW){
   if(++queued>64){ok=0;break;}
   const char *owner=(const char*)sqlite3_column_text(q,0),*id=(const char*)sqlite3_column_text(q,1);
   if(sqlite3_column_type(q,0)!=SQLITE_TEXT||sqlite3_column_type(q,1)!=SQLITE_TEXT||
      !owner||!id||(size_t)sqlite3_column_bytes(q,0)!=strlen(owner)||sqlite3_column_bytes(q,1)!=32||
      strlen(id)!=32||dl_attachments_draft(reader,DL_ATTACHMENT_CHAT,owner,&draft)!=DL_ATTACHMENT_OK||strcmp(id,draft.id))ok=0;
   else found=1;
  }
  if(rc!=SQLITE_DONE)ok=0;
  if(sqlite3_finalize(q)!=SQLITE_OK)ok=0;
 }
 dl_attachments_close(reader);
 if(ok)*pending=found;
 return ok;
}
static dunlin_model_status budget_preview_capture(void *ctx,const dunlin_model_config *cfg,
 const dunlin_protocol_options *options,J *history,J *tools,const dunlin_model_events *events,
 J **out,char *error,size_t size){
 (void)ctx;(void)cfg;(void)options;(void)tools;(void)events;(void)error;(void)size;
 *out=json_object_get(history);return DUNLIN_MODEL_OK;
}
static int budget_preview_opaque(J *messages){
 for(size_t i=0;i<json_object_array_length(messages);i++){
  J *m=json_object_array_get_idx(messages,i);
  const char *fields[]={"_dunlin_attachments","_dunlin_tool_image",DC_TOOL_ATTACHMENTS,
   DC_TOOL_ATTACHMENT_CHILDREN,"reasoning_content","reasoning_details","encrypted_content"};
  for(size_t k=0;k<sizeof fields/sizeof *fields;k++){
   J *v=get(m,fields[k]);
   if(!v)continue;
   if(json_object_is_type(v,json_type_string)&&!json_object_get_string_len(v))continue;
   if(json_object_is_type(v,json_type_array)&&!json_object_array_length(v))continue;
   return 1;
  }
 }
 return 0;
}
#ifdef __APPLE__
/* Swift 和 json-c 的字典遍历顺序不同。费用建议的来源和目标都要使用同一份
 * 按键排序的请求。保留所有字段（含 null）、原始类型和数组次序，不改调用者的对象。 */
static int budget_preview_key_compare(const void *a,const void *b){
 return strcmp(*(const char *const *)a,*(const char *const *)b);
}
static int budget_preview_ordered(J *v,unsigned depth,J **out){
 if(depth>64)return 0;
 if(json_object_is_type(v,json_type_object)){
  size_t n=(size_t)json_object_object_length(v),i=0;
  const char **keys=n?calloc(n,sizeof *keys):NULL;
  if(n&&!keys)return 0;
  json_object_object_foreach(v,key,child){(void)child;keys[i++]=key;}
  if(n>1)qsort(keys,n,sizeof *keys,budget_preview_key_compare);
  J *copy=json_object_new_object();
  for(i=0;copy&&i<n;i++){
   J *value=NULL;
   if(!budget_preview_ordered(get(v,keys[i]),depth+1,&value)||
      json_object_object_add(copy,keys[i],value)!=0){
    json_object_put(value);json_object_put(copy);copy=NULL;
   }
  }
  free(keys);
  *out=copy;return copy!=NULL;
 }
 if(json_object_is_type(v,json_type_array)){
  J *copy=json_object_new_array();
  if(!copy)return 0;
  for(size_t i=0;i<json_object_array_length(v);i++){
   J *value=NULL;
   if(!budget_preview_ordered(json_object_array_get_idx(v,i),depth+1,&value)||
      json_object_array_add(copy,value)!=0){
    json_object_put(value);json_object_put(copy);return 0;
   }
  }
  *out=copy;return 1;
 }
 /* json-c 可能保留源文本中的十进制写法。按同一 double 值编码，不舍入到固定精度。 */
 if(json_object_is_type(v,json_type_double)){
  *out=json_object_new_double(json_object_get_double(v));return *out!=NULL;
 }
 *out=json_object_get(v);return 1;
}
static J *budget_preview_run(dc_store *s,J *request);
J *dc_budget_preview_request(dc_store *s,J *request){
 if(!get(request,"referencePrice"))return budget_preview_run(s,request);
 J *ordered=NULL;
 if(!budget_preview_ordered(request,0,&ordered))return budget_preview_reply(NULL,"无法核对费用建议的请求。");
 J *result=budget_preview_run(s,ordered);
 json_object_put(ordered);
 return result;
}
static J *budget_preview_run(dc_store *s,J *request){
#else
J *dc_budget_preview_request(dc_store *s,J *request){
#endif
 const char *chat=budget_preview_string(request,"chat"),*model=budget_preview_string(request,"model");
 const char *input=budget_preview_string(request,"input");
 J *revision=get(request,"revision"),*policy=get(request,"context");
 if(!s||!valid(chat)||!valid(model)||!input||strlen(input)>1048576||
    !json_object_is_type(revision,json_type_int)||json_object_get_int64(revision)<0||
    json_object_get_uint64(revision)>INT64_MAX||!json_object_is_type(policy,json_type_object))
  return budget_preview_reply(NULL,"预算预览参数无效或草稿过大。");
 const char *flags[]={"ptcOnly","inboxAutoTurn","approvalChannel"};
#ifdef __APPLE__
 J *interactive=NULL;
 if(json_object_object_get_ex(request,"interactiveHost",&interactive)&&
    !json_object_is_type(interactive,json_type_boolean))
  return budget_preview_reply(NULL,"无效的交互宿主标志。");
#endif
 for(size_t i=0;i<sizeof flags/sizeof *flags;i++)
  if(get(request,flags[i])&&!json_object_is_type(get(request,flags[i]),json_type_boolean))
   return budget_preview_reply(NULL,"预算预览的工作流选项无效。");
 if(json_object_get_boolean(get(request,"ptcOnly"))||json_object_get_boolean(get(request,"inboxAutoTurn")))
  return budget_preview_reply(NULL,"项目工作流包含运行时生成的上下文，当前预览不会执行工作流来预测内容。");
 if(!sqlite3_get_autocommit(s->db))
  return budget_preview_reply(NULL,"本地记录正在提交，请稍后刷新预算预览。");
 int prior_query_only=0,read_started=0,changes=sqlite3_total_changes(s->db);
 if(!budget_preview_integer(s,"PRAGMA query_only",NULL,&prior_query_only)||
    sqlite3_exec(s->db,"PRAGMA query_only=ON",NULL,NULL,NULL)!=SQLITE_OK)
  return budget_preview_reply(NULL,"无法取得只读预算快照。");
 J *cfg=NULL,*checkpoint=NULL,*binding=NULL,*project=NULL,*skills=NULL,*enabled=NULL,*data=NULL;
 J *documents=NULL,*knowledge=NULL,*history=NULL,*tools=NULL,*wire=NULL,*model_request=NULL;
 J *profile_system=NULL,*followup=NULL,*fingerprint=NULL;
 dc_compactor_views target_views={0};dc_context_assembly target={0};
 char *workspace=NULL,*expanded=NULL,*settings_raw=NULL;
 char detail[512]="当前请求暂不可计量，请刷新预览。";
 ah_tool_service file_tools={0},agent_tools={0},progress_tools={0},background_tools={0},persistent_tools={0};
 dc_web_search_host search_host={0};dc_web_search_context search_context={&search_host,s->directory};
 if(sqlite3_exec(s->db,"SAVEPOINT dc_budget_preview",NULL,NULL,NULL)!=SQLITE_OK)goto done;
 read_started=1;
 sqlite3_stmt *q=prepare(s,"SELECT c.workspace,p.model,p.active,p.archived FROM chats c "
  "JOIN chat_properties p ON p.chat=c.id WHERE c.id=?");
 if(q)bind(q,1,chat);
 int matched=q&&sqlite3_step(q)==SQLITE_ROW;
 if(matched){
  const char *stored=(const char*)sqlite3_column_text(q,1);
  matched=stored&&!strcmp(stored,model)&&!sqlite3_column_int(q,2)&&!sqlite3_column_int(q,3);
  if(matched)workspace=strdup((const char*)sqlite3_column_text(q,0));
 }
 sqlite3_finalize(q);
 if(!matched||!workspace){snprintf(detail,sizeof detail,"聊天或模型绑定已变化，或回合仍在运行，请刷新预览。");goto done;}
 checkpoint=state(s,chat);
 int blank_state=0;
 if(!budget_preview_integer(s,"SELECT state IS NULL OR state='' FROM chats WHERE id=?",chat,&blank_state)||
    (!checkpoint&&!blank_state)||(checkpoint&&!json_object_is_type(checkpoint,json_type_object))){
  snprintf(detail,sizeof detail,"原始聊天快照不可读，未假定历史为空。");goto done;
 }
 if(checkpoint&&(json_object_get_boolean(get(checkpoint,"active"))||get(checkpoint,"pending"))){
  snprintf(detail,sizeof detail,"当前回合仍有待确认的恢复状态，暂不预测下一回合预算。");goto done;
 }
 int children=0;
 if(!budget_preview_integer(s,"SELECT EXISTS(SELECT 1 FROM agent_jobs WHERE chat=?)",chat,&children)||children||
    s->agent_delivery||dc_agents_job_input(s)){
  snprintf(detail,sizeof detail,"协作任务需要所属运行器的完整上下文，当前预览不可用。");goto done;
 }
 int attachments=0;
 if(!budget_preview_attachments(s,chat,&attachments)){
  snprintf(detail,sizeof detail,"附件状态无法读取，当前不能提供完整预算范围。");goto done;
 }
 if(attachments){
  snprintf(detail,sizeof detail,"草稿含待确认附件，当前预览不会忽略这些输入来计算下限。");goto done;
 }
 J *prior=get(checkpoint,"messages");
 if(prior&&(!json_object_is_type(prior,json_type_array)||json_object_array_length(prior)>4096||budget_preview_opaque(prior))){
  snprintf(detail,sizeof detail,"历史含未定价的媒体或模型续接内容，当前不能提供完整预算范围。");goto done;
 }
 J *query=json_object_new_object();
 if(!query)goto done;
 json_object_object_add(query,"op",json_object_new_string("config.model"));
 json_object_object_add(query,"id",json_object_new_string(model));
 json_object_object_add(query,"revision",json_object_get(revision));
 J *resolved=dc_config_request(s,query);json_object_put(query);
 if(resolved&&json_object_get_boolean(get(resolved,"ok")))cfg=clone_json(get(resolved,"data"));
 json_object_put(resolved);
 if(!cfg){snprintf(detail,sizeof detail,"模型配置已变化，请重新打开预算页。");goto done;}
 int64_t requested=json_object_get_int64(get(policy,"requestedOutput"));
 int64_t output_limit=json_object_get_int64(get(policy,"outputLimit"));
 if(requested<DUNLIN_OUTPUT_TOKENS_MIN||(!requested&&!json_object_is_type(get(policy,"requestedOutput"),json_type_int))){snprintf(detail,sizeof detail,"请先填写有效的输出预算。");goto done;}
 if(output_limit>0&&requested>output_limit)requested=output_limit;
 json_object_object_add(cfg,"max_tokens",json_object_new_int64(requested));
 json_object_object_add(cfg,"desktop_context",json_object_get(policy));
 binding=dc_chat_workspace_view(s,chat);project=dc_chat_project(s,chat);
 if(!binding)goto done;
 const char *project_id=budget_preview_string(binding,"project");
 int unbound=dc_chat_workspace_unbound(binding)&&!*workspace;
 int available=json_object_get_boolean(get(binding,"available"));
 int unavailable=!unbound&&(!available||(project_id&&*project_id&&
     (!project||!json_object_get_boolean(get(project,"available")))));
 int no_work_root=unbound||unavailable;
 const char *policy_name=unavailable?"noTools":dc_agent_tool_policy(
     project?budget_preview_string(project,"policy"):NULL,
     project?budget_preview_string(project,"policy"):"ask");
 if(!policy_name)goto done;
 if(unbound&&strcmp(policy_name,"noTools")){
  snprintf(detail,sizeof detail,"此聊天的临时文件授权上下文需在请求时确认，当前预览不可用。");goto done;
 }
 json_object_object_add(cfg,"desktop_tools",json_object_new_string(policy_name));
 int extensions=0,compat=0;
 if(!budget_preview_integer(s,"SELECT EXISTS(SELECT 1 FROM extension_bindings WHERE enabled<>0)",NULL,&extensions)||
    !budget_preview_integer(s,"SELECT desired FROM compatibility_environment WHERE singleton=1",NULL,&compat))goto done;
 if(extensions||compat){
  snprintf(detail,sizeof detail,"扩展或兼容宿主含动态上下文，预览不会启动外部服务来取得定义。");goto done;
 }
 if(!no_work_root&&!strcmp(policy_name,"ask")){
  q=prepare(s,"SELECT servers FROM native_mcp_config WHERE id=1");
  J *servers=NULL;
  if(q&&sqlite3_step(q)==SQLITE_ROW){
   const char *raw=(const char*)sqlite3_column_text(q,0);
   if(raw)servers=dunlin_json_parse(raw,strlen(raw));
  }
  sqlite3_finalize(q);
  int known=json_object_is_type(servers,json_type_array),active=0;
  for(size_t i=0;known&&i<json_object_array_length(servers);i++)
   if(json_object_get_boolean(get(json_object_array_get_idx(servers,i),"enabled")))active=1;
  json_object_put(servers);
  if(!known)goto done;
  if(active){snprintf(detail,sizeof detail,"MCP 工具定义需要在请求时确认，预览不会连接外部服务器。");goto done;}
 }
 skills=dc_skills_resolve(s,project?budget_preview_string(project,"id"):NULL,chat);
 enabled=json_object_new_array();
 if(!skills||!enabled)goto done;
 for(size_t i=0;i<json_object_array_length(skills);i++){
  J *skill=json_object_array_get_idx(skills,i);
  if(json_object_get_boolean(get(skill,"enabled"))&&json_object_array_add(enabled,json_object_get(skill)))goto done;
 }
 if(!dc_project_tools_open(&file_tools,no_work_root?"":workspace,policy_name))goto done;
 if(!no_work_root&&!dc_project_tools_identity(&file_tools,
     budget_preview_string(binding,"device"),budget_preview_string(binding,"inode")))goto done;
 int dsh=0;const char *file_profile=budget_preview_string(cfg,"desktop_file_profile");
#ifdef __APPLE__
 /* 独立宿主可以像真实回合一样显式选择旧版文件工具。该设置只供本次
  * 草稿计量，不能改写会话配置，也不允许未知值降级为默认工具。 */
 if(json_object_object_get_ex(request,"desktop_file_profile",NULL)){
  file_profile=budget_preview_string(request,"desktop_file_profile");
  if(!file_profile||strcmp(file_profile,"dsh-rc3")){
   snprintf(detail,sizeof detail,"无效的桌面文件工具配置。");goto done;
  }
  json_object_object_add(cfg,"desktop_file_profile",json_object_get(get(request,"desktop_file_profile")));
 }
#endif
 if(file_profile){if(strcmp(file_profile,"dsh-rc3"))goto done;dsh=1;}
#ifdef __APPLE__
 if(dsh)json_object_object_add(cfg,"tool_surface",json_object_new_string("legacy"));
#endif
 if(dsh){dc_project_tools_enable_dsh_mutations(&file_tools);dc_project_tools_enable_dsh_glob_sampling(&file_tools);}
 int search_ready=dc_web_search_resolve_host(s,&search_host);
 if(search_ready&&!strcmp(policy_name,"ask"))dc_project_tools_web_search(&file_tools,&search_context);
 if(!strcmp(policy_name,"ask"))dc_project_tools_enable_web_fetch(&file_tools,dsh,dsh);
#ifdef __APPLE__
 int local_command=!no_work_root&&dc_workspace_local_command_available();
 if(!no_work_root)
  dc_project_tools_require_isolated_commands(&file_tools,local_command?0:-1);
#endif
 char disclosed[PATH_MAX]="",device[32],inode[32];
 int disclose=!no_work_root&&strcmp(policy_name,"noTools")&&
  dc_workspace_root(s,workspace,disclosed,device,inode)&&!strcmp(disclosed,workspace)&&
  !strcmp(device,budget_preview_string(binding,"device"))&&!strcmp(inode,budget_preview_string(binding,"inode"));
 if(disclose&&!dc_project_tools_bound_reads(&file_tools,disclosed))goto done;
#ifdef __APPLE__
 if(project_uses_shell_surface(s,disclose,dsh,0,policy_name))
  dc_project_tools_converged_surface(&file_tools,1);
#endif
 int prompt=prepare_desktop_prompt(s,cfg,project,enabled,1,0,unavailable,unbound,disclose,disclosed,policy_name);
#ifdef __APPLE__
 if(prompt==1&&disclose)append_host_facts(s,chat,cfg,disclosed,input);
#endif
 if(prompt!=1){snprintf(detail,sizeof detail,prompt==2?"启用的 Skills 内容超过当前配置上限。":"无法准备当前系统指令。");goto done;}
 if(!unavailable)dc_project_tools_skills(&file_tools,s->directory,enabled);
 if(!unavailable&&(project||get(request,"projectContext"))){
  const char *failure=NULL;
  documents=dc_project_references(project,get(request,"projectContext"),!get(request,"projectContext"),&failure);
  if(!documents){snprintf(detail,sizeof detail,"%s",failure?failure:"所选固定资料不可用。");goto done;}
  if(json_object_array_length(documents)){
   expanded=dc_project_reference_input(input,documents);
   if(!expanded)goto done;
  }
 }
 J *knowledge_options=get(request,"knowledge");
 if(knowledge_options&&json_object_get_boolean(get(knowledge_options,"rag"))){
  snprintf(detail,sizeof detail,"语义检索需动态准备向量来源，当前预览不会调用模型来预测这些输入。");goto done;
 }
 if(knowledge_options&&(json_object_get_boolean(get(knowledge_options,"memory"))||
                       json_object_get_boolean(get(knowledge_options,"rag")))){
  const char *failure=NULL;
  knowledge=dc_knowledge_snapshot_read(s,chat,input,knowledge_options,&failure);
  if(!knowledge){snprintf(detail,sizeof detail,"%s",failure?failure:"无法准备知识引用快照。");goto done;}
 }
 int delegation=!no_work_root&&strcmp(policy_name,"noTools");
 if(!dc_agents_tools(s,&file_tools,&agent_tools))goto done;
 const ah_tool_service *base=agent_tools.ctx?&agent_tools:&file_tools;
 settings_raw=copyjson(cfg);
 int foreground=s->ordinary_vault!=NULL;
#ifdef __APPLE__
 /* 前台宿主只声明本次计量对应交互式输入。只读计量没有运行期凭据，
  * 不取凭据、不派发任务，不将这个标记作为任何工具的执行授权。 */
 foreground|=json_object_get_boolean(interactive)&&get(cfg,"desktop_profile_id");
#endif
 if(delegation&&!strcmp(policy_name,"ask")&&foreground&&!agent_tools.ctx){
  if(!settings_raw||!dc_agents_ordinary_tools(s,&file_tools,&agent_tools,
      project?budget_preview_string(project,"id"):NULL,chat,"preview",model,settings_raw,NULL,NULL,NULL))goto done;
  if(agent_tools.ctx)base=&agent_tools;
 }
 if(delegation){
  if(!dl_agent_progress_open(base,chat,0,&progress_tools))goto done;
  base=&progress_tools;
 }
 dc_file_history_run history_run={.store=s,.chat=chat,.run="preview",.proposal=-1};
 dc_background_tool_run background={.base=base,.turn=&history_run,.root=workspace,
  .device=strtoull(budget_preview_string(binding,"device")?budget_preview_string(binding,"device"):"0",NULL,10),
  .inode=strtoull(budget_preview_string(binding,"inode")?budget_preview_string(binding,"inode"):"0",NULL,10),
  .effects=!strcmp(policy_name,"ask")};
 if(available&&strcmp(policy_name,"noTools")){
  if(!dc_background_tools(&background,&background_tools))goto done;
  base=&background_tools;
 }
#ifdef __APPLE__
 /* 只借用正式链路的定义，避免预览创建发现会话、登记程序或取得远程凭据。 */
 ah_tool_service docker_tools={0},ssh_tools={0},discovery_tools={0},host_tools={0};
 dc_docker_tool_run docker={.base=base,.turn=&history_run,.root=workspace,.effects=background.effects};
 dc_ssh_tool_run ssh={.effects=background.effects};
 dc_discovery_run discovery={0};
 dc_host_exec_run host={.discovery=&discovery,.effects=background.effects};
 if(delegation){
  if(!dc_docker_tools(&docker,&docker_tools))goto done;
  ssh.base=&docker_tools;
  ssh_tools=(ah_tool_service){.ctx=&ssh,.schema=dc_ssh_tool_schema};
  base=&ssh_tools;
  if(s->discovery){
   discovery.base=base;
   discovery_tools=(ah_tool_service){.ctx=&discovery,.schema=dc_discovery_tool_schema};
   host.base=&discovery_tools;
   host_tools=(ah_tool_service){.ctx=&host,.schema=dc_host_exec_tool_schema};
   base=&host_tools;
  }
 }
#endif
 dc_shell_tools_run shell={.base=base,.turn=&history_run,.root=workspace,
  .device=background.device,.inode=background.inode};
 int persistent_shell=delegation&&!strcmp(policy_name,"ask")&&s->shell_pool&&dc_permissions_shell_enabled(s,chat);
#ifdef __APPLE__
 workspace_local_bundle shell_helper;
 if(persistent_shell&&local_command&&workspace_local_bundle_resolve(&shell_helper))
  shell.local_helper=&shell_helper;
#endif
 if(persistent_shell){
  if(!dc_shell_tools(&shell,&persistent_tools))goto done;
  base=&persistent_tools;
 }
 dc_attachment_tools attachment={s,chat,base,0,dsh&&delegation};
 ah_tool_service attachment_adapter=dc_attachment_read_tools(&attachment);
 if(dsh&&delegation)base=&attachment_adapter;
#ifdef __APPLE__
 dc_memory_tools memory_tools={s,chat,base,&file_tools};
 ah_tool_service memory_adapter=dc_memory_adapter(&memory_tools);
 if(project_has_memory_index(s,delegation,0))base=&memory_adapter;
#endif
 lease preview_session={.store=s,.id=chat,.run=""};
 dc_plan_run plan={.session=&preview_session,.base=base};
 ah_tool_service plan_tools={&plan,dc_plan_tool_schema,dc_plan_tool_check,dc_plan_tool_call};
 dc_goal_tools goals={.store=s,.chat=chat,.run="preview",.base=&plan_tools};
 ah_tool_service goal_tools=dc_goal_tool_adapter(&goals);
 if(delegation)base=&goal_tools;
 tools=base->schema(base->ctx);
 if(!json_object_is_type(tools,json_type_array))goto done;
#ifdef __APPLE__
 /* 运行时会按模型的工具时限收紧调用参数。预览也必须计量同一份请求定义，
  * 否则临界窗口会误报超限，快照的工具摘要也与发送时不同。 */
 if(json_object_array_length(tools)){
  J *timeout=get(cfg,"tool_timeout_ms");
  unsigned budget=timeout?(unsigned)json_object_get_int64(timeout):ah_default_limits().tool_timeout_ms;
  J *actual=dunlin_request_tools(tools,budget);
  if(!actual)goto done;
  json_object_put(tools);
  tools=actual;
 }
#endif
 history=json_object_new_array();if(!history)goto done;
 for(size_t i=0;prior&&i<json_object_array_length(prior);i++)
  if(json_object_array_add(history,json_object_get(json_object_array_get_idx(prior,i))))goto done;
 J *user=json_object_new_object();if(!user)goto done;
 json_object_object_add(user,"role",json_object_new_string("user"));
 json_object_object_add(user,"content",json_object_new_string(expanded?expanded:input));
 if(json_object_array_add(history,user)){json_object_put(user);goto done;}
 if(dunlin_request_prompt(budget_preview_string(cfg,"system_prompt"),NULL,NULL,history,tools,
      &model_request,&profile_system,&followup,detail,sizeof detail)!=DUNLIN_MODEL_OK)goto done;
 dc_plan_mode plan_mode;
 if(!dc_plan_read(s,chat,&plan_mode))goto done;
 int approval_channel=get(request,"approvalChannel")?json_object_get_boolean(get(request,"approvalChannel")):1;
 wire=dc_plan_prompt_view(model_request,plan_mode.wanted,delegation&&approval_channel);
 if(!wire)goto done;
 if(dsh&&!strcmp(policy_name,"ask")){
  dunlin_context_projector_v1 capture={NULL,budget_preview_capture};
  size_t cap=get(cfg,"max_output_bytes")?(size_t)json_object_get_int64(get(cfg,"max_output_bytes")):
      ah_default_limits().max_output_bytes;
  dc_web_projection web={&capture,cap,1,search_ready};
  dunlin_model_config config={0};dunlin_protocol_options options={.protocol=DUNLIN_PROTOCOL_CHAT};
  J *displayed=NULL;
  if(dc_web_project(&web,&config,&options,wire,tools,NULL,&displayed,detail,sizeof detail)!=DUNLIN_MODEL_OK)goto done;
  json_object_put(wire);wire=displayed;
 }
 if(knowledge){
  dc_knowledge_authority authority={.store=s,.chat=chat,.snapshot=knowledge};
  dc_knowledge_projection projected={0};
  dunlin_context_projector_v1 capture={NULL,budget_preview_capture};
  ah_limits limits=ah_default_limits();limits.max_message_bytes=1048576;limits.max_context_bytes=2097152;limits.max_messages=4096;
  const dunlin_context_projector_v1 *service=dc_knowledge_projector(&projected,&authority,&capture,&limits,NULL);
  J *augmented=NULL;
  if(service!=&capture){
   dunlin_model_config config={0};dunlin_protocol_options options={.protocol=DUNLIN_PROTOCOL_CHAT};
   if(service->project(service->user,&config,&options,wire,tools,NULL,&augmented,detail,sizeof detail)!=DUNLIN_MODEL_OK)goto done;
   json_object_put(wire);wire=augmented;
  }
 }
 data=dc_compactor_preview_views(s,chat,policy,wire,tools,&target_views,detail,sizeof detail);
 if(!data)goto done;
 dc_context_assembly_observe(cfg,policy,target_views.full,target_views.protected_view,
  target_views.lower_bound_only,tools,s->directory,json_object_get_uint64(revision),NULL,NULL,NULL,&target);
 J *target_metadata=dc_context_assembly_metadata(&target);
 if(target_metadata)json_object_object_add(data,"targetView",target_metadata);
 dc_compactor_views_release(&target_views);
 fingerprint=json_object_new_object();if(!fingerprint){json_object_put(data);data=NULL;goto done;}
 json_object_object_add(fingerprint,"request",json_object_get(request));
 json_object_object_add(fingerprint,"profile",json_object_get(cfg));
 json_object_object_add(fingerprint,"source",json_object_get(checkpoint));
 json_object_object_add(fingerprint,"binding",json_object_get(binding));
 json_object_object_add(fingerprint,"project",json_object_get(project));
 json_object_object_add(fingerprint,"skills",json_object_get(enabled));
 json_object_object_add(fingerprint,"documents",json_object_get(documents));
 json_object_object_add(fingerprint,"knowledge",json_object_get(knowledge));
 json_object_object_add(fingerprint,"messages",json_object_get(wire));
 json_object_object_add(fingerprint,"tools",json_object_get(tools));
 json_object_object_add(fingerprint,"planRevision",json_object_new_int64(plan_mode.revision));
 char digest[65];const char *raw=json_object_to_json_string_ext(fingerprint,JSON_C_TO_STRING_PLAIN);
 if(!raw){json_object_put(data);data=NULL;goto done;}
 dc_sha256(raw,strlen(raw),digest);json_object_object_add(data,"fingerprint",json_object_new_string(digest));
 if(get(request,"referencePrice")){
  J *advice=dc_reference_advice_preview(s,request,&target,digest);
  if(!advice){json_object_put(data);data=NULL;goto done;}
  json_object_object_add(data,"referenceAdvice",advice);
 }
 if(profile_system){
  const char *text=budget_preview_string(profile_system,"content");
  if(text){dc_sha256(text,strlen(text),digest);json_object_object_add(data,"systemPromptHash",json_object_new_string(digest));}
 }
 done:
 dc_context_assembly_release(&target);dc_compactor_views_release(&target_views);
 dl_agent_progress_close(&progress_tools);
 dc_agents_tools_close(&agent_tools);
 dc_project_tools_close(&file_tools);
 json_object_put(cfg);json_object_put(checkpoint);json_object_put(binding);json_object_put(project);
 json_object_put(skills);json_object_put(enabled);json_object_put(documents);json_object_put(knowledge);
 json_object_put(history);json_object_put(tools);json_object_put(wire);json_object_put(model_request);json_object_put(fingerprint);
 free(workspace);free(expanded);free(settings_raw);
 if(read_started&&sqlite3_exec(s->db,"ROLLBACK TO dc_budget_preview; RELEASE dc_budget_preview",NULL,NULL,NULL)!=SQLITE_OK){
  json_object_put(data);data=NULL;snprintf(detail,sizeof detail,"无法释放只读预算快照，请稍后重试。");
 }
 if(!prior_query_only&&sqlite3_exec(s->db,"PRAGMA query_only=OFF",NULL,NULL,NULL)!=SQLITE_OK){
  json_object_put(data);data=NULL;snprintf(detail,sizeof detail,"本地存储状态需要重新检查，未提供预算范围。");
 }
 if(sqlite3_total_changes(s->db)!=changes){
  json_object_put(data);data=NULL;snprintf(detail,sizeof detail,"预算快照的只读约束未得到确认。");
 }
 J *reply=budget_preview_reply(data,detail);
 J *reply_data=get(reply,"data");
 if(get(request,"referencePrice")&&reply_data&&!get(reply_data,"referenceAdvice")){
  J *unavailable=json_object_new_object();
  if(unavailable){
   json_object_object_add(unavailable,"available",json_object_new_boolean(0));
   json_object_object_add(unavailable,"reason",json_object_new_string(detail));
   json_object_object_add(reply_data,"referenceAdvice",unavailable);
  }
 }
 return reply;
}
