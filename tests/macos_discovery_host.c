#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#define main fixture_runtime_main
#include "macos_authorization_v2_host.c"
#undef main
#include "macos_discovery.h"
#include "workspace_commands.h"
#include "../dunlin-compact/platform/clock.h"
#include <assert.h>
#include <spawn.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <errno.h>
#include <stdint.h>
#include <dlfcn.h>
static unsigned process_starts(void){unsigned (*count)(void)=dlsym(RTLD_DEFAULT,"dc_test_process_starts");assert(count);return count();}
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){return json_object_get_string(get(o,k));}
static uint64_t clock_ms=10000;
static uint64_t fake_clock(void *u){(void)u;return clock_ms;}
static uint64_t real_clock(void *u){return ah_os_now_ms(u);}
static J *invoke(ah_tool_service *tools,const char *name,J *args,ah_status expected,int *children){
 int approval=-1,effect=-1;char error[256];assert(tools->check(tools->ctx,name,args,&approval,&effect,error,sizeof error)==AH_DONE);assert(!approval&&!effect);
 ah_hooks hooks={.now_ms=real_clock};char *raw=NULL;int before=(int)process_starts();ah_status status=tools->call(tools->ctx,name,args,&hooks,65536,5000,&raw);*children=(int)process_starts()-before;
 printf("%s %s => status=%d process_starts=%d %s\n",name,json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN),status,*children,raw?raw:"(null)");fflush(stdout);
 assert(status==expected&&raw);J *v=json_tokener_parse(raw);free(raw);assert(v);return v;
}
static J *query(const char *s){J *a=json_object_new_object();if(s)json_object_object_add(a,"query",json_object_new_string(s));return a;}
static J *action(const char *program,const char *path){J *o=json_object_new_object(),*a=json_object_new_array();json_object_object_add(o,"program",json_object_new_string(program));if(path)json_object_array_add(a,json_object_new_string(path));json_object_object_add(o,"argv",a);return o;}
int main(int argc,char **argv){
 if(argc<2||strcmp(argv[1],"--component"))return fixture_runtime_main(argc,argv);
 assert(argc==5);const char *root=argv[2],*state=argv[3];dc_store *store=dc_open(state);assert(store);ah_tool_service project={0},tools={0};assert(dc_project_tools_open(&project,root,"ask"));assert(dc_project_tools_bound_reads(&project,root));
 dc_workspace_local_route route={.project=&project,.local_state=state};dc_project_tools_probes(&project,&route,dc_workspace_local_probe,NULL);dc_project_discovery_runner(&project,dc_workspace_local_discovery);
 dc_file_history_run turn={.store=store,.chat="owned",.run="fixture"};dc_discovery_catalog *catalog=dc_discovery_catalog_open();assert(catalog);dc_discovery_run run={.base=&project,.project=&project,.turn=&turn,.root=root,.catalog=catalog,.now_ms=fake_clock};assert(dc_discovery_tools(&run,&tools));
 int children;J *args=query(NULL),*v=invoke(&tools,"capabilities",args,AH_DONE,&children);assert(!children&&!strcmp(str(v,"layer"),"L0"));assert(json_object_get_int(get(v,"probeStarts"))==0);json_object_put(args);json_object_put(v);
 args=query("arch");v=invoke(&tools,"capabilities",args,AH_DONE,&children);assert(!children&&!strcmp(str(v,"state"),"declared"));json_object_put(args);json_object_put(v);
 args=query("git.version");v=invoke(&tools,"capabilities",args,AH_DONE,&children);assert(children==1&&!strcmp(str(v,"state"),"ok"));assert(!strcmp(str(get(v,"provenance"),"context"),"L1a"));json_object_put(v);
 v=invoke(&tools,"capabilities",args,AH_DONE,&children);assert(!children&&json_object_get_boolean(get(v,"cacheHit")));json_object_put(v);
 clock_ms+=600001;v=invoke(&tools,"capabilities",args,AH_DONE,&children);assert(children==1&&!json_object_get_boolean(get(v,"cacheHit")));json_object_put(args);json_object_put(v);
 args=action("/bin/cat","note.txt");v=invoke(&tools,"probe_readonly",args,AH_DONE,&children);assert(children==1&&!strcmp(str(v,"state"),"ok")&&strstr(str(v,"output"),"OWNED_WORKSPACE_READ")&&json_object_get_boolean(get(v,"inputSnapshot")));json_object_put(args);json_object_put(v);
 FILE *list=fopen(argv[4],"r");assert(list);char *path=NULL;size_t cap=0;while(getline(&path,&cap,list)>0){path[strcspn(path,"\r\n")]=0;args=action("/bin/cat",path);v=invoke(&tools,"probe_readonly",args,AH_DENIED,&children);assert(!children&&!strcmp(str(v,"state"),"denied"));assert(strcmp(str(v,"state"),"absent"));json_object_put(args);json_object_put(v);}free(path);fclose(list);
 args=action("/usr/bin/curl","http://127.0.0.1:9");v=invoke(&tools,"probe_readonly",args,AH_DENIED,&children);assert(!children&&!strcmp(str(v,"state"),"denied"));json_object_put(args);json_object_put(v);
 args=action("/bin/rm","note.txt");v=invoke(&tools,"probe_readonly",args,AH_DENIED,&children);assert(!children);json_object_put(args);json_object_put(v);
 args=query("docker.version");json_object_object_add(args,"argv",json_tokener_parse("[\"run\",\"--privileged\"]"));int a,b;char error[256];assert(tools.check(tools.ctx,"capabilities",args,&a,&b,error,sizeof error)==AH_DENIED);json_object_put(args);
 void (*fault)(const char *,int)=dlsym(RTLD_DEFAULT,"dc_test_path_fault");assert(fault);
 fault("/opt/homebrew/bin/node",ENOENT);args=query("node.version");v=invoke(&tools,"capabilities",args,AH_DONE,&children);assert(!children&&!strcmp(str(v,"state"),"absent"));json_object_put(v);
 clock_ms+=600001;fault("/opt/homebrew/bin/node",EACCES);v=invoke(&tools,"capabilities",args,AH_DONE,&children);assert(!children&&!strcmp(str(v,"state"),"unknown"));json_object_put(args);json_object_put(v);fault(NULL,0);
 args=query("node.version");clock_ms+=600001;char *short_raw=NULL;ah_hooks short_hooks={.now_ms=real_clock};assert(tools.call(tools.ctx,"capabilities",args,&short_hooks,65536,1,&short_raw)==AH_DONE);v=json_tokener_parse(short_raw);printf("timeout receipt %s\n",short_raw);assert(v&&!strcmp(str(v,"state"),"unknown"));json_object_put(v);free(short_raw);json_object_put(args);
 const char *broker[]={"docker.version","docker.compose","docker.info","docker.socket"};for(size_t i=0;i<4;i++){args=query(broker[i]);v=invoke(&tools,"capabilities",args,AH_DONE,&children);assert(children==1&&!strcmp(str(v,"state"),"ok"));assert(!strcmp(str(get(v,"provenance"),"context"),"L1b"));json_object_put(v);v=invoke(&tools,"capabilities",args,AH_DONE,&children);assert(!children&&json_object_get_boolean(get(v,"cacheHit")));json_object_put(args);json_object_put(v);}
 args=query(NULL);v=invoke(&tools,"capabilities",args,AH_DONE,&children);assert(!children);json_object_put(args);json_object_put(v);
 assert(sqlite3_exec(store->db,"CREATE TRIGGER fail_discovery BEFORE INSERT ON discovery_audit BEGIN SELECT RAISE(ABORT,'owned audit failure');END",NULL,NULL,NULL)==SQLITE_OK);
 args=action("/bin/cat","note.txt");char *raw=NULL;ah_hooks hooks={.now_ms=real_clock};int before=(int)process_starts();assert(tools.call(tools.ctx,"probe_readonly",args,&hooks,65536,5000,&raw)==AH_DENIED);assert((int)process_starts()==before);free(raw);json_object_put(args);
 dc_discovery_tools_close(&run);dc_discovery_catalog_close(catalog);dc_project_tools_close(&project);dc_close(store);puts("PASS L0 actual zero starts, L1a/helper and L1b/broker fixed/cache/TTL, L2 signed snapshot/admission, no-effect audit failure");return 0;
}
