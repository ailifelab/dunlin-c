/* Observe canonical factories and checks; do not replace shell/helper behavior. */
#include "../desktop/persistent_shell.h"
static int observed_shell_tools(dc_shell_tools_run *,ah_tool_service *);
#define dc_shell_tools observed_shell_tools
#define valid desktop_valid
#include "../desktop/desktop.c"
#undef valid
#undef dc_shell_tools

static int phase,install_count[3],helper_seen[3],validation[3],approvals;
static J *schemas[3];
static unsigned checks;
#define CHECK(x) do { checks++;if(!(x)){fprintf(stderr,"FAIL preview-shell line %d: %s\n",__LINE__,#x);exit(1);} }while(0)
static J *shell_schema(ah_tool_service *tools){
 J *all=tools->schema(tools->ctx),*out=json_object_new_array();CHECK(all&&out);
 for(size_t i=0;i<json_object_array_length(all);i++){
  J *item=json_object_array_get_idx(all,i);const char *name=json_object_get_string(get(get(item,"function"),"name"));
  if(name&&!strncmp(name,"shell_session_",14))CHECK(!json_object_array_add(out,json_object_get(item)));
 }
 json_object_put(all);CHECK(json_object_array_length(out)==3);return out;
}
static int observed_shell_tools(dc_shell_tools_run *run,ah_tool_service *tools){
 int ok=dc_shell_tools(run,tools);
 if(ok&&phase){
  CHECK(++install_count[phase]==1);helper_seen[phase]=run->local_helper!=NULL;
  schemas[phase]=shell_schema(tools);
  J *args=json_tokener_parse("{\"command\":\"builtin printf preview-check-only\"}");
  int approval=-1,effect=-1;char error[256]={0};
  validation[phase]=tools->check(tools->ctx,"shell_session_run",args,&approval,&effect,error,sizeof error);
  printf("observation phase=%s helper=%d validation=%d approval=%d effect=%d reason=%s\n",phase==1?"turn":"preview",helper_seen[phase],validation[phase],approval,effect,error);fflush(stdout);
  json_object_put(args);
 }
 return ok;
}
static J *take(char *raw){CHECK(raw);J *o=json_tokener_parse(raw);dc_free(raw);CHECK(o);return o;}
static J *api(dc_store *s,const char *raw){J *o=take(dc_workspace_request(s,raw));if(!json_object_get_boolean(get(o,"ok")))fprintf(stderr,"API failure %s\n",json_object_to_json_string_ext(o,0));CHECK(json_object_get_boolean(get(o,"ok")));return o;}
static void request(dc_store *s,const char *raw){J *o=api(s,raw);json_object_put(o);}
static int reject(void *u,const char *n,const char *a){(void)u;(void)n;(void)a;approvals++;return 0;}
int main(int argc,char **argv){
 CHECK(argc==5);int expected=atoi(argv[4]);workspace_local_bundle bundle;
 CHECK(workspace_local_bundle_resolve(&bundle)==expected);
 dc_store *s=dc_open(argv[1]);CHECK(s);char raw[8192];
 snprintf(raw,sizeof raw,"{\"op\":\"config.save\",\"revision\":0,\"providers\":[],\"models\":[{\"id\":\"fixture\",\"name\":\"Shell preview fixture\",\"endpoint\":\"http://127.0.0.1:%s/v1\",\"model\":\"fixture\",\"protocolName\":\"chat\",\"authentication\":\"none\",\"maxOutput\":512,\"contextLimit\":32768,\"deploymentLimit\":16384,\"contextBudget\":8192,\"contextReserve\":128}]}",argv[3]);request(s,raw);
 snprintf(raw,sizeof raw,"{\"op\":\"projects.create\",\"id\":\"owned\",\"name\":\"Owned preview\",\"path\":\"%s\",\"instructions\":\"Literal facts\",\"model\":\"fixture\",\"policy\":\"ask\",\"context\":[]}",argv[2]);request(s,raw);
 CHECK(dc_add_chat(s,"shell-preview","Owned preview",argv[2]));
 request(s,"{\"op\":\"chats.update\",\"id\":\"shell-preview\",\"field\":\"project\",\"value\":\"owned\"}");
 request(s,"{\"op\":\"chats.update\",\"id\":\"shell-preview\",\"field\":\"model\",\"value\":\"fixture\"}");
 request(s,"{\"op\":\"permissions.shell.set\",\"chat\":\"shell-preview\",\"enabled\":true}");
 J *cfg=api(s,"{\"op\":\"config.model\",\"id\":\"fixture\",\"revision\":1}");
 J *settings=json_object_get(get(cfg,"data"));json_object_put(cfg);
 json_object_object_add(settings,"desktop_tools",json_object_new_string("ask"));
 json_object_object_add(settings,"desktop_persistent_shell",json_object_new_boolean(1));
 json_object_object_add(settings,"stream",json_object_new_boolean(0));
 dc_hooks hooks={.approve=reject};int committed=0;phase=1;
 J *result=take(dc_run_message_with_secret(s,"shell-preview",json_object_to_json_string_ext(settings,0),"Preview schema comparison",&hooks,NULL,NULL,&committed));phase=0;
 CHECK(committed&&json_object_get_string(get(result,"status"))&&!strcmp(json_object_get_string(get(result,"status")),"completed"));json_object_put(result);json_object_put(settings);
 int changes=sqlite3_total_changes(s->db);phase=2;
 result=api(s,"{\"op\":\"context.preview\",\"chat\":\"shell-preview\",\"model\":\"fixture\",\"revision\":1,\"input\":\"Preview schema comparison\",\"context\":{\"modelLimit\":32768,\"deploymentLimit\":16384,\"selectedLimit\":8192,\"outputLimit\":512,\"requestedOutput\":512,\"reserve\":128,\"strategy\":\"recent\",\"automatic\":true,\"threshold\":0.8,\"retainTurns\":1,\"summaryOutput\":128},\"projectContext\":[],\"knowledge\":{\"memory\":false,\"rag\":false},\"ptcOnly\":false,\"inboxAutoTurn\":false}");phase=0;
 printf("preview %s\n",json_object_to_json_string_ext(result,0));fflush(stdout);
 CHECK(json_object_get_boolean(get(get(result,"data"),"available")));CHECK(changes==sqlite3_total_changes(s->db));json_object_put(result);
 CHECK(install_count[1]==1&&install_count[2]==1&&approvals==0);
 CHECK(json_object_equal(schemas[1],schemas[2]));CHECK(helper_seen[1]==expected);CHECK(validation[1]==(expected?AH_DONE:AH_TOOL_UNAVAILABLE));
 CHECK(helper_seen[2]==expected);CHECK(validation[2]==validation[1]);
 json_object_put(schemas[1]);json_object_put(schemas[2]);dc_close(s);
 printf("PASS %u preview/ordinary shell checks; helper=%d, three exact schemas, availability matches, preview readonly, no command calls/approvals\n",checks,expected);return 0;
}
