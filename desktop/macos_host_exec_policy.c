#ifdef __APPLE__
#include "macos_host_exec_policy.h"
#include "macos_docker_policy.h"
#include "dunlin/static_config.h"
#include "dunlin/content_hash.h"
#include "../dunlin-compact/platform/destructive_guard.h"
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <limits.h>
#include <errno.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,k,&v);return v;}
static const char *string(J *v){if(!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static void text(J *o,const char *k,const char *v){json_object_object_add(o,k,json_object_new_string(v));}
static const char *leaf(const char *p){const char *s=p?strrchr(p,'/'):NULL;return s?s+1:p;}
static int wrapper(const char *p){const char *s=leaf(p);const char *names[]={"sh","bash","zsh","dash","ksh","csh","tcsh","fish","env","command","exec","xargs","sudo","nohup","nice"};for(size_t i=0;s&&i<sizeof names/sizeof *names;i++)if(!strcasecmp(s,names[i]))return 1;return 0;}
J *dc_host_program_identity(const char *absolute,const char **error){
 *error="absolute-discovered-program-required-call-capabilities";if(!absolute||absolute[0]!='/'||strlen(absolute)>=PATH_MAX||wrapper(absolute))return NULL;
 char resolved[PATH_MAX];if(!realpath(absolute,resolved)||wrapper(resolved))return NULL;
 int fd=open(resolved,O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);struct stat st;
 int ok=fd>=0&&!fstat(fd,&st)&&S_ISREG(st.st_mode)&&!(st.st_mode&(S_IWGRP|S_IWOTH))&&!access(resolved,X_OK);if(fd>=0)close(fd);if(!ok)return NULL;
 J *o=json_object_new_object();if(!o)return NULL;text(o,"path",absolute);text(o,"resolvedProgram",resolved);
 const char *keys[]={"device","inode","size","mtimeSec","mtimeNsec","ctimeSec","ctimeNsec"};int64_t values[]={(int64_t)st.st_dev,(int64_t)st.st_ino,st.st_size,st.st_mtimespec.tv_sec,st.st_mtimespec.tv_nsec,st.st_ctimespec.tv_sec,st.st_ctimespec.tv_nsec};
 for(size_t i=0;i<7;i++)json_object_object_add(o,keys[i],json_object_new_int64(values[i]));*error=NULL;return o;
}
int dc_host_program_matches(J *identity,const char **error){
 *error="discovered-executable-identity-changed-call-capabilities";const char *p=string(get(identity,"path"));const char *ignored=NULL;J *fresh=dc_host_program_identity(p,&ignored);int ok=fresh&&json_object_equal(fresh,identity);json_object_put(fresh);if(ok)*error=NULL;return ok;
}
static int literal(const char *s){if(!s||strstr(s,"$(")||strchr(s,'`')||strchr(s,';')||strchr(s,'|')||strchr(s,'<')||strchr(s,'>')||strstr(s,"&&"))return 0;for(const unsigned char *p=(const unsigned char*)s;*p;p++)if(*p<32||*p==127)return 0;return 1;}
static int root_user(const char *s){if(!s)return 1;char *end=NULL;unsigned long uid=strtoul(s,&end,10);return !strcasecmp(s,"root")||!strncasecmp(s,"root:",5)||(end!=s&&(!*end||*end==':')&&uid==0);}
static int bound(int root,const char *value,char out[PATH_MAX]){
 if(!value||!*value||!literal(value)||strchr(value,'$')||value[0]=='~')return 0;char base[PATH_MAX];if(fcntl(root,F_GETPATH,base)<0)return 0;
 const char *relative=value;size_t n=strlen(base);if(value[0]=='/'){if(!strcmp(value,base))relative=".";else if(!strncmp(value,base,n)&&value[n]=='/')relative=value+n+1;else return 0;}if(!strncmp(relative,"./",2))relative+=2;
 int fd=dc_project_open_relative(root,relative,1);if(fd<0)fd=dc_project_open_relative(root,relative,0);if(fd<0)return 0;int ok=fcntl(fd,F_GETPATH,out)>=0;close(fd);return ok;
}
static char *short_mount(int root,const char *value){char *s=value?strdup(value):NULL;if(!s)return NULL;char *colon=strchr(s,':');char path[PATH_MAX];if(!colon){free(s);return NULL;}*colon=0;if(!bound(root,s,path)){free(s);return NULL;}size_t n=strlen(path)+strlen(colon+1)+2;char *out=malloc(n);if(out)snprintf(out,n,"%s:%s",path,colon+1);free(s);return out;}
static char *long_mount(int root,const char *value){char *s=value?strdup(value):NULL;if(!s)return NULL;char *save=NULL,*source=NULL,*type=NULL;unsigned sources=0,types=0;for(char *v=strtok_r(s,",",&save);v;v=strtok_r(NULL,",",&save)){if(!strncmp(v,"source=",7)){source=v+7;sources++;}else if(!strncmp(v,"src=",4)){source=v+4;sources++;}else if(!strncmp(v,"type=",5)){type=v+5;types++;}}
 char path[PATH_MAX];int ok=sources==1&&types<=1&&(!type||!strcmp(type,"bind"))&&bound(root,source,path);free(s);if(!ok)return NULL;
 /* Relative spelling stays relative to the pinned workspace cwd. The same
  * nofollow validation runs independently again in the broker. */
 return strdup(value);
}
static int forbidden_flag(const char *p,const char *next){
 const char *always[]={"--privileged","--cap-add","--device","--device-cgroup-rule","--gpus","--project-name","--project-directory","--env-file","--config","--context","--host"};
 for(size_t i=0;i<sizeof always/sizeof *always;i++){size_t n=strlen(always[i]);if(!strncmp(p,always[i],n)&&(!p[n]||p[n]=='='))return 1;}
 if(!strncmp(p,"-p",2)||!strncmp(p,"-H",2)||!strncmp(p,"COMPOSE_PROJECT_NAME",20)||!strncmp(p,"DOCKER_HOST=",12))return 1;
 const char *host[]={"--pid","--network","--net","--userns"};for(size_t i=0;i<4;i++){size_t n=strlen(host[i]);if((!strcmp(p,host[i])&&next&&!strcmp(next,"host"))||(!strncmp(p,host[i],n)&&p[n]=='='&&!strcmp(p+n+1,"host")))return 1;}
 return ((!strcmp(p,"-u")||!strcmp(p,"--user"))&&root_user(next))||(!strncmp(p,"--user=",7)&&root_user(p+7))||(!strncmp(p,"-u",2)&&p[2]&&root_user(p+2+(p[2]=='=')));
}
static int static_tree(J *o,unsigned depth){if(depth>32)return 0;if(json_object_is_type(o,json_type_string)){const char *s=string(o);return s&&!strchr(s,'$');}if(json_object_is_type(o,json_type_array))for(size_t i=0;i<json_object_array_length(o);i++)if(!static_tree(json_object_array_get_idx(o,i),depth+1))return 0;if(json_object_is_type(o,json_type_object)){json_object_object_foreach(o,k,v){if(strchr(k,'$')||!static_tree(v,depth+1))return 0;}}return 1;}
static int compose_tree(int root,J *value,const char **error,unsigned depth){
 if(depth>32)return 0;if(json_object_is_type(value,json_type_array)){for(size_t i=0;i<json_object_array_length(value);i++)if(!compose_tree(root,json_object_array_get_idx(value,i),error,depth+1))return 0;return 1;}if(!json_object_is_type(value,json_type_object))return 1;
 json_object_object_foreach(value,key,v){const char *s=string(v);
  if((!strcmp(key,"privileged")&&json_object_get_boolean(v))||!strcmp(key,"cap_add")||!strcmp(key,"devices")||!strcmp(key,"device_cgroup_rules")||((!strcmp(key,"pid")||!strcmp(key,"network_mode")||!strcmp(key,"userns_mode")||!strcmp(key,"network"))&&s&&!strcmp(s,"host"))){*error="container-host-privilege-namespace-or-device-blocked";return 0;}
  if(!strcmp(key,"user")&&((s&&root_user(s))||(json_object_is_type(v,json_type_int)&&!json_object_get_int64(v)))){*error="explicit-root-user-blocked";return 0;}
  if(!strcmp(key,"include")||!strcmp(key,"extends")||!strcmp(key,"env_file")||!strcmp(key,"driver_opts")||(!strcmp(key,"external")&&json_object_get_boolean(v))){*error="external-or-dynamic-compose-input-not-bound";return 0;}
  if(!strcmp(key,"source")&&s&&string(get(value,"type"))&&!strcmp(string(get(value,"type")),"bind")){char path[PATH_MAX];if(!bound(root,s,path)){*error="compose-bind-outside-workspace";return 0;}text(value,key,path);}
  if(!strcmp(key,"volumes")&&json_object_is_type(v,json_type_array))for(size_t i=0;i<json_object_array_length(v);i++){
   J *mount=json_object_array_get_idx(v,i);const char *short_form=string(mount);
   if(short_form){char *normalized=short_mount(root,short_form);if(!normalized){*error="compose-volume-needs-existing-workspace-source";return 0;}json_object_array_put_idx(v,i,json_object_new_string(normalized));free(normalized);}
   else if(!string(get(mount,"type"))||strcmp(string(get(mount,"type")),"bind")||!string(get(mount,"source"))||!string(get(mount,"target"))||string(get(mount,"target"))[0]!='/'){*error="compose-volume-needs-bound-bind-source";return 0;}
  }
  if((!strcmp(key,"context")||!strcmp(key,"file"))&&s){char path[PATH_MAX];if(!bound(root,s,path)){*error="compose-file-or-build-context-outside-workspace";return 0;}text(value,key,path);}
  if(!strcmp(key,"dockerfile")&&s){char path[PATH_MAX],joined[PATH_MAX];const char *context=string(get(value,"context"));if(context&&s[0]!='/'){int n=snprintf(joined,sizeof joined,"%s/%s",context,s);if(n<0||n>=(int)sizeof joined)return 0;s=joined;}if(!bound(root,s,path)){*error="compose-dockerfile-outside-workspace";return 0;}text(value,key,path);}
  if(!compose_tree(root,get(value,key),error,depth+1))return 0;
 }return 1;
}
static J *compose_file(int root,const char *file,const char **error,char relative_path[PATH_MAX]){
 char path[PATH_MAX],base[PATH_MAX];if(!file||!bound(root,file,path)||fcntl(root,F_GETPATH,base)<0){*error="compose-file-outside-workspace-or-symlink";return NULL;}const char *relative=path+strlen(base);if(*relative=='/')relative++;int fd=dc_project_open_relative(root,relative,0);if(fd<0)return NULL;struct stat st;if(fstat(fd,&st)||st.st_size<=0||st.st_size>1048576){close(fd);return NULL;}
 char *bytes=malloc((size_t)st.st_size);size_t used=0;if(!bytes){close(fd);return NULL;}while(used<(size_t)st.st_size){ssize_t n=read(fd,bytes+used,(size_t)st.st_size-used);if(n<=0)break;used+=(size_t)n;}close(fd);dc_static_config_error e;J *o=used==(size_t)st.st_size?dc_static_config_parse(bytes,used,&e):NULL;free(bytes);
 *error=NULL;
 if(!json_object_is_type(o,json_type_object)||!static_tree(o,0)||!compose_tree(root,o,error,0)){json_object_put(o);if(!*error)*error="static-bound-compose-config-required";return NULL;}json_object_object_del(o,"name");snprintf(relative_path,PATH_MAX,"%s",relative);return o;
}
/* Locate the command past Compose global option values. Handle detached
 * starts and interactive removals. Other commands pass through. */
static int compose_lifecycle(J **arguments,const char **error){
 J *args=*arguments;size_t n=json_object_array_length(args),command=1;
 for(;command<n;command++){
  const char *s=string(json_object_array_get_idx(args,command));
  if(s[0]!='-')break;
  if(!strcmp(s,"--")){
   if(command+1<n&&!strcmp(string(json_object_array_get_idx(args,command+1)),"up")){*error="compose-up-use-command-before-option-separator";return 0;}
   return 1;
  }
  if(!strcmp(s,"--ansi")||!strcmp(s,"--parallel")||!strcmp(s,"--profile")||!strcmp(s,"--progress"))command++;
 }
 /* Plain compose rm prompts on stdin. A broker job cannot answer
  * that prompt. Never silently insert force or change the target. */
 if(command<n&&!strcmp(string(json_object_array_get_idx(args,command)),"rm")){
  size_t i=command+1;
  while(i<n&&string(json_object_array_get_idx(args,i))[0]!='-')i++;
  if(i==n){
   *error="Noninteractive job cannot confirm compose rm. Use host_exec argv [dunlin-project,containers] then [dunlin-project,rm,FULL_CONTAINER_ID] for a stopped project container. Do not add force.";
   return 0;
  }
 }
 if(command>=n||strcmp(string(json_object_array_get_idx(args,command)),"up"))return 1;
 int detached=0;
 for(size_t i=command+1;i<n;i++){
  const char *s=string(json_object_array_get_idx(args,i));if(!strcmp(s,"--"))break;
  if(!strcmp(s,"-d")||!strcmp(s,"--detach"))detached=1;
  const char *value=!strncmp(s,"--detach=",9)?s+9:!strncmp(s,"-d=",3)?s+3:NULL;
  if(value){if(strcmp(value,"1")&&strcasecmp(value,"true")&&strcasecmp(value,"t")){*error="compose-up-requires-detach-use-compose-logs";return 0;}detached=1;}
 }
 if(detached)return 1;
 size_t bytes=0;for(size_t i=0;i<n;i++)bytes+=strlen(string(json_object_array_get_idx(args,i)))+1;
 if(n>=DC_HOST_ARG_ITEMS||bytes>DC_HOST_ARG_BYTES-sizeof "--detach"){*error="detached-compose-argv-exceeds-existing-bound";return 0;}
 J *normalized=json_object_new_array();if(!normalized){*error="compose-lifecycle-plan-unavailable";return 0;}
 for(size_t i=0;i<n;i++){
  J *word=json_object_get(json_object_array_get_idx(args,i));
  if(json_object_array_add(normalized,word)){json_object_put(word);goto failed;}
  if(i==command){word=json_object_new_string("--detach");if(!word)goto failed;if(json_object_array_add(normalized,word)){json_object_put(word);goto failed;}}
 }
 json_object_put(args);*arguments=normalized;return 1;
failed:json_object_put(normalized);*error="compose-lifecycle-plan-unavailable";return 0;
}
/* These are private host_exec verbs. Build literal Docker argv here so that
 * the risk record, job audit and independent broker use the same target. */
static J *project_docker_plan(int root,const char *program,J *words,const char **error){
 size_t count=json_object_array_length(words);
 const char *op=string(json_object_array_get_idx(words,1));
 const char *id=string(json_object_array_get_idx(words,2));
 *error="dunlin-project: list containers/images first; rm needs one full container ID, rmi one sha256: image ID";
 if(!op)return NULL;
 int image=!strcmp(op,"images")||!strcmp(op,"rmi");
 int list=!strcmp(op,"images")||!strcmp(op,"containers");
 if(list?count!=2:count!=3||(!image&&strcmp(op,"rm")))return NULL;
 const char *argv[10]={image?"image":"container",list?"ls":"rm"};
 size_t n=2;
 char label[128];
 if(list){
  struct stat st;char input[128],digest[65];
  if(fstat(root,&st))return NULL;
  snprintf(input,sizeof input,"%llu:%llu",(unsigned long long)st.st_dev,(unsigned long long)st.st_ino);
  dc_sha256(input,strlen(input),digest);
  snprintf(label,sizeof label,"label=com.docker.compose.project=dunlin-%.32s",digest);
  argv[n++]="--all";argv[n++]="--no-trunc";argv[n++]="--filter";argv[n++]=label;
  argv[n++]="--format";
  argv[n++]=image?"{{.ID}} {{.Repository}}:{{.Tag}}":"{{.ID}} {{.Names}} {{.State}}";
 }else{
  if(!id||(image&&strncmp(id,"sha256:",7)))return NULL;
  const char *hex=id+(image?7:0);
  if(strlen(hex)!=64||strspn(hex,"0123456789abcdef")!=64)return NULL;
  if(image)argv[n++]="--no-prune";
  argv[n++]=id;
 }
 J *plan=json_object_new_object(),*args=json_object_new_array();
 if(!plan||!args)goto failed;
 for(size_t i=0;i<n;i++){
  J *word=json_object_new_string(argv[i]);
  if(!word||json_object_array_add(args,word)){json_object_put(word);goto failed;}
 }
 text(plan,"program",program);text(plan,"projectDocker",op);
 if(!get(plan,"program")||!get(plan,"projectDocker")||json_object_object_add(plan,"argv",args))goto failed;
 *error=NULL;return plan;
failed:
 json_object_put(plan);json_object_put(args);return NULL;
}
int dc_host_raw_container_cleanup(J *plan){
 const char *program=string(get(plan,"program"));
 J *args=get(plan,"argv");
 if(!program||strcmp(leaf(program),"docker")||get(plan,"projectDocker")||
    !json_object_is_type(args,json_type_array)||!json_object_array_length(args))return 0;
 const char *first=string(json_object_array_get_idx(args,0));
 const char *second=string(json_object_array_get_idx(args,1));
 if(!first)return 0;
 if(!strcmp(first,"rm")||!strcmp(first,"remove"))return 1;
 if(!second)return 0;
 return (!strcmp(first,"container")&&(!strcmp(second,"rm")||!strcmp(second,"remove")||!strcmp(second,"prune")))||
        ((!strcmp(first,"system")||!strcmp(first,"image"))&&!strcmp(second,"prune"));
}
/* 选路和代理共用同一参数边界，避免把原本需要项目执行器的语法送去代理后才拒绝。 */
int dc_host_literal_argv(const char *program,J *argv){
 if(!program||!json_object_is_type(argv,json_type_array)||json_object_array_length(argv)>DC_HOST_ARG_ITEMS)return 0;
 size_t size=0;
 for(size_t i=0;i<json_object_array_length(argv);i++){
  const char *s=string(json_object_array_get_idx(argv,i));
  if(!literal(s)||(size+=strlen(s)+1)>DC_HOST_ARG_BYTES)return 0;
  if(s[0]=='-'&&(s[1]=='c'||s[1]=='e'))return 0;
  if(!strncmp(leaf(program),"node",4)&&(!strncmp(s,"-p",2)||!strncmp(s,"--print",7)))return 0;
  if(!strcmp(s,"--execute")||!strcmp(s,"--eval-file")||!strcasecmp(s,"--eval")||
     !strncasecmp(s,"--eval=",7)||!strcasecmp(s,"--command")||!strcasecmp(s,"-EncodedCommand"))return 0;
 }
 return 1;
}
J *dc_host_action_plan(int root,const char *program,J *argv,const char **error){
 *error="literal-bounded-host-argv-required";if(!program||program[0]!='/'||wrapper(program)||!json_object_is_type(argv,json_type_array)||json_object_array_length(argv)>DC_HOST_ARG_ITEMS)return NULL;
 /* 会话库存也可能包含远端客户端。两端均要求走已登记主机。 */
 const char *name=leaf(program);
 if(!strcmp(name,"ssh")||!strcmp(name,"scp")||!strcmp(name,"sftp")){
  *error="use-registered-ssh_exec-for-remote-hosts";
  return NULL;
 }
 if(!dc_host_literal_argv(program,argv))return NULL;
 char root_path[PATH_MAX];if(fcntl(root,F_GETPATH,root_path)<0)return NULL;int docker=!strcmp(leaf(program),"docker");if(!docker&&destructive_workspace_request(program,argv,root_path)){*error="hard-refusal";return NULL;}
 if(docker&&json_object_array_length(argv)){
  size_t count=json_object_array_length(argv);
  const char *verb=string(json_object_array_get_idx(argv,0));
  const char *sub=string(json_object_array_get_idx(argv,1));
  int image=!strcmp(verb,"image")&&sub;
  if(!strcmp(verb,"rmi")||(image&&(!strcmp(sub,"rm")||!strcmp(sub,"remove")))){
   const char *id=string(json_object_array_get_idx(argv,count-1));
   *error="Use docker_images then image rm with exactly one sha256:FULL_ID. No flags or batch deletion.";
   if(count!=(image?3u:2u)||strncmp(id,"sha256:",7)||strlen(id)!=71||strspn(id+7,"0123456789abcdef")!=64)return NULL;
   J *plan=json_object_new_object(),*args=json_tokener_parse("[\"image\",\"rm\",\"--no-prune\"]");
   if(!plan||!args){json_object_put(plan);json_object_put(args);return NULL;}
   json_object_array_add(args,json_object_new_string(id));
   json_object_object_add(plan,"argv",args);
   text(plan,"program",program);text(plan,"localImage",id);
   *error=NULL;return plan;
  }
 }
 if(docker&&json_object_array_length(argv)&&!strcmp(string(json_object_array_get_idx(argv,0)),"dunlin-project"))
  return project_docker_plan(root,program,argv,error);
 if(wrapper(program)){*error="shell-or-environment-wrapper-blocked";return NULL;}
 J *out=json_object_new_object(),*args=json_object_new_array(),*compose=NULL;if(!out||!args)goto failed;
 char compose_path[PATH_MAX];
 int is_compose=docker&&json_object_array_length(argv)&&!strcmp(string(json_object_array_get_idx(argv,0)),"compose");
 for(size_t i=0;i<json_object_array_length(argv);i++){
  const char *s=string(json_object_array_get_idx(argv,i)),*next=string(json_object_array_get_idx(argv,i+1));
  if(docker&&s[0]=='-'&&s[1]&&s[1]!='-'&&strchr("itdq",s[1])&&strpbrk(s+2,"uvpH")){*error="split-sensitive-short-options-required";goto failed;}
  if(docker&&forbidden_flag(s,next)){*error="host-privilege-project-or-engine-override-blocked";goto failed;}
  if(docker&&i==0&&s[0]=='-'&&strcmp(s,"--version")&&strcmp(s,"--help")){*error="docker-leading-global-override-blocked";goto failed;}
  if(is_compose&&i&&(!strcmp(s,"-f")||!strcmp(s,"--file")||!strncmp(s,"--file=",7)||(!strncmp(s,"-f",2)&&s[2]))){
   const char *file=s[1]=='-'?(s[6]=='='?s+7:next):(s[2]?s+2:next);if(!file||compose){*error="one-existing-compose-file-required";goto failed;}compose=compose_file(root,file,error,compose_path);if(!compose)goto failed;if((s[1]=='-'&&s[6]!='=')||(s[1]!='-'&&!s[2]))i++;continue;
  }
  char *mount=NULL;if(docker&&(!strcmp(s,"-v")||!strcmp(s,"--volume"))){mount=next?short_mount(root,next):NULL;i++;}
  else if(docker&&(!strncmp(s,"--volume=",9)||(!strncmp(s,"-v",2)&&s[2])))mount=short_mount(root,s[1]=='-'?s+9:s+2);
  else if(docker&&(!strcmp(s,"--mount")||!strncmp(s,"--mount=",8))){mount=long_mount(root,s[7]=='='?s+8:next);if(s[7]!='=')i++;}
  else{json_object_array_add(args,json_object_get(json_object_array_get_idx(argv,i)));continue;}
  if(!mount){*error="mount-source-outside-bound-workspace";goto failed;}
  if(!strncmp(s,"--mount",7))json_object_array_add(args,json_object_new_string("--mount"));else json_object_array_add(args,json_object_new_string("--volume"));json_object_array_add(args,json_object_new_string(mount));free(mount);
 }
 if(is_compose&&!compose){const char *names[]={"compose.yml","compose.yaml","docker-compose.yml","docker-compose.yaml"};for(size_t i=0;i<4&&!compose;i++)compose=compose_file(root,names[i],error,compose_path);if(!compose){*error="provide-existing-bound-compose-file";goto failed;}}
 if(is_compose&&!compose_lifecycle(&args,error))goto failed;
 /* A generic Compose build can use project approval only when the fixed
  * broker independently produces exactly the same bounded plan. Both
  * sides of host_exec reconstruct this marker, never accept it as input. */
 if(compose&&json_object_array_length(args)>=2&&
    !strcmp(string(json_object_array_get_idx(args,1)),"up")&&
    json_object_is_type(get(compose,"services"),json_type_object)){
  J *services=get(compose,"services");
  json_object_object_foreach(services,key,service){
   (void)key;
   if(!get(service,"build"))continue;
   const char *reason=NULL;
   J *fixed=dc_docker_compose_plan(root,compose_path,&reason);
   char digest[65];
   if(fixed&&json_object_equal(fixed,compose)&&dc_docker_automatic_action(fixed,0,digest))
    text(out,"projectBuild",digest);
   json_object_put(fixed);
   break;
  }
 }
 text(out,"program",program);json_object_object_add(out,"argv",args);if(compose)json_object_object_add(out,"compose",compose);*error=NULL;return out;
failed:json_object_put(out);json_object_put(args);json_object_put(compose);return NULL;
}
int dc_host_docker_endpoint(const char *s){return s&&strlen(s)<4096&&literal(s)&&!strpbrk(s," \t@?\r\n")&&(!strncmp(s,"unix:///",8)||!strncmp(s,"tcp://",6));}
#endif
