#ifdef __APPLE__
#include "docker_broker.h"
#include "authorization_v2.h"
#include "macos_docker_policy.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
#include "dunlin/compact/tools.h"
#include "../dunlin-compact/platform/clock.h"
#include <Security/Security.h>
#include <CoreFoundation/CoreFoundation.h>
#include <spawn.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>
#include <limits.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);if(!json_object_is_type(v,json_type_string))return NULL;const char *p=json_object_get_string(v);return p&&strlen(p)==(size_t)json_object_get_string_len(v)?p:NULL;}
static void text(J *o,const char *k,const char *v){json_object_object_add(o,k,json_object_new_string(v?v:""));}
static ah_status message(char **out,ah_status status,const char *why){*out=strdup(why);return *out?status:AH_FAILED;}
static const char app_invalid[]="Docker broker unavailable: the macOS application failed signature validation. If Xcode is building, wait for it to finish and launch the new build before retrying.";
static const char broker_missing[]="Docker broker unavailable: Contents/Helpers/dunlin-docker-broker is missing or has an unexpected path. Build or install the complete macOS app.";
static const char broker_invalid[]="Docker broker unavailable: the bundled helper failed signature or entitlement validation. Build or install the complete signed macOS app.";
static const char *authenticate(char path[PATH_MAX]){
 CFBundleRef bundle=CFBundleGetMainBundle();CFStringRef identifier=bundle?CFBundleGetIdentifier(bundle):NULL;
 if(!identifier||(!CFEqual(identifier,CFSTR("org.dunlin.desktop"))&&!CFEqual(identifier,CFSTR("org.dunlin.desktop.acceptance"))))return app_invalid;
 CFURLRef app=CFBundleCopyBundleURL(bundle);char app_path[PATH_MAX];
 int ok=app&&CFURLGetFileSystemRepresentation(app,true,(UInt8*)app_path,sizeof app_path);
 if(!ok){if(app)CFRelease(app);return app_invalid;}
 int n=snprintf(path,PATH_MAX,"%s/Contents/Helpers/dunlin-docker-broker",app_path);
 char resolved[PATH_MAX];
 if(n<=0||n>=PATH_MAX||!realpath(path,resolved)||strcmp(path,resolved)){CFRelease(app);return broker_missing;}

 SecStaticCodeRef code=NULL;
 ok=SecStaticCodeCreateWithPath(app,kSecCSDefaultFlags,&code)==errSecSuccess&&
    SecStaticCodeCheckValidity(code,kSecCSStrictValidate|kSecCSCheckNestedCode,NULL)==errSecSuccess;
 CFRelease(app);
 if(code)CFRelease(code);
 if(!ok)return app_invalid;

 code=NULL;
 CFURLRef url=CFURLCreateFromFileSystemRepresentation(NULL,(const UInt8*)path,strlen(path),false);
 SecRequirementRef requirement=NULL;
 ok=url&&SecStaticCodeCreateWithPath(url,kSecCSDefaultFlags,&code)==errSecSuccess&&
    SecRequirementCreateWithString(CFSTR("identifier \"org.dunlin.desktop.docker-broker\""),kSecCSDefaultFlags,&requirement)==errSecSuccess&&
    SecStaticCodeCheckValidity(code,kSecCSStrictValidate,requirement)==errSecSuccess;
 CFDictionaryRef info=NULL;
 if(ok){
  ok=SecCodeCopySigningInformation(code,kSecCSSigningInformation,&info)==errSecSuccess&&info;
  if(ok){
   CFDictionaryRef ent=CFDictionaryGetValue(info,kSecCodeInfoEntitlementsDict);
   if(ent&&CFDictionaryGetValue(ent,CFSTR("com.apple.security.app-sandbox"))==kCFBooleanTrue)ok=0;
  }
 }
 if(info)CFRelease(info);
 if(requirement)CFRelease(requirement);
 if(code)CFRelease(code);
 if(url)CFRelease(url);
 return ok?NULL:broker_invalid;
}
static int docker_audit(sqlite3 *db,const char *id,const char *project,const char *action,long long grant,int finish,int code,const char *hash){
 if(sqlite3_exec(db,"CREATE TABLE IF NOT EXISTS docker_broker_audit(id TEXT PRIMARY KEY,project TEXT NOT NULL,action TEXT NOT NULL,grant_id INTEGER NOT NULL,via TEXT NOT NULL,state TEXT NOT NULL,exit_code INTEGER,output_sha256 TEXT,at INTEGER NOT NULL DEFAULT(unixepoch()))",NULL,NULL,NULL)!=SQLITE_OK)return 0;
 /* Preserve both durable transitions without changing the legacy receipt or
  * the current-state table. Trigger failure aborts the same INSERT/UPDATE, so
  * admission cannot succeed without its audit event. sqlite3_changes reports
  * the outer row only and must still be exactly one. */
 if(sqlite3_exec(db,
  "CREATE TABLE IF NOT EXISTS docker_broker_audit_events("
  "id TEXT NOT NULL,event TEXT NOT NULL,project TEXT NOT NULL,action TEXT NOT NULL,"
  "grant_id INTEGER NOT NULL,via TEXT NOT NULL,exit_code INTEGER,output_sha256 TEXT,"
  "at INTEGER NOT NULL DEFAULT(unixepoch()),PRIMARY KEY(id,event));"
  "CREATE TRIGGER IF NOT EXISTS docker_broker_admission_event AFTER INSERT ON docker_broker_audit BEGIN "
  "INSERT INTO docker_broker_audit_events(id,event,project,action,grant_id,via) "
  "VALUES(NEW.id,NEW.state,NEW.project,NEW.action,NEW.grant_id,NEW.via); END;"
  "CREATE TRIGGER IF NOT EXISTS docker_broker_settlement_event AFTER UPDATE OF state ON docker_broker_audit "
  "WHEN OLD.state='admitted' AND NEW.state='returned' BEGIN "
  "INSERT INTO docker_broker_audit_events(id,event,project,action,grant_id,via,exit_code,output_sha256) "
  "VALUES(NEW.id,NEW.state,NEW.project,NEW.action,NEW.grant_id,NEW.via,NEW.exit_code,NEW.output_sha256); END;",
  NULL,NULL,NULL)!=SQLITE_OK)return 0;
 sqlite3_stmt *q=NULL;const char *sql=finish==2?"UPDATE docker_broker_audit SET state='not_dispatched',exit_code=?2,output_sha256=?3 WHERE id=?1 AND state='admitted'":finish?"UPDATE docker_broker_audit SET state='returned',exit_code=?2,output_sha256=?3 WHERE id=?1 AND state='admitted'":"INSERT INTO docker_broker_audit(id,project,action,grant_id,via,state) VALUES(?1,?2,?3,?4,COALESCE((SELECT via FROM grant_decision_audit WHERE grant_id=?4),'host_policy'),'admitted')";
 if(sqlite3_prepare_v2(db,sql,-1,&q,NULL)!=SQLITE_OK)return 0;sqlite3_bind_text(q,1,id,-1,SQLITE_TRANSIENT);
 if(finish){sqlite3_bind_int(q,2,code);sqlite3_bind_text(q,3,hash,-1,SQLITE_TRANSIENT);}else{sqlite3_bind_text(q,2,project,-1,SQLITE_TRANSIENT);sqlite3_bind_text(q,3,action,-1,SQLITE_TRANSIENT);sqlite3_bind_int64(q,4,grant);}
 int ok=sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(db)==1;sqlite3_finalize(q);return ok;
}
typedef struct {char broker[PATH_MAX],root[PATH_MAX],action[32],compose[PATH_MAX],id[65],project[65],auto_plan[65];char *database;uint64_t device,inode;long long grant;unsigned timeout;int admitted,spawned,exit_code;} docker_job;
static int record_start(sqlite3 *db,const docker_job *job){
 if(sqlite3_exec(db,"CREATE TABLE IF NOT EXISTS docker_automatic_plans(id TEXT PRIMARY KEY,digest TEXT NOT NULL);"
    "CREATE TRIGGER IF NOT EXISTS docker_plan_grant_deleted AFTER DELETE ON grant_records BEGIN "
    "DELETE FROM docker_automatic_plans WHERE id IN (SELECT id FROM docker_broker_audit WHERE grant_id=OLD.id); END;"
    "CREATE TRIGGER IF NOT EXISTS docker_plan_deleted AFTER DELETE ON docker_broker_audit BEGIN "
    "DELETE FROM docker_automatic_plans WHERE id=OLD.id; END;",NULL,NULL,NULL)!=SQLITE_OK)return 0;
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(db,"INSERT INTO docker_automatic_plans VALUES(?,?)",-1,&q,NULL)!=SQLITE_OK)return 0;
 sqlite3_bind_text(q,1,job->id,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,2,job->auto_plan,-1,SQLITE_TRANSIENT);
 int ok=sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);return ok;
}
static ah_status invoke(docker_job *job,const ah_hooks *hooks,size_t cap,char **out,const dl_job_worker *worker){
 *out=NULL;sqlite3 *db=NULL;int root=-1,ends[2]={-1,-1},input=-1,admission_ready=job->admitted;ah_status status=AH_FAILED;char *bytes=NULL;size_t used=0;
 job->spawned=0;job->exit_code=-1;
 if(sqlite3_open_v2(job->database,&db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_NOFOLLOW,NULL)!=SQLITE_OK)goto finish;sqlite3_busy_timeout(db,3000);
 if(sqlite3_exec(db,"PRAGMA synchronous=FULL",NULL,NULL,NULL)!=SQLITE_OK)goto finish;
 root=open(job->root,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);struct stat st;
 if(root<0||fstat(root,&st)||(uint64_t)st.st_dev!=job->device||(uint64_t)st.st_ino!=job->inode){status=message(out,AH_DENIED,"Docker workspace identity changed");goto finish;}
 if(!job->admitted&&!docker_audit(db,job->id,job->project,job->action,job->grant,0,0,NULL)){status=message(out,AH_DENIED,"Docker audit unavailable; invocation was not executed");goto finish;}
 admission_ready=1;
 if((hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))||(worker&&worker->cancelled(worker->user))){status=AH_CANCELLED;goto finish;}
 char checked[PATH_MAX];const char *problem=authenticate(checked);
 if(problem||strcmp(checked,job->broker)){status=message(out,AH_TOOL_UNAVAILABLE,problem?problem:broker_missing);goto finish;}
 bytes=calloc(cap+1,1);if(!bytes||pipe(ends))goto finish;input=open("/dev/null",O_RDONLY|O_CLOEXEC);if(input<0)goto finish;
 posix_spawn_file_actions_t actions;int error=posix_spawn_file_actions_init(&actions);if(error)goto finish;
 error=posix_spawn_file_actions_adddup2(&actions,input,0);
 if(!error)error=posix_spawn_file_actions_adddup2(&actions,ends[1],1);
 if(!error)error=posix_spawn_file_actions_adddup2(&actions,ends[1],2);
 posix_spawnattr_t attr;int attr_ready=posix_spawnattr_init(&attr)==0;
 if(!attr_ready)error=ENOMEM;
 if(!error)error=posix_spawnattr_setflags(&attr,POSIX_SPAWN_CLOEXEC_DEFAULT|POSIX_SPAWN_SETPGROUP);
 if(!error)error=posix_spawnattr_setpgroup(&attr,0);
 char device[32],inode[32];snprintf(device,sizeof device,"%llu",(unsigned long long)job->device);snprintf(inode,sizeof inode,"%llu",(unsigned long long)job->inode);
 char *argv[]={job->broker,job->root,job->action,job->compose,device,inode,job->auto_plan[0]?job->auto_plan:NULL,NULL};
 const char *home=getenv("HOME");char home_env[PATH_MAX+8];snprintf(home_env,sizeof home_env,"HOME=%s",home?home:"/var/empty");char *environment[]={"PATH=/usr/bin:/bin","LANG=C",home_env,NULL};
 uint64_t start=ah_os_now_ms(NULL);pid_t pid=-1;if(!error)error=posix_spawn(&pid,job->broker,&actions,&attr,argv,environment);
 posix_spawn_file_actions_destroy(&actions);if(attr_ready)posix_spawnattr_destroy(&attr);if(error)goto finish;
 job->spawned=1;
 close(ends[1]);ends[1]=-1;status=AH_DONE;int eof=0,code=0,reaped=0;
 if(fcntl(ends[0],F_SETFL,O_NONBLOCK)<0)status=AH_UNKNOWN;
 while(status==AH_DONE&&(!eof||!reaped)){
  if((hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))||(worker&&worker->cancelled(worker->user))){status=AH_UNKNOWN;break;}
  if(job->timeout&&ah_os_now_ms(NULL)-start>=job->timeout){status=AH_UNKNOWN;break;}
  struct pollfd fd={eof?-1:ends[0],POLLIN|POLLHUP,0};int ready=poll(&fd,1,20);if(ready<0&&errno!=EINTR){status=AH_UNKNOWN;break;}
  if(!eof){char block[8192];ssize_t got;
   while((got=read(ends[0],block,sizeof block))>0){size_t n=(size_t)got;if(n>cap-used)n=cap-used;memcpy(bytes+used,block,n);used+=n;
    if((worker&&(!worker->output(worker->user,block,(size_t)got)||worker->cancelled(worker->user)))||
       (hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))||(job->timeout&&ah_os_now_ms(NULL)-start>=job->timeout)){status=AH_UNKNOWN;break;}}
   if(status!=AH_DONE)break;if(!got)eof=1;else if(errno!=EAGAIN&&errno!=EINTR){status=AH_UNKNOWN;break;}
  }
  if(!reaped){pid_t child=waitpid(pid,&code,WNOHANG);if(child==pid)reaped=1;else if(child<0&&errno!=EINTR){status=AH_UNKNOWN;break;}}
 }
 if(status!=AH_DONE)kill(-pid,SIGKILL);
 if(!reaped){pid_t child;do{child=waitpid(pid,&code,0);}while(child<0&&errno==EINTR);reaped=child==pid;}
 int exit_code=reaped&&WIFEXITED(code)?WEXITSTATUS(code):-1;
 job->exit_code=exit_code;
 char digest[65];dc_sha256(bytes,used,digest);
 int saved=docker_audit(db,job->id,job->project,job->action,job->grant,1,exit_code,digest);
 if(!saved)saved=docker_audit(db,job->id,job->project,job->action,job->grant,1,exit_code,digest);
 /* Only a settled, successful automatic start can authorize a later down.
  * A missing digest simply keeps the later operation interactive. */
 if(saved&&status==AH_DONE&&exit_code==0&&job->auto_plan[0]&&!strcmp(job->action,"docker_compose_up"))
  (void)record_start(db,job);
 if(!saved){status=message(out,AH_UNKNOWN,"Docker returned but audit settlement failed; do not replay");goto finish;}
 if(status==AH_DONE&&exit_code<0)status=AH_UNKNOWN;
 if(status==AH_DONE&&exit_code)status=AH_EXEC_FAILED;
 if(status==AH_DONE||status==AH_EXEC_FAILED){
  if(!ah_utf8_text(bytes,used)){status=AH_EXEC_FAILED;goto finish;}
  J *receipt=json_object_new_object();text(receipt,"project",job->project);text(receipt,"action",job->action);text(receipt,"output",bytes);text(receipt,"outputSha256",digest);json_object_object_add(receipt,"exit_code",json_object_new_int(exit_code));json_object_object_add(receipt,"outputLimitReached",json_object_new_boolean(used==cap));
  if(!strcmp(job->action,"docker_compose_ps")){
   text(receipt,"projectActions",
        "For stop or removal call capabilities query docker.version then host_exec with exactly two fields: program /usr/local/bin/docker and argv. Omit timeout_ms, cwd and env. "
        "Stop only: argv [compose,-f,ABSOLUTE_COMPOSE_PATH,stop,SERVICE]. "
        "Individual cleanup: use [dunlin-project,containers] or [dunlin-project,images] for full IDs then "
        "[dunlin-project,rm,FULL_CONTAINER_ID] or [dunlin-project,rmi,sha256:FULL_IMAGE_ID]. "
        "Never use raw rm/rmi or names. Verify job_status and job_output.");
   const char *extended=json_object_to_json_string_ext(receipt,JSON_C_TO_STRING_PLAIN);
   if(!extended||strlen(extended)>cap)json_object_object_del(receipt,"projectActions");
  }
  const char *raw=json_object_to_json_string_ext(receipt,JSON_C_TO_STRING_PLAIN);if(!raw||strlen(raw)>cap)status=AH_EXEC_FAILED;else *out=strdup(raw);json_object_put(receipt);
 }
