/* Isolated PTC approval boundary. The host callback always refuses. */
#include "../desktop/ptc.c"
#include <assert.h>
dc_mcp_session *fixture_catalog(char aliases[3][64]);
static dunlin_permission_mode enabled(void *value){
 return *(dunlin_permission_mode *)value;
}
static int prompts;
static int refuse(void *user,const char *tool,const char *args){
 (void)user;(void)args;prompts++;printf("manual %s\n",tool);return 0;
}
static int attempt(dispatch *d,const char *tool,const char *args){
 long long grant=0;dl_grant_registration *registration=NULL;
 ah_status rc=authorize(d,tool,args,&grant,&registration);
 dl_grant_cancellation_end(registration);
 printf("%s status=%d prompts=%d\n",tool,rc,prompts);
 if(rc==AH_DONE){
  assert(dc_grant_end(d->outer.store,grant));
  sqlite3_stmt *q=prepare(d->outer.store,"SELECT 1 FROM grant_risk_v2 WHERE grant_id=? AND via='host_policy' AND decision='allow'");
  assert(q);sqlite3_bind_int64(q,1,grant);assert(sqlite3_step(q)==SQLITE_ROW);sqlite3_finalize(q);
 }
 return rc;
}
int main(int argc,char **argv){
 assert(argc==3);setbuf(stdout,NULL);
 dc_store *s=dc_open(argv[2]);assert(s&&dc_add_chat(s,"owned","Fixture",argv[1]));
 ah_tool_service project={0};assert(dc_project_tools_open(&project,argv[1],"ask")&&dc_project_tools_bound_reads(&project,argv[1]));
 dc_hooks host={.approve=refuse};
 dc_file_history_run history={.store=s,.chat="owned",.run="run"};
 dc_ptc_run run={.host=&host,.project=&project,.base=&project,.history=&history,.generation=dc_extensions_ptc_generation(s)};
 dunlin_permission_mode assist=DUNLIN_PERMISSION_AGENT;
 run.assisted=enabled;run.approval_context=&assist;
 char aliases[3][64];run.mcp=fixture_catalog(aliases);
 dispatch d={.run=&run,.outer=history,.deadline=clock_ms()+10000};
 const char *args="{\"path\":\"new.txt\",\"text\":\"test\",\"expected_sha256\":\"new\"}";
 d.output=32768;
 run.definitions=json_tokener_parse("[{\"name\":\"write_file\"}]");
 J *invocation=json_tokener_parse("{\"call\":1,\"name\":\"write_file\"}");
 json_object_object_add(invocation,"arguments",json_tokener_parse(args));
 J *reply=invoke_one(&d,invocation);
 printf("nested receipt %s\n",json_object_to_json_string(reply));
 assert(!prompts&&!d.unknown&&d.effect_started);
 char path[4096];snprintf(path,sizeof path,"%s/new.txt",argv[1]);
 FILE *file=fopen(path,"r");char content[32]={0};
 assert(file&&fread(content,1,sizeof content,file)==4&&!strcmp(content,"test"));fclose(file);
 json_object_object_add(invocation,"call",json_object_new_int(2));
 json_object_object_add(get(invocation,"arguments"),"text",json_object_new_string("conflicting write"));
 J *conflict=invoke_one(&d,invocation);
 printf("conflict receipt %s\n",json_object_to_json_string(conflict));
 assert(!prompts&&strstr(json_object_to_json_string(conflict),"conflict"));
 file=fopen(path,"r");assert(file&&fread(content,1,sizeof content,file)==4&&!strcmp(content,"test"));fclose(file);
 json_object_put(conflict);json_object_put(reply);json_object_put(invocation);json_object_put(run.definitions);
 assert(attempt(&d,"write_file",args)==AH_DONE&&!prompts);
 assert(attempt(&d,"write_file","{\"path\":\".env\"}")==AH_DENIED&&prompts==1);
 assert(attempt(&d,"write_file","{\"path\":\".git/config\"}")==AH_DENIED&&prompts==2);
 assert(attempt(&d,"job_start","{}")==AH_DENIED&&prompts==3);
 assert(attempt(&d,aliases[0],"{}")==AH_DONE&&prompts==3);
 assert(attempt(&d,aliases[1],"{}")==AH_DONE&&prompts==3);
 assert(attempt(&d,aliases[2],"{\"uri\":\"private:doc\"}")==AH_DONE&&prompts==3);
 assert(attempt(&d,"mcp__resource_list_spoof","{}")==AH_DONE&&prompts==3);
 assert(attempt(&d,aliases[0],"{\"extra\":1}")==AH_DENIED&&prompts==4);
 assist=DUNLIN_PERMISSION_REQUEST;
 assert(attempt(&d,"write_file",args)==AH_DENIED&&prompts==5);
 assist=DUNLIN_PERMISSION_AGENT;
 assert(sqlite3_exec(s->db,"CREATE TRIGGER fail_audit BEFORE INSERT ON grant_risk_v2 BEGIN SELECT RAISE(ABORT,'fixture');END",NULL,NULL,NULL)==SQLITE_OK);
 assert(attempt(&d,"write_file",args)==AH_FAILED&&prompts==5);
 /* 完全访问不能扩大子工具授权，审计写入失败也不得派发。 */
 assist=DUNLIN_PERMISSION_FULL_ACCESS;
 assert(attempt(&d,"write_file",args)==AH_FAILED&&prompts==5);
 assert(attempt(&d,aliases[0],"{}")==AH_DENIED&&prompts==6);
 assert(attempt(&d,"job_start","{}")==AH_DENIED&&prompts==7);
 dc_mcp_session_close(run.mcp);
 dc_project_tools_close(&project);dc_close(s);puts("PASS nested approval");
}
