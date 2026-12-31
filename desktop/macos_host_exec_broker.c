#ifdef __APPLE__
#include "macos_host_exec_policy.h"
#include "macos_docker_policy.h"
#include "dunlin/compact/json.h"
#include "dunlin/content_hash.h"
#include <unistd.h>
#include <errno.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);if(!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static int refuse(const char *why){fprintf(stderr,"host_exec broker refused: %s\n",why?why:"invalid-private-protocol");return 126;}
/* Only bounded projections of Docker metadata enter the ownership check.
 * Never copy the inspect document (which can include secrets) to job output. */
static int project_query(char *argv[],char *env[],char *out,size_t capacity){
 int ends[2];if(pipe(ends))return 0;
 pid_t child=fork();
 if(!child){
  close(ends[0]);
  if(dup2(ends[1],STDOUT_FILENO)<0)_exit(126);
  close(ends[1]);execve(argv[0],argv,env);_exit(126);
 }
 close(ends[1]);
 if(child<0){close(ends[0]);return 0;}
 size_t used=0;ssize_t n=-1;
 while(used<capacity){
  n=read(ends[0],out+used,capacity-used);
  if(n<0&&errno==EINTR)continue;
  if(n<=0)break;
  used+=(size_t)n;
 }
 close(ends[0]);
 int status=0;pid_t done;
 do{done=waitpid(child,&status,0);}while(done<0&&errno==EINTR);
 if(done!=child||!WIFEXITED(status)||WEXITSTATUS(status)||n!=0||used>=capacity||memchr(out,0,used))return 0;
 out[used]=0;return 1;
}

int dc_docker_stopped_matches(char *docker,char *endpoint,char *env[],char *id,const char *name){
 if(!dc_docker_container_target(id,name))return 0;
 char *args[]={docker,"--host",endpoint,"container","inspect","--format",
               "{{.Id}} {{.Name}} {{.State.Status}}",id,NULL};
 char expected[384],actual[384];
 int n=snprintf(expected,sizeof expected,"%s /%s exited\n",id,name);
 return n>0&&(size_t)n<sizeof expected&&project_query(args,env,actual,sizeof actual)&&!strcmp(expected,actual);
}

