#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "macos_docker_policy.h"
#include "macos_host_exec_policy.h"
#include "macos_discovery_probes.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
#include <sys/wait.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <stdint.h>
static int refuse(const char *reason){fprintf(stderr,"Docker broker refused: %s\n",reason);return 126;}
/* A preexisting volume must have been created for this Compose project by
 * the local driver, with no driver options that can mount host paths. */
static int local_volume(const char *socket,const char *project,const char *volume,
                        char *const environment[]){
 char url[256];
 int n=snprintf(url,sizeof url,"http://localhost/volumes/%s_%s",project,volume);
 if(n<0||(size_t)n>=sizeof url)return 0;
 int output[2];if(pipe(output))return 0;
 pid_t child=fork();
 if(!child){
  close(output[0]);
  if(dup2(output[1],STDOUT_FILENO)<0)_exit(127);
  close(output[1]);
  char *args[]={"/usr/bin/curl","--disable","--silent","--max-time","3","--max-filesize","8192",
      "--noproxy","*","--unix-socket",(char *)socket,"--write-out","%{http_code}",url,NULL};
  execve(args[0],args,environment);_exit(127);
 }
 close(output[1]);
 if(child<0){close(output[0]);return 0;}
 char bytes[8200];size_t used=0;
 while(used<sizeof bytes){
  ssize_t count=read(output[0],bytes+used,sizeof bytes-used);
  if(count<0&&errno==EINTR)continue;
  if(count<=0)break;
  used+=(size_t)count;
 }
 close(output[0]);
 int status;pid_t waited;
 do{waited=waitpid(child,&status,0);}while(waited<0&&errno==EINTR);
 if(waited!=child||!WIFEXITED(status)||WEXITSTATUS(status)||used<3||used==sizeof bytes)return 0;
 if(!memcmp(bytes+used-3,"404",3))return 1;
 if(memcmp(bytes+used-3,"200",3))return 0;
 struct json_object *object=dunlin_json_parse(bytes,used-3),*driver=NULL,*scope=NULL,
     *options=NULL,*labels=NULL,*owner=NULL,*key=NULL;
 if(json_object_is_type(object,json_type_object)){
  json_object_object_get_ex(object,"Driver",&driver);
  json_object_object_get_ex(object,"Scope",&scope);
  json_object_object_get_ex(object,"Options",&options);
  if(json_object_object_get_ex(object,"Labels",&labels)){
   json_object_object_get_ex(labels,"com.docker.compose.project",&owner);
   json_object_object_get_ex(labels,"com.docker.compose.volume",&key);
  }
 }
 int ok=json_object_is_type(driver,json_type_string)&&!strcmp(json_object_get_string(driver),"local")&&
  json_object_is_type(scope,json_type_string)&&!strcmp(json_object_get_string(scope),"local")&&
  (!options||(json_object_is_type(options,json_type_object)&&!json_object_object_length(options)))&&
  json_object_is_type(owner,json_type_string)&&!strcmp(json_object_get_string(owner),project)&&
  json_object_is_type(key,json_type_string)&&!strcmp(json_object_get_string(key),volume);
 json_object_put(object);return ok;
}
static int discovery_probe(const char *id){
 const dc_discovery_probe *p=dc_discovery_probe_find(id);if(!p||!p->broker)return refuse("not-a-fixed-broker-probe");
 char program[PATH_MAX],socket_path[PATH_MAX],home_env[PATH_MAX+8];struct stat st;
 if(!realpath(p->program,program)){fprintf(stderr,"Fixed probe program unavailable\n");return 127;}
 int fd=open(program,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);int ok=fd>=0&&!fstat(fd,&st)&&S_ISREG(st.st_mode)&&!(st.st_mode&(S_IWGRP|S_IWOTH))&&!access(program,X_OK);if(fd>=0)close(fd);if(!ok)return refuse("fixed-probe-program-unavailable");
 const char *home=getenv("HOME");if(!home||home[0]!='/'||strlen(home)>=PATH_MAX)return refuse("host-home-unavailable");
 snprintf(home_env,sizeof home_env,"HOME=%s",home);snprintf(socket_path,sizeof socket_path,"%s/.docker/run/docker.sock",home);
 char *command[16]={program};size_t n=1;
 for(size_t i=0;p->argv[i]&&n<15;i++)command[n++]=!strcmp(p->argv[i],"@HOST_DOCKER_SOCKET@")?socket_path:(char *)p->argv[i];
 char *env[]={home_env,"PATH=/usr/bin:/bin","LANG=C","LC_ALL=C",NULL};execve(program,command,env);return refuse("fixed-probe-exec-failed");
}
int main(int argc,char **argv){
 if(argc==2&&!strcmp(argv[1],"--host-exec"))return dc_host_broker_main();
 if(argc==3&&!strcmp(argv[1],"--discovery-probe"))return discovery_probe(argv[2]);
 /* Internal protocol, not a docker CLI proxy. No caller flags/options/env. */
 if(argc!=6&&argc!=7)return refuse("expected bound workspace, narrow action, compose relative path (or '-')");
 int action=dc_docker_action(argv[2]);if(!action)return refuse("action-not-allowlisted");
 const char *automatic=argc==7?argv[6]:NULL;
 if(automatic&&((action!=1&&action!=2)||strlen(automatic)!=64||strspn(automatic,"0123456789abcdef")!=64))return refuse("invalid-automatic-compose-proof");
 char root_path[PATH_MAX];if(argv[1][0]!='/'||!realpath(argv[1],root_path)||strcmp(root_path,argv[1]))return refuse("workspace-must-be-canonical");
 int root=open(root_path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);struct stat identity;if(root<0||fstat(root,&identity)||(uint64_t)identity.st_dev!=strtoull(argv[4],NULL,10)||(uint64_t)identity.st_ino!=strtoull(argv[5],NULL,10))return refuse("workspace-unavailable");
 char container[65]={0};const char *name=NULL;
 const char *error=NULL;struct json_object *plan=NULL;int has_build=0;
 if(action<=4){plan=dc_docker_compose_plan(root,argv[3],&error);if(!plan){close(root);return refuse(error);}}
 else if(action==DC_DOCKER_REMOVE_STOPPED){
  if(strlen(argv[3])<66||argv[3][64]!=':'){close(root);return refuse("expected-container-id-and-name");}
  memcpy(container,argv[3],64);name=argv[3]+65;
  if(!dc_docker_container_target(container,name)){close(root);return refuse("invalid-container-id-or-name");}
 }
 else if(strcmp(argv[3],"-")){close(root);return refuse("query-takes-no-compose-or-flags");}
 if(automatic){
  char checked[65];
  if(!dc_docker_automatic_action(plan,action==2,checked)||strcmp(checked,automatic)){
   json_object_put(plan);close(root);return refuse("approved-compose-plan-changed-request-again");
  }
 }
 if(plan){
  struct json_object *warnings=NULL,*services=NULL;
  if(json_object_object_get_ex(plan,"x-dunlin-warnings",&warnings)){
   for(size_t i=0;i<json_object_array_length(warnings);i++)fprintf(stderr,"Warning: %s\n",json_object_get_string(json_object_array_get_idx(warnings,i)));
   json_object_object_del(plan,"x-dunlin-warnings");
  }
  if(json_object_object_get_ex(plan,"services",&services)){
   json_object_object_foreach(services,key,value){(void)key;struct json_object *build=NULL;if(json_object_object_get_ex(value,"build",&build))has_build=1;}
  }
 }

 char docker[PATH_MAX];struct stat executable;
 if(!realpath("/usr/local/bin/docker",docker)||stat(docker,&executable)||!S_ISREG(executable.st_mode)||
    (executable.st_mode&(S_IWGRP|S_IWOTH))||access(docker,X_OK)){
  json_object_put(plan);close(root);fprintf(stderr,"Docker is unavailable at /usr/local/bin/docker. Install Docker Desktop, open it, and enable its CLI symlink at /usr/local/bin/docker. Then retry the narrow broker tool; no shell fallback.\n");return 127;
 }
 char project_input[128],digest[65],project[48];snprintf(project_input,sizeof project_input,"%llu:%llu",(unsigned long long)identity.st_dev,(unsigned long long)identity.st_ino);dc_sha256(project_input,strlen(project_input),digest);snprintf(project,sizeof project,"dunlin-%.32s",digest);
 char config_path[]="/tmp/dunlin-docker-compose-XXXXXX",config_fd[48];int config=-1;
 char *command[24]={docker,NULL};size_t n=1;
 const char *home=getenv("HOME");char host[PATH_MAX+8],home_env[PATH_MAX+8];
 if(!home||home[0]!='/'||strlen(home)>PATH_MAX-1){json_object_put(plan);close(root);return refuse("host-home-unavailable");}
 snprintf(home_env,sizeof home_env,"HOME=%s",home);
 char *environment[]={"PATH=/usr/bin:/bin","LANG=C","LC_ALL=C",home_env,NULL};
 if(automatic||action==6||action==DC_DOCKER_LIST||action==DC_DOCKER_REMOVE_STOPPED){
  int size=home&&home[0]=='/'?snprintf(host,sizeof host,"unix://%s/.docker/run/docker.sock",home):-1;
  struct stat endpoint;
  if(size<0||(size_t)size>=sizeof host||lstat(host+7,&endpoint)||!S_ISSOCK(endpoint.st_mode)||endpoint.st_uid!=geteuid()){
   json_object_put(plan);close(root);return refuse(automatic?"automatic-compose-requires-local-docker-desktop":"local-docker-desktop-socket-unavailable");
  }
  struct json_object *volumes=NULL;
  if(plan&&json_object_object_get_ex(plan,"volumes",&volumes)){
   json_object_object_foreach(volumes,name,definition){
    (void)definition;
    if(!local_volume(host+7,project,name,environment)){
     json_object_put(plan);close(root);return refuse("automatic-compose-volume-not-project-local");
    }
   }
  }
  command[n++]="--host";command[n++]=host;
 }
 if(plan){
  config=mkstemp(config_path);if(config<0){json_object_put(plan);close(root);return refuse("private-config-unavailable");}unlink(config_path);
  const char *json=json_object_to_json_string_ext(plan,JSON_C_TO_STRING_PLAIN|JSON_C_TO_STRING_NOSLASHESCAPE);size_t size=strlen(json),used=0;
  while(used<size){ssize_t got=write(config,json+used,size-used);if(got<=0){close(config);json_object_put(plan);close(root);return refuse("private-config-write-failed");}used+=(size_t)got;}
  lseek(config,0,SEEK_SET);snprintf(config_fd,sizeof config_fd,"/dev/fd/%d",config);
  command[n++]="compose";command[n++]="--project-directory";command[n++]=root_path;command[n++]="-f";command[n++]=config_fd;command[n++]="-p";command[n++]=project;
  if(action==1){command[n++]="up";command[n++]="--detach";if(!has_build)command[n++]="--no-build";command[n++]="--pull";command[n++]="never";}
  else if(action==2){command[n++]="down";if(!automatic)command[n++]="--remove-orphans";}
  else if(action==3){command[n++]="ps";command[n++]="--all";command[n++]="--format";command[n++]="json";}
  else {command[n++]="logs";command[n++]="--no-color";command[n++]="--timestamps";command[n++]="--tail";command[n++]="1000";}
 }else if(action==DC_DOCKER_LIST){
  command[n++]="ps";command[n++]="--all";command[n++]="--no-trunc";command[n++]="--format";
  command[n++]="{\"ID\":{{json .ID}},\"Names\":{{json .Names}},\"Image\":{{json .Image}},"
               "\"State\":{{json .State}},\"Status\":{{json .Status}},\"CreatedAt\":{{json .CreatedAt}}}";
 }else if(action==DC_DOCKER_REMOVE_STOPPED){
  if(!dc_docker_stopped_matches(docker,host,environment,container,name)){
   close(root);return refuse("container-not-exited-or-identity-changed-refresh-docker_ps");
  }
  /* No --force or --volumes. The engine refuses a concurrently restarted container. */
  command[n++]="container";command[n++]="rm";command[n++]=container;
 }
 else if(action==6){
  command[n++]="images";command[n++]="--no-trunc";command[n++]="--format";
  command[n++]="{\"ID\":{{json .ID}},\"Repository\":{{json .Repository}},\"Tag\":{{json .Tag}},"
               "\"Size\":{{json .Size}},\"CreatedAt\":{{json .CreatedAt}}}";
 }
 else {command[n++]="version";command[n++]="--format";command[n++]="json";}
 /* Fixed environment only. DOCKER_HOST/CONTEXT/CONFIG from tool/model or the
  * shell environment are never inherited. The local Desktop context is chosen
  * by the installed user's Docker configuration, outside the agent sandbox. */
 json_object_put(plan);close(root);execve(docker,command,environment);if(config>=0)close(config);return refuse("fixed-docker-exec-failed");
}
