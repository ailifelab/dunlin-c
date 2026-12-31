/* Exercise the desktop callback and real bounded file reader without a provider. */
#define valid desktop_valid
#include "../desktop/desktop.c"
#undef valid
#include <assert.h>
dc_mcp_session *fixture_catalog(char aliases[3][64]);
static int prompts;
static char summary[16384];
static void check_segment(J *rows,size_t index,int line,const char *source,const char *expected){
 J *row=json_object_array_get_idx(rows,index);
 int begin=json_object_get_int(get(row,"start")),end=json_object_get_int(get(row,"end"));
 assert(json_object_get_int(get(row,"line"))==line&&begin>=0&&end>begin&&(size_t)end<=strlen(source));
 assert((size_t)(end-begin)==strlen(expected)&&!memcmp(source+begin,expected,strlen(expected)));
}
static int manual(void *ctx,const char *name,const char *args){
 const char *projection=dc_current_command_review();
 snprintf(summary,sizeof summary,"%s",projection?projection:"");
 (void)ctx;(void)args;printf("prompt %s\n",name);prompts++;return 0;
}
static int observation(ah_tool_service *tools,const char *tool,const char *input,const char *expected){
 J *args=json_tokener_parse(input);int ask=-1,effect=-1;char error[512],*raw=NULL;
 ah_status rc=tools->check(tools->ctx,tool,args,&ask,&effect,error,sizeof error);
 printf("%s %s check=%d ask=%d effect=%d\n",tool,input,rc,ask,effect);
 int ok=rc==AH_DONE&&!ask&&!effect;
 if(expected&&ok){
  assert(tools->call(tools->ctx,tool,args,NULL,32768,3000,&raw)==AH_DONE);
  J *r=json_tokener_parse(raw);printf("%s\n",raw);
  if(get(r,"matches")){
   J *matches=get(r,"matches");assert(json_object_array_length(matches)==1);
   J *match=json_object_array_get_idx(matches,0);
   assert(json_object_get_int(get(match,"lineNumber"))==1&&!strcmp(json_object_get_string(get(match,"line")),"alpha"));
  }
  else if(get(r,"lines"))assert(strstr(raw,"alpha")&&!strstr(raw,"beta"));
  else assert(r&&get(r,"output")&&!strcmp(json_object_get_string(get(r,"output")),expected));
  assert(!json_object_get_boolean(get(r,"effectApplied")));json_object_put(r);free(raw);
 }
 json_object_put(args);return expected?ok:!ok;
}
static int decide(dc_observer *o,const char *tool,const char *args){
 static int seq;
 dc_tool_record_run *r=o->session->tool_records;
 char id[32],error[256],src[512];snprintf(id,sizeof id,"c%d",++seq);
 snprintf(src,sizeof src,"{\"messages\":[{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"%s\",\"type\":\"function\",\"function\":{\"name\":\"%s\",\"arguments\":\"{}\"}}]}]}",id,tool);
 J *state=json_tokener_parse(src);assert(dc_tool_records_append(r->store,r->chat,r->run,state,0,r));json_object_put(state);
 ah_tool_pipeline_v1 pipeline=dc_tool_records_pipeline(r);
 assert(pipeline.pre_execute(r,id,tool,NULL,NULL,error,sizeof error)==AH_DONE);
 return approval(o,tool,args);
}
int main(int argc,char **argv){
 assert(argc==3);setbuf(stdout,NULL);
 ah_tool_service tools={0};assert(dc_project_tools_open(&tools,argv[1],"ask"));
 assert(dc_project_tools_bound_reads(&tools,argv[1]));dc_project_tools_require_isolated_commands(&tools,0);
 int ok=observation(&tools,"shell","{\"command\":\"head -n 1 note.txt\"}","alpha\n");
 ok&=observation(&tools,"shell","{\"command\":\"tail -n 1 note.txt\"}","beta\n");
 ok&=observation(&tools,"shell","{\"command\":\"wc -l note.txt\"}","2\n");
 ok&=observation(&tools,"exec","{\"executable\":\"/usr/bin/head\",\"argv\":[\"-n\",\"1\",\"note.txt\"]}","alpha\n");
 ok&=observation(&tools,"exec","{\"executable\":\"/usr/bin/wc\",\"argv\":[\"-c\",\"note.txt\"]}","11\n");
 ok&=observation(&tools,"shell","{\"command\":\"tail -n 1 note.txt | wc -l\"}","1\n");
 ok&=observation(&tools,"shell","{\"command\":\"sed -n '2,2p' note.txt\"}","beta\n");
 ok&=observation(&tools,"shell","{\"command\":\"cat ./note.txt | sed -n '1p'\"}","alpha\n");
 ok&=observation(&tools,"shell","{\"command\":\"grep -En 'alpha|gamma' note.txt\"}","1:alpha\n");
 ok&=observation(&tools,"shell","{\"command\":\"cat note.txt | grep -En 'alpha|gamma'\"}","1:alpha\n");
 ok&=observation(&tools,"shell","{\"command\":\"tail -n 1 ./note.txt\"}","beta\n");
 const char *bad[]={"sed -n '1w out' note.txt","sed -i x note.txt","sed -n '2p' .env","sed -n '1p' link","grep -Ef note.txt note.txt","cat ./../note.txt","tail -f note.txt","head .env","wc -l link","head note.txt > out","tail -n 1 note.txt; echo extra","head -n 1 ../note.txt","wc -l missing"};
 for(size_t i=0;i<sizeof bad/sizeof *bad;i++){
  char input[256];snprintf(input,sizeof input,"{\"command\":\"%s\"}",bad[i]);assert(observation(&tools,"shell",input,NULL));
 }
 dc_store *store=dc_open(argv[2]);assert(store&&dc_add_chat(store,"owned","Owned",argv[1]));
 dc_file_history_run turn={.store=store,.chat="owned"};struct stat st;assert(!stat(argv[1],&st));
 dc_docker_tool_run docker={.base=&tools,.turn=&turn,.root=argv[1],.device=st.st_dev,.inode=st.st_ino,.effects=1};
 dc_hooks hooks={.approve=manual};
 dc_tool_record_run records={.store=store,.chat="owned",.run="fixture"};lease session={.tool_records=&records};
 dc_observer o={.session=&session,.store=store,.chat="owned",.hooks=&hooks,.authorization_docker=&docker,.authorization_tools=&tools,.permission_mode=DUNLIN_PERMISSION_AGENT};
 assert(decide(&o,"shell","{\"command\":\"du -sh .tmp/* 2>/dev/null\\nls -la\\nls -la deploy deploy/local\"}")&&prompts==0&&o.host_policy_allowed);
 end_grant_registration(&o);
 const char *batch="{\"command\":\"echo '海🌊;&&'\\n\\n# notes\\nls -la; npm-unknown install &&\\n pwd\\ncat .env\\nls\"}";
 assert(!decide(&o,"shell",batch)&&prompts==1&&*summary&&!dc_current_command_review());
 J *projection=json_tokener_parse(summary),*rows=get(projection,"items"),*original=json_tokener_parse(batch);
 const char *source=json_object_get_string(get(original,"command"));
 assert(json_object_get_int(get(projection,"total"))==6&&json_object_array_length(rows)==2);
 check_segment(rows,0,4,source,"npm-unknown install");
 check_segment(rows,1,6,source,"cat .env");
 assert(!strcmp(json_object_get_string(get(json_object_array_get_idx(rows,1),"reason")),"credential"));
 printf("PASS mixed selection %s\n",summary);
 json_object_put(projection);json_object_put(original);
 assert(!decide(&o,"ssh_exec","{\"target\":\"fixture\",\"command\":\"ls\\nreboot\\nid\",\"timeout_ms\":5000}")&&*summary);
 assert(!decide(&o,"job_start","{\"command\":\"ls\\ncat .env\\npwd\"}")&&*summary);
 assert(decide(&o,"shell_session_run","{\"command\":\"ls\\nrm file\\npwd\"}")&&o.host_policy_allowed);
 end_grant_registration(&o);
 assert(decide(&o,"shell","{\"command\":\"ls\\ncat <<END\\npwd\\nEND\"}")&&o.host_policy_allowed);
 end_grant_registration(&o);
 assert(decide(&o,"shell","{\"command\":\"ls\\necho $(pwd)\\nls\"}")&&o.host_policy_allowed);
 end_grant_registration(&o);
 assert(decide(&o,"shell","{\"command\":\"ls\\nif true; then pwd; fi\"}")&&o.host_policy_allowed);
 end_grant_registration(&o);
 assert(decide(&o,"shell","{\"command\":\"ls | grep deploy # filter\\nfalse || pwd\\nls \\\\\\n -la\"}")&&o.host_policy_allowed);
 end_grant_registration(&o);
 assert(decide(&o,"shell","{\"command\":\"pwd\\nls |\\n unknown-filter\\nls\"}")&&o.host_policy_allowed);
 end_grant_registration(&o);
 projection=json_object_get(get(o.current_risk,"commandReview"));rows=get(projection,"items");
 assert(json_object_array_length(rows)==1);
 check_segment(rows,0,2,"pwd\nls |\n unknown-filter\nls","ls |\n unknown-filter");
 json_object_put(projection);
 int prior=prompts;
 assert(!decide(&o,"shell","{\"command\":\"ls\\nsudo shutdown\\npwd\"}")&&prompts==prior);
 o.permission_mode=DUNLIN_PERMISSION_REQUEST;
 assert(!decide(&o,"shell",batch)&&!*summary);
 o.permission_mode=DUNLIN_PERMISSION_AGENT;prompts=0;
 const char *compound="{\"command\":\"du -sh .tmp/* 2>/dev/null; ls -la; ls -la deploy deploy/local\"}";
 assert(decide(&o,"shell",compound)&&prompts==0&&o.host_policy_allowed);
 end_grant_registration(&o);
 J *cfg=json_object_new_object(),*skills=json_object_new_array();
 assert(prepare_desktop_prompt(store,cfg,NULL,skills,1,0,0,0,1,argv[1],"ask")==1);
 const char *prompt=json_object_get_string(get(cfg,"system_prompt"));
 assert(strstr(prompt,"绝对路径")&&strstr(prompt,argv[1])&&!strstr(prompt,"search relative paths"));
 json_object_put(cfg);json_object_put(skills);
 J *schema=tools.schema(tools.ctx);assert(strstr(json_object_to_json_string(schema),"Absolute filesystem path"));json_object_put(schema);
 char input[4096],path[4096],error[512],*raw=NULL;int ask,effect;
 snprintf(input,sizeof input,"{\"path\":\"%s/dir with space\"}",argv[1]);
 J *mkdir_args=json_tokener_parse(input);
 assert(tools.check(tools.ctx,"mkdir_workspace",mkdir_args,&ask,&effect,error,sizeof error)==AH_DONE&&ask&&effect);
 assert(decide(&o,"mkdir_workspace",input)&&o.host_policy_allowed&&prompts==0);
 assert(tools.call(tools.ctx,"mkdir_workspace",mkdir_args,NULL,32768,3000,&raw)==AH_DONE);
 free(raw);json_object_put(mkdir_args);end_grant_registration(&o);
 snprintf(path,sizeof path,"%s/dir with space",argv[1]);assert(!access(path,F_OK));
 snprintf(input,sizeof input,"{\"path\":\"%s/dir with space/new.txt\",\"text\":\"hello\",\"expected_sha256\":\"new\"}",argv[1]);
 J *write_args=json_tokener_parse(input);
 assert(tools.check(tools.ctx,"write_file",write_args,&ask,&effect,error,sizeof error)==AH_DONE&&ask&&effect);
 assert(decide(&o,"write_file",input)&&o.host_policy_allowed&&prompts==0);
 assert(tools.call(tools.ctx,"write_file",write_args,NULL,32768,3000,&raw)==AH_DONE);
 free(raw);end_grant_registration(&o);
 snprintf(path,sizeof path,"%s/dir with space/new.txt",argv[1]);assert(!access(path,F_OK));
 const char *bad_paths[]={"-other/x","/../outside/x","/.env","/link"};
 for(size_t i=0;i<4;i++){
  snprintf(path,sizeof path,"%s%s",argv[1],bad_paths[i]);
  json_object_object_add(write_args,"path",json_object_new_string(path));
  J *risk=dc_project_authorization_risk(&tools,"write_file",write_args);
  assert(strcmp(json_object_get_string(get(risk,"riskClass")),"workspace-write"));json_object_put(risk);
  if(i<3)assert(tools.check(tools.ctx,"write_file",write_args,&ask,&effect,error,sizeof error)!=AH_DONE);
 }
 json_object_put(write_args);
 assert(decide(&o,"shell","{\"command\":\"du -sh .tmp/\\\\* 2>/dev/null; ls -la; ls -la deploy deploy/local\"}")&&o.host_policy_allowed);
 end_grant_registration(&o);
 assert(decide(&o,"exec","{\"executable\":\"/usr/bin/du\",\"argv\":[\"-sh\",\"deploy\"]}")&&o.host_policy_allowed);
 end_grant_registration(&o);
 assert(decide(&o,"web_search","{\"query\":\"fixture\"}")&&o.host_policy_allowed);end_grant_registration(&o);
 assert(decide(&o,"shell_session_run","{\"command\":\"ls -la\"}")&&o.host_policy_allowed);end_grant_registration(&o);
 /* 超过只读识别上限的合法参数仍按动作授权，末尾敏感目标也必须检查。 */
 J *many=json_tokener_parse("{\"executable\":\"/usr/bin/printf\",\"argv\":[]}");
 for(int i=0;i<70;i++)json_object_array_add(get(many,"argv"),json_object_new_string("ordinary"));
 assert(decide(&o,"exec",json_object_to_json_string(many))&&o.host_policy_allowed);
 end_grant_registration(&o);
 json_object_array_add(get(many,"argv"),json_object_new_string(".ssh/id_rsa"));
 assert(!decide(&o,"exec",json_object_to_json_string(many))&&!o.host_policy_allowed);
 json_object_put(many);
 const char *mixed[]={"ls; sudo shutdown","ls; cat .env","ls; cat .git/config","ls; rm -rf /","ls $(whoami)","du -sh .tmp/*; unknown"};
 for(size_t i=0;i<sizeof mixed/sizeof *mixed;i++){
  snprintf(input,sizeof input,"{\"command\":\"%s\"}",mixed[i]);
  int automatic=i>=4;
  assert(decide(&o,"shell",input)==automatic&&o.host_policy_allowed==automatic);
  if(automatic)end_grant_registration(&o);
 }
 prompts=0;
 assert(decide(&o,"job_start",compound)&&o.host_policy_allowed);end_grant_registration(&o);
 assert(decide(&o,"ssh_exec","{\"target\":\"fixture\",\"command\":\"ls -la; du -sh deploy\",\"timeout_ms\":5000}")&&o.host_policy_allowed);end_grant_registration(&o);
 const char *unsafe[]={"ls; sudo shutdown","ls; rm -rf /","ls $(whoami)","ls; cat .ssh/id_rsa","ls; env sh -c bad"};
 for(size_t i=0;i<5;i++){
  snprintf(input,sizeof input,"{\"target\":\"fixture\",\"command\":\"%s\",\"timeout_ms\":5000}",unsafe[i]);
  int before=prompts;
  int automatic=i==2||i==4;
  assert(decide(&o,"ssh_exec",input)==automatic&&o.host_policy_allowed==automatic);
  assert(prompts==before+(i==3));
  if(automatic)end_grant_registration(&o);
 }
 /* 前两条硬拒绝，凭据需复核，其余普通命令逐次自动授权。 */
 assert(prompts==1);prompts=0;
 snprintf(input,sizeof input,"{\"compose_file\":\"%s/compose.yml\"}",argv[1]);
 assert(decide(&o,"docker_compose_down",input)&&prompts==0&&docker.auto_grant>0&&strlen(docker.auto_plan)==64);
 long long previous=docker.auto_grant;end_grant_registration(&o);
 const char *args="{\"compose_file\":\"compose.yml\"}";
 assert(decide(&o,"docker_compose_down",args)&&prompts==0&&docker.auto_grant>previous&&o.last_grant==docker.auto_grant);
 previous=docker.auto_grant;end_grant_registration(&o);
 assert(decide(&o,"docker_compose_up",args)&&prompts==0&&docker.auto_grant>previous&&strlen(docker.auto_plan)==64);
 printf("digest %s\n",docker.auto_plan);
 end_grant_registration(&o);
 /* Fixture settlement only. No Docker daemon or actual container. */
 char key[128],project[65];snprintf(key,sizeof key,"%llu:%llu",(unsigned long long)st.st_dev,(unsigned long long)st.st_ino);dc_sha256(key,strlen(key),project);
 char *sql=sqlite3_mprintf("CREATE TABLE docker_broker_audit(id TEXT PRIMARY KEY,project TEXT,action TEXT,grant_id INTEGER,state TEXT,exit_code INTEGER);"
 "INSERT INTO docker_broker_audit VALUES('owned','%q','docker_compose_up',%lld,'returned',0);"
 "CREATE TABLE docker_automatic_plans(id TEXT PRIMARY KEY,digest TEXT NOT NULL);INSERT INTO docker_automatic_plans VALUES('owned','%q');",project,docker.auto_grant,docker.auto_plan);
 assert(sqlite3_exec(store->db,sql,NULL,NULL,NULL)==SQLITE_OK);sqlite3_free(sql);
 int down=decide(&o,"docker_compose_down",args);
 printf("same plan automatic down=%d prompts=%d\n",down,prompts);
 assert(down&&prompts==0&&o.last_grant==docker.auto_grant);
 end_grant_registration(&o);
 o.permission_mode=DUNLIN_PERMISSION_REQUEST;
 assert(!decide(&o,"docker_compose_down",args)&&prompts==1);
 o.permission_mode=DUNLIN_PERMISSION_AGENT;
 turn.chat="different";
 assert(decide(&o,"docker_compose_down",args)&&prompts==1&&docker.auto_grant>previous&&o.last_grant==docker.auto_grant);
 previous=docker.auto_grant;end_grant_registration(&o);
 turn.chat="owned";
 assert(sqlite3_exec(store->db,"INSERT INTO docker_broker_audit SELECT 'later',project,'docker_compose_down',0,'admitted',NULL FROM docker_broker_audit",NULL,NULL,NULL)==SQLITE_OK);
 assert(!decide(&o,"docker_compose_down",args)&&prompts==2);
 assert(sqlite3_exec(store->db,"UPDATE docker_broker_audit SET state='returned',exit_code=0 WHERE id='later'",NULL,NULL,NULL)==SQLITE_OK);
 assert(decide(&o,"docker_compose_down",args)&&prompts==2&&docker.auto_grant>previous&&o.last_grant==docker.auto_grant);
 previous=docker.auto_grant;end_grant_registration(&o);
 assert(sqlite3_exec(store->db,"DELETE FROM docker_broker_audit WHERE id='later'; UPDATE docker_broker_audit SET exit_code=1",NULL,NULL,NULL)==SQLITE_OK);
 assert(decide(&o,"docker_compose_down",args)&&prompts==2&&docker.auto_grant>previous&&o.last_grant==docker.auto_grant);
 previous=docker.auto_grant;end_grant_registration(&o);
 assert(sqlite3_exec(store->db,"UPDATE docker_broker_audit SET exit_code=0; UPDATE docker_automatic_plans SET digest='changed'",NULL,NULL,NULL)==SQLITE_OK);
 assert(decide(&o,"docker_compose_down",args)&&prompts==2&&docker.auto_grant>previous&&o.last_grant==docker.auto_grant);
 previous=docker.auto_grant;end_grant_registration(&o);
 char aliases[3][64];o.authorization_mcp=fixture_catalog(aliases);
 assert(nested_assisted(&o));
 assert(decide(&o,aliases[0],"{}")&&prompts==2);end_grant_registration(&o);
 assert(decide(&o,aliases[1],"{}")&&prompts==2);end_grant_registration(&o);
 assert(decide(&o,aliases[2],"{\"uri\":\"private:doc\"}")&&prompts==2&&o.host_policy_allowed);end_grant_registration(&o);
 assert(decide(&o,"mcp__resource_list_spoof","{}")&&prompts==2&&o.host_policy_allowed);end_grant_registration(&o);
 o.require_interaction=1;
 assert(!nested_assisted(&o)&&!decide(&o,aliases[0],"{}")&&prompts==3);
 o.require_interaction=0;
 dc_live_permissions live;atomic_init(&live.mode,DUNLIN_PERMISSION_REQUEST);o.live_permissions=&live;
 assert(!nested_assisted(&o)&&!decide(&o,aliases[0],"{}")&&prompts==4);
 atomic_store(&live.mode,DUNLIN_PERMISSION_AGENT);
 assert(nested_assisted(&o)&&decide(&o,aliases[0],"{}")&&prompts==4);
 end_grant_registration(&o);
 dc_mcp_session_close(o.authorization_mcp);
 json_object_put(o.current_risk);free(o.approved_arguments);dc_tool_records_finish(&records,AH_DONE,0);dc_close(store);dc_project_tools_close(&tools);
 assert(ok);puts("PASS assisted tools");
}
