#define _XOPEN_SOURCE 700
#include "../desktop/project_files.h"
#include "dunlin/content_hash.h"
#include <json-c/json.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

/* Compile only project_files.c with the dl_failure_* wrappers below for open,
 * openat, fstat, malloc, strdup and JSON constructors/add. They inject local
 * faults inside this host without touching shared records or user state. */
static int fail_registry;
static int fail_string,fail_add,fail_bool,fail_object,fail_unknown_text;
static int fail_existing_open,existing_opens,fail_scope_open,scope_opens;
static int fail_scope_stat,statfault_triggered;
static int fail_file_allocation,file_allocations;
struct json_object *dl_failure_string(const char *text){if(fail_string&&!--fail_string)return NULL;return json_object_new_string(text);}
struct json_object *dl_failure_bool(json_bool value){if(fail_bool){fail_bool=0;return NULL;}return json_object_new_boolean(value);}
struct json_object *dl_failure_object(void){if(fail_object){fail_object=0;return NULL;}return json_object_new_object();}
int dl_failure_add(struct json_object *o,const char *key,struct json_object *value){if(fail_add&&!--fail_add)return -1;return json_object_object_add(o,key,value);}
char *dl_failure_strdup(const char *text){if(fail_unknown_text&&!strncmp(text,"Permission denied",17))return NULL;return strdup(text);}
void *dl_failure_malloc(size_t size){if(size==1048577&&fail_file_allocation&&++file_allocations==fail_file_allocation)return NULL;return malloc(size);}
int dl_failure_open(const char *path,int flags,...) {
 if(fail_registry&&!strncmp(path,"/tmp/.dunlin-workspaces-",24)){errno=EIO;return -1;}
 if(flags&O_CREAT){va_list ap;va_start(ap,flags);int mode=va_arg(ap,int);va_end(ap);return open(path,flags,mode);}
 return open(path,flags);
}
int dl_failure_openat(int dir,const char *path,int flags,...){
 if(fail_scope_stat&&!strcmp(path,"."))scope_opens++;
 if((fail_existing_open&&!strcmp(path,"existing.txt")&&++existing_opens==fail_existing_open)||
    (fail_scope_open&&!strcmp(path,".")&&++scope_opens==fail_scope_open)){errno=EIO;return -1;}
 if(flags&O_CREAT){va_list ap;va_start(ap,flags);int mode=va_arg(ap,int);va_end(ap);return openat(dir,path,flags,mode);}
 return openat(dir,path,flags);
}
int dl_failure_fstat(int fd,struct stat *state){
 if(fail_scope_stat&&scope_opens>=3){fail_scope_stat=0;statfault_triggered=1;errno=EIO;return -1;}
 return fstat(fd,state);
}
static struct json_object *field(struct json_object *o,const char *key){struct json_object *v=NULL;json_object_object_get_ex(o,key,&v);return v;}
static int fail_settlement;
static int prepare(void *user,const char *name,const char *path,struct json_object *args,int existed,
                   const char *before,const char *after,const char *device,const char *inode,char id[65]){
 (void)user;(void)name;(void)path;(void)args;(void)existed;(void)before;(void)after;(void)device;(void)inode;
 memset(id,'a',64);id[64]=0;return 1;
}
static int settle(void *user,const char *id,const char *state,const char *detail){
 (void)user;(void)id;assert(detail&&*detail);assert(!strcmp(state,"failed")||!strcmp(state,"applied")||!strcmp(state,"unknown"));return !fail_settlement;
}
static struct json_object *write_result(ah_tool_service *tools,const char *path,const char *expected,
                                      ah_status wanted,const char *error){
 struct json_object *args=json_object_new_object();
 json_object_object_add(args,"path",json_object_new_string(path));
 json_object_object_add(args,"text",json_object_new_string("owned test content\n"));
 json_object_object_add(args,"expected_sha256",json_object_new_string(expected));
 int approval=0,effect=0;char reason[256]={0};
 assert(tools->check(tools->ctx,"write_file",args,&approval,&effect,reason,sizeof reason)==AH_DONE);
 assert(approval&&effect);char *out=NULL;
 /* Direct deterministic service fixture. No model or automatic approvals. */
 ah_status status=tools->call(tools->ctx,"write_file",args,NULL,65536,1000,&out);
 if(status!=wanted)fprintf(stderr,"status %d != %d: %s\n",status,wanted,out?out:"");
 assert(status==wanted);
 assert(out||wanted==AH_FAILED||wanted==AH_UNKNOWN);
 struct json_object *receipt=out?json_tokener_parse(out):NULL;free(out);json_object_put(args);
 if(error){
  assert(receipt&&!strcmp(json_object_get_string(field(receipt,"error")),error));
  assert(!strcmp(json_object_get_string(field(receipt,"path")),path));
  assert(!json_object_get_boolean(field(receipt,"effectApplied")));
  assert(json_object_get_string(field(receipt,"message")));
 }
 return receipt;
}
int main(int argc,char **argv){
 assert(argc==2&&geteuid()!=0);char root[4096],path[4096];
 assert(snprintf(root,sizeof root,"%s/file-errors-XXXXXX",argv[1])<(int)sizeof root);assert(mkdtemp(root));
 ah_tool_service tools={0};assert(dc_project_tools_open(&tools,root,"ask"));
 struct json_object *schema=tools.schema(tools.ctx);const char *catalog=json_object_to_json_string(schema);
 assert(strstr(catalog,"mkdir_workspace")&&strstr(catalog,".tmp-share-check")&&strstr(catalog,"parent_missing"));json_object_put(schema);
 struct json_object *receipt=write_result(&tools,".tmp-share-check/harness.html","new",AH_TOOL_REPORTED_FAILURE,"parent_missing");
 assert(!strcmp(json_object_get_string(field(receipt,"fix")),"先用 mkdir_workspace 创建 .tmp-share-check，再只重试这次写入"));json_object_put(receipt);
 for(int i=1;i<=4;i++){fail_string=i;assert(!write_result(&tools,".tmp-share-check/harness.html","new",AH_FAILED,NULL));fail_string=0;}
 for(int i=1;i<=5;i++){fail_add=i;assert(!write_result(&tools,".tmp-share-check/harness.html","new",AH_FAILED,NULL));fail_add=0;}
 fail_bool=1;assert(!write_result(&tools,".tmp-share-check/harness.html","new",AH_FAILED,NULL));
 fail_object=1;assert(!write_result(&tools,".tmp-share-check/harness.html","new",AH_FAILED,NULL));
 snprintf(path,sizeof path,"%s/link",root);assert(!symlink("/tmp",path));
 json_object_put(write_result(&tools,"link/dunlin-must-not-write.txt","new",AH_TOOL_REPORTED_FAILURE,"parent_unsafe"));assert(!unlink(path));
 snprintf(path,sizeof path,"%s/locked",root);assert(!mkdir(path,0500));
 json_object_put(write_result(&tools,"locked/denied.html","new",AH_TOOL_REPORTED_FAILURE,"permission_denied"));
 dc_file_journal_v1 journal={NULL,prepare,settle};dc_project_tools_journal(&tools,&journal);fail_settlement=1;
 receipt=write_result(&tools,"locked/denied.html","new",AH_UNKNOWN,NULL);
 assert(!receipt); /* A failed settlement must not claim effectApplied=false. */
 fail_unknown_text=1;
 assert(!write_result(&tools,"locked/denied.html","new",AH_UNKNOWN,NULL));
 fail_unknown_text=0;
 fail_settlement=0;dc_project_tools_journal(&tools,NULL);assert(!chmod(path,0700));assert(!rmdir(path));
 fail_registry=1;
 json_object_put(write_result(&tools,"registry.txt","new",AH_FAILED,"workspace_registry_unavailable"));
 struct json_object *directory=json_tokener_parse("{\"path\":\"registry-dir\"}");char *diagnostic=NULL;
 assert(tools.call(tools.ctx,"mkdir_workspace",directory,NULL,65536,1000,&diagnostic)==AH_FAILED);
 assert(diagnostic&&strstr(diagnostic,"workspace_peers_load"));free(diagnostic);json_object_put(directory);fail_registry=0;
 snprintf(path,sizeof path,"%s/existing.txt",root);int fd=open(path,O_CREAT|O_EXCL|O_WRONLY,0600);assert(fd>=0&&write(fd,"external",8)==8&&!close(fd));
 json_object_put(write_result(&tools,"existing.txt","new",AH_TOOL_REPORTED_FAILURE,"file_version_conflict"));
 char hash[65];dc_sha256("external",8,hash);
 for(int i=2;i<=3;i++){
  existing_opens=0;fail_existing_open=i;
  assert(!write_result(&tools,"existing.txt",hash,AH_FAILED,NULL));fail_existing_open=0;
 }
 for(int i=2;i<=3;i++){
  file_allocations=0;fail_file_allocation=i;
  assert(!write_result(&tools,"existing.txt",hash,AH_FAILED,NULL));fail_file_allocation=0;
 }
 /* Root operation, registry scan, then the parent scope verification. */
 scope_opens=0;fail_scope_open=3;
 assert(!write_result(&tools,"existing.txt",hash,AH_FAILED,NULL));fail_scope_open=0;
 scope_opens=statfault_triggered=0;fail_scope_stat=1;
 assert(!write_result(&tools,"existing.txt",hash,AH_FAILED,NULL));assert(statfault_triggered);
 char bytes[9]={0};fd=open(path,O_RDONLY);assert(fd>=0&&read(fd,bytes,8)==8&&!close(fd)&&!strcmp(bytes,"external"));assert(!unlink(path));
 /* Publication has happened: losing any part of its receipt stays unknown. */
 snprintf(path,sizeof path,"%s/applied.txt",root);
 for(int i=0;i<3;i++){
  if(i==0)fail_string=1;else if(i==1)fail_add=1;else fail_object=1;
  assert(!write_result(&tools,"applied.txt","new",AH_UNKNOWN,NULL));
  struct stat st;assert(!stat(path,&st)&&st.st_size==(off_t)strlen("owned test content\n"));assert(!unlink(path));
 }
 /* The unchanged optimization must not turn a transient receipt allocation
  * failure into a recoverable conflict on its second encoding attempt. */
 dc_project_tools_journal(&tools,&journal);
 json_object_put(write_result(&tools,"unchanged.txt","new",AH_DONE,NULL));
 dc_project_tools_journal(&tools,NULL);fail_string=1;
 assert(!write_result(&tools,"unchanged.txt",hash,AH_FAILED,NULL));
 snprintf(path,sizeof path,"%s/unchanged.txt",root);assert(!unlink(path));
 dc_project_tools_close(&tools);assert(!rmdir(root));
 puts("PASS missing parent/fix/catalog, symlink and OS permission rejection, registry storage failure, foreign conflict, receipt allocation/add failures, source recheck I/O/allocation, scope I/O, unknown settlement even without diagnostic; rejected writes unchanged, published writes with lost receipts unknown");return 0;
}
