#define _DARWIN_C_SOURCE
#include "dunlin/desktop.h"
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define CHECK(x) do{if(!(x)){fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);exit(1);}}while(0)
static double seconds(void){return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1e9;}
typedef struct {double started;int cancel,approvals;} host;
static int cancelled(void *raw){host *h=raw;return h->cancel&&seconds()-h->started>=2;}
static int approve(void *raw,const char *tool,const char *arguments){
 host *h=raw;h->approvals++;json_object *args=json_tokener_parse(arguments),*exe=NULL,*argv=NULL,*timeout=NULL;
 int ok=args&&!strcmp(tool,"exec")&&json_object_object_length(args)==3&&
  json_object_object_get_ex(args,"executable",&exe)&&!strcmp(json_object_get_string(exe),"/bin/sleep")&&
  json_object_object_get_ex(args,"argv",&argv)&&json_object_array_length(argv)==1&&
  !strcmp(json_object_get_string(json_object_array_get_idx(argv,0)),"300")&&
  json_object_object_get_ex(args,"timeout_ms",&timeout)&&json_object_get_int(timeout)==310000;
 printf("FIXED_COMMAND_APPROVAL %d\n",ok);fflush(stdout);json_object_put(args);return ok;
}
int main(int argc,char **argv){
 CHECK(argc==4);dc_store *store=dc_open(argv[1]);CHECK(store);
 char settings[1024];snprintf(settings,sizeof settings,"{\"base_url\":\"http://127.0.0.1:%s/v1\",\"model\":\"owned-timeout-peer\",\"protocol\":\"chat\",\"stream\":false,\"desktop_auth\":\"none\",\"desktop_tools\":\"ask\",\"tool_timeout_ms\":330000,\"task_timeout_ms\":0,\"max_tokens\":256}",argv[3]);
 for(int cancel=0;cancel<2;cancel++){
  const char *chat=cancel?"cancel":"long";CHECK(dc_add_chat(store,chat,chat,argv[2]));
  host h={.started=seconds(),.cancel=cancel};dc_hooks hooks={.user=&h,.approve=approve,.cancelled=cancelled};
  int committed=0;char *result=dc_run_message_with_secret(store,chat,settings,chat,&hooks,NULL,NULL,&committed);
  CHECK(result);printf("NATIVE_RESULT seconds=%.3f %s\n",seconds()-h.started,result);fflush(stdout);
  json_object *row=json_tokener_parse(result),*status=NULL;CHECK(row&&json_object_object_get_ex(row,"status",&status));
  CHECK(!strcmp(json_object_get_string(status),cancel?"cancelled":"completed"));
  CHECK(h.approvals==1&&committed);CHECK(cancel||seconds()-h.started>=300);
  json_object_put(row);dc_free(result);
 }
 dc_close(store);puts("PASS signed native SDK, fixed sleep 300 approval, settlement and explicit cancellation; no SwiftUI or live model acceptance");return 0;
}
