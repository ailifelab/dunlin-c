#ifdef __APPLE__
#include "macos_docker_policy.h"
#include "dunlin/static_config.h"
#include "dunlin/compact/agent.h"
#include "dunlin/content_hash.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <limits.h>
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
typedef struct json_object J;
static const char *const actions[]={"docker_compose_up","docker_compose_down","docker_compose_ps","docker_compose_logs","docker_ps","docker_images","docker_version","docker_remove_stopped"};
int dc_docker_container_target(const char *id,const char *name){
 const char *alnum="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
 if(!id||strlen(id)!=64||strspn(id,"0123456789abcdef")!=64||
    !name||!*name||!strchr(alnum,*name)||strlen(name)>255)return 0;
 return strspn(name,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-")==strlen(name);
}
int dc_docker_action(const char *name){if(name)for(size_t i=0;i<sizeof actions/sizeof actions[0];i++)if(!strcmp(name,actions[i]))return (int)i+1;return 0;}
int dc_docker_effect(const char *name){int i=dc_docker_action(name);return i==1||i==2||i==DC_DOCKER_REMOVE_STOPPED;}
static J *get(J *o,const char *k){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *v){return json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;}
static int automatic_restart(J *value){
 const char *mode=str(value);
 if(!mode)return 0;
 if(!strcmp(mode,"no")||!strcmp(mode,"always")||!strcmp(mode,"unless-stopped")||!strcmp(mode,"on-failure"))return 1;
 static const char prefix[]="on-failure:";
 if(strncmp(mode,prefix,sizeof prefix-1))return 0;
 const char *count=mode+sizeof prefix-1;
 return *count&&strspn(count,"0123456789")==strlen(count);
}
/* Bind sources have already passed the workspace no-follow walker. A directory
 * bind additionally exposes its contents, including any nested host sockets. */
static int bind_directory_safe(int fd,dev_t device,unsigned depth,size_t *remaining){
 DIR *dir=fdopendir(fd);
 if(!dir){close(fd);return 0;}
 int ok=1;
 while(ok){
  errno=0;struct dirent *entry=readdir(dir);
  if(!entry){ok=!errno;break;}
  if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,".."))continue;
  struct stat st;
  if(!*remaining||fstatat(fd,entry->d_name,&st,AT_SYMLINK_NOFOLLOW)||st.st_dev!=device){ok=0;break;}
  --*remaining;
  if(S_ISDIR(st.st_mode)&&depth<64){
   int child=openat(fd,entry->d_name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
   ok=child>=0&&bind_directory_safe(child,device,depth+1,remaining);
  }else ok=S_ISREG(st.st_mode)&&st.st_nlink==1;
 }
 closedir(dir);return ok;
}
static int automatic_bind(J *mount,const char *source,size_t *remaining){
 J *readonly=get(mount,"read_only");
 if(!source||*source!='/'||strchr(source,'$')||(readonly&&!json_object_is_type(readonly,json_type_boolean)))return 0;
 struct stat st;
 if(lstat(source,&st))return 0;
 if(S_ISREG(st.st_mode))return st.st_nlink==1;
 if(!S_ISDIR(st.st_mode))return 0;
 int fd=open(source,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
 return fd>=0&&bind_directory_safe(fd,st.st_dev,0,remaining);
}
static int loopback_address(const char *ip){
 struct in_addr v4;struct in6_addr v6;
 return ip&&((inet_pton(AF_INET,ip,&v4)==1&&(ntohl(v4.s_addr)>>24)==127)||
             (inet_pton(AF_INET6,ip,&v6)==1&&IN6_IS_ADDR_LOOPBACK(&v6)));
}
static int port_number(const char *s,size_t n){
 if(!n||n>5)return 0;
 unsigned value=0;
 for(size_t i=0;i<n;i++){if(s[i]<'0'||s[i]>'9')return 0;value=value*10+(unsigned)(s[i]-'0');}
 return value>0&&value<=65535;
}
static int port_value(J *v){
 const char *s=str(v);
 if(s)return port_number(s,strlen(s));
 return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>0&&json_object_get_int64(v)<=65535;
}
static int loopback_port(J *port){
 if(json_object_is_type(port,json_type_object)){
  json_object_object_foreach(port,key,value){
   (void)value;
   if(strcmp(key,"host_ip")&&strcmp(key,"target")&&strcmp(key,"published")&&strcmp(key,"protocol"))return 0;
  }
  J *proto=get(port,"protocol");const char *protocol=str(proto);
  return loopback_address(str(get(port,"host_ip")))&&port_value(get(port,"target"))&&port_value(get(port,"published"))&&
    (!proto||(protocol&&(!strcmp(protocol,"tcp")||!strcmp(protocol,"udp"))));
 }
 const char *s=str(port);if(!s)return 0;
 const char *ip=s,*end=*s=='['?strchr(++ip,']'):strchr(ip,':');
 char address[INET6_ADDRSTRLEN];
 if(!end||end==ip||(size_t)(end-ip)>=sizeof address)return 0;
 memcpy(address,ip,(size_t)(end-ip));address[end-ip]=0;
 const char *sep=*s=='['?end+1:end;
 if(*sep!=':'||!loopback_address(address))return 0;
 const char *published=sep+1,*colon=strchr(published,':');
 if(!colon||!port_number(published,(size_t)(colon-published)))return 0;
 const char *target=colon+1,*suffix=strchr(target,'/');
 return port_number(target,suffix?(size_t)(suffix-target):strlen(target))&&
  (!suffix||!strcmp(suffix,"/tcp")||!strcmp(suffix,"/udp"));
}
static int automatic_mounts(J *volumes,J *mounts,size_t *remaining){
 if(!json_object_is_type(mounts,json_type_array))return 0;
 for(size_t i=0;i<json_object_array_length(mounts);i++){
  J *mount=json_object_array_get_idx(mounts,i),*definition=NULL;
  const char *type=str(get(mount,"type")),*source=str(get(mount,"source"));
  if(type&&!strcmp(type,"bind")){if(!automatic_bind(mount,source,remaining))return 0;continue;}
  if(!type||strcmp(type,"volume")||!source||!json_object_is_type(volumes,json_type_object)||
     !json_object_object_get_ex(volumes,source,&definition))return 0;
  if(definition&&(!json_object_is_type(definition,json_type_object)||
     json_object_object_length(definition)))return 0;
 }
 return 1;
}
int dc_docker_automatic_plan(const J *plan,char digest[65]){
 return dc_docker_automatic_action(plan,0,digest);
}
int dc_docker_automatic_action(const J *plan,int down,char digest[65]){
 J *services=get((J *)plan,"services");
 if(!json_object_is_type(services,json_type_object)||!json_object_object_length(services))return 0;
 /* Only up can build images or publish ports. Both pin the complete plan. */
 if(!down){
  size_t remaining=100000;
  json_object_object_foreach(services,service,config){
   (void)service;
   if(!json_object_is_type(config,json_type_object))return 0;
   J *build=get(config,"build"),*image=get(config,"image");
   /* build_plan already fixed both paths to this workspace. An explicit image
    * tag on a build can replace an unrelated engine image. */
   if(build){if(image||!str(get(build,"context"))||!str(get(build,"dockerfile")))return 0;}
   else if(!str(image))return 0;
   /* Consume only the normalized plan from dc_docker_compose_plan. */
   json_object_object_foreach(config,key,value){
    if(!strcmp(key,"build"))continue;
    if(!strcmp(key,"ports")){
     if(!json_object_is_type(value,json_type_array))return 0;
     for(size_t i=0;i<json_object_array_length(value);i++)if(!loopback_port(json_object_array_get_idx(value,i)))return 0;
     continue;
    }
    if(!strcmp(key,"volumes")){
     if(!automatic_mounts(get((J *)plan,"volumes"),value,&remaining))return 0;
     continue;
    }
    if(!strcmp(key,"restart")){
     if(!automatic_restart(value))return 0;
     continue;
    }
    const char *allowed[]={"image","command","entrypoint","environment","working_dir","healthcheck","depends_on","hostname","networks","expose","init","read_only","user"};
    size_t i=0;
    while(i<sizeof allowed/sizeof *allowed&&strcmp(key,allowed[i]))i++;
    if(i==sizeof allowed/sizeof *allowed)return 0;
   }
  }
 }
 const char *raw=json_object_to_json_string_ext((J *)plan,JSON_C_TO_STRING_PLAIN|JSON_C_TO_STRING_NOSLASHESCAPE);
 if(!raw)return 0;
 dc_sha256(raw,strlen(raw),digest);return 1;
}
#include "macos_compose_env.h"
static int name(const char *s){return s&&*s&&strlen(s)<=128&&s[0]!='-'&&strspn(s,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")==strlen(s);}
/* Resolve only against the bound directory. No symlink following, parent
 * traversal or remote build contexts. Missing bind suffixes are allowed only
 * with explicit create_host_path, after checking every existing ancestor. */
static int workspace_relative(const char *source,const char *root_path,char out[PATH_MAX]){
 if(!source||!*source)return 0;size_t n=strlen(root_path);
 if(*source=='/'){if(strncmp(source,root_path,n)||source[n]!='/')return 0;source+=n+1;}
 if(strlen(source)>=PATH_MAX)return 0;
 while(!strncmp(source,"./",2))source+=2;
 if(!*source)source=".";
 const char *p=source;
 while(*p){const char *slash=strchr(p,'/');size_t size=slash?(size_t)(slash-p):strlen(p);
  if(!size||(size==2&&!memcmp(p,"..",2)))return 0;
  if(!slash)break;p=slash+1;if(!*p)return 0;
 }
 snprintf(out,PATH_MAX,"%s",source);return 1;
}
static int bind_source(int root,J *mount,const char *root_path,int create){
 char relative[PATH_MAX];if(!workspace_relative(str(get(mount,"source")),root_path,relative))return 0;
 int fd=dc_project_open_relative(root,relative,1);if(fd<0)fd=dc_project_open_relative(root,relative,0);
 char absolute[PATH_MAX];
 if(fd>=0){int ok=fcntl(fd,F_GETPATH,absolute)>=0;close(fd);if(!ok)return 0;}
 else{
  if(!create)return 0;
  char copy[PATH_MAX],prefix[PATH_MAX]="";snprintf(copy,sizeof copy,"%s",relative);
  int parent=dc_project_open_relative(root,".",1),missing=0;if(parent<0)return 0;
  char *save=NULL;
  for(char *part=strtok_r(copy,"/",&save);part;part=strtok_r(NULL,"/",&save)){
   if(!strcmp(part,"."))continue;
   if(!missing){struct stat st;if(fstatat(parent,part,&st,AT_SYMLINK_NOFOLLOW)){
     if(errno!=ENOENT){close(parent);return 0;}missing=1;
    }else{
     if(!S_ISDIR(st.st_mode)){close(parent);return 0;}
     size_t used=strlen(prefix);int n=snprintf(prefix+used,sizeof prefix-used,"%s%s",used?"/":"",part);
     if(n<0||(size_t)n>=sizeof prefix-used){close(parent);return 0;}
     int next=dc_project_open_relative(root,prefix,1);close(parent);if(next<0)return 0;parent=next;
    }
   }
  }
  close(parent);if(!missing)return 0;
  int n=snprintf(absolute,sizeof absolute,"%s/%s",root_path,relative);if(n<0||n>=PATH_MAX)return 0;
 }
 json_object_object_add(mount,"source",json_object_new_string(absolute));return 1;
}
static int explicit_values(J *values){
 if(!values)return 1;
 if(json_object_is_type(values,json_type_object)){
  json_object_object_foreach(values,key,value){
   if(!env_key(key,strlen(key))||!value||json_object_is_type(value,json_type_null)||json_object_is_type(value,json_type_object)||json_object_is_type(value,json_type_array))return 0;
  }return 1;
 }
 if(!json_object_is_type(values,json_type_array))return 0;
 for(size_t i=0;i<json_object_array_length(values);i++){
  const char *s=str(json_object_array_get_idx(values,i));const char *eq=s?strchr(s,'='):NULL;
  if(!eq||!env_key(s,(size_t)(eq-s)))return 0;
 }return 1;
}
static int build_plan(int root,J *service,const char *root_path){
 J *build=get(service,"build");if(!build)return 1;
 if(json_object_is_type(build,json_type_string)){
  J *object=json_object_new_object();if(!object)return 0;
  json_object_object_add(object,"context",json_object_get(build));json_object_object_add(service,"build",object);build=object;
 }
 if(!json_object_is_type(build,json_type_object))return 0;
 json_object_object_foreach(build,k,v){(void)v;if(strcmp(k,"context")&&strcmp(k,"dockerfile")&&strcmp(k,"args"))return 0;}
 const char *context=str(get(build,"context"));if(get(build,"context")&&!context)return 0;if(!context)context=".";
 char relative[PATH_MAX],absolute[PATH_MAX];if(!workspace_relative(context,root_path,relative))return 0;
 int fd=dc_project_open_relative(root,relative,1);if(fd<0)return 0;int ok=fcntl(fd,F_GETPATH,absolute)>=0;close(fd);if(!ok)return 0;
 const char *dockerfile=str(get(build,"dockerfile"));if(get(build,"dockerfile")&&!dockerfile)return 0;if(!dockerfile)dockerfile="Dockerfile";
 char joined[PATH_MAX],file_relative[PATH_MAX];
 int n=*dockerfile=='/'?snprintf(joined,sizeof joined,"%s",dockerfile):snprintf(joined,sizeof joined,"%s/%s",relative,dockerfile);
 if(n<0||n>=PATH_MAX||!workspace_relative(joined,root_path,file_relative))return 0;
 fd=dc_project_open_relative(root,file_relative,0);if(fd<0)return 0;
 char file_absolute[PATH_MAX];ok=fcntl(fd,F_GETPATH,file_absolute)>=0;close(fd);if(!ok)return 0;
 J *args=get(build,"args");if(!explicit_values(args))return 0;
 json_object_object_add(build,"context",json_object_new_string(absolute));
 json_object_object_add(build,"dockerfile",json_object_new_string(file_absolute));return 1;
}
static int mounts(int root,J *service,const char *root_path){
 J *list=get(service,"volumes");if(!list)return 1;if(!json_object_is_type(list,json_type_array))return 0;
 for(size_t i=0;i<json_object_array_length(list);i++){
  J *v=json_object_array_get_idx(list,i),*mount=NULL;
  const char *short_form=str(v);
  if(short_form){
   char *copy=strdup(short_form);if(!copy)return 0;char *target=strchr(copy,':'),*mode=target?strchr(target+1,':'):NULL;
   if(!target){free(copy);return 0;}*target++=0;if(mode)*mode++=0;
   if(!*target||target[0]!='/'||(mode&&strcmp(mode,"ro")&&strcmp(mode,"rw"))){free(copy);return 0;}
   mount=json_object_new_object();json_object_object_add(mount,"type",json_object_new_string((copy[0]=='/'||copy[0]=='.'||strchr(copy,'/'))?"bind":"volume"));json_object_object_add(mount,"source",json_object_new_string(copy));json_object_object_add(mount,"target",json_object_new_string(target));json_object_object_add(mount,"read_only",json_object_new_boolean(mode&&!strcmp(mode,"ro")));free(copy);
  }else if(json_object_is_type(v,json_type_object))mount=json_object_get(v);
  else return 0;
  const char *type=str(get(mount,"type")),*source=str(get(mount,"source")),*target=str(get(mount,"target"));int ok=type&&source&&target&&target[0]=='/';
  json_object_object_foreach(mount,key,value){(void)value;if(strcmp(key,"type")&&strcmp(key,"source")&&strcmp(key,"target")&&strcmp(key,"read_only")&&strcmp(key,"bind"))ok=0;}
  J *bind=get(mount,"bind");int create=0;
  if(bind){
   if(!type||strcmp(type,"bind")||!json_object_is_type(bind,json_type_object))ok=0;
   else{json_object_object_foreach(bind,key,value){if(strcmp(key,"create_host_path")||!json_object_is_type(value,json_type_boolean))ok=0;}
    create=json_object_get_boolean(get(bind,"create_host_path"));}
  }
  if(type&&!strcmp(type,"bind"))ok=ok&&bind_source(root,mount,root_path,create);
  else ok=ok&&type&&!strcmp(type,"volume")&&name(source)&&get(service,"volumes");
  if(!ok){json_object_put(mount);return 0;}
  if(json_object_array_put_idx(list,i,mount)){json_object_put(mount);return 0;}
 }return 1;
}
J *dc_docker_compose_plan(int root,const char *relative,const char **error){
 *error="compose-file-must-be-in-bound-workspace";int fd=dc_project_open_relative(root,relative,0);if(fd<0)return NULL;
 struct stat st;char root_path[PATH_MAX];if(fstat(fd,&st)||st.st_size<=0||st.st_size>1048576||fcntl(root,F_GETPATH,root_path)<0){close(fd);return NULL;}
 char *bytes=malloc((size_t)st.st_size+1);if(!bytes){close(fd);return NULL;}size_t used=0;while(used<(size_t)st.st_size){ssize_t n=read(fd,bytes+used,(size_t)st.st_size-used);if(n<=0)break;used+=(size_t)n;}close(fd);
 bytes[used]=0;
 dc_static_config_error parse_error;J *plan=used==(size_t)st.st_size?dc_static_config_parse(bytes,used,&parse_error):NULL;
 *error="Compose requires a bounded static YAML/JSON object; includes and aliases are forbidden";
 if(!json_object_is_type(plan,json_type_object))goto fail;
 int ignored_name=get(plan,"name")!=NULL;json_object_object_del(plan,"name");
 /* Network rejection is a prerequisite, independent of missing private .env
  * values. Preserve the source line without retaining or logging those values. */
 J *networks=get(plan,"networks");
 if(json_object_is_type(networks,json_type_object)){
  json_object_object_foreach(networks,network,config){
   if(!name(network)){*error="invalid Compose network name";goto fail;}
   if(json_object_get_boolean(get(config,"external"))){
    size_t line=1,found=0;int section=0;
    for(const char *p=bytes;*p;){const char *end=strchr(p,'\n');size_t length=end?(size_t)(end-p):strlen(p);
     if(!strncmp(p,"networks:",9))section=1;
     else if(section&&length&&*p!=' '&&*p!='\t'&&*p!='#')section=0;
     const char *word=p;while(word<p+length&&(*word==' '||*word=='\t'))word++;
     if(section&&strlen(network)<length&&(size_t)(p+length-word)>strlen(network)&&!memcmp(word,network,strlen(network))&&word[strlen(network)]==':'){found=line;break;}
     if(!end)break;p=end+1;line++;
    }
    snprintf(compose_error,sizeof compose_error,"%s%sExternal network '%s' at line %zu is forbidden; configure declarative networks (声明式网络) in a future work package",ignored_name?compose_name_warning:"",ignored_name?"; ":"",network,found?found:1);
    *error=compose_error;goto fail;
   }
  }
 }
 J *env=compose_env(root,error);if(!env)goto fail;
 size_t expansion_budget=1048576;int expanded=compose_expand(plan,env,0,&expansion_budget,error);json_object_put(env);if(!expanded)goto fail;
 *error="Compose top-level key outside broker allowlist; include/extends/configs/secrets and external resources forbidden";
 json_object_object_foreach(plan,key,value){
  if(!strcmp(key,"services")||!strcmp(key,"version"))continue;
  /* Only project-scoped engine-managed resources. No external resources,
   * drivers/options, includes, secrets/files or caller project names. */
  if(strcmp(key,"volumes")&&strcmp(key,"networks"))goto fail;
  if(!json_object_is_type(value,json_type_object))goto fail;
  json_object_object_foreach(value,n,v){if(!name(n)||(v&&(!json_object_is_type(v,json_type_object)||json_object_object_length(v))))goto fail;}
 }
 J *services=get(plan,"services");if(!json_object_is_type(services,json_type_object)||!json_object_object_length(services))goto fail;
 json_object_object_foreach(services,service,v){
  if(!name(service)||!json_object_is_type(v,json_type_object))goto fail;
  json_object_object_foreach(v,key,value){
   if(!strcmp(key,"privileged")||!strcmp(key,"pid")||!strcmp(key,"network_mode")||!strcmp(key,"cap_add")||!strcmp(key,"devices")){*error="container-host-privilege-or-device-access-blocked";goto fail;}
   const char *allowed[]={"image","build","command","entrypoint","environment","ports","volumes","working_dir","restart","healthcheck","depends_on","hostname","networks","labels","expose","init","read_only","user"};int ok=0;
   for(size_t i=0;i<sizeof allowed/sizeof *allowed;i++)if(!strcmp(key,allowed[i]))ok=1;
   if(!ok){*error="compose-service-key-outside-broker-allowlist";goto fail;}
   if(!strcmp(key,"user")){
    char number[32];const char *u=str(value);
    if(json_object_is_type(value,json_type_int)){snprintf(number,sizeof number,"%lld",(long long)json_object_get_int64(value));u=number;}
    char *end=NULL;unsigned long uid=u?strtoul(u,&end,10):0;
    int numeric=u&&end!=u&&(!*end||*end==':');
    if(!u||(numeric&&uid==0)||!strcmp(u,"root")||!strncmp(u,"root:",5)){*error="explicit-container-root-user-blocked";goto fail;}
    if(u==number)json_object_object_add(v,"user",json_object_new_string(number));
   }
  }
  if(!str(get(v,"image"))&&!get(v,"build")){*error="broker-requires-image-or-workspace-build";goto fail;}
  if(!explicit_values(get(v,"environment"))){*error="Compose environment must contain explicit literal values; host environment inheritance forbidden";goto fail;}
  J *service_networks=get(v,"networks");if(service_networks){
   if(!json_object_is_type(service_networks,json_type_array)){*error="service networks must be project-scoped names";goto fail;}
   for(size_t i=0;i<json_object_array_length(service_networks);i++){
    const char *n=str(json_object_array_get_idx(service_networks,i));
    if(!name(n)||(!get(networks,n)&&strcmp(n,"default"))){*error="service network must be declared project-scoped network";goto fail;}
   }
  }
  if(!build_plan(root,v,root_path)){*error="build resolved path (解析后路径) context/dockerfile must be a no-follow workspace path; only literal build args allowed";goto fail;}
  if(!mounts(root,v,root_path)){*error="mount resolved path (解析后路径) must stay in bound workspace; create_host_path never permits outside paths";goto fail;}
 }
 if(ignored_name){J *warnings=json_object_new_array();json_object_array_add(warnings,json_object_new_string(compose_name_warning));json_object_object_add(plan,"x-dunlin-warnings",warnings);}
 if(!compose_escape(plan,0)){*error="could not encode literal Compose values";goto fail;}
 free(bytes);*error=NULL;return plan;
fail:free(bytes);json_object_put(plan);return NULL;
}
#endif
