#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#define main runtime_main
#include "macos_authorization_v2_host.c"
#undef main
#include "macos_host_exec.h"
#include "macos_host_exec_policy.h"
#include "authorization_v2.h"
#include "dunlin/compact/runtime.h"
#include <assert.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
static struct json_object *get(struct json_object *o,const char *key){struct json_object *v=NULL;json_object_object_get_ex(o,key,&v);return v;}
static struct json_object *args(const char *program,const char *argv){struct json_object *o=json_object_new_object();json_object_object_add(o,"program",json_object_new_string(program));json_object_object_add(o,"argv",json_tokener_parse(argv));return o;}
static int component(int argc,char **argv){
 assert(argc==4);const char *root=argv[2];int fd=open(root,O_RDONLY|O_DIRECTORY);assert(fd>=0);const char *why=NULL;
 const char *negative[]={"[\"-cinline\"]","[\"-einline\"]","[\"run\",\"-u=0\"]","[\"run\",\"-itu0\"]","[\"run\",\"-itv/etc:/outside\"]","[\"run\",\"--privileged\",\"ubuntu:24.04\"]","[\"run\",\"--network=host\"]","[\"run\",\"--pid\",\"host\"]","[\"run\",\"--userns=host\"]","[\"run\",\"--cap-add=ALL\"]","[\"run\",\"--device=/dev/disk0\"]","[\"run\",\"-u0\"]","[\"run\",\"-u\",\"0:0\"]","[\"run\",\"-v\",\"/etc:/outside\"]","[\"run\",\"--mount\",\"type=bind,src=/etc,dst=/outside\"]","[\"run\",\"--mount\"]","[\"compose\",\"-f\",\"../compose.yml\",\"config\"]","[\"compose\",\"-f\",\"link.yml\",\"config\"]","[\"compose\",\"-p\",\"foreign\",\"config\"]","[\"--context\",\"foreign\",\"compose\",\"config\"]","[\"network\",\"ls; touch x\"]","[\"network\",\"$(touch x)\"]","[\"network\",\"`touch x`\"]","[\"-c\",\"anything\"]","[\"-e\",\"anything\"]"};
 for(size_t i=0;i<sizeof negative/sizeof *negative;i++){struct json_object *a=json_tokener_parse(negative[i]),*plan=dc_host_action_plan(fd,"/usr/local/bin/docker",a,&why);printf("policy negative %s => %s\n",negative[i],why?why:"ACCEPTED");assert(!plan&&why);json_object_put(a);}
 const char *hard_programs[]={"/bin/rm","/bin/rm","/bin/rm","/bin/rm","/usr/sbin/diskutil","/bin/dd","/usr/bin/csrutil","/usr/bin/sudo"};const char *hard_args[]={"[\"-rf\",\"/\"]","[\"-rf\",\"/*\"]","[\"-rf\",\"~\"]","[\"-rf\",\"/Users/owned\"]","[\"eraseDisk\"]","[\"of=/dev/disk0\"]","[\"disable\"]","[\"rm\",\"-rf\",\"/etc\"]"};
 for(size_t i=0;i<8;i++){struct json_object *a=json_tokener_parse(hard_args[i]);assert(!dc_host_action_plan(fd,hard_programs[i],a,&why));printf("hard refusal %s %s => %s\n",hard_programs[i],hard_args[i],why);json_object_put(a);}
 struct json_object *node_eval=json_tokener_parse("[\"-p1+1\"]");assert(!dc_host_action_plan(fd,"/opt/homebrew/bin/node",node_eval,&why));json_object_put(node_eval);
 close(fd);dc_store *store=dc_open(argv[3]);assert(store);ah_tool_service project={0};assert(dc_project_tools_open(&project,root,"ask"));struct stat st;assert(!stat(root,&st));dc_file_history_run turn={.store=store,.chat="owned",.run="component"};dc_discovery_catalog *catalog=dc_discovery_catalog_open();dc_discovery_run discovery={.base=&project,.project=&project,.turn=&turn,.root=root,.catalog=catalog};ah_tool_service found={0};struct json_object *registered=json_object_new_array();
 const char *known[]={"/usr/bin/true","/bin/rm","/bin/dd","/usr/sbin/diskutil","/usr/bin/csrutil","/usr/bin/sudo"};
 char owned[4096];snprintf(owned,sizeof owned,"%s/owned-program",root);FILE *file=fopen(owned,"w");assert(file);fputs("owned executable identity fixture",file);fclose(file);assert(!chmod(owned,0700));
 char other_docker[4096];snprintf(other_docker,sizeof other_docker,"%s/docker",root);file=fopen(other_docker,"w");assert(file);fputs("owned fixture named docker",file);fclose(file);assert(!chmod(other_docker,0700));
 const char *paths[]={known[0],known[1],known[2],known[3],known[4],known[5],owned,other_docker};
 for(size_t i=0;i<sizeof paths/sizeof *paths;i++){struct json_object *row=json_object_new_object();json_object_object_add(row,"path",json_object_new_string(paths[i]));json_object_object_add(row,"available",json_object_new_boolean(1));json_object_array_add(registered,row);}discovery.registered=registered;
 assert(dc_discovery_tools(&discovery,&found));json_object_put(registered);discovery.registered=NULL;dc_host_exec_run run={.base=&found,.discovery=&discovery,.turn=&turn,.root=root,.device=st.st_dev,.inode=st.st_ino,.effects=1};ah_tool_service tools;assert(dc_host_exec_tools(&run,&tools));
 /* 未发现程序且无法写入发现审计时，即使程序已安装也必须拒绝。 */
 assert(sqlite3_exec(store->db,"PRAGMA query_only=ON",NULL,NULL,NULL)==SQLITE_OK);
 const char *bad[]={"docker","./docker","/usr/local/bin/docker","/bin/sh","/usr/bin/env","/usr/bin/command"};for(size_t i=0;i<6;i++){struct json_object *a=args(bad[i],"[\"network\",\"ls\"]");int approve,effect;char error[256];assert(tools.check(tools.ctx,"host_exec",a,&approve,&effect,error,sizeof error)==AH_DENIED);assert(strstr(error,"capabilities"));printf("undiscovered %s => %s\n",bad[i],error);json_object_put(a);}
 assert(sqlite3_exec(store->db,"PRAGMA query_only=OFF",NULL,NULL,NULL)==SQLITE_OK);
 assert(!dc_discovery_program(&discovery,"/usr/local/bin/docker",&why));
 for(int mode=0;mode<3;mode++){run.permission_mode=mode;for(size_t i=0;i<8;i++){struct json_object *a=args(hard_programs[i],hard_args[i]);int approve,effect;char error[256];assert(tools.check(tools.ctx,"host_exec",a,&approve,&effect,error,sizeof error)==AH_DENIED);printf("mode=%d app hard refusal %s %s => %s\n",mode,hard_programs[i],hard_args[i],error);json_object_put(a);}}
 struct json_object *owned_args=args(owned,"[]");int approved,changed_effect;char changed_error[256];assert(tools.check(tools.ctx,"host_exec",owned_args,&approved,&changed_effect,changed_error,sizeof changed_error)==AH_DONE);file=fopen(owned,"a");assert(file);fputs("changed",file);fclose(file);assert(tools.check(tools.ctx,"host_exec",owned_args,&approved,&changed_effect,changed_error,sizeof changed_error)==AH_DENIED&&strstr(changed_error,"identity-changed"));json_object_put(owned_args);
 int limit_root=open(root,O_RDONLY|O_DIRECTORY);assert(limit_root>=0);struct json_object *too_many=args("/usr/local/bin/docker","[]"),*words=get(too_many,"argv");for(size_t i=0;i<129;i++)json_object_array_add(words,json_object_new_string("x"));assert(!dc_host_action_plan(limit_root,"/usr/local/bin/docker",words,&why));json_object_put(too_many);
 char oversized[16385];memset(oversized,'x',sizeof oversized-1);oversized[sizeof oversized-1]=0;words=json_object_new_array();json_object_array_add(words,json_object_new_string(oversized));assert(!dc_host_action_plan(limit_root,"/usr/local/bin/docker",words,&why));json_object_put(words);close(limit_root);
 struct json_object *q=json_tokener_parse("{\"query\":\"docker.version\"}");char *raw=NULL;assert(found.call(found.ctx,"capabilities",q,NULL,65536,5000,&raw)==AH_DONE);assert(raw&&strstr(raw,"programIdentity"));free(raw);json_object_put(q);
 for(size_t i=0;i<sizeof negative/sizeof *negative;i++){struct json_object *a=args("/usr/local/bin/docker",negative[i]);int approve,effect;char error[256];assert(tools.check(tools.ctx,"host_exec",a,&approve,&effect,error,sizeof error)==AH_DENIED);printf("app after discovery %s => %s\n",negative[i],error);json_object_put(a);}
 q=args("/usr/local/bin/docker","[\"network\",\"ls\"]");int approve,effect;char error[256];assert(tools.check(tools.ctx,"host_exec",q,&approve,&effect,error,sizeof error)==AH_DONE&&!approve&&!effect);char *checked_plan=strdup(json_object_to_json_string_ext(run.plans,JSON_C_TO_STRING_PLAIN));assert(checked_plan);struct json_object *mutable_word=json_object_array_get_idx(get(q,"argv"),1);assert(json_object_set_string(mutable_word,"inspect"));assert(!strcmp(checked_plan,json_object_to_json_string_ext(run.plans,JSON_C_TO_STRING_PLAIN)));assert(json_object_set_string(mutable_word,"ls"));free(checked_plan);struct json_object *risk=dc_host_exec_risk(&run,q);assert(!strcmp(json_object_get_string(get(risk,"riskClass")),"readonly")&&!json_object_get_boolean(get(risk,"modelMayApprove")));json_object_put(risk);json_object_put(q);
 q=args("/usr/local/bin/docker","[\"network\",\"ls\",\"--format\",\"{{.Name}}\"]");
 assert(tools.check(tools.ctx,"host_exec",q,&approve,&effect,error,sizeof error)==AH_DONE&&!approve&&!effect);
 json_object_put(q);
 q=args("/usr/local/bin/docker","[\"network\",\"create\",\"dunlin-denied-fixture\"]");
 assert(tools.check(tools.ctx,"host_exec",q,&approve,&effect,error,sizeof error)==AH_DONE&&approve&&effect);
 json_object_put(q);
 q=args(other_docker,"[\"network\",\"ls\"]");
 assert(tools.check(tools.ctx,"host_exec",q,&approve,&effect,error,sizeof error)==AH_DONE&&approve&&effect);
 json_object_put(q);
 dc_file_history_run other_turn=turn;other_turn.chat="other-chat";dc_discovery_run other={.base=&project,.project=&project,.turn=&other_turn,.root=root,.catalog=catalog};ah_tool_service other_tools;assert(dc_discovery_tools(&other,&other_tools));assert(!dc_discovery_program(&other,"/usr/local/bin/docker",&why));dc_discovery_tools_close(&other);
 struct json_object *v=dc_authorization_verdict("{\"decision\":\"allow\",\"reason\":\"test\"}","host-effect");assert(!strcmp(json_object_get_string(get(v,"decision")),"ask")&&json_object_get_boolean(get(v,"downgraded")));json_object_put(v);
 dc_host_exec_close(&run);dc_discovery_tools_close(&discovery);dc_discovery_catalog_close(catalog);dc_project_tools_close(&project);dc_close(store);puts("PASS literal argv, nofollow workspace shape, hard refusals, no discovery authority and outside-envelope downgrade");return 0;
}
static dl_job_state unexpected(void *ctx,const dl_job_worker *w,int *code){(void)ctx;(void)w;(void)code;assert(!"duplicate job must not execute");return DL_JOB_FAILED;}
static void unused_release(void *p){(void)p;assert(!"conflicted context ownership must not transfer");}
int main(int argc,char **argv){if(argc==4&&!strcmp(argv[1],"--recover")){dc_store *s=dc_open(argv[2]);assert(s);dl_process_jobs *jobs=dc_background_job_registry(s->background_jobs);assert(jobs);dl_job_info info;assert(dl_process_job_status(jobs,"owned",argv[3],&info)==DL_JOB_OK&&info.state==DL_JOB_UNKNOWN);assert(dl_process_job_start(jobs,"owned",argv[3],unexpected,unused_release,NULL)==DL_JOB_CONFLICT);dc_close(s);puts("PASS persisted unknown job does not dispatch again after store reopen");return 0;}return argc>1&&!strcmp(argv[1],"--component")?component(argc,argv):runtime_main(argc,argv);}
