#define _DARWIN_C_SOURCE 1
#include "remote_hosts.h"
#include "remote_ssh.h"
#include "ssh_broker.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
#include "dunlin/process_jobs.h"
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
typedef struct json_object J;
static J *get(J *v,const char *k){J *x=NULL;if(json_object_is_type(v,json_type_object))json_object_object_get_ex(v,k,&x);return x;}
static const char *str(J *v,const char *k){J *x=get(v,k);if(!json_object_is_type(x,json_type_string))return NULL;const char *s=json_object_get_string(x);return s&&strlen(s)==(size_t)json_object_get_string_len(x)?s:NULL;}
static int write_all(const char *bytes,size_t n){while(n){ssize_t got=write(STDOUT_FILENO,bytes,n);if(got<0&&errno==EINTR)continue;if(got<=0)return 0;bytes+=got;n-=(size_t)got;}return 1;}
typedef struct {char *bytes;size_t used;} stream;
static int emit(void *context,const char *bytes,size_t size){stream *s=context;if(size>DL_JOB_SPOOL_LIMIT_BYTES-s->used)return 0;memcpy(s->bytes+s->used,bytes,size);s->used+=size;return write_all(bytes,size);}
int main(int argc,char **argv){
 /* Fixed internal protocol: DB path, admitted operation ID, pinned workspace.
  * No host/user/options in CLI or model arguments; command arrives on stdin. */
 if(argc!=4||strlen(argv[2])!=64||strspn(argv[2],"0123456789abcdef")!=64)return 126;
 sqlite3 *db=NULL;if(sqlite3_open_v2(argv[1],&db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_NOFOLLOW,NULL)!=SQLITE_OK){if(db)sqlite3_close(db);return 126;}
 sqlite3_busy_timeout(db,3000);if(sqlite3_exec(db,"PRAGMA synchronous=FULL",NULL,NULL,NULL)!=SQLITE_OK){sqlite3_close(db);return 126;}
 const char *failure="SSH broker admission or target unavailable; no remote command executed";J *target=NULL,*input=NULL;sqlite3_stmt *q=NULL;int spawned=0,code=-1;const char *state="not_dispatched";stream output={calloc(DL_JOB_SPOOL_LIMIT_BYTES+1,1),0};
 if(!output.bytes)goto finish;
 if(sqlite3_prepare_v2(db,"SELECT target,target_revision,command_sha256,instr(command_summary,' upload ') FROM ssh_broker_audit WHERE id=? AND state='admitted'",-1,&q,NULL)!=SQLITE_OK)goto finish;
 sqlite3_bind_text(q,1,argv[2],-1,SQLITE_TRANSIENT);if(sqlite3_step(q)!=SQLITE_ROW)goto finish;
 int upload=sqlite3_column_int(q,3)>0;
 target=dc_remote_host_load(db,(const char *)sqlite3_column_text(q,0));sqlite3_int64 revision=sqlite3_column_int64(q,1);char expected[65];snprintf(expected,sizeof expected,"%s",sqlite3_column_text(q,2));sqlite3_finalize(q);q=NULL;
 /* A durable one-shot claim prevents a duplicate helper invocation from
  * replaying an admitted command. A losing contender never settles its owner. */
 if(sqlite3_prepare_v2(db,"INSERT INTO ssh_broker_claims(id) SELECT id FROM ssh_broker_audit WHERE id=? AND state='admitted'",-1,&q,NULL)!=SQLITE_OK){json_object_put(target);free(output.bytes);sqlite3_close(db);return 126;}
 sqlite3_bind_text(q,1,argv[2],-1,SQLITE_TRANSIENT);int claimed=sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(db)==1;sqlite3_finalize(q);q=NULL;
 if(!claimed){json_object_put(target);free(output.bytes);sqlite3_close(db);return 126;}
 if(!target||json_object_get_int64(get(target,"revision"))!=revision||!dc_remote_ssh_target_valid(target)){failure="SSH target changed since approval; register/review the target and submit a new request";goto finish;}
 /* 普通请求以 EOF 结束。整包请求使用零字节分隔签名代理的控制头和二进制输入。 */
 char bytes[32769];
 size_t used=0;
 int input_fd=-1;
 for(;;){
  ssize_t n=read(STDIN_FILENO,bytes+used,sizeof bytes-1-used);
  if(n<0&&errno==EINTR)continue;
  if(n<0)goto finish;
  if(!n)break;
  char *end=memchr(bytes+used,0,(size_t)n);
  if(end){
   used=(size_t)(end-bytes);
   off_t start=(off_t)used+1;
   struct stat source;
   if(fstat(STDIN_FILENO,&source)||!S_ISREG(source.st_mode)||source.st_size<start||
      source.st_size-start>64*1024*1024||lseek(STDIN_FILENO,start,SEEK_SET)!=start)goto finish;
   input_fd=STDIN_FILENO;
   break;
  }
  used+=(size_t)n;
  if(used==sizeof bytes-1){failure="SSH command request exceeds internal bound";goto finish;}
 }
 if(upload!=(input_fd>=0))goto finish;
 bytes[used]=0;
 input=dunlin_json_parse(bytes,used);const char *command=str(input,"command");J *timeout=get(input,"timeout_ms");
 if(!command||!*command||strlen(command)>16384||!ah_utf8_text(command,strlen(command))||!json_object_is_type(timeout,json_type_int)||json_object_get_int64(timeout)<1||json_object_get_int64(timeout)>86400000)goto finish;
 char hash[65];dc_sha256(command,strlen(command),hash);if(strcmp(hash,expected))goto finish;
 const char *identity=str(target,"identity"),*known=str(target,"known_hosts");struct stat st;
 if(!identity||lstat(identity,&st)||!S_ISREG(st.st_mode)||access(identity,R_OK)){failure="SSH identity path is missing/unreadable; no default identity fallback";goto finish;}
 if(!known||lstat(known,&st)||!S_ISREG(st.st_mode)||access(known,R_OK)){failure="SSH known_hosts path is missing/unreadable; configure the registered host, no host-key fallback";goto finish;}
 char destination[1200],port[8],known_option[4096+32];snprintf(destination,sizeof destination,"%s@%s",str(target,"user"),str(target,"host"));snprintf(port,sizeof port,"%d",json_object_get_int(get(target,"port")));snprintf(known_option,sizeof known_option,"UserKnownHostsFile=%s",known);
 const char *ssh[]={"/usr/bin/ssh","-i",identity,"-o",known_option,"-p",port,destination,"--",command,NULL};
 int root=open(argv[3],O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(root<0)goto finish;
 ah_hooks hooks={0};char *receipt=NULL;
 ah_status result=dc_remote_ssh_execute_input(input_fd,root,argv[2],ssh,1,&hooks,DL_JOB_SPOOL_LIMIT_BYTES,(unsigned)json_object_get_int64(timeout),&receipt,&spawned,emit,&output);close(root);
 J *settlement=receipt?dunlin_json_parse(receipt,strlen(receipt)):NULL;
 J *exit=get(settlement,"exit_code");if(json_object_is_type(exit,json_type_int))code=json_object_get_int(exit);
 if(spawned&&(result==AH_DONE||result==AH_EXEC_FAILED)&&code>=0&&code<255){state="returned";failure=NULL;}
 else if(spawned){state="unknown";failure=NULL;}
 else failure="SSH setup failed before spawn; no remote effect";
 json_object_put(settlement);free(receipt);
finish:
 sqlite3_finalize(q);
 if(failure&&output.bytes){size_t n=strlen(failure);if(n<DL_JOB_SPOOL_LIMIT_BYTES-output.used){memcpy(output.bytes+output.used,failure,n);output.used+=n;write_all(failure,n);}}
 char digest[65];dc_sha256(output.bytes?output.bytes:"",output.used,digest);
 int saved=dc_ssh_audit_finish(db,argv[2],state,spawned,code,digest);if(!saved)saved=dc_ssh_audit_finish(db,argv[2],state,spawned,code,digest);
 json_object_put(input);json_object_put(target);free(output.bytes);sqlite3_close(db);
 return saved?0:125;
}
