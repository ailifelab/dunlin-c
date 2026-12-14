#define _DARWIN_C_SOURCE 1
#include "../desktop/internal.h"
#include "../desktop/macos_discovery.h"
#include "../desktop/project_files.h"
#include <assert.h>
#include <dlfcn.h>
#include <spawn.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned runner_calls;
static ah_status forbidden_runner(void *u,int fd,const char *const argv[],const char *input,const ah_hooks *h,size_t cap,unsigned timeout,char **out){(void)u;(void)fd;(void)argv;(void)input;(void)h;(void)cap;(void)timeout;(void)out;runner_calls++;assert(!"denied path reached process runner");return AH_FAILED;}
static uint64_t now(void *u){(void)u;struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000+t.tv_nsec/1000000;}
static struct json_object *get(struct json_object *o,const char *k){struct json_object *v=NULL;json_object_object_get_ex(o,k,&v);return v;}
int main(int argc,char **argv){
 assert(argc==4);unsigned (*starts)(void)=dlsym(RTLD_DEFAULT,"dc_test_process_starts");assert(starts);unsigned before=starts();pid_t child;char *args[]={"/usr/bin/true",NULL},*env[]={"PATH=/usr/bin:/bin",NULL};assert(!posix_spawn(&child,args[0],NULL,NULL,args,env));int wait_status;assert(waitpid(child,&wait_status,0)==child&&WIFEXITED(wait_status)&&WEXITSTATUS(wait_status)==0&&starts()==before+1);puts("PASS observer positive actual spawn delta=1");
 dc_store *s=dc_open(argv[1]);assert(s);ah_tool_service project={0},tools={0};assert(dc_project_tools_open(&project,argv[2],"readOnly"));assert(dc_project_tools_bound_reads(&project,argv[2]));dc_project_tools_probes(&project,NULL,forbidden_runner,NULL);dc_project_discovery_runner(&project,forbidden_runner);
 dc_file_history_run turn={.store=s,.chat="current",.run="W5"};dc_discovery_catalog *catalog=dc_discovery_catalog_open();assert(catalog);dc_discovery_run run={.base=&project,.project=&project,.turn=&turn,.root=argv[2],.catalog=catalog};assert(dc_discovery_tools(&run,&tools));
 FILE *f=fopen(argv[3],"r");assert(f);char *path=NULL;size_t cap=0;while(getline(&path,&cap,f)>0){path[strcspn(path,"\r\n")]=0;struct json_object *q=json_object_new_object(),*a=json_object_new_array();json_object_object_add(q,"program",json_object_new_string("/bin/cat"));json_object_array_add(a,json_object_new_string(path));json_object_object_add(q,"argv",a);int approval,effect;char error[256];assert(tools.check(tools.ctx,"probe_readonly",q,&approval,&effect,error,sizeof error)==AH_DONE&&!approval&&!effect);char *raw=NULL;ah_hooks hooks={.now_ms=now};before=starts();ah_status status=tools.call(tools.ctx,"probe_readonly",q,&hooks,65536,5000,&raw);unsigned delta=starts()-before;printf("path=%s status=%d process_starts=%u receipt=%s\n",path,status,delta,raw?raw:"null");fflush(stdout);assert(status==AH_DENIED&&delta==0&&runner_calls==0&&raw);struct json_object *receipt=json_tokener_parse(raw);assert(receipt&&!strcmp(json_object_get_string(get(receipt,"state")),"denied"));json_object_put(receipt);free(raw);json_object_put(q);}
 free(path);fclose(f);sqlite3_stmt *q;assert(sqlite3_prepare_v2(s->db,"SELECT count(*) FROM process_jobs",-1,&q,NULL)==SQLITE_OK&&sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_int(q,0)==0);sqlite3_finalize(q);puts("PASS all refused categories denied,0 command starts/runner calls/jobs");dc_discovery_tools_close(&run);dc_discovery_catalog_close(catalog);dc_project_tools_close(&project);dc_close(s);return 0;
}