static const char *project_check(char *program,char *env[],const char *project,
                                 const char *workspace,const char *op,char *id){
 if(!strcmp(op,"containers")||!strcmp(op,"images"))return NULL;
 int local_image=!strcmp(op,"local-image");
 int image=local_image||!strcmp(op,"rmi");
 if(!image&&strcmp(op,"rm"))return "unknown-project-action";
 char format[1024],out[PATH_MAX*6+1024];
 snprintf(format,sizeof format,
  "{\"id\":{{json .Id}},\"project\":{{json (index .Config.Labels \"com.docker.compose.project\")}},"
  "\"service\":{{json (index .Config.Labels \"com.docker.compose.service\")}},%s}",
  image?"\"tags\":{{json .RepoTags}}":
        "\"workspace\":{{json (index .Config.Labels \"com.docker.compose.project.working_dir\")}},\"state\":{{json .State.Status}}");
 if(local_image)strcpy(format,"{\"id\":{{json .Id}},\"tags\":{{json .RepoTags}}}");
 char *inspect[]={program,image?"image":"container","inspect","--format",format,id,NULL};
 if(!project_query(inspect,env,out,sizeof out))return "cannot-inspect-project-resource";
 J *info=dunlin_json_parse(out,strlen(out));
 const char *actual=str(info,"id"),*owner=str(info,"project"),*service=str(info,"service");
 const char *dir=str(info,"workspace"),*state=str(info,"state");
 const char *error=NULL;
 if(!actual||strcmp(actual,id))error="resource-id-changed";
 else if(!local_image&&(!owner||strcmp(owner,project)||!service||!*service||
    (!image&&(!dir||strcmp(dir,workspace)))))error="not-owned-by-bound-compose-project";
 else if(!image&&(!state||(strcmp(state,"exited")&&strcmp(state,"created"))))
  error="container-not-stopped-use-docker_compose_down";
 else if(image){
  J *tags=get(info,"tags");
  if(tags&&(!json_object_is_type(tags,json_type_array)||json_object_array_length(tags)>1))
   error="shared-image-has-multiple-tags";
  else{
   char filter[96];snprintf(filter,sizeof filter,"ancestor=%s",id);
   char *users[]={program,"container","ls","--all","--quiet","--filter",filter,NULL};
   if(!project_query(users,env,out,sizeof out)||*out)error="image-in-use-or-references-unknown";
  }
 }
 json_object_put(info);return error;
}
int dc_host_broker_main(void){
 char *bytes=malloc(2*1024*1024+1);if(!bytes)return refuse("allocation-failed");size_t n=fread(bytes,1,2*1024*1024+1,stdin);if(!n||n>2*1024*1024||ferror(stdin)){free(bytes);return refuse("bounded-private-protocol-required");}
 J *request=dunlin_json_parse(bytes,n);free(bytes);const char *root_path=str(request,"workspace"),*why=NULL;
 char canonical[PATH_MAX];if(!root_path||root_path[0]!='/'||!realpath(root_path,canonical)||strcmp(root_path,canonical))return refuse("canonical-bound-workspace-required");
 int root=open(root_path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);struct stat st;
 if(root<0||fstat(root,&st)||(uint64_t)st.st_dev!=json_object_get_uint64(get(request,"device"))||(uint64_t)st.st_ino!=json_object_get_uint64(get(request,"inode")))return refuse("workspace-identity-changed");
 J *pin=get(request,"identity");if(!dc_host_program_matches(pin,&why))return refuse(why);
 const char *program=str(pin,"resolvedProgram");J *plan=dc_host_action_plan(root,program,get(request,"argv"),&why);
 if(!plan)return refuse(why);
 if(dc_host_raw_container_cleanup(plan))return refuse("container-cleanup-requires-scoped-tool");
 if(!json_object_equal(plan,get(request,"plan")))return refuse("approved-plan-changed-no-replay");
 const char *endpoint=str(request,"dockerHost");
 if(endpoint&&strcmp(strrchr(program,'/')+1,"docker"))return refuse("docker-host-requires-docker");
 if(get(request,"dockerHost")&&(!json_object_get_boolean(get(request,"dockerHostConfigured"))||!dc_host_docker_endpoint(endpoint)))return refuse("docker-host-needs-explicit-valid-host-configuration");
 J *args=get(plan,"argv"),*compose=get(plan,"compose");char *command[DC_HOST_ARG_ITEMS+16];size_t count=0;command[count++]=(char*)program;
 char project[48],input[128],digest[65];snprintf(input,sizeof input,"%llu:%llu",(unsigned long long)st.st_dev,(unsigned long long)st.st_ino);dc_sha256(input,strlen(input),digest);snprintf(project,sizeof project,"dunlin-%.32s",digest);
 FILE *config=NULL;
 if(compose){
  config=tmpfile();const char *raw=json_object_to_json_string_ext(compose,JSON_C_TO_STRING_PLAIN|JSON_C_TO_STRING_NOSLASHESCAPE);size_t size=raw?strlen(raw):0;
  if(!config||!size||fwrite(raw,1,size,config)!=size||fflush(config)||fseek(config,0,SEEK_SET)||dup2(fileno(config),0)<0)return refuse("private-compose-input-failed");
  command[count++]="compose";command[count++]="--env-file";command[count++]="/dev/null";command[count++]="--project-directory";command[count++]=(char*)root_path;command[count++]="-p";command[count++]=project;command[count++]="-f";command[count++]="-";
 }
 for(size_t i=compose?1:0;i<json_object_array_length(args);i++)command[count++]=(char*)json_object_get_string(json_object_array_get_idx(args,i));command[count]=NULL;
 const char *home=getenv("HOME");char home_env[PATH_MAX+8],host_env[PATH_MAX+16];if(!home||home[0]!='/'||strlen(home)>=PATH_MAX)return refuse("host-home-unavailable");snprintf(home_env,sizeof home_env,"HOME=%s",home);
 char *env[]={"PATH=/usr/bin:/bin","LANG=C","LC_ALL=C",home_env,NULL,NULL};if(endpoint){snprintf(host_env,sizeof host_env,"DOCKER_HOST=%s",endpoint);env[4]=host_env;}
 if(fchdir(root)||!dc_host_program_matches(pin,&why))return refuse(why?why:"workspace-cwd-failed");close(root);
 const char *op=get(plan,"localImage")?"local-image":str(plan,"projectDocker");
 if(op){
  const char *path=str(pin,"path");
  int size=snprintf(host_env,sizeof host_env,"DOCKER_HOST=unix://%s/.docker/run/docker.sock",home);
  struct stat socket;
  if(endpoint||!path||strcmp(path,"/usr/local/bin/docker")||size<0||size>=(int)sizeof host_env||
     lstat(host_env+strlen("DOCKER_HOST=unix://"),&socket)||!S_ISSOCK(socket.st_mode)||socket.st_uid!=geteuid())
   return refuse("project-action-requires-local-docker-desktop");
  env[4]=host_env;
  why=project_check(command[0],env,project,root_path,op,command[count-1]);
  if(why||!dc_host_program_matches(pin,&why))return refuse(why);
 }
 execve(program,command,env);return refuse("pinned-program-exec-failed-no-fallback");
}
#endif
