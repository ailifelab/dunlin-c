#define _DARWIN_C_SOURCE 1
#include "background_jobs.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
/* Primitive dependency has no local command capability. The real job wrapper,
 * registry, SQLite store and its check/call implementations are not mocked. */
static struct json_object *empty(void *p){(void)p;return json_object_new_array();}
static ah_status absent(void *p,const char *n,struct json_object *a,int *approve,int *effect,char *e,size_t c){(void)p;(void)n;(void)a;(void)e;(void)c;*approve=*effect=0;return AH_TOOL_UNAVAILABLE;}
static ah_status no_call(void *p,const char *n,struct json_object *a,const ah_hooks *h,size_t c,unsigned t,char **out){(void)p;(void)n;(void)a;(void)h;(void)c;(void)t;*out=NULL;return AH_TOOL_UNAVAILABLE;}
int main(int argc,char **argv){
 assert(argc==2);dc_store *s=dc_open(argv[1]);assert(s);assert(dc_add_chat(s,"owned","Unbound SSH inspection",""));
 int fd=open(argv[1],O_RDONLY|O_DIRECTORY|O_NOFOLLOW);struct stat st;assert(fd>=0&&!fstat(fd,&st));close(fd);
 dc_file_history_run turn={.store=s,.chat="owned",.run="owned"};ah_tool_service base={NULL,empty,absent,no_call},tools={0};
 dc_background_tool_run run={.base=&base,.turn=&turn,.root=argv[1],.device=(uint64_t)st.st_dev,.inode=(uint64_t)st.st_ino,.effects=1};assert(dc_background_inspection_tools(&run,&tools));
 struct json_object *schema=tools.schema(tools.ctx);assert(schema);int count=0;
 for(size_t i=0;i<json_object_array_length(schema);i++){
  struct json_object *entry=json_object_array_get_idx(schema,i),*fn=NULL,*name=NULL;assert(json_object_object_get_ex(entry,"function",&fn)&&json_object_object_get_ex(fn,"name",&name));
  const char *n=json_object_get_string(name);assert(strcmp(n,"job_start"));if(!strcmp(n,"job_list")||!strcmp(n,"job_status")||!strcmp(n,"job_output")||!strcmp(n,"job_cancel"))count++;
 }assert(count==4);json_object_put(schema);
 struct json_object *args=json_tokener_parse("{\"command\":\"printf must-not-start\"}");int approve=9,effect=9;char message[512];
 assert(tools.check(tools.ctx,"job_start",args,&approve,&effect,message,sizeof message)==AH_DENIED&&!approve&&!effect);
 char *out=NULL;assert(tools.call(tools.ctx,"job_start",args,NULL,4096,1000,&out)==AH_DENIED&&out&&strstr(out,"no process dispatched"));free(out);json_object_put(args);
 sqlite3_stmt *q=NULL;assert(sqlite3_prepare_v2(s->db,"SELECT COUNT(*) FROM process_jobs",-1,&q,NULL)==SQLITE_OK&&sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_int(q,0)==0);sqlite3_finalize(q);dc_close(s);
 puts("PASS real inspection wrapper exposes four job controls; direct job_start check/call refused, zero jobs, no local execution");return 0;
}
