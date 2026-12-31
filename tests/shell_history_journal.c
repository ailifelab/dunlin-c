#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "project_files.h"
#include "dunlin/content_hash.h"
#include "dunlin/file_journal.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>
typedef struct json_object J;
static J *args(const char *command){J *o=json_object_new_object();json_object_object_add(o,"command",json_object_new_string(command));return o;}
static int cancel(void *p){return *(int *)p;}
static uint64_t now(void *p){(void)p;return (uint64_t)time(NULL)*1000;}
typedef struct { int prepares,settles; char operation[16]; int index; char path[256],before[4096],after[4096]; int existed,after_exists; } captured;
static captured got[8];static int count;
static int prepare(void *u,const char *op,const char *path,J *arguments,int existed,const char *before,const char *after,const char *dev,const char *ino,char id[65]){
 (void)u;(void)arguments;assert(dev&&ino&&*dev&&*ino);
 if(count<8){captured *c=&got[count];memset(c,0,sizeof *c);snprintf(c->operation,sizeof c->operation,"%s",op);snprintf(c->path,sizeof c->path,"%s",path);snprintf(c->before,sizeof c->before,"%s",before?before:"");c->existed=existed;c->after_exists=after!=NULL;if(after)snprintf(c->after,sizeof c->after,"%s",after);c->index=0;}
 got[count].prepares++;snprintf(id,65,"%064d",count+1);count++;return 1;
}
static int prepare_path(void *u,const char *op,int index,const char *path,J *arguments,int existed,const char *before,const char *after,const char *dev,const char *ino,char id[65]){
 int at=count;int rc=prepare(u,op,path,arguments,existed,before,after,dev,ino,id);
 if(at<8)got[at].index=index;got[at].prepares=1;return rc;
}
static int settle(void *u,const char *id,const char *state,const char *detail){
 (void)u;(void)id;(void)detail;assert(!strcmp(state,"applied"));got[count-1].settles++;return 1;
}
static void write_text(const char *root,const char *name,const char *text){
 char path[4096];snprintf(path,sizeof path,"%s/%s",root,name);int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);assert(fd>=0);size_t n=strlen(text);assert(write(fd,text,n)==(ssize_t)n);close(fd);
}
static void read_text(const char *root,const char *name,char *out,size_t cap){
 char path[4096];snprintf(path,sizeof path,"%s/%s",root,name);int fd=open(path,O_RDONLY);assert(fd>=0);ssize_t n=read(fd,out,cap-1);assert(n>=0);out[n]=0;close(fd);
}
/* 使用注入执行器验证真实桌面路径的 shell 历史记录，不启动沙箱子进程。 */
static ah_status executor(void *user,int workspace,const char *operation,const char *const argv[],int include_exit_status,
 const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 (void)user;(void)workspace;(void)operation;(void)include_exit_status;(void)hooks;(void)cap;(void)timeout;
 assert(argv[0]&&!strcmp(argv[0],"/bin/sh")&&argv[1]&&!strcmp(argv[1],"-c")&&argv[2]);
 const char *cmd=argv[2];
 if(strstr(cmd,"write-a"))write_text(".","a.txt","A2");
 if(strstr(cmd,"write-b"))write_text(".","b.txt","B2");
 if(strstr(cmd,"delete-a"))unlink("a.txt");
 *out=strdup("executed");return *out?AH_DONE:AH_FAILED;
}
int main(int argc,char **argv){
 assert(argc==2);assert(!chdir(argv[1]));
 write_text(argv[1],"a.txt","A1");write_text(argv[1],"b.txt","B1");
 char hA1[65],hB1[65],hA2[65],hB2[65];
 dc_sha256("A1",2,hA1);dc_sha256("B1",2,hB1);dc_sha256("A2",2,hA2);dc_sha256("B2",2,hB2);
 ah_tool_service tools={0};assert(dc_project_tools_open(&tools,argv[1],"ask"));
 dc_project_tools_bound_reads(&tools,argv[1]);
 dc_project_tools_converged_surface(&tools,1);
 dc_project_tools_require_isolated_commands(&tools,0);
 dc_file_journal_v1 journal={NULL,prepare,settle,prepare_path};
 dc_project_tools_journal(&tools,&journal);
 char command_id[65];memset(command_id,'a',64);command_id[64]=0;
 int stopped=0;ah_hooks hooks={.user=&stopped,.cancelled=cancel,.now_ms=now};
 J *cmd=args("write-a; write-b");J *map=json_object_new_object();
 json_object_object_add(map,"a.txt",json_object_new_string(hA1));
 json_object_object_add(map,"b.txt",json_object_new_string(hB1));
 json_object_object_add(cmd,"expected_sha256",map);
 char *out=NULL;
 ah_status st=dc_project_tools_approved_process(&tools,command_id,"shell",cmd,&hooks,32768,1000,executor,NULL,&out);
 if(st!=AH_DONE)fprintf(stderr,"approved status=%d out=%s\n",st,out?out:"(null)");
 assert(st==AH_DONE&&out&&!strcmp(out,"executed"));free(out);
 assert(count==2&&got[0].prepares==1&&got[1].prepares==1&&got[0].settles==1&&got[1].settles==1);
 assert(!strcmp(got[0].path,"a.txt")&&got[0].existed&&strcmp(got[0].before,"A1")==0&&strcmp(got[0].after,"A2")==0&&got[0].index==0);
 assert(!strcmp(got[1].path,"b.txt")&&got[1].existed&&strcmp(got[1].before,"B1")==0&&strcmp(got[1].after,"B2")==0&&got[1].index==1);
 char body[64];read_text(argv[1],"a.txt",body,sizeof body);assert(!strcmp(body,"A2"));
 read_text(argv[1],"b.txt",body,sizeof body);assert(!strcmp(body,"B2"));
 /* 无变化命令不写历史。 */
 int before_count=count;
 J *noop=args("write-a-noop");J *noop_map=json_object_new_object();
 json_object_object_add(noop_map,"a.txt",json_object_new_string(hA2));
 json_object_object_add(noop_map,"b.txt",json_object_new_string(hB2));
 json_object_object_add(noop,"expected_sha256",noop_map);
 assert(dc_project_tools_approved_process(&tools,command_id,"shell",noop,&hooks,32768,1000,executor,NULL,&out)==AH_DONE);free(out);out=NULL;
 assert(count==before_count);
 json_object_put(noop);json_object_put(cmd);
 /* 删除目标记录 after_exists=0 与 before 文本。 */
 J *del=args("delete-a");J *del_map=json_object_new_object();
 json_object_object_add(del_map,"a.txt",json_object_new_string(hA2));
 json_object_object_add(del,"expected_sha256",del_map);
 assert(dc_project_tools_approved_process(&tools,command_id,"shell",del,&hooks,32768,1000,executor,NULL,&out)==AH_DONE);free(out);out=NULL;
 json_object_put(del);
 assert(count==before_count+1&&!got[before_count].after_exists&&!strcmp(got[before_count].before,"A2"));
 dc_project_tools_close(&tools);
 puts("PASS shell expected_sha256 journal before/after, multi-target unique indexes, no-op skip and deletion history");
 return 0;
}
