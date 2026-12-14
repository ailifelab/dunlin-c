#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "macos_discovery_process.h"
#include "macos_host_exec_policy.h"
#include <fcntl.h>
#include <unistd.h>
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
typedef struct {size_t observed;int stop;} sink;
static int cancelled(void *p){(void)p;return 0;}
static int output(void *p,const void *bytes,size_t n){(void)bytes;sink *s=p;s->observed+=n;return !s->stop;}
int main(int argc,char **arguments){
 if(argc==2){int root=open(arguments[1],O_RDONLY|O_DIRECTORY|O_NOFOLLOW);assert(root>=0);const char *why=NULL;struct json_object *a=json_tokener_parse("[\"compose\",\"up\"]"),*first=dc_host_action_plan(root,"/usr/local/bin/docker",a,&why);assert(first);json_object_put(a);struct json_object *words=NULL;assert(json_object_object_get_ex(first,"argv",&words)&&json_object_array_length(words)==3);assert(!strcmp(json_object_get_string(json_object_array_get_idx(words,2)),"--detach"));struct json_object *second=dc_host_action_plan(root,"/usr/local/bin/docker",words,&why);assert(second&&json_object_equal(first,second));json_object_put(first);json_object_put(second);close(root);puts("PASS shared detached lifecycle normalization is idempotent");}

 size_t n=105538;char *input=malloc(n+1);assert(input);memset(input,'x',n);memcpy(input+65535,"\xe4\xb8\xad",3);input[n]=0;
 const char *argv[]={"/bin/cat",NULL},*env[]={"PATH=/usr/bin:/bin","LANG=C",NULL};sink s={0};dl_job_worker worker={&s,cancelled,output};int code=-1,limited=0;
 ah_status status=dc_discovery_process(argv,env,-1,1,input,NULL,&worker,65536,5000,NULL,&code,&limited);
 printf("stream status=%d exit=%d observed=%zu prefix_limited=%d\n",status,code,s.observed,limited);assert(status==AH_DONE&&code==0&&limited&&s.observed==n);
 char *raw=NULL;s.observed=0;status=dc_discovery_process(argv,env,-1,1,input,NULL,&worker,65536,5000,&raw,&code,&limited);
 assert(status==AH_READ_FAILED&&raw==NULL&&s.observed==n);puts("PASS existing bounded UTF-8 capture contract unchanged");
 s.stop=1;status=dc_discovery_process(argv,env,-1,1,input,NULL,&worker,65536,5000,NULL,&code,&limited);assert(status==AH_UNKNOWN);free(input);
 puts("PASS discarded audit prefix does not stop byte stream; actual callback failure remains unknown");return 0;
}
