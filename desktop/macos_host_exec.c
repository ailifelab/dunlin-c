#ifdef __APPLE__
#include "macos_host_exec.h"
#include "macos_docker_policy.h"
#include "macos_host_exec_policy.h"
#include "macos_discovery_process.h"
#include "authorization_v2.h"
#include "dunlin/compact/json.h"
#include "dunlin/content_hash.h"
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);if(!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static void text(J *o,const char *k,const char *s){json_object_object_add(o,k,json_object_new_string(s?s:""));}
static ah_status message(char **out,ah_status st,const char *s){*out=strdup(s);return *out?st:AH_FAILED;}
static const char missing[]="Signed host_exec broker unavailable. Reinstall the current Dunlin Copilot macOS app including Contents/Helpers/dunlin-docker-broker, then call capabilities again. For Docker, install/open Docker Desktop and enable its CLI tools. No shell or legacy-tool fallback.";
static int workspace(dc_host_exec_run *r){
 if(r->discovery->ordinary){
  int fd=dc_project_default_open(r->discovery->project);struct stat st;
  if(fd<0)return -1;
  if(fstat(fd,&st)||(r->inode&&((uint64_t)st.st_dev!=r->device||(uint64_t)st.st_ino!=r->inode))){
   close(fd);return -1;
  }
  r->device=st.st_dev;r->inode=st.st_ino;
  return fd;
 }
 int fd=open(r->root,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);struct stat st;if(fd<0||fstat(fd,&st)||(uint64_t)st.st_dev!=r->device||(uint64_t)st.st_ino!=r->inode){if(fd>=0)close(fd);return -1;}return fd;}
static int endpoint(dc_host_exec_run *,J *);
static J *prepare(dc_host_exec_run *r,J *args,const char **why){
 *why="host_exec accepts exactly program and literal argv. Remove extra fields including timeout_ms and cwd. For Docker call capabilities query docker.version then retry with only program and argv.";
 if(!json_object_is_type(args,json_type_object)||json_object_object_length(args)!=2||!str(args,"program")||!get(args,"argv"))return NULL;
 J *pin=dc_discovery_program(r->discovery,str(args,"program"),why);if(!pin)return NULL;
 int root=workspace(r);if(root<0){json_object_put(pin);*why="bound-workspace-identity-changed";return NULL;}
 J *plan=dc_host_action_plan(root,str(pin,"resolvedProgram"),get(args,"argv"),why);close(root);if(!plan){json_object_put(pin);return NULL;}
 if(dc_host_raw_container_cleanup(plan)){
  json_object_put(pin);json_object_put(plan);
  *why="Use dunlin-project for owned cleanup. Otherwise use docker_remove_stopped or image rm sha256:FULL_ID with individual approval. No bulk removal.";
  return NULL;
 }
 J *request=json_object_new_object();if(!request){json_object_put(pin);json_object_put(plan);return NULL;}
 text(request,"workspace",r->root);json_object_object_add(request,"device",json_object_new_uint64(r->device));json_object_object_add(request,"inode",json_object_new_uint64(r->inode));json_object_object_add(request,"identity",pin);json_object_object_add(request,"argv",json_object_get(get(args,"argv")));json_object_object_add(request,"plan",plan);
 if(!endpoint(r,request)){json_object_put(request);*why="Invalid explicit hostExecDockerHost configuration; fix settings.json, no fallback";return NULL;}
 if(r->discovery->ordinary&&(get(plan,"projectDocker")||get(plan,"compose"))){
  json_object_put(request);*why="Bind a workspace before using Compose or dunlin-project. For local images use docker_images then image rm sha256:FULL_ID.";return NULL;
 }
 if(get(plan,"localImage")&&(get(request,"dockerHost")||strcmp(str(pin,"path"),"/usr/local/bin/docker"))){
  json_object_put(request);*why="Local image deletion requires /usr/local/bin/docker without a host override";return NULL;
 }
 if(get(plan,"projectDocker")&&(get(request,"dockerHost")||strcmp(str(pin,"path"),"/usr/local/bin/docker"))){
  json_object_put(request);*why="dunlin-project requires local Docker Desktop without a host override";return NULL;
 }
 /* Jobs outlive the call and caller-owned JSON. Neither checked cache nor
  * worker input may retain mutable aliases into that borrowed object. */
 J *owned=NULL;if(json_object_deep_copy(request,&owned,NULL)||!owned){json_object_put(request);*why="host-plan-copy-unavailable";return NULL;}json_object_put(request);request=owned;
 /* Pin the first checked semantics for this turn. Rechecks cannot silently
  * approve a different compose body or executable under identical arguments. */
 char key[65];const char *raw=json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN);dc_sha256(raw,strlen(raw),key);
 if(!r->plans)r->plans=json_object_new_object();J *prior=get(r->plans,key);
 if(!r->plans||(prior&&!json_object_equal(prior,request))){json_object_put(request);*why="checked-host-plan-changed-request-again";return NULL;}
 if(!prior)json_object_object_add(r->plans,key,json_object_get(request));*why=NULL;return request;
}
static J *schema(void *ctx){dc_host_exec_run *r=ctx;J *all=r->base->schema(r->base->ctx);if(!all||!r->effects)return all;
 J *entry=json_tokener_parse("{\"type\":\"function\",\"function\":{\"name\":\"host_exec\",\"description\":\"Exactly two fields: program and argv. No timeout_ms, cwd or env. Use capabilities query program:NAME to locate installed CLIs. Execute a program discovered by capabilities in this session via the signed host broker. Use its absolute path and literal argv only, no shell/scripts. Fixed Docker observations such as network ls and bounded compose ps/logs/config run without approval. Assisted mode checks each resolved program and normalized argument list; full-access executes subject to hard refusals. Arbitrary subcommands, bounded workspace mounts/Compose config and derived project. Compose up starts detached and completes on return; read logs with compose logs without -f. Use logs --follow only when the user explicitly requests following; cancelling a follow retains unknown effect semantics. Returns job_id: job_status/job_output pagination and job_cancel use existing jobs. Docker Desktop: first call capabilities with query docker.version, then host_exec with program /usr/local/bin/docker. To stop without removing, use argv [compose,-f,ABSOLUTE_COMPOSE_PATH,stop,SERVICE]. Do not use down for stop-only. For a non-project unused local image, call docker_images then request argv [image,rm,sha256:FULL_ID] for one manual approval. For owned project removals use the following project commands. Broker argv [dunlin-project,containers] or [dunlin-project,images] lists this local Compose project even without its file. Use [dunlin-project,rm,FULL_CONTAINER_ID] for one stopped container or [dunlin-project,rmi,sha256:FULL_IMAGE_ID] for one unused project-built image. Read job_output and check exit_code. Use docker_compose_down only to tear down the whole deployment including its network. Never use shell, force, volumes or global prune for project cleanup.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"program\":{\"type\":\"string\"},\"argv\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"maxItems\":128}},\"required\":[\"program\",\"argv\"],\"additionalProperties\":false}}}");if(entry&&r->discovery->ordinary)text(get(entry,"function"),"description",
  "Local signed host broker, not SSH. Discover any installed CLI with capabilities query program:NAME. Use its returned absolute program and literal argv only. No shell, env, cwd or timeout fields. The default chat folder is the working directory. Read job_status and job_output. For a user-requested unused local image deletion, use program:docker then argv [image,rm,sha256:FULL_ID] from docker_images. Present candidates with names and sizes first. Submit one full ID per call. The user may confirm a checklist or change the request. Follow the latest selection only. No force or prune. For exited containers use docker_remove_stopped.");
 if(entry)json_object_array_add(all,entry);return all;
}
/* Observations expose only columns already shown by image ls. Never
 * authorize a general inspect template (configuration may hold secrets). */
