/* Signed production-chain fixture: mutate owned registration revision only
 * during approval to prove a stale target is refused before dispatch. */
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "dunlin/desktop.h"
#include "internal.h"
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct {struct json_object *prompts;int allow,mutate;dc_store *store;} host;
static int approve(void *ctx,const char *tool,const char *args){(void)args;host *h=ctx;json_object_array_add(h->prompts,json_object_new_string(tool));if(h->mutate&&!strcmp(tool,"ssh_exec")){if(sqlite3_exec(h->store->db,"UPDATE remote_hosts SET revision=revision+1",NULL,NULL,NULL)!=SQLITE_OK)return 0;}return h->allow;}
static int cancelled(void *ctx){(void)ctx;return 0;}
static char *read_text(const char *path){FILE *f=fopen(path,"rb");if(!f)return NULL;if(fseek(f,0,SEEK_END)){fclose(f);return NULL;}long n=ftell(f);if(n<0||n>65536||fseek(f,0,SEEK_SET)){fclose(f);return NULL;}char *s=calloc((size_t)n+1,1);if(!s||fread(s,1,(size_t)n,f)!=(size_t)n){free(s);s=NULL;}fclose(f);return s;}
int main(int argc,char **argv){
 if(argc!=5)return 2;char *config=read_text(argv[2]),*input=read_text(argv[3]);if(!config||!input)return 2;
 dc_store *s=dc_open(argv[1]);if(!s)return 3;host h={.prompts=json_object_new_array(),.allow=strcmp(argv[4],"deny")!=0,.mutate=!strcmp(argv[4],"mutate"),.store=s};dc_hooks hooks={.user=&h,.approve=approve,.cancelled=cancelled};
 char *result=dc_run_with_secret(s,"owned",config,input,&hooks,"");if(!result)return 4;
 struct json_object *out=json_object_new_object();json_object_object_add(out,"result",json_tokener_parse(result));dc_free(result);result=dc_messages(s,"owned");json_object_object_add(out,"messages",result?json_tokener_parse(result):NULL);dc_free(result);result=dc_workspace_request(s,"{\"op\":\"grants.list\",\"chat\":\"owned\"}");json_object_object_add(out,"grantsReply",result?json_tokener_parse(result):NULL);dc_free(result);json_object_object_add(out,"prompts",h.prompts);
 printf("%s\n",json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN));json_object_put(out);dc_close(s);free(config);free(input);return 0;
}
