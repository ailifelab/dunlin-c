#define _DARWIN_C_SOURCE
#include "../dunlin-compact/platform/macos/workspace_local_execute.h"
#include <json-c/json.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
typedef struct json_object J;
static uint64_t now(void *p){(void)p;return clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/UINT64_C(1000000);}
static int stop(void *p){return p!=NULL;}
static J *get(J *o,const char *key){J *v=NULL;assert(json_object_object_get_ex(o,key,&v));return v;}
static void receipt(workspace_local_host_store *store,int fd,const char *const argv[],const char *input,
                    ah_status expected,int code,const char *needle,const char *data){
 ah_hooks hooks={.now_ms=now};char *out=NULL;
 ah_status status=workspace_local_host_probe(store,fd,argv,input,&hooks,32768,5000,&out);
 if(status!=expected)fprintf(stderr,"status=%d expected=%d output=%s\n",status,expected,out?out:"");
 assert(status==expected&&out);J *r=json_tokener_parse(out);assert(r);
 assert(json_object_get_int(get(r,"exit_code"))==code);
 const char *cwd=json_object_get_string(get(r,"cwd"));assert(cwd[0]=='/'&&!strncmp(cwd,data,strlen(data)));
 struct stat info;assert(lstat(cwd,&info)<0); /* Input snapshot was removed. */
 assert(json_object_get_boolean(get(r,"inputSnapshot")));
 if(needle)assert(strstr(json_object_get_string(get(r,"output")),needle));
 assert(!json_object_get_boolean(get(r,"outputLimitReached")));
 puts(out);json_object_put(r);free(out);
}
int main(int argc,char **argv){
 assert(argc==4);workspace_local_host_store store;assert(workspace_local_host_store_open(&store,argv[1]));
 int fd=open(argv[2],O_RDONLY|O_DIRECTORY|O_NOFOLLOW);assert(fd>=0);
 const char *version[]={argv[3],"--version",NULL};
 receipt(&store,fd,version,NULL,AH_DONE,0,"v",argv[1]);
 const char *syntax[]={argv[3],"--check","public/photo-viewer.js",NULL};
 receipt(&store,fd,syntax,syntax[2],AH_DONE,0,NULL,argv[1]);
 const char *invalid[]={argv[3],"--check","invalid.js",NULL};
 receipt(&store,fd,invalid,invalid[2],AH_EXEC_FAILED,1,"SyntaxError",argv[1]);
 /* Trusted negative host invocation; this argv cannot pass model policy. */
 const char *negative[]={"/bin/sh","-c","if printf bad > \"$1\"; then exit 91; fi; printf discarded > private-only; printf confined","owned",argv[2],NULL};
 char target[4096];assert(snprintf(target,sizeof target,"%s/no-publication.txt",argv[2])<(int)sizeof target);
 negative[4]=target;receipt(&store,fd,negative,NULL,AH_DONE,0,"confined",argv[1]);
 struct stat info;assert(lstat(target,&info)<0&&fstatat(fd,"private-only",&info,AT_SYMLINK_NOFOLLOW)<0);
 ah_hooks hooks={.now_ms=now,.cancelled=stop,.user=(void *)1};char *out=NULL;
 assert(workspace_local_host_probe(&store,fd,version,NULL,&hooks,32768,1000,&out)==AH_CANCELLED);free(out);out=NULL;
 hooks.user=NULL;
 assert(workspace_local_host_probe(&store,fd,syntax,"../outside.js",&hooks,32768,1000,&out)==AH_READ_FAILED);free(out);out=NULL;
 assert(workspace_local_host_probe(&store,fd,version,NULL,&hooks,32,1000,&out)==AH_BUDGET);free(out);out=NULL;
 const char *timeout[]={"/bin/sleep","10",NULL};
 assert(workspace_local_host_probe(&store,fd,timeout,NULL,&hooks,32768,50,&out)==AH_TIMEOUT);free(out);
 /* Trusted independent host authorizes these fixed test commands and retains
  * their pending identity before dispatch. No model/UI approval is simulated. */
 char pending[4096];assert(snprintf(pending,sizeof pending,"%s/owned-pending.json",argv[1])<(int)sizeof pending);
 FILE *checkpoint=fopen(pending,"w");assert(checkpoint);
 assert(fputs("{\"operation\":\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\",\"argv\":[\"/bin/pwd\"]}",checkpoint)>=0);
 assert(!fflush(checkpoint)&&!fsync(fileno(checkpoint))&&!fclose(checkpoint));
 int data_fd=open(argv[1],O_RDONLY|O_DIRECTORY);assert(data_fd>=0&&!fsync(data_fd));
 const char *pwd[]={"/bin/pwd",NULL};out=NULL;
 assert(workspace_local_host_execute(&store,fd,"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc",pwd,1,&hooks,32768,5000,&out)==AH_DONE);
 assert(out&&strstr(out,"exit_code=0\ncwd=\"/"));puts(out);free(out);out=NULL;
 checkpoint=fopen(pending,"w");assert(checkpoint);
 assert(fputs("{\"operation\":\"dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd\",\"argv\":[\"/bin/sh\",\"-c\",\"printf forbidden > tiny-cap-executed\"]}",checkpoint)>=0);
 assert(!fflush(checkpoint)&&!fsync(fileno(checkpoint))&&!fclose(checkpoint));
 assert(!fsync(data_fd));close(data_fd);
 const char *small[]={"/bin/sh","-c","printf forbidden > tiny-cap-executed",NULL};
 assert(workspace_local_host_execute(&store,fd,"dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd",small,1,&hooks,32,5000,&out)==AH_BUDGET);
 assert(fstatat(fd,"tiny-cap-executed",&info,AT_SYMLINK_NOFOLLOW)<0);free(out);
 /* 超限的稀疏文件应在复制首份快照时被拒，不能把未启动的命令挂成未知效果。 */
 int large=openat(fd,"large-input",O_WRONLY|O_CREAT|O_EXCL,0600);
 assert(large>=0&&!ftruncate(large,1073741825)&&!close(large));
 const char *op="eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee";
 const char *marker[]={"/bin/sh","-c","touch unexpected-execution",NULL};
 out=NULL;
 ah_status failed=workspace_local_host_execute(&store,fd,op,marker,1,&hooks,32768,5000,&out);
 fprintf(stderr,"snapshot rejection status=%d detail=%s\n",failed,out?out:"");
 assert(failed==AH_TOOL_REPORTED_FAILURE&&out&&strstr(out,"未启动")&&strstr(out,"1 GiB"));
 free(out);out=NULL;
 char start[80];snprintf(start,sizeof start,"start-%s",op);
 assert(fstatat(store.journal,start,&info,AT_SYMLINK_NOFOLLOW)<0&&errno==ENOENT);
 assert(!unlinkat(fd,"large-input",0));
 assert(workspace_local_host_execute(&store,fd,op,marker,1,&hooks,32768,5000,&out)==AH_UNKNOWN);
 free(out);
 assert(fstatat(fd,"unexpected-execution",&info,AT_SYMLINK_NOFOLLOW)<0&&errno==ENOENT);
 puts("PASS snapshot rejected before launch, no journal, reserved operation never replayed");
 /* 特殊文件在快照阶段失败，与启动后才发生的超时必须走不同结算。 */
 op="ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff";
 assert(!mkfifoat(fd,"fixture-pipe",0600));
 out=NULL;
 assert(workspace_local_host_execute(&store,fd,op,marker,1,&hooks,32768,5000,&out)==AH_TOOL_REPORTED_FAILURE);
 assert(out&&strstr(out,"未启动")&&strstr(out,"文件类型"));free(out);
 assert(!unlinkat(fd,"fixture-pipe",0));
 snprintf(start,sizeof start,"start-%s",op);
 assert(fstatat(store.journal,start,&info,AT_SYMLINK_NOFOLLOW)<0&&errno==ENOENT);
 op="bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
 out=NULL;
 ah_status late=workspace_local_host_execute(&store,fd,op,timeout,1,&hooks,32768,1500,&out);
 assert((late==AH_TIMEOUT||late==AH_UNKNOWN)&&out&&!strstr(out,"未启动"));free(out);
 snprintf(start,sizeof start,"start-%s",op);
 assert(!fstatat(store.journal,start,&info,AT_SYMLINK_NOFOLLOW)&&S_ISREG(info.st_mode));
 out=NULL;
 assert(workspace_local_host_execute(&store,fd,op,marker,1,&hooks,32768,5000,&out)==AH_UNKNOWN);
 free(out);
 assert(fstatat(fd,"unexpected-execution",&info,AT_SYMLINK_NOFOLLOW)<0&&errno==ENOENT);
 puts("PASS unsupported snapshot rejected; launch timeout journal retained; replay refused");
 /* 新操作能继续，已完成的同编号追加若被重发，文件会出现第二个字节。 */
 op="1212121212121212121212121212121212121212121212121212121212121212";
 const char *append[]={"/bin/sh","-c","printf x >> once.txt",NULL};
 out=NULL;
 assert(workspace_local_host_execute(&store,fd,op,append,1,&hooks,32768,5000,&out)==AH_DONE);
 assert(out&&strstr(out,"exit_code=0"));free(out);out=NULL;
 assert(workspace_local_host_execute(&store,fd,op,append,1,&hooks,32768,5000,&out)==AH_UNKNOWN);
 free(out);
 int once=openat(fd,"once.txt",O_RDONLY|O_NOFOLLOW);
 char contents[2];
 assert(once>=0&&read(once,contents,sizeof contents)==1&&contents[0]=='x'&&!close(once));
 puts("PASS next operation committed, repeated operation refused, one byte appended exactly once");
 close(fd);workspace_local_host_store_close(&store);
 puts("PASS independent C host + actual authenticated sandbox transport: installed Node syntax/version/nonzero, no original writes/publication, absolute cwd in probe and ordinary receipts, no execution when cwd cannot fit, snapshot cleanup, cancellation/budget/timeout and unsafe input");
}