finish:
 if(db&&admission_ready&&!job->spawned){char empty[65];dc_sha256("",0,empty);if(!docker_audit(db,job->id,job->project,job->action,job->grant,2,-1,empty))(void)docker_audit(db,job->id,job->project,job->action,job->grant,2,-1,empty);}
 if(root>=0)close(root);if(input>=0)close(input);if(ends[0]>=0)close(ends[0]);if(ends[1]>=0)close(ends[1]);if(db)sqlite3_close(db);free(bytes);if(!*out)*out=strdup(status==AH_UNKNOWN?"Docker result unknown; inspect the job/project before retrying. Cancellation does not undo engine effects.":"Docker broker invocation unavailable");return status;
}
static dl_job_state execute(void *context,const dl_job_worker *worker,int *code){docker_job *job=context;char *out=NULL;ah_status status=invoke(job,NULL,65536,&out,worker);*code=job->exit_code;free(out);return (status==AH_DONE||status==AH_EXEC_FAILED)&&*code>=0?DL_JOB_COMPLETED:status==AH_UNKNOWN&&job->spawned?DL_JOB_UNKNOWN:DL_JOB_FAILED;}
static void release(void *p){docker_job *job=p;free(job->database);free(job);}
static J *schemas(void *p){
 dc_docker_tool_run *run=p;J *array=run->base->schema(run->base->ctx);if(!array)return NULL;
 const char *names[]={"docker_compose_up","docker_compose_down","docker_compose_ps","docker_compose_logs","docker_ps","docker_images","docker_version","docker_remove_stopped"};
 for(size_t i=0;i<sizeof names/sizeof names[0];i++){
  int action=dc_docker_action(names[i]);
  if(run->system_only&&action!=DC_DOCKER_LIST&&action!=6&&action!=DC_DOCKER_REMOVE_STOPPED)continue;
  if(!run->effects&&dc_docker_effect(names[i]))continue;J *entry=json_object_new_object(),*fn=json_object_new_object(),*par=json_object_new_object(),*props=json_object_new_object(),*required=json_object_new_array();
  text(entry,"type","function");text(fn,"name",names[i]);text(fn,"description",action==6?"List local Docker Desktop images with full sha256 IDs and tags, not usage. Check references before deletion.":action==DC_DOCKER_LIST?
      "List ALL local Docker Desktop containers, including exited ones. Pass {}. Full IDs, names, images, state, status and creation time only. No shell or workspace needed.":
      action==DC_DOCKER_REMOVE_STOPPED?
      "Remove ONE exited local container only after individual user approval. Use exact container_id (64 lowercase hex) and name from docker_ps. No force or volumes. Prefer project-scoped cleanup for workspace deployments.":
      i==0?"Start a bounded workspace Compose project using the signed Docker broker. Returns existing job ID; inspect job_status/job_output; cancel through job_cancel. No shell, arbitrary flags or external mounts.":i==1?"Stop and remove this workspace Compose deployment, retaining volumes and images. For stopped leftovers or unused project-built images see host_exec dunlin-project.":i==2?"List this Compose project including stopped containers. Use this to verify stop without removal. For host_exec use capabilities query docker.version first.":i==3?"Read bounded Compose logs through the signed broker. Returns a job ID; paginate with job_output byte cursors.":"Narrow signed host Docker broker action, bound to the workspace-derived project; no arbitrary Docker subcommands or options.");
  if(i<4){json_object_object_add(props,"compose_file",json_tokener_parse("{\"type\":\"string\",\"description\":\"Absolute path of an existing Compose file inside the workspace; workspace .env variables and literal defaults supported; no symlinks/includes/external networks.\"}"));json_object_array_add(required,json_object_new_string("compose_file"));}
  if(action==DC_DOCKER_REMOVE_STOPPED){
   json_object_object_add(props,"container_id",json_tokener_parse("{\"type\":\"string\",\"pattern\":\"^[0-9a-f]{64}$\"}"));
   json_object_object_add(props,"name",json_tokener_parse("{\"type\":\"string\"}"));
   json_object_array_add(required,json_object_new_string("container_id"));
   json_object_array_add(required,json_object_new_string("name"));
  }
  text(par,"type","object");json_object_object_add(par,"properties",props);json_object_object_add(par,"required",required);json_object_object_add(par,"additionalProperties",json_object_new_boolean(0));json_object_object_add(fn,"parameters",par);json_object_object_add(entry,"function",fn);json_object_array_add(array,entry);
 }return array;
}
static const char *compose_path(const dc_docker_tool_run *run,J *args){
 const char *path=str(args,"compose_file");
 if(!path||*path!='/')return path;
 if(!run||!run->root)return NULL;
 size_t n=strlen(run->root);
 return !strncmp(path,run->root,n)&&path[n]=='/'?path+n+1:NULL;
}
static ah_status check(void *p,const char *name,J *args,int *approval,int *effect,char *error,size_t cap){
 dc_docker_tool_run *run=p;int action=dc_docker_action(name);if(!action)return run->base->check(run->base->ctx,name,args,approval,effect,error,cap);
 *approval=*effect=dc_docker_effect(name);
 const char *why=NULL;
 if(run->system_only&&action!=DC_DOCKER_LIST&&action!=6&&action!=DC_DOCKER_REMOVE_STOPPED)why="This Docker action requires a bound workspace";
 else if(action==DC_DOCKER_REMOVE_STOPPED){
  if(!run->effects||!json_object_is_type(args,json_type_object)||json_object_object_length(args)!=2||
     !dc_docker_container_target(str(args,"container_id"),str(args,"name")))
   why="Removal requires effects enabled and exactly one full container_id and name from docker_ps";
 }
 else if(!json_object_is_type(args,json_type_object)||json_object_object_length(args)!=(action<=4?1:0)||(action<=4&&!compose_path(run,args)))why="Docker broker accepts only its named tool and compose_file; arbitrary flags/subcommands/project names are rejected";
 else if(*effect&&!run->effects)why="Docker effects disabled by project policy";
 if(!why&&action<=4){int root=open(run->root,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);J *plan=root<0?NULL:dc_docker_compose_plan(root,compose_path(run,args),&why);if(root>=0)close(root);if(!plan&&!why)why="Docker workspace unavailable";json_object_put(plan);}
 if(why){snprintf(error,cap,"%s",why);return AH_DENIED;}return AH_DONE;
}
/* A fresh down is scoped by the current project and plan. Never let an
 * earlier unresolved admission turn into an automatic retry. */
