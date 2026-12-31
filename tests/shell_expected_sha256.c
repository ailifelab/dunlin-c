#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "project_files.h"
#include "dunlin/compact/session.h"
#include "dunlin/content_hash.h"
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
static J *expect(const char *name,const char *command,const char *path,const char *hash){
 J *o=args(command),*m=json_object_new_object();
 json_object_object_add(m,path,json_object_new_string(hash));
 json_object_object_add(o,"expected_sha256",m);
 return o;
}
static void write_text(const char *root,const char *name,const char *text){
 char path[4096];snprintf(path,sizeof path,"%s/%s",root,name);
 int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);assert(fd>=0);
 size_t n=strlen(text);assert(write(fd,text,n)==(ssize_t)n);close(fd);
}
static int exists(const char *root,const char *name){
 char path[4096];snprintf(path,sizeof path,"%s/%s",root,name);struct stat st;return stat(path,&st)==0;
}
static void read_text(const char *root,const char *name,char *out,size_t cap){
 char path[4096];snprintf(path,sizeof path,"%s/%s",root,name);
 int fd=open(path,O_RDONLY);assert(fd>=0);ssize_t n=read(fd,out,cap-1);assert(n>=0);out[n]=0;close(fd);
}
static int cancel(void *p){return *(int *)p;}
static uint64_t now(void *p){
 struct timespec t;(void)p;assert(!clock_gettime(CLOCK_MONOTONIC,&t));
 return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
}
int main(int argc,char **argv){
 assert(argc==2);const char *root=argv[1];
 write_text(root,"a.txt","one\n");
 char one[65],three[65],body[64];dc_sha256("one\n",4,one);dc_sha256("three\n",4,three);
 ah_tool_service tools={0};assert(dc_project_tools_open(&tools,root,"ask"));
 dc_project_tools_converged_surface(&tools,1);
#ifdef __APPLE__
 dc_project_tools_require_isolated_commands(&tools,0);
#endif
 int stopped=0;ah_hooks h={.user=&stopped,.cancelled=cancel,.now_ms=now};
 int approval=-1,effect=-1;char error[512];char *out=NULL;
 /* 正确哈希放行；不匹配与 new 目标已存在均不派发，也不改变文件。 */
 J *ok=expect("a.txt","printf 'two\\n' > a.txt","a.txt",one);
 assert(tools.check(tools.ctx,"shell",ok,&approval,&effect,error,sizeof error)==AH_DONE);
#ifndef __APPLE__
 assert(tools.call(tools.ctx,"shell",ok,&h,32768,1000,&out)==AH_DONE);free(out);out=NULL;
 read_text(root,"a.txt",body,sizeof body);assert(!strcmp(body,"two\n"));
#else
 (void)three;(void)body;
#endif
 json_object_put(ok);
#ifdef __APPLE__
 const char *stale_hash="0000000000000000000000000000000000000000000000000000000000000000";
#else
 const char *stale_hash=one;
#endif
 J *stale=expect("a.txt","touch should-not-exist","a.txt",stale_hash);
 assert(tools.check(tools.ctx,"shell",stale,&approval,&effect,error,sizeof error)==AH_FAILED);
 assert(strstr(error,"file_version_conflict"));
 out=NULL;assert(tools.call(tools.ctx,"shell",stale,&h,32768,1000,&out)==AH_FAILED);
 assert(out&&strstr(out,"file_version_conflict"));free(out);out=NULL;
 assert(!exists(root,"should-not-exist"));
 json_object_put(stale);
 J *new_existing=expect("a.txt","touch should-not-exist","a.txt","new");
 assert(tools.check(tools.ctx,"shell",new_existing,&approval,&effect,error,sizeof error)==AH_FAILED);
 json_object_put(new_existing);
#ifndef __APPLE__
 J *absent=expect("b.txt","printf 'three\\n' > b.txt","b.txt","new");
 assert(tools.check(tools.ctx,"shell",absent,&approval,&effect,error,sizeof error)==AH_DONE);
 assert(tools.call(tools.ctx,"shell",absent,&h,32768,1000,&out)==AH_DONE);free(out);out=NULL;
 read_text(root,"b.txt",body,sizeof body);assert(!strcmp(body,"three\n"));
 json_object_put(absent);
 /* 第二个写入者用过期哈希不会覆盖第一个结果。 */
 J *second=expect("b.txt","printf 'one\\n' > b.txt","b.txt","new");
 assert(tools.check(tools.ctx,"shell",second,&approval,&effect,error,sizeof error)==AH_FAILED);
 json_object_put(second);
 (void)three;
#endif
 J *bad=json_tokener_parse("{\"command\":\"cat a.txt\",\"expected_sha256\":{\"../x\":\"new\"}}");
 assert(tools.check(tools.ctx,"shell",bad,&approval,&effect,error,sizeof error)==AH_INVALID_ARGUMENTS);json_object_put(bad);
 bad=json_tokener_parse("{\"command\":\"cat a.txt\",\"expected_sha256\":{}}");
 assert(tools.check(tools.ctx,"shell",bad,&approval,&effect,error,sizeof error)==AH_INVALID_ARGUMENTS);json_object_put(bad);
 bad=json_tokener_parse("{\"command\":\"cat a.txt\",\"expected_sha256\":{\"a.txt\":\"NEW\"}}");
 assert(tools.check(tools.ctx,"shell",bad,&approval,&effect,error,sizeof error)==AH_INVALID_ARGUMENTS);json_object_put(bad);
 dc_project_tools_close(&tools);
 puts("PASS shell expected_sha256 preconditions, stale conflict no dispatch, absent/new creation and invalid map refusal");
 return 0;
}
