#ifdef __APPLE__
#include "ssh_broker.h"
#include "../dunlin-compact/platform/destructive_guard.h"
#include "authorization_v2.h"
#include "project_files.h"
#include "dunlin/compact/readonly_command.h"
#include "remote_hosts.h"
#include "remote_ssh.h"
#include "docker_broker.h"
#include "macos_discovery_process.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);if(!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static void text(J *o,const char *k,const char *v){json_object_object_add(o,k,json_object_new_string(v?v:""));}
static ah_status error(char **out,ah_status status,const char *s){*out=strdup(s);return *out?status:AH_FAILED;}
int dc_ssh_broker_path(char path[4096]){
 CFBundleRef bundle=CFBundleGetMainBundle();CFStringRef id=bundle?CFBundleGetIdentifier(bundle):NULL;
 if(!id||(!CFEqual(id,CFSTR("org.dunlin.desktop"))&&!CFEqual(id,CFSTR("org.dunlin.desktop.acceptance"))))return 0;
 CFURLRef app=CFBundleCopyBundleURL(bundle);SecStaticCodeRef code=NULL;int ok=app&&SecStaticCodeCreateWithPath(app,kSecCSDefaultFlags,&code)==errSecSuccess&&SecStaticCodeCheckValidity(code,kSecCSStrictValidate|kSecCSCheckNestedCode,NULL)==errSecSuccess;
 if(code)CFRelease(code);code=NULL;char root[PATH_MAX];ok=ok&&CFURLGetFileSystemRepresentation(app,true,(UInt8 *)root,sizeof root);if(app)CFRelease(app);if(!ok)return 0;
 int n=snprintf(path,4096,"%s/Contents/Helpers/dunlin-ssh-broker",root);if(n<0||n>=4096)return 0;char resolved[PATH_MAX];if(!realpath(path,resolved)||strcmp(path,resolved))return 0;
 CFURLRef url=CFURLCreateFromFileSystemRepresentation(NULL,(const UInt8 *)path,strlen(path),false);SecRequirementRef requirement=NULL;
 ok=url&&SecStaticCodeCreateWithPath(url,kSecCSDefaultFlags,&code)==errSecSuccess&&SecRequirementCreateWithString(CFSTR("identifier \"org.dunlin.desktop.ssh-broker\""),kSecCSDefaultFlags,&requirement)==errSecSuccess&&SecStaticCodeCheckValidity(code,kSecCSStrictValidate,requirement)==errSecSuccess;
 CFDictionaryRef info=NULL;if(ok){ok=SecCodeCopySigningInformation(code,kSecCSSigningInformation,&info)==errSecSuccess;if(ok){CFDictionaryRef ent=CFDictionaryGetValue(info,kSecCodeInfoEntitlementsDict);if(ent&&CFDictionaryGetCount(ent))ok=0;}}
 if(info)CFRelease(info);if(requirement)CFRelease(requirement);if(code)CFRelease(code);if(url)CFRelease(url);return ok;
}
typedef struct {char broker[PATH_MAX],root[PATH_MAX],id[65];char *database,*input;unsigned char *payload;size_t length;uint64_t device,inode;unsigned timeout;} ssh_job;
static void release(void *p){ssh_job *job=p;free(job->database);free(job->input);free(job->payload);free(job);}
typedef struct {const dl_job_worker *worker;char *bytes;size_t used;} capture;
static int output(void *p,const void *bytes,size_t n){capture *c=p;if(n>DL_JOB_SPOOL_LIMIT_BYTES-c->used)return 0;memcpy(c->bytes+c->used,bytes,n);c->used+=n;return c->worker->output(c->worker->user,bytes,n);}
static int cancelled(void *p){capture *c=p;return c->worker->cancelled(c->worker->user);}
static dl_job_state execute(void *p,const dl_job_worker *worker,int *exit_code){
 ssh_job *job=p;*exit_code=-1;sqlite3 *db=NULL;int root=-1,spawned=0,code=-1,truncated=0;capture bytes={worker,NULL,0};dl_job_state state=DL_JOB_FAILED;
 if(sqlite3_open_v2(job->database,&db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_NOFOLLOW,NULL)!=SQLITE_OK)goto finish;
 sqlite3_busy_timeout(db,3000);if(sqlite3_exec(db,"PRAGMA synchronous=FULL",NULL,NULL,NULL)!=SQLITE_OK)goto finish;
 root=open(job->root,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);struct stat st;char path[PATH_MAX];
 if(root<0||fstat(root,&st)||(uint64_t)st.st_dev!=job->device||(uint64_t)st.st_ino!=job->inode||!dc_ssh_broker_path(path)||strcmp(path,job->broker))goto finish;
 bytes.bytes=malloc(DL_JOB_SPOOL_LIMIT_BYTES);if(!bytes.bytes)goto finish;
 const char *argv[]={job->broker,job->database,job->id,job->root,NULL};const char *env[]={"PATH=/usr/bin:/bin","LANG=C","LC_ALL=C",NULL};
 dl_job_worker observed=*worker;observed.user=&bytes;observed.output=output;observed.cancelled=cancelled;
 (void)dc_discovery_process_payload(argv,env,root,1,job->input,job->payload,job->length,NULL,&observed,DL_JOB_SPOOL_LIMIT_BYTES,job->timeout,NULL,&code,&truncated,&spawned);
 /* The helper settles after its owned SSH waitpid. Compare exact delivered raw
  * output before accepting that durable result; cancellation is never rollback. */
 if(spawned){
  state=DL_JOB_UNKNOWN;char hash[65];dc_sha256(bytes.bytes,bytes.used,hash);sqlite3_stmt *q=NULL;
  if(sqlite3_prepare_v2(db,"SELECT state,ssh_spawned,exit_code,output_sha256 FROM ssh_broker_audit WHERE id=?",-1,&q,NULL)==SQLITE_OK){
   sqlite3_bind_text(q,1,job->id,-1,SQLITE_TRANSIENT);
   if(sqlite3_step(q)==SQLITE_ROW){const char *settled=(const char *)sqlite3_column_text(q,0),*digest=(const char *)sqlite3_column_text(q,3);int inner=sqlite3_column_int(q,1),remote=sqlite3_column_int(q,2);
    if(settled&&!strcmp(settled,"not_dispatched")&&!inner)state=DL_JOB_FAILED;
    else if(settled&&!strcmp(settled,"admitted")&&code==126)state=DL_JOB_FAILED;
    else if(settled&&!strcmp(settled,"returned")&&inner&&remote>=0&&remote<255&&digest&&!strcmp(digest,hash)&&!truncated){state=DL_JOB_COMPLETED;*exit_code=remote;}
   }
  }sqlite3_finalize(q);
 }
finish:
 if(db){char hash[65];dc_sha256(bytes.bytes?bytes.bytes:"",bytes.used,hash);
  /* Already returned rows are immutable. A failed attempt here is not used to
   * turn a locally observed pre-spawn failure into recovery/unknown. */
  const char *status=state==DL_JOB_UNKNOWN?"unknown":"not_dispatched";
  if(!dc_ssh_audit_finish(db,job->id,status,state==DL_JOB_UNKNOWN?-1:0,-1,hash))(void)dc_ssh_audit_finish(db,job->id,status,state==DL_JOB_UNKNOWN?-1:0,-1,hash);
 }
 if(root>=0)close(root);if(db)sqlite3_close(db);free(bytes.bytes);return state;
}
static J *target(dc_ssh_tool_run *run,const char *name){
 for(size_t i=0;i<json_object_array_length(run->targets);i++){J *v=json_object_array_get_idx(run->targets,i);if(name&&!strcmp(str(v,"name"),name))return v;}return NULL;
}
#include "ssh_write.inc"
#include "ssh_upload.inc"
static ah_status check(void *p,const char *name,J *args,int *approval,int *effect,char *why,size_t size){
 dc_ssh_tool_run *run=p;if(strcmp(name,"ssh_exec"))return run->base->check(run->base->ctx,name,args,approval,effect,why,size);
 *approval=*effect=1;const char *message=NULL,*alias=str(args,"target"),*command=str(args,"command");J *limit=get(args,"timeout_ms");
 J *upload=get(args,"upload");
 int valid_body=upload?run->bound_project&&upload_valid(upload):get(args,"write")?ssh_write_valid(get(args,"write")):
     command&&*command&&strlen(command)<=16384&&ah_utf8_text(command,strlen(command));
 if(!json_object_is_type(args,json_type_object)||json_object_object_length(args)!=3||!dc_remote_host_name(alias)||!valid_body||!json_object_is_type(limit,json_type_int)||json_object_get_int64(limit)<1||json_object_get_int64(limit)>86400000)message="ssh_exec accepts only registered target, one command, write, or bound workspace upload (source or files and fresh temporary path) and timeout_ms 1..86400000; host/user/port/SSH flags cannot be supplied";
 else if(!run->effects)message="SSH commands disabled by project policy";
 /* 检查和实际派发共用此入口，写入数据不作为脚本扫描。 */
 else if(command&&mac_remote_refusal(command))message="hard-refusal: prohibited remote system operation";
 else{J *host=target(run,alias);if(!host)message="SSH target is not registered for this identity. Open Settings → 远程主机 and register name, host, port, user, identity and known_hosts paths; no local shell/default identity fallback";
  else if(!str(host,"known_hosts")||!*str(host,"known_hosts"))message="SSH known_hosts absolute path is missing; configure this registered target; strict checking is never downgraded";
  else if(!dc_remote_ssh_target_valid(host))message="Registered SSH target is invalid; review its paths and connection fields in Settings → 远程主机";
  else{struct stat st;if(lstat(str(host,"identity"),&st)||!S_ISREG(st.st_mode)||access(str(host,"identity"),R_OK))message="Registered SSH identity path is missing or unreadable; no default identity fallback";
   else if(lstat(str(host,"known_hosts"),&st)||!S_ISREG(st.st_mode)||access(str(host,"known_hosts"),R_OK))message="Registered SSH known_hosts path is missing or unreadable; configure the path, no host-key fallback";}
 }
 if(message){snprintf(why,size,"%s",message);return AH_DENIED;}return AH_DONE;
}
J *dc_ssh_tool_schema(void *p){dc_ssh_tool_run *run=p;J *array=run->base->schema(run->base->ctx);if(!array)return NULL;
 J *entry=json_tokener_parse("{\"type\":\"function\",\"function\":{\"name\":\"ssh_exec\",\"description\":\"Execute one command on an identity-registered SSH target through the signed host broker. Command is one argument, interpreted by the REMOTE shell only. For one existing project file supply source (relative path) and target (registered alias). The host creates a fresh /tmp destination and returns its path. Do not put JSON inside target. Supply exactly one of source, command, upload or write. For custom destinations use upload with an absolute path under /tmp and either source for raw bytes or files for an explicit list of relative files to package as tar.gz. Up to 256 regular files, archive member names up to 100 UTF-8 bytes, 64 MiB total. No local shell, base64 or model chunks needed. Remote /usr/bin/python3 verifies SHA-256. A completed upload returns exit_code and verified output directly. Only a submitted job needs job_output. For inline text use write with a fresh unique file under /tmp/ or /var/tmp/ (existing subdirectories must be owned by the SSH user, with no symlinks or group/other write access), UTF-8 text (up to 12000 Base64 characters or 4000 arbitrary UTF-8 bytes per chunk), and offset in bytes starting at 0. Requires /usr/bin/python3 on target. Wait for each job to return exit_code 0 and use the first integer of its output as the next offset. Stop on unknown results. Separate deployment and deletion from transfers. Returns job_id; use job_status/job_output/job_cancel. Cancelling local SSH does not guarantee remote effects stop. No free host/user/port/options or default identity.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"target\":{\"type\":\"string\"},\"source\":{\"type\":\"string\"},\"command\":{\"type\":\"string\"},\"upload\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"source\":{\"type\":\"string\"},\"files\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"minItems\":1,\"maxItems\":256}},\"required\":[\"path\"],\"additionalProperties\":false},\"write\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"offset\":{\"type\":\"integer\",\"minimum\":0},\"text\":{\"type\":\"string\",\"maxLength\":12000}},\"required\":[\"path\",\"offset\",\"text\"],\"additionalProperties\":false},\"timeout_ms\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":86400000}},\"required\":[\"target\",\"timeout_ms\"],\"additionalProperties\":false}}}");
 if(!entry){json_object_put(array);return NULL;}json_object_array_add(array,entry);return array;
}
static ah_status call(void *p,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 dc_ssh_tool_run *run=p;if(strcmp(name,"ssh_exec"))return run->base->call(run->base->ctx,name,args,hooks,cap,timeout,out);
 int approval=0,effect=0;char why[512];ah_status checked=check(p,name,args,&approval,&effect,why,sizeof why);if(checked!=AH_DONE)return error(out,checked,why);
 if(!dc_exact_tool_approval(run->turn,name,args))return error(out,AH_DENIED,"Missing exact durable SSH approval");
 char broker[PATH_MAX];if(!dc_ssh_broker_path(broker))return error(out,AH_TOOL_UNAVAILABLE,"Signed dunlin-ssh-broker unavailable; reinstall Dunlin Copilot with its SSH helper. No local shell fallback");
 if(!cap||!timeout)return error(out,AH_INVALID_ARGUMENTS,"SSH tool budget unavailable");
 J *host=target(run,str(args,"target"));J *current=dc_remote_host_load(run->turn->store->db,str(args,"target"));int unchanged=current&&json_object_equal(host,current);json_object_put(current);if(!unchanged)return error(out,AH_DENIED,"SSH target changed since turn start; review registered host and submit a new approved request");
 ssh_job *job=calloc(1,sizeof *job);if(!job)return AH_FAILED;
 snprintf(job->broker,sizeof job->broker,"%s",broker);snprintf(job->root,sizeof job->root,"%s",run->root);job->device=run->device;job->inode=run->inode;job->timeout=(unsigned)json_object_get_int64(get(args,"timeout_ms"));if(job->timeout>timeout)job->timeout=timeout;
 const char *database=sqlite3_db_filename(run->turn->store->db,"main");job->database=database?strdup(database):NULL;
 char raw[768],id[65],digest[65],summary[320];int n=snprintf(raw,sizeof raw,"ssh:v1:%s:%lld:%s",run->turn->run,run->turn->proposal,run->turn->call);if(n<0||n>=(int)sizeof raw||!job->database){release(job);return AH_FAILED;}dc_sha256(raw,(size_t)n,id);snprintf(job->id,sizeof job->id,"%s",id);
 const char *command=str(args,"command");
 char generated[16385],metadata[192]="";
 sqlite3 *db=run->turn->store->db;
 if(!sqlite3_get_autocommit(db)||sqlite3_exec(db,"PRAGMA synchronous=FULL",NULL,NULL,NULL)!=SQLITE_OK){
  release(job);
  return error(out,AH_DENIED,"SSH admission audit unavailable");
 }
 int assisted_write=run->auto_write_grant&&*run->auto_write_grant==run->turn->grant&&run->turn->grant>0;
 J *upload=get(args,"upload");
 if(upload&&!upload_snapshot(job,upload)){
  release(job);
  return error(out,AH_DENIED,"Upload not sent. Check bound workspace, regular files, links, protected paths and 64 MiB limit.");
 }
 int writing=upload||assisted_write||get(args,"write");
 if(writing){
  /* 同一事务读取上一块并登记下一块，其他提交只能看到完整的待结算记录。 */
  if(sqlite3_exec(db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK){
   release(job);
   return error(out,AH_DENIED,"SSH write admission busy");
  }
  J *plan=upload?NULL:ssh_write_plan(args);
  int valid=upload?upload_command(run,host,upload,job,generated,metadata):plan&&(!assisted_write||dc_authorization_host_rule(run->turn->store,run->turn->grant,DC_SSH_WRITE_RULE))
      &&ssh_write_command(run,host,plan,generated,metadata);
  json_object_put(plan);
  if(!valid){
   sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);
   release(job);
   return error(out,AH_DENIED,upload?"This upload was not dispatched. Read the previous job_output and verify the destination before any new upload. Do not retry automatically.":"SSH write not sent. Check previous job settlement, offset, repeated implicit append or encoded size. Use explicit offsets and at most 4000 UTF-8 bytes or 12000 Base64 characters. Never replay an uncertain chunk.");
  }
  command=generated;
 }
 dc_sha256(command,strlen(command),digest);
 snprintf(summary,sizeof summary,"sha256:%s bytes:%zu%s",digest,strlen(command),metadata);
 J *input=json_object_new_object();text(input,"command",command);json_object_object_add(input,"timeout_ms",json_object_new_int64(job->timeout));job->input=strdup(json_object_to_json_string_ext(input,JSON_C_TO_STRING_PLAIN));json_object_put(input);if(!job->input){if(writing)sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);release(job);return AH_FAILED;}
 sqlite3_stmt *q=NULL;
 int ok=sqlite3_prepare_v2(db,"INSERT INTO ssh_broker_audit(id,chat,target,host,port,user,identity,known_hosts,target_revision,command_summary,command_sha256,grant_id,state) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,'admitted')",-1,&q,NULL)==SQLITE_OK;
 if(ok){const char *values[]={id,run->turn->chat,str(host,"name"),str(host,"host"),NULL,str(host,"user"),str(host,"identity"),str(host,"known_hosts")};for(int i=0;i<8;i++)if(i==4)sqlite3_bind_int64(q,i+1,json_object_get_int64(get(host,"port")));else sqlite3_bind_text(q,i+1,values[i],-1,SQLITE_TRANSIENT);sqlite3_bind_int64(q,9,json_object_get_int64(get(host,"revision")));sqlite3_bind_text(q,10,summary,-1,SQLITE_TRANSIENT);sqlite3_bind_text(q,11,digest,-1,SQLITE_TRANSIENT);sqlite3_bind_int64(q,12,run->turn->grant);ok=sqlite3_step(q)==SQLITE_DONE;}
 sqlite3_finalize(q);
 if(writing){
  ok=ok&&sqlite3_exec(db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK;
  if(!ok)sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);
 }
 if(!ok){release(job);return error(out,AH_DENIED,"SSH admission audit unavailable; no process dispatched");}
 dl_process_jobs *registry=dc_background_job_registry(run->turn->store->background_jobs);dl_job_status started=registry?dl_process_job_start(registry,run->turn->chat,id,execute,release,job):DL_JOB_INVALID;
 if(started!=DL_JOB_OK){char empty[65];dc_sha256("",0,empty);if(!dc_ssh_audit_finish(db,id,"not_dispatched",0,-1,empty))(void)dc_ssh_audit_finish(db,id,"not_dispatched",0,-1,empty);release(job);return error(out,AH_DENIED,"SSH job admission failed; no process dispatched or automatic replay");}
 /* 短上传直接交付原任务结果，避免模型为读取摘要重抄任务号。未结束时只交付查询凭据。 */
 if(upload&&cap>=4096){
  J *page=NULL;
  ah_status waited=dc_background_wait_page(run->turn->store->background_jobs,run->turn->chat,id,
      hooks,timeout<3000?timeout:3000,cap,&page);
  if(waited!=AH_DONE){
   char detail[192];
   snprintf(detail,sizeof detail,"Upload wait interrupted. Check job_output for %s before any retry.",id);
   return error(out,waited,detail);
  }
  const char *kind=str(page,"kind");
  if(kind&&!strcmp(kind,"foreground")){
   ah_status status=error(out,AH_DONE,json_object_to_json_string_ext(page,JSON_C_TO_STRING_PLAIN));
   json_object_put(page);
   return status;
  }
  json_object_put(page);
 }
 J *receipt=json_object_new_object();text(receipt,"job_id",id);text(receipt,"state","submitted");text(receipt,"outputTool","job_output");text(receipt,"commandInterpreter",*metadata?"bounded remote file write":"remote shell; no local shell");text(receipt,"cancellation","Stopping local SSH does not guarantee remote processes stop; inspect remote state before retrying");
 if(upload)text(receipt,"next","Upload already submitted. Call job_output with this job_id to check exit_code, byte count and SHA-256. Stop when completed. Do not submit another upload.");
 ah_status status=error(out,AH_DONE,json_object_to_json_string_ext(receipt,JSON_C_TO_STRING_PLAIN));json_object_put(receipt);return status;
}
int dc_ssh_tools(dc_ssh_tool_run *run,ah_tool_service *out){
 if(!run||!out||!run->base||!run->turn||!run->root||!dc_remote_hosts_schema(run->turn->store->db))return 0;
 run->targets=dc_remote_hosts_snapshot(run->turn->store->db);if(!run->targets)return 0;*out=(ah_tool_service){run,dc_ssh_tool_schema,check,call};return 1;
}
void dc_ssh_tools_close(dc_ssh_tool_run *run){if(run){json_object_put(run->targets);run->targets=NULL;}}
#endif