static int settled_project(const dc_docker_tool_run *run){
 if(!run->turn||!run->turn->store||!run->turn->chat)return 0;
 char key[128],project[65];
 snprintf(key,sizeof key,"%llu:%llu",(unsigned long long)run->device,(unsigned long long)run->inode);
 dc_sha256(key,strlen(key),project);
 sqlite3 *db=run->turn->store->db;
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(db,"SELECT count(*) FROM sqlite_master WHERE name='docker_broker_audit'",-1,&q,NULL)!=SQLITE_OK)return 0;
 int absent=sqlite3_step(q)==SQLITE_ROW&&!sqlite3_column_int(q,0);
 sqlite3_finalize(q);
 if(absent)return 1;
 if(sqlite3_prepare_v2(db,"SELECT 1 FROM docker_broker_audit WHERE project=?1 AND state='admitted' "
    "AND action IN ('docker_compose_up','docker_compose_down') LIMIT 1",-1,&q,NULL)!=SQLITE_OK)return 0;
 int ok=sqlite3_bind_text(q,1,project,-1,SQLITE_TRANSIENT)==SQLITE_OK&&sqlite3_step(q)==SQLITE_DONE;
 sqlite3_finalize(q);return ok;
}
J *dc_docker_compose_risk(dc_docker_tool_run *run,const char *name,J *args){
 if(!name||!dc_docker_effect(name)||dc_docker_action(name)>2)return NULL;
 const char *compose=compose_path(run,args);
 if(!run||!run->effects||!compose||json_object_object_length(args)!=1)return NULL;
 int root=open(run->root,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(root<0)return NULL;
 struct stat identity;const char *why=NULL;
 J *plan=!fstat(root,&identity)&&(uint64_t)identity.st_dev==run->device&&(uint64_t)identity.st_ino==run->inode?
    dc_docker_compose_plan(root,compose,&why):NULL;
 close(root);
 char digest[65];int confined=dc_docker_automatic_action(plan,!strcmp(name,"docker_compose_down"),digest);json_object_put(plan);
 if(!confined||(!strcmp(name,"docker_compose_down")&&!settled_project(run)))return NULL;
 J *action=json_object_new_object();if(!action)return NULL;
 text(action,"tool",name);text(action,"workspace",run->root);text(action,"path",compose);text(action,"target",digest);
 J *risk=dc_authorization_scoped(action,"workspace-container",DC_DOCKER_AUTOMATIC_RULE);
 json_object_put(action);return risk;
}
static ah_status call(void *p,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 dc_docker_tool_run *run=p;int action=dc_docker_action(name);if(!action)return run->base->call(run->base->ctx,name,args,hooks,cap,timeout,out);
 int approval=0,effect=0;char error[256];ah_status status=check(p,name,args,&approval,&effect,error,sizeof error);if(status!=AH_DONE)return message(out,status,error);
 if(action==DC_DOCKER_REMOVE_STOPPED){
  if(run->manual_removal_grant<=0||run->manual_removal_grant!=run->turn->grant)
   return message(out,AH_DENIED,"Container removal requires individual human approval");
  run->manual_removal_grant=0;
 }
 if(effect&&!dc_exact_tool_approval(run->turn,name,args))return message(out,AH_DENIED,"Missing exact durable Docker action approval");
 char broker[PATH_MAX];const char *problem=authenticate(broker);if(problem)return message(out,AH_TOOL_UNAVAILABLE,problem);
 if(!cap||cap>16*1024*1024||!timeout)return message(out,AH_INVALID_ARGUMENTS,"Invalid existing tool budget");
 docker_job *job=calloc(1,sizeof *job);if(!job)return AH_FAILED;
 snprintf(job->broker,sizeof job->broker,"%s",broker);snprintf(job->root,sizeof job->root,"%s",run->root);snprintf(job->action,sizeof job->action,"%s",name);snprintf(job->compose,sizeof job->compose,"%s",action<=4?compose_path(run,args):"-");job->device=run->device;job->inode=run->inode;job->timeout=timeout;job->grant=effect?run->turn->grant:0;
 if(action==DC_DOCKER_REMOVE_STOPPED)
  snprintf(job->compose,sizeof job->compose,"%s:%s",str(args,"container_id"),str(args,"name"));
 if(effect&&job->grant>0&&job->grant==run->auto_grant){
  if(!run->auto_plan[0]||!dc_authorization_host_rule(run->turn->store,job->grant,DC_DOCKER_AUTOMATIC_RULE)){release(job);return message(out,AH_DENIED,"Missing exact automatic Compose plan");}
  memcpy(job->auto_plan,run->auto_plan,sizeof job->auto_plan);
 }
 const char *database=sqlite3_db_filename(run->turn->store->db,"main");job->database=database?strdup(database):NULL;
 char id[512];int n=snprintf(id,sizeof id,"docker:%s:%lld:%s",run->turn->run,run->turn->proposal,run->turn->call);if(!job->database||n<=0||n>=(int)sizeof id){release(job);return AH_FAILED;}dc_sha256(id,(size_t)n,job->id);snprintf(id,sizeof id,"%llu:%llu",(unsigned long long)run->device,(unsigned long long)run->inode);dc_sha256(id,strlen(id),job->project);
 if(action==2&&job->auto_plan[0]){
  /* Recheck unresolved effects, under the same writer lock as admission. */
  sqlite3 *db=run->turn->store->db;
  if(!sqlite3_get_autocommit(db)||sqlite3_exec(db,"PRAGMA synchronous=FULL; BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK){
   release(job);return message(out,AH_DENIED,"Compose audit unavailable");
  }
  if(!settled_project(run)||
     !docker_audit(db,job->id,job->project,job->action,job->grant,0,0,NULL)||
     sqlite3_exec(db,"COMMIT",NULL,NULL,NULL)!=SQLITE_OK){
   sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);
   release(job);return message(out,AH_DENIED,"Compose ownership or audit changed; request again");
  }
  job->admitted=1;
 }
 if(action==1||action==4){
  sqlite3 *db=run->turn->store->db;
  if(!sqlite3_get_autocommit(db)||sqlite3_exec(db,"PRAGMA synchronous=FULL",NULL,NULL,NULL)!=SQLITE_OK||!docker_audit(db,job->id,job->project,job->action,job->grant,0,0,NULL)){release(job);return message(out,AH_DENIED,"Docker audit unavailable; invocation was not executed");}
  job->admitted=1;
  dl_process_jobs *registry=dc_background_job_registry(run->turn->store->background_jobs);dl_job_status started=registry?dl_process_job_start(registry,run->turn->chat,job->id,execute,release,job):DL_JOB_INVALID;
  if(started!=DL_JOB_OK){char empty[65];dc_sha256("",0,empty);if(!docker_audit(db,job->id,job->project,job->action,job->grant,2,-1,empty))(void)docker_audit(db,job->id,job->project,job->action,job->grant,2,-1,empty);release(job);return message(out,AH_DENIED,"Docker job not admitted; no automatic replay");}
  J *r=json_object_new_object();/* worker may already have released job */
  char digest[65];
  n=snprintf(id,sizeof id,"docker:%s:%lld:%s",run->turn->run,run->turn->proposal,run->turn->call);dc_sha256(id,(size_t)n,digest);
  text(r,"job_id",digest);text(r,"state","submitted");text(r,"outputTool","job_output");const char *raw=json_object_to_json_string_ext(r,JSON_C_TO_STRING_PLAIN);status=message(out,AH_DONE,raw);json_object_put(r);return status;
 }
 status=invoke(job,hooks,cap,out,NULL);release(job);return status;
}
int dc_docker_tools(dc_docker_tool_run *run,ah_tool_service *out){if(!run||!out||!run->base||!run->turn||!run->root||!run->root[0])return 0;*out=(ah_tool_service){run,schemas,check,call};return 1;}

int dc_docker_broker_path(char path[4096]){return !authenticate(path);}

/* Fixed discovery is separate from legacy Docker effect/job/audit routing. */
#include "macos_discovery.h"
#include "macos_discovery_process.h"
ah_status dc_docker_discovery_probe(const dc_discovery_probe *probe,const ah_hooks *h,size_t cap,unsigned timeout,char **out){
 if(!probe||dc_discovery_probe_find(probe->id)!=probe||!probe->broker)return AH_INVALID_ARGUMENTS;
 char path[PATH_MAX];const char *problem=authenticate(path);if(problem)return message(out,AH_TOOL_UNAVAILABLE,problem);
 const char *argv[]={path,"--discovery-probe",probe->id,NULL};
 const char *home=getenv("HOME");char home_env[PATH_MAX+8];snprintf(home_env,sizeof home_env,"HOME=%s",home?home:"/var/empty");
 const char *env[]={home_env,"PATH=/usr/bin:/bin","LANG=C","LC_ALL=C",NULL};int code=-1,truncated=0;
 char *raw=NULL;size_t window=cap>1024?(cap-512)/6:128;
 ah_status status=dc_discovery_process(argv,env,-1,1,NULL,h,NULL,window,timeout,&raw,&code,&truncated);
 J *receipt=json_object_new_object();text(receipt,"output",raw);json_object_object_add(receipt,"exit_code",json_object_new_int(code));json_object_object_add(receipt,"outputLimitReached",json_object_new_boolean(truncated));
 const char *encoded=json_object_to_json_string_ext(receipt,JSON_C_TO_STRING_PLAIN);*out=encoded?strdup(encoded):NULL;free(raw);json_object_put(receipt);return *out?status:AH_FAILED;
}
#endif
