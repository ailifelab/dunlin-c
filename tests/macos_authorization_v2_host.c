#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "dunlin/desktop.h"
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct {struct json_object *prompts;int allow;} host;
static int approve(void *ctx,const char *tool,const char *args){
 host *h=ctx;
 json_object_array_add(h->prompts,json_object_new_string(tool));
 if(h->allow!=2)return h->allow;
 /* 本组夹具只授权顺序、文件、正文和版本完全相符的两条动作，其他提案一律拒绝。 */
 static const char *const expected[]={
    "{\"path\": \"receipt.txt\", \"text\": \"PRIVATE_WRITE_BODY\", \"expected_sha256\": \"new\"}",
    "{\"path\": \"receipt.txt\", \"text\": \"PRIVATE_WRITE_BODY\", \"expected_sha256\": \"97fe792a9d67e9403a20068046f40bec227412681849a84d455db942ddbdd05e\"}"
 };
 size_t step=json_object_array_length(h->prompts);
 return step>=1&&step<=2&&!strcmp(tool,"write_file")&&args&&!strcmp(args,expected[step-1]);
}
static int cancelled(void *ctx){(void)ctx;return 0;}
static char *read_text(const char *path){FILE *f=fopen(path,"rb");if(!f)return NULL;if(fseek(f,0,SEEK_END)){fclose(f);return NULL;}long n=ftell(f);if(n<0||n>65536||fseek(f,0,SEEK_SET)){fclose(f);return NULL;}char *s=calloc((size_t)n+1,1);if(!s||fread(s,1,(size_t)n,f)!=(size_t)n){free(s);s=NULL;}fclose(f);return s;}
int main(int argc,char **argv){
 if(argc!=5)return 2;char *config=read_text(argv[2]),*input=read_text(argv[3]);if(!config||!input)return 2;
 dc_store *s=dc_open(argv[1]);if(!s)return 3;host h={json_object_new_array(),!strcmp(argv[4],"fixture-write")?2:!strcmp(argv[4],"allow")};dc_hooks hooks={.user=&h,.approve=approve,.cancelled=cancelled};
 char *result=dc_run_with_secret(s,"owned",config,input,&hooks,"");if(!result)return 4;
 struct json_object *out=json_object_new_object();json_object_object_add(out,"result",json_tokener_parse(result));dc_free(result);result=dc_messages(s,"owned");json_object_object_add(out,"messages",result?json_tokener_parse(result):NULL);dc_free(result);result=dc_workspace_request(s,"{\"op\":\"grants.list\",\"chat\":\"owned\"}");json_object_object_add(out,"grantsReply",result?json_tokener_parse(result):NULL);dc_free(result);json_object_object_add(out,"prompts",h.prompts);
 printf("%s\n",json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN));json_object_put(out);dc_close(s);free(config);free(input);return 0;
}