static int image_columns(const char *fmt){
 if(!fmt||strlen(fmt)>128)return 0;
 int fields=0;
 while(*fmt){
  if(!strncmp(fmt,"{{.Repository}}",15))fmt+=15;
  else if(!strncmp(fmt,"{{.Tag}}",8))fmt+=8;
  else if(!strncmp(fmt,"{{.ID}}",7))fmt+=7;
  else return 0;
  fields++;
  if(!*fmt)break;
  if(*fmt!=' '&&*fmt!=':')return 0;
  fmt++;
 }
 return fields>0;
}
/* Parse only image list arguments. The caller separately checks the
 * optional reference against this workspace and rejects host overrides. */
static int image_options(J *words,size_t n,size_t i,const char **ref){
 int full=0,format=0;
 *ref=NULL;
 for(;i<n;i++){
  const char *s=json_object_get_string(json_object_array_get_idx(words,i));
  if(!s||!*s)return 0;
  if(!strcmp(s,"--no-trunc")){
   if(full++)return 0;
  }else if(!strcmp(s,"--format")||!strncmp(s,"--format=",9)){
   if(format++)return 0;
   const char *fmt=s[8]=='='?s+9:json_object_get_string(json_object_array_get_idx(words,++i));
   if(!image_columns(fmt))return 0;
  }else{
   if(*s=='-'||*ref)return 0;
   *ref=s;
  }
 }
 return 1;
}
static int image_metadata(J *words,size_t n,const char *first,const char *second){
 int image=!strcmp(first,"image"),container=!strcmp(first,"container");
 size_t i=image||container?2:1;
 if(strcmp(i==2?second:first,"inspect")||n!=i+3)return 0;
 const char *opt=json_object_get_string(json_object_array_get_idx(words,i));
 const char *fmt=json_object_get_string(json_object_array_get_idx(words,i+1));
 if(!opt||!fmt||(strcmp(opt,"--format")&&strcmp(opt,"-f")))return 0;
 if(strcmp(fmt,"{{.Id}}"))return 0;
 const char *target=json_object_get_string(json_object_array_get_idx(words,i+2));
 return target&&*target&&*target!='-'&&strlen(target)<=255&&
  strspn(target,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-")==strlen(target);
}
/* Only these fixed observations can run through the host broker without a
 * grant. Classify the checked, pinned plan, not the model's description. */
static int host_readonly(J *request){
 J *plan=get(request,"plan"),*pin=get(request,"identity"),*words=get(plan,"argv");
 const char *path=str(pin,"path"),*program=str(pin,"resolvedProgram");
 const char *leaf=program?strrchr(program,'/'):NULL;
 if(!path||strcmp(path,"/usr/local/bin/docker")||!leaf||strcmp(leaf+1,"docker")||
    !json_object_is_type(words,json_type_array))return 0;
 size_t n=json_object_array_length(words);
 const char *first=json_object_get_string(json_object_array_get_idx(words,0));
 const char *second=json_object_get_string(json_object_array_get_idx(words,1));
 const char *op=str(plan,"projectDocker");
 if(op)return !get(request,"dockerHost")&&(!strcmp(op,"containers")||!strcmp(op,"images"));
 if(!first)return 0;
 if(n==1)return !strcmp(first,"ps")||!strcmp(first,"images")||
   !strcmp(first,"version")||!strcmp(first,"--version");
 if(!second)return 0;
 if(!get(request,"dockerHost")&&image_metadata(words,n,first,second))return 1;
 const char *third=json_object_get_string(json_object_array_get_idx(words,2));
 const char *fourth=json_object_get_string(json_object_array_get_idx(words,3));
 /* Only literal filters for the project derived by the signed brokers.
  * Docker interprets network name filters as regular expressions. */
 int network=n==4&&!strcmp(first,"network")&&!strcmp(second,"ls");
 const char *ref=NULL;
 int image_name=(!strcmp(first,"images")||(!strcmp(first,"image")&&!strcmp(second,"ls")))&&
   image_options(words,n,!strcmp(first,"images")?1:2,&ref);
 if(image_name&&!ref)return !get(request,"dockerHost");
 int resources=!strcmp(first,"ps")||!strcmp(first,"images");
 if(!get(request,"dockerHost")&&get(request,"device")&&get(request,"inode")&&
    (image_name||(n==4&&(network||(resources&&(!strcmp(second,"-a")||!strcmp(second,"--all"))))&&
      third&&!strcmp(third,"--filter"))||
     (resources&&n==3&&!strcmp(second,"--filter")))){
  char input[128],digest[65],filter[96];
  snprintf(input,sizeof input,"%llu:%llu",(unsigned long long)json_object_get_uint64(get(request,"device")),
           (unsigned long long)json_object_get_uint64(get(request,"inode")));
  dc_sha256(input,strlen(input),digest);
  if(image_name){
   snprintf(filter,sizeof filter,"dunlin-%.32s-",digest);
   /* A simple local base image lookup is narrower than unfiltered
    * images. Keep reserved project names bound to the workspace. */
   if(ref&&*ref>='a'&&*ref<='z'&&strncmp(ref,"dunlin-",7)){
    size_t len=strspn(ref,"abcdefghijklmnopqrstuvwxyz0123456789_.-");
    if(len>128)return 0;
    if(!ref[len])return 1;
    if(ref[len]!=':'||!ref[len+1])return 0;
    const char *tag=ref+len+1;
    return strlen(tag)<=128&&strspn(tag,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")==strlen(tag);
   }
   if(ref&&!strncmp(ref,filter,strlen(filter))){
    const char *name=ref+strlen(filter);
    size_t len=strspn(name,"abcdefghijklmnopqrstuvwxyz0123456789_.-");
    return len&&len<=128&&(!name[len]||!strcmp(name+len,":latest"));
   }
  }
  if(!image_name){
   snprintf(filter,sizeof filter,"label=com.docker.compose.project=dunlin-%.32s",digest);
   const char *requested=n==4?fourth:third;
   if(!requested)return 0;
   if(!strcmp(requested,filter))return 1;
   if(!network)return 0;
   snprintf(filter,sizeof filter,"name=dunlin-%.32s_",digest);
   if(strncmp(requested,filter,strlen(filter)))return 0;
   const char *suffix=requested+strlen(filter);
   return *suffix&&strlen(suffix)<=128&&
     strspn(suffix,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==strlen(suffix);
  }
 }
 if((!strcmp(first,"ps")||!strcmp(first,"images"))&&n==2)
  return !strcmp(second,"-a")||!strcmp(second,"--all")||!strcmp(second,"-q")||
         !strcmp(second,"--quiet")||!strcmp(second,"-aq")||!strcmp(second,"-qa");
 if(!strcmp(first,"system")&&!strcmp(second,"df"))return n==2;
 if(!strcmp(second,"ls")&&(!strcmp(first,"container")||!strcmp(first,"image")||!strcmp(first,"volume")))
  return n==2||(n==3&&third&&(!strcmp(third,"-q")||!strcmp(third,"--quiet")||
      (strcmp(first,"volume")&&(!strcmp(third,"-a")||!strcmp(third,"--all")))));
 if(!strcmp(first,"network")&&!strcmp(second,"ls"))
  return n==2||(n==4&&third&&fourth&&!strcmp(third,"--format")&&!strcmp(fourth,"{{.Name}}"));
 if(!get(plan,"compose")||strcmp(first,"compose"))return 0;
 if(!strcmp(second,"config"))return n==2;
 if(!strcmp(second,"ps")){
  enum {all=1,quiet=2,full=4,json=8};
  unsigned seen=0;
  for(size_t i=2;i<n;i++){
   const char *arg=json_object_get_string(json_object_array_get_idx(words,i));
   unsigned flag;
   if(!arg)return 0;
   if(!strcmp(arg,"-a")||!strcmp(arg,"--all"))flag=all;
   else if(!strcmp(arg,"-q")||!strcmp(arg,"--quiet"))flag=quiet;
   else if(!strcmp(arg,"-aq")||!strcmp(arg,"-qa"))flag=all|quiet;
   else if(!strcmp(arg,"--no-trunc"))flag=full;
   else if(!strcmp(arg,"--format=json"))flag=json;
   else if(!strcmp(arg,"--format")&&i+1<n){
    const char *value=json_object_get_string(json_object_array_get_idx(words,++i));
    if(!value||strcmp(value,"json"))return 0;
    flag=json;
   }else return 0;
   if(seen&flag)return 0;
   seen|=flag;
  }
  return (seen&(quiet|json))!=(quiet|json);
 }
 return !strcmp(second,"logs")&&(n==2||(n==3&&third&&!strcmp(third,"--no-color")));
}
static ah_status check(void *ctx,const char *name,J *args,int *approval,int *effect,char *error,size_t cap){dc_host_exec_run *r=ctx;if(strcmp(name,"host_exec"))return r->base->check(r->base->ctx,name,args,approval,effect,error,cap);*approval=*effect=1;const char *why=NULL;J *request=r->effects?prepare(r,args,&why):NULL;if(!r->effects)why="host effects disabled by project policy";int ok=request!=NULL;if(ok&&host_readonly(request))*approval=*effect=0;json_object_put(request);if(!ok){snprintf(error,cap,"%s",why?why:"host-exec preparation unavailable");return why?AH_DENIED:AH_FAILED;}return AH_DONE;}
/* The caller has pinned the program, workspace and normalized compose body.
 * Never infer scope from the executable basename alone. */
static int host_scoped(J *request){
 J *pin=get(request,"identity"),*plan=get(request,"plan"),*words=get(plan,"argv");
 const char *path=str(pin,"path"),*program=str(pin,"resolvedProgram");
 if(!path||!program||!json_object_is_type(words,json_type_array)||get(request,"dockerHost"))return 0;
 size_t n=json_object_array_length(words);
 if(!strcmp(path,program)&&(!strcmp(path,"/bin/ls")||!strcmp(path,"/usr/bin/du")||
    !strcmp(path,"/bin/pwd")||!strcmp(path,"/usr/bin/uname"))){
  for(size_t i=0;i<n;i++){
   const char *word=json_object_get_string(json_object_array_get_idx(words,i));
   if(!word||!str(request,"workspace")||(*word!='-'&&strcmp(word,".")&&strcmp(word,str(request,"workspace")))||
      (*word=='-'&&strspn(word,"-alhsdFi")!=strlen(word)))return 0;
  }
  return 1;
 }
 if(strcmp(path,"/usr/local/bin/docker")||!strrchr(program,'/')||strcmp(strrchr(program,'/'),"/docker")||n<2)return 0;
 const char *first=json_object_get_string(json_object_array_get_idx(words,0));
 const char *sub=json_object_get_string(json_object_array_get_idx(words,1));
 const char *op=str(plan,"projectDocker");
 if(op)return !strcmp(op,"rm")||!strcmp(op,"rmi");
 if(!first||strcmp(first,"compose")||!sub)return 0;
 int stop=!strcmp(sub,"stop"),down=!strcmp(sub,"down")||stop;
 if(!down&&strcmp(sub,"up"))return 0;
 if(down&&!stop&&n!=2)return 0;
 /* Stop neither builds nor removes resources. Only literal service names
  * from this exact plan may follow it. Never authorize lifecycle hooks or
  * external provider commands via a stop request. */
 J *body=get(plan,"compose"),*services=get(body,"services");
 if(!json_object_is_type(body,json_type_object)||json_object_object_length(body)!=1||
    !json_object_is_type(services,json_type_object))return 0;
 if(stop||!down)for(size_t i=2;i<n;i++){
  const char *service=json_object_get_string(json_object_array_get_idx(words,i));
  if(!down&&service&&(!strcmp(service,"--build")||!strcmp(service,"-d")||
     !strcmp(service,"--detach")||!strcmp(service,"--no-build")))continue;
  if(!service||!*service||*service=='-'||strlen(service)>128||
     strspn(service,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")!=strlen(service)||
     !get(services,service))return 0;
 }
 int builds=0;
 json_object_object_foreach(services,service,config){
  (void)service;
  if(!json_object_is_type(config,json_type_object)||get(config,"container_name")||
     get(config,"provider")||get(config,"pre_stop"))return 0;
  if(get(config,"build"))builds=1;
 }
 char digest[65];
 if(!dc_docker_automatic_action(body,down,digest))return 0;
 if(!builds||stop)return 1;
 const char *checked=str(plan,"projectBuild");
 return !down&&checked&&!strcmp(checked,digest);
}
J *dc_host_exec_risk(dc_host_exec_run *r,J *args){
 const char *why=NULL;J *request=prepare(r,args,&why);
 J *a=json_object_new_object();text(a,"tool","host_exec");text(a,"workspace",r->root);
 const char *program=str(get(request,"identity"),"resolvedProgram");
 text(a,"target",program);
 J *argv=json_object_new_array();json_object_array_add(argv,json_object_new_string(program?program:""));
 J *words=get(get(request,"plan"),"argv");
 if(words)for(size_t i=0;i<json_object_array_length(words);i++)json_object_array_add(argv,json_object_get(json_object_array_get_idx(words,i)));
 json_object_object_add(a,"argv",argv);
 J *risk=get(get(request,"plan"),"localImage")?dc_authorization_scoped(a,"host-effect","manual-local-image"):
   host_scoped(request)?dc_authorization_scoped(a,"host-effect","scoped-host-command"):
   dc_authorization_risk(a,0,0,!request,host_readonly(request));
 json_object_put(a);json_object_put(request);return risk;
}
typedef struct {char broker[PATH_MAX],id[65],project[65];char *database,*home,*via;long long grant;unsigned timeout;int admitted,readonly;J *request;} host_job;
static void release(void *ctx){host_job *j=ctx;free(j->database);free(j->home);free(j->via);json_object_put(j->request);free(j);}
static int audit(sqlite3 *db,host_job *j,int finish,int exit_code,const char *digest,int limited){
 if(sqlite3_exec(db,"CREATE TABLE IF NOT EXISTS host_exec_audit(id TEXT PRIMARY KEY,project TEXT NOT NULL,workspace TEXT NOT NULL,program TEXT NOT NULL,resolution TEXT NOT NULL,argv TEXT NOT NULL,executed_argv TEXT NOT NULL,risk TEXT NOT NULL,via TEXT NOT NULL,grant_id INTEGER NOT NULL,state TEXT NOT NULL,exit_code INTEGER,output_sha256 TEXT,output_limited INTEGER,at INTEGER NOT NULL DEFAULT(unixepoch()))",NULL,NULL,NULL)!=SQLITE_OK)return 0;
 sqlite3_stmt *q=NULL;const char *sql;
 if(finish==2)sql="UPDATE host_exec_audit SET state='not_dispatched',exit_code=?2,output_sha256=?3,output_limited=?4 WHERE id=?1 AND state='admitted'";
 else if(finish)sql="UPDATE host_exec_audit SET state='returned',exit_code=?2,output_sha256=?3,output_limited=?4 WHERE id=?1 AND state='admitted'";
 /* A fresh store may never have created the approval audit table. */
 else if(j->readonly)sql="INSERT INTO host_exec_audit(id,project,workspace,program,resolution,argv,executed_argv,risk,via,grant_id,state) VALUES(?1,?2,?3,?4,?5,?6,?7,'readonly','host_policy',0,'admitted')";
 else sql="INSERT INTO host_exec_audit(id,project,workspace,program,resolution,argv,executed_argv,risk,via,grant_id,state) SELECT ?1,?2,?3,?4,?5,?6,?7,'host-effect',?8,?9,'admitted' WHERE EXISTS(SELECT 1 FROM grant_risk_v2 WHERE grant_id=?9 AND risk='host-effect')";
 if(sqlite3_prepare_v2(db,sql,-1,&q,NULL)!=SQLITE_OK)return 0;sqlite3_bind_text(q,1,j->id,-1,SQLITE_TRANSIENT);
 if(finish){sqlite3_bind_int(q,2,exit_code);sqlite3_bind_text(q,3,digest,-1,SQLITE_TRANSIENT);sqlite3_bind_int(q,4,limited);}else{
  J *pin=get(j->request,"identity"),*plan=get(j->request,"plan"),*actual=json_object_new_array();text(plan,"program",str(pin,"resolvedProgram"));
  json_object_array_add(actual,json_object_get(get(pin,"resolvedProgram")));
  J *args=get(plan,"argv");int compose=get(plan,"compose")!=NULL;
  if(compose){char project[48];snprintf(project,sizeof project,"dunlin-%.32s",j->project);const char *fixed[]={"compose","--env-file","/dev/null","--project-directory",str(j->request,"workspace"),"-p",project,"-f","-"};for(size_t i=0;i<sizeof fixed/sizeof *fixed;i++)json_object_array_add(actual,json_object_new_string(fixed[i]));}
  for(size_t i=compose?1:0;i<json_object_array_length(args);i++)json_object_array_add(actual,json_object_get(json_object_array_get_idx(args,i)));
  const char *values[]={j->project,str(j->request,"workspace"),str(pin,"resolvedProgram"),str(pin,"path"),json_object_to_json_string_ext(get(j->request,"argv"),JSON_C_TO_STRING_PLAIN),json_object_to_json_string_ext(actual,JSON_C_TO_STRING_PLAIN),j->via};
  for(int i=0;i<6;i++)sqlite3_bind_text(q,i+2,values[i],-1,SQLITE_TRANSIENT);
  if(!j->readonly){sqlite3_bind_text(q,8,j->via,-1,SQLITE_TRANSIENT);sqlite3_bind_int64(q,9,j->grant);}
  json_object_put(actual);
 }
 int ok=sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(db)==1;sqlite3_finalize(q);return ok;
}
typedef struct {const dl_job_worker *worker;unsigned char bytes[DC_HOST_OUTPUT_BYTES];size_t used;int limited;} relay;
static int cancelled(void *p){relay *r=p;return r->worker->cancelled(r->worker->user);}
static int output(void *p,const void *bytes,size_t n){relay *r=p;size_t take=n;if(take>sizeof r->bytes-r->used){take=sizeof r->bytes-r->used;r->limited=1;}memcpy(r->bytes+r->used,bytes,take);r->used+=take;return r->worker->output(r->worker->user,bytes,n);}
static dl_job_state execute(void *ctx,const dl_job_worker *worker,int *code){
 host_job *j=ctx;sqlite3 *db=NULL;*code=-1;
 if(sqlite3_open_v2(j->database,&db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_NOFOLLOW,NULL)!=SQLITE_OK){if(db)sqlite3_close(db);return DL_JOB_FAILED;}sqlite3_busy_timeout(db,3000);
 if(sqlite3_exec(db,"PRAGMA synchronous=FULL",NULL,NULL,NULL)!=SQLITE_OK||(!j->admitted&&!audit(db,j,0,0,NULL,0))){const char *why="host_exec audit unavailable; broker not dispatched";worker->output(worker->user,why,strlen(why));sqlite3_close(db);return DL_JOB_FAILED;}
 char path[PATH_MAX];if(!dc_docker_broker_path(path)||strcmp(path,j->broker)){char empty[65];dc_sha256("",0,empty);if(!audit(db,j,2,-1,empty,0))(void)audit(db,j,2,-1,empty,0);worker->output(worker->user,missing,strlen(missing));sqlite3_close(db);return DL_JOB_FAILED;}
 char home[PATH_MAX+8];snprintf(home,sizeof home,"HOME=%s",j->home);const char *env[]={home,"PATH=/usr/bin:/bin","LANG=C","LC_ALL=C",NULL},*argv[]={j->broker,"--host-exec",NULL};
 const char *input=json_object_to_json_string_ext(j->request,JSON_C_TO_STRING_PLAIN|JSON_C_TO_STRING_NOSLASHESCAPE);relay r={.worker=worker};dl_job_worker bounded={&r,cancelled,output};int truncated=0;
 /* Only the audit prefix is retained here. The job worker receives every byte,
  * including binary data or UTF-8 crossing the audit-prefix boundary. */
 int spawned=0;
 ah_status status=dc_discovery_process_observed(argv,env,-1,1,input,NULL,&bounded,DC_HOST_OUTPUT_BYTES,j->timeout,NULL,code,&truncated,&spawned);
 char digest[65];dc_sha256(r.bytes,r.used,digest);int finish=spawned?1:2;
 int saved=audit(db,j,finish,*code,digest,r.limited);
 if(!saved)saved=audit(db,j,finish,*code,digest,r.limited);
 sqlite3_close(db);
 /* Audit failure before spawn cannot make an external effect unknown. */
 if(!spawned)return status==AH_CANCELLED?DL_JOB_CANCELLED:DL_JOB_FAILED;
 if(!saved)return DL_JOB_UNKNOWN;if((status==AH_DONE||status==AH_EXEC_FAILED)&&*code>=0)return DL_JOB_COMPLETED;
 return status==AH_CANCELLED?DL_JOB_CANCELLED:status==AH_UNKNOWN||status==AH_READ_FAILED?DL_JOB_UNKNOWN:DL_JOB_FAILED;
}
static int endpoint(dc_host_exec_run *r,J *request){
 /* Explicit trusted per-identity setting, never process env or tool input. */
 int dir=open(r->turn->store->directory,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(dir<0)return 0;int fd=openat(dir,"settings.json",O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);close(dir);if(fd<0)return errno==ENOENT;
 struct stat st;char bytes[65537];ssize_t n=fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_size>65536?-1:read(fd,bytes,65536);close(fd);if(n<0)return 0;
 J *settings=dunlin_json_parse(bytes,(size_t)n),*value=get(settings,"hostExecDockerHost");const char *host=str(settings,"hostExecDockerHost");int ok=settings&&(!value||dc_host_docker_endpoint(host));if(value&&ok){text(request,"dockerHost",host);json_object_object_add(request,"dockerHostConfigured",json_object_new_boolean(1));}json_object_put(settings);return ok;
}
static ah_status call(void *ctx,const char *name,J *args,const ah_hooks *h,size_t cap,unsigned timeout,char **out){
 dc_host_exec_run *r=ctx;if(strcmp(name,"host_exec"))return r->base->call(r->base->ctx,name,args,h,cap,timeout,out);int approval,effect;char error[256];ah_status st=check(r,name,args,&approval,&effect,error,sizeof error);if(st!=AH_DONE)return message(out,st,error);
 if(approval&&!dc_exact_tool_approval(r->turn,name,args))return message(out,AH_DENIED,"Missing exact durable host_exec approval");
 if(h&&h->cancelled&&h->cancelled(h->user))return message(out,AH_CANCELLED,"host_exec cancelled before job submission");
 char broker[PATH_MAX];if(!dc_docker_broker_path(broker))return message(out,AH_TOOL_UNAVAILABLE,missing);
 if(!timeout||!cap)return message(out,AH_INVALID_ARGUMENTS,"Existing tool budget required");const char *why=NULL;J *request=prepare(r,args,&why);if(!request)return message(out,AH_DENIED,why);
 if(host_readonly(request)!=!approval){json_object_put(request);return message(out,AH_DENIED,"host_exec risk changed before dispatch");}
 
 if(get(get(request,"plan"),"localImage")){
  if(r->manual_image_grant<=0||r->manual_image_grant!=r->turn->grant){
   json_object_put(request);return message(out,AH_DENIED,"Individual human approval required for image removal");
  }
  r->manual_image_grant=0;
 }
 int project_hint=!get(request,"dockerHost")&&(get(get(request,"plan"),"compose")||get(get(request,"plan"),"projectDocker"));
 int automatic=approval&&dc_authorization_host_rule(r->turn->store,r->turn->grant,"scoped-host-command");
 if(automatic){
  if(!host_scoped(request)){json_object_put(request);return message(out,AH_DENIED,"Host scope changed before dispatch");}
  if(get(get(request,"plan"),"compose")){
   const char *home=getenv("HOME");char socket[PATH_MAX];struct stat st;
   int n=home?snprintf(socket,sizeof socket,"unix://%s/.docker/run/docker.sock",home):-1;
   if(n<0||n>=(int)sizeof socket||lstat(socket+7,&st)||!S_ISSOCK(st.st_mode)||st.st_uid!=geteuid()){
    json_object_put(request);return message(out,AH_DENIED,"Automatic Compose requires the local Docker Desktop socket");
   }
   text(request,"dockerHost",socket);
   json_object_object_add(request,"dockerHostConfigured",json_object_new_boolean(1));
  }
 }
 host_job *j=calloc(1,sizeof *j);if(!j){json_object_put(request);return AH_FAILED;}j->request=request;j->readonly=!approval;j->grant=approval?r->turn->grant:0;j->timeout=timeout;
 snprintf(j->broker,sizeof j->broker,"%s",broker);const char *database=sqlite3_db_filename(r->turn->store->db,"main"),*home=getenv("HOME");j->database=database?strdup(database):NULL;j->home=home?strdup(home):NULL;j->via=strdup((automatic||j->readonly)?"host_policy":r->permission_mode==DUNLIN_PERMISSION_FULL_ACCESS?"full_access":"manual");
 sqlite3_stmt *source=NULL;
 if(sqlite3_prepare_v2(r->turn->store->db,"SELECT via FROM grant_decision_audit WHERE grant_id=?",-1,&source,NULL)==SQLITE_OK){sqlite3_bind_int64(source,1,j->grant);if(sqlite3_step(source)==SQLITE_ROW){const char *via=(const char*)sqlite3_column_text(source,0);if(via&&(!strcmp(via,"manual")||!strcmp(via,"turn_class"))){free(j->via);j->via=strdup(via);}}}sqlite3_finalize(source);
 char id[768],project[128];int n=snprintf(id,sizeof id,"host-exec:v1:%s:%lld:%s",r->turn->run,r->turn->proposal,r->turn->call);if(n<0||n>=(int)sizeof id||!j->database||!j->home||!j->via){release(j);return AH_FAILED;}dc_sha256(id,(size_t)n,j->id);snprintf(project,sizeof project,"%llu:%llu",(unsigned long long)r->device,(unsigned long long)r->inode);dc_sha256(project,strlen(project),j->project);char job_id[65];memcpy(job_id,j->id,sizeof job_id);
 /* Admission is synchronous: a failed INSERT must return denied rather than
  * a submitted receipt for a worker that can never be dispatched. */
 sqlite3 *db=r->turn->store->db;
 if(!sqlite3_get_autocommit(db)||sqlite3_exec(db,"PRAGMA synchronous=FULL",NULL,NULL,NULL)!=SQLITE_OK||!audit(db,j,0,0,NULL,0)){release(j);return message(out,AH_DENIED,"host_exec audit unavailable; broker not dispatched");}
 j->admitted=1;
 dl_process_jobs *registry=dc_background_job_registry(r->turn->store->background_jobs);dl_job_status started=registry?dl_process_job_start(registry,r->turn->chat,j->id,execute,release,j):DL_JOB_INVALID;if(started!=DL_JOB_OK){char empty[65];dc_sha256("",0,empty);if(!audit(db,j,2,-1,empty,0))(void)audit(db,j,2,-1,empty,0);release(j);return message(out,AH_DENIED,"host_exec job not admitted; no automatic replay");}
 if(!approval&&h&&h->event){
  static const char observed[]="{\"tool\":\"host_exec\",\"via\":\"host_policy\",\"riskClass\":\"readonly\"}";
  h->event(h->user,"approval.readonly",observed,sizeof observed-1);
 }
 J *receipt=json_object_new_object();text(receipt,"job_id",job_id);text(receipt,"state","submitted");text(receipt,"outputTool","job_output");text(receipt,"riskClass",approval?"host-effect":"readonly");
 if(project_hint)text(receipt,"projectActions",
  "Verify job_status and job_output. Stop only: host_exec argv [compose,-f,ABS_PATH,stop,SERVICE]. "
  "For individual removal use host_exec argv [dunlin-project,containers] or [dunlin-project,images] for IDs, "
  "then [dunlin-project,rm,FULL_CONTAINER_ID] or [dunlin-project,rmi,sha256:FULL_IMAGE_ID]. "
  "Do not use compose rm, raw rm/rmi, names or force.");
 const char *raw=json_object_to_json_string_ext(receipt,JSON_C_TO_STRING_PLAIN);st=message(out,AH_DONE,raw);json_object_put(receipt);return st;
}
int dc_host_exec_tools(dc_host_exec_run *r,ah_tool_service *out){if(!r||!r->base||!r->turn||!r->discovery||!r->discovery->session||!r->root)return 0;*out=(ah_tool_service){r,schema,check,call};return 1;}
void dc_host_exec_close(dc_host_exec_run *r){if(r){json_object_put(r->plans);r->plans=NULL;}}
static int entropy(void *ctx,void *bytes,size_t n){dc_host_exec_run *r=ctx;return r->inner_effects&&r->inner_effects->fill_random&&r->inner_effects->fill_random(r->inner_effects->user,bytes,n);}
static ah_status effect(void *ctx,const ah_tool_service *tools,const char *id,const char *name,J *args,const ah_hooks *h,size_t cap,unsigned timeout,char **out){dc_host_exec_run *r=ctx;if(!strcmp(name,"host_exec"))return tools->call(tools->ctx,name,args,h,cap,timeout,out);return r->inner_effects->execute(r->inner_effects->user,tools,id,name,args,h,cap,timeout,out);}
ah_approved_effects_v1 dc_host_exec_effects(dc_host_exec_run *r,const ah_approved_effects_v1 *base){r->inner_effects=base;return (ah_approved_effects_v1){r,entropy,effect};}
#endif
