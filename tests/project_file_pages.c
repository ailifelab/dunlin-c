#define _XOPEN_SOURCE 700
#include "../desktop/project_files.h"
#include "dunlin/compact/tools.h"
#include "dunlin/content_hash.h"
#include <json-c/json.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
static struct json_object *get(struct json_object *j,const char *key){struct json_object *v=NULL;json_object_object_get_ex(j,key,&v);return v;}
static void put(const char *directory,const char *name,const char *text,size_t size){char path[4096];snprintf(path,sizeof path,"%s/%s",directory,name);int fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0600);assert(fd>=0);assert(write(fd,text,size)==(ssize_t)size);assert(!close(fd));}
static ah_status invoke(ah_tool_service *tools,const char *name,const char *path,int64_t offset,int64_t max,size_t budget,char **output){struct json_object *a=json_object_new_object();json_object_object_add(a,"path",json_object_new_string(path));if(offset>=0)json_object_object_add(a,"offset",json_object_new_int64(offset));if(max>=0)json_object_object_add(a,"max_bytes",json_object_new_int64(max));int approval=99,effect=99;char error[256]={0};ah_status checked=tools->check(tools->ctx,name,a,&approval,&effect,error,sizeof error);if(checked!=AH_DONE){*output=strdup(error);json_object_put(a);return checked;}assert(!approval&&!effect);ah_status status=tools->call(tools->ctx,name,a,NULL,budget,2000,output);json_object_put(a);return status;}
static void read_all(ah_tool_service *tools,const char *name,const char *text,size_t size,size_t budget){size_t offset=0;char *collected=calloc(size+1,1);char expected[65];dc_sha256(text,size,expected);do{char *raw=NULL;ah_status result=invoke(tools,"read_file",name,(int64_t)offset,-1,budget,&raw);if(result!=AH_DONE)fprintf(stderr,"read_file(%s) status=%d: %s\n",name,(int)result,raw?raw:"NULL");assert(result==AH_DONE&&raw);assert(strlen(raw)<=budget);struct json_object *page=json_tokener_parse(raw);assert(page);const char *value=json_object_get_string(get(page,"text"));size_t bytes=strlen(value);assert(ah_utf8_text(value,bytes));assert(!strcmp(json_object_get_string(get(page,"sha256")),expected));assert((size_t)json_object_get_int64(get(page,"offset"))==offset);assert((size_t)json_object_get_int64(get(page,"totalBytes"))==size);assert(bytes<=size-offset);memcpy(collected+offset,value,bytes);offset+=bytes;assert((size_t)json_object_get_int64(get(page,"nextOffset"))==offset);assert(json_object_get_boolean(get(page,"truncated"))==(offset<size));if(offset<size)assert(bytes>0);json_object_put(page);free(raw);}while(offset<size);assert(!memcmp(collected,text,size));free(collected);}
static void negatives(ah_tool_service *tools,const char *root){
 char *raw=NULL,path[4096],other[4096];
 const char *bad[]={"../README.md","/etc/passwd","docs/../README.md","missing.md"};
 for(unsigned i=0;i<4;i++){assert(invoke(tools,"read_file",bad[i],-1,-1,16384,&raw)!=AH_DONE);free(raw);}
 snprintf(path,sizeof path,"%s/link",root);assert(!symlink("README.md",path));
 snprintf(path,sizeof path,"%s/hard",root);snprintf(other,sizeof other,"%s/README.md",root);assert(!link(other,path));
 snprintf(path,sizeof path,"%s/pipe",root);assert(!mkfifo(path,0600));
 put(root,"invalid","\xff",1);put(root,"unicode","中",3);
 char *large=malloc(1048577);assert(large);memset(large,'x',1048577);put(root,"oversized",large,1048577);free(large);
 const char *unsafe[]={"link","hard","pipe","invalid","oversized"};
 for(unsigned i=0;i<5;i++){assert(invoke(tools,"read_file",unsafe[i],-1,-1,16384,&raw)!=AH_DONE);free(raw);}
 assert(invoke(tools,"read_file","unicode",1,-1,16384,&raw)==AH_INVALID_ARGUMENTS);free(raw);
 assert(invoke(tools,"read_file","unicode",4,-1,16384,&raw)==AH_INVALID_ARGUMENTS);free(raw);
 assert(invoke(tools,"read_file","unicode",0,1,16384,&raw)==AH_BUDGET);free(raw);
 assert(invoke(tools,"read_file","AGENTS.md",0,-1,1,&raw)==AH_BUDGET);free(raw);
 assert(invoke(tools,"read_file","AGENTS.md",0,7,16384,&raw)==AH_DONE);struct json_object *j=json_tokener_parse(raw);assert(strlen(json_object_get_string(get(j,"text")))==7);json_object_put(j);free(raw);
 j=json_object_new_object();json_object_object_add(j,"path",json_object_new_string("AGENTS.md"));json_object_object_add(j,"offset",json_object_new_string("0"));int approval=0,effect=0;char error[256];assert(tools->check(tools->ctx,"read_file",j,&approval,&effect,error,sizeof error)==AH_INVALID_ARGUMENTS);json_object_put(j);
 snprintf(path,sizeof path,"%s/hard",root);assert(!unlink(path));
 puts("PASS missing/traversal/symlink/hardlink/FIFO/nonUTF8/1MiB guards, byte ranges and impossible budgets");
}
int main(int argc,char **argv){(void)argv;char root[]="/tmp/dunlin-file-pages-XXXXXX";assert(mkdtemp(root));char *text=malloc(18000);memset(text,'a',18000);put(root,"AGENTS.md",text,16559);put(root,"README.md",text,17395);char docs[4096];snprintf(docs,sizeof docs,"%s/docs",root);assert(!mkdir(docs,0700));put(docs,"note.md","owned",5);ah_tool_service tools={0};assert(dc_project_tools_open(&tools,root,"readOnly"));char *raw=NULL;assert(invoke(&tools,"list_files","",-1,-1,16384,&raw)==AH_DONE);assert(strstr(raw,"AGENTS.md")&&strstr(raw,"README.md")&&strstr(raw,"docs"));free(raw);if(argc==1){read_all(&tools,"AGENTS.md",text,16559,16384);read_all(&tools,"README.md",text,17395,16384);}assert(invoke(&tools,"list_files","docs",-1,-1,16384,&raw)==AH_DONE);struct json_object *entries=json_tokener_parse(raw);assert(entries&&json_object_array_length(entries)==1);assert(!strcmp(json_object_get_string(get(json_object_array_get_idx(entries,0),"path")),"docs/note.md"));json_object_put(entries);free(raw);assert(invoke(&tools,"list_files","",-1,-1,16384,&raw)==AH_DONE);if(!strstr(raw,"docs"))fprintf(stderr,"second root listing unexpectedly lost entries: %s\n",raw);assert(strstr(raw,"AGENTS.md")&&strstr(raw,"README.md")&&strstr(raw,"docs"));free(raw);struct json_object *query=json_object_new_object();json_object_object_add(query,"op",json_object_new_string("files.read"));json_object_object_add(query,"path",json_object_new_string("README.md"));struct json_object *preview=dc_project_file_query(root,query);assert(preview&&strlen(json_object_get_string(get(preview,"text")))==17395&&!get(preview,"truncated"));json_object_put(preview);json_object_put(query);negatives(&tools,root);dc_project_tools_close(&tools);free(text);puts("PASS reported-size project files read in explicit pages at unchanged16KiB result budget; docs listing remains available");return 0;}
