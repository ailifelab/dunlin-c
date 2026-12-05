#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "../desktop/persistent_shell.h"
#include "../desktop/grants.h"
#include "dunlin/compact/json.h"
#include "dunlin/compact/runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
static int checks,requests,deny_base;
static const ah_hooks *active_hooks;
static int late(void *u){return clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000>=*(uint64_t *)u;}
#define CHECK(x) do{checks++;if(!(x)){fprintf(stderr,"FAIL desktop line %d: %s\n",__LINE__,#x);exit(1);}}while(0)
static struct json_object *schema(void *u){(void)u;return json_object_new_array();}
static ah_status check(void *u,const char *n,struct json_object *a,int *p,int *e,char *error,size_t cap){
 (void)u;(void)n;(void)a;*p=*e=1;if(deny_base){snprintf(error,cap,"project readOnly/noTools");return AH_DENIED;}return AH_DONE;
}
static ah_status never(void *u,const char *n,struct json_object *a,const ah_hooks *h,size_t c,unsigned t,char **o){
 (void)u;(void)n;(void)a;(void)h;(void)c;(void)t;(void)o;abort();
}
static int approve(void *u,const char *name,const char *args){(void)u;CHECK(!strcmp(name,"shell_session_run"));CHECK(strstr(args,"P2_")||strstr(args,"builtin"));requests++;return 1;}
static struct json_object *run(ah_tool_service *tools,dc_file_history_run *turn,const char *name,const char *raw,int grant,ah_status expected){
 struct json_object *args=dunlin_json_parse(raw,strlen(raw));CHECK(args);turn->authorized_arguments=raw;
 if(grant){turn->grant=dc_grant_begin(turn->store,turn->chat,name,raw);CHECK(turn->grant>0);CHECK(dc_grant_decide(turn->store,turn->grant,1,0));}else turn->grant=0;
 char *receipt=NULL;ah_status status=tools->call(tools->ctx,name,args,active_hooks,8192,3000,&receipt);
 CHECK(status==expected);struct json_object *out=receipt?dunlin_json_parse(receipt,strlen(receipt)):NULL;
 if(grant)CHECK(dc_grant_end(turn->store,turn->grant));
 free(receipt);json_object_put(args);return out;
}
static const char *text(struct json_object *o,const char *k){struct json_object *v=NULL;json_object_object_get_ex(o,k,&v);return json_object_get_string(v);}
int main(int argc,char **argv){
 CHECK(argc==2);struct stat root;CHECK(!stat(argv[1],&root));workspace_local_bundle helpers;CHECK(workspace_local_bundle_resolve(&helpers));
 dc_store store={0};CHECK(sqlite3_open(":memory:",&store.db)==SQLITE_OK);CHECK(dc_grants_schema(&store));store.shell_pool=dc_shell_pool_open();CHECK(store.shell_pool);
 ah_tool_service base={&store,schema,check,never};dc_file_history_run turn={.store=&store,.chat="chat-A",.run="owned-run",.proposal=1};strcpy(turn.call,"owned-call");
 dc_shell_tools_run scope={.base=&base,.turn=&turn,.root=argv[1],.device=(uint64_t)root.st_dev,.inode=(uint64_t)root.st_ino,.local_helper=&helpers};
 ah_tool_service tools;CHECK(dc_shell_tools(&scope,&tools));
 const char *first="{\"command\":\"P2_VALUE=desktop-kept; cd child; builtin pwd\"}";
 dunlin_permission_v2 policy={.request=approve};
 for(int mode=0;mode<3;mode++){
  char chat[32],second[512];snprintf(chat,sizeof chat,"mode-chat-%d",mode);turn.chat=chat;
  policy.mode=(dunlin_permission_mode)mode;int before=requests;
  CHECK(dunlin_permission_authorize(&policy,"shell_session_run",first));CHECK(requests==before+(mode==2?0:1));
  struct json_object *one=run(&tools,&turn,"shell_session_run",first,1,AH_DONE);CHECK(one&&strstr(text(one,"output"),"/child"));
  snprintf(second,sizeof second,"{\"command\":\"builtin printf 'P2_%%s' \\\"$P2_VALUE\\\"; builtin pwd\",\"session_id\":\"%s\"}",text(one,"session_id"));json_object_put(one);
  before=requests;CHECK(dunlin_permission_authorize(&policy,"shell_session_run",second));CHECK(requests==before+(mode==2?0:1));
  one=run(&tools,&turn,"shell_session_run",second,1,AH_DONE);CHECK(one&&strstr(text(one,"output"),"P2_desktop-kept")&&strstr(text(one,"output"),"/child"));json_object_put(one);
  CHECK(dc_shell_drop_chat(store.shell_pool,chat));
 }
 turn.chat="chat-A";
 struct json_object *a=run(&tools,&turn,"shell_session_run",first,1,AH_DONE);CHECK(a&&strstr(text(a,"output"),"/child"));char id[65];snprintf(id,sizeof id,"%s",text(a,"session_id"));json_object_put(a);
 char raw[512];snprintf(raw,sizeof raw,"{\"command\":\"builtin printf 'P2_%%s' \\\"$P2_VALUE\\\"\",\"session_id\":\"%s\"}",id);
 a=run(&tools,&turn,"shell_session_run",raw,0,AH_DENIED);json_object_put(a);
 a=run(&tools,&turn,"shell_session_run",raw,1,AH_DONE);CHECK(a&&strstr(text(a,"output"),"P2_desktop-kept"));json_object_put(a);
 /* A live slot cannot bypass changed capability or base project policy. */
 struct json_object *args=dunlin_json_parse(raw,strlen(raw));int p=1,e=1;char error[256];scope.local_helper=NULL;
 CHECK(tools.check(tools.ctx,"shell_session_run",args,&p,&e,error,sizeof error)==AH_TOOL_UNAVAILABLE&&p==0&&e==0);scope.local_helper=&helpers;
 /* A new run may choose Guest while an old local interpreter still exists.
  * Test the new run's real factory/check/call, not only the first launch. */
 dc_file_history_run next_turn=turn;next_turn.run="owned-next-run";next_turn.proposal=2;strcpy(next_turn.call,"owned-next-call");
 dc_shell_tools_run next_scope=scope;next_scope.turn=&next_turn;next_scope.local_helper=NULL;
 ah_tool_service next_tools;CHECK(dc_shell_tools(&next_scope,&next_tools));
 char blocked[512],marker[4096];snprintf(blocked,sizeof blocked,"{\"command\":\"P2_VALUE=must-not-run; builtin printf forbidden > P2_HELPER_SWITCH_MARKER\",\"session_id\":\"%s\"}",id);
 CHECK(snprintf(marker,sizeof marker,"%s/child/P2_HELPER_SWITCH_MARKER",argv[1])<(int)sizeof marker);CHECK(access(marker,F_OK)!=0);
 struct json_object *blocked_args=dunlin_json_parse(blocked,strlen(blocked));CHECK(blocked_args);
 int callbacks_before=requests;p=e=1;
 CHECK(next_tools.check(next_tools.ctx,"shell_session_run",blocked_args,&p,&e,error,sizeof error)==AH_TOOL_UNAVAILABLE&&p==0&&e==0);
 json_object_put(blocked_args);
 /* Even a previously granted exact effect cannot bypass the call-time check. */
 a=run(&next_tools,&next_turn,"shell_session_run",blocked,1,AH_TOOL_UNAVAILABLE);json_object_put(a);
 CHECK(access(marker,F_OK)!=0&&requests==callbacks_before);
 a=run(&next_tools,&next_turn,"shell_session_status","{}",0,AH_DONE);CHECK(a&&!strcmp(text(a,"session_id"),id));json_object_put(a);
 a=run(&tools,&turn,"shell_session_run",raw,1,AH_DONE);CHECK(a&&!strcmp(text(a,"session_id"),id)&&strstr(text(a,"output"),"P2_desktop-kept"));json_object_put(a);
 CHECK(access(marker,F_OK)!=0);
 puts("PASS actual live session -> new run helper=NULL: unavailable before dispatch, zero approval/effect, no marker/state mutation; STATUS remains available");
 deny_base=1;CHECK(tools.check(tools.ctx,"shell_session_run",args,&p,&e,error,sizeof error)==AH_DENIED);deny_base=0;json_object_put(args);
 turn.chat="chat-B";
 a=run(&tools,&turn,"shell_session_run",raw,1,AH_FAILED);json_object_put(a);
 a=run(&tools,&turn,"shell_session_run","{\"command\":\"builtin printf 'P2_%s' \\\"${P2_VALUE-unset}\\\"\"}",1,AH_DONE);CHECK(a&&strstr(text(a,"output"),"P2_unset"));
 char cancelled_args[512];snprintf(cancelled_args,sizeof cancelled_args,"{\"command\":\"/bin/sleep 2\",\"session_id\":\"%s\"}",text(a,"session_id"));json_object_put(a);
 uint64_t stop=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000+100;ah_hooks hooks={.user=&stop,.cancelled=late};active_hooks=&hooks;
 a=run(&tools,&turn,"shell_session_run",cancelled_args,1,AH_UNKNOWN);CHECK(a&&!strcmp(text(a,"state"),"cancelled"));json_object_put(a);active_hooks=NULL;
 a=run(&tools,&turn,"shell_session_run",cancelled_args,1,AH_FAILED);json_object_put(a);
 turn.chat="chat-A";scope.inode++;
 a=run(&tools,&turn,"shell_session_run",raw,1,AH_FAILED);json_object_put(a);scope.inode--;
 CHECK(dc_shell_drop_chat(store.shell_pool,"chat-B"));CHECK(dc_shell_drop_chat(store.shell_pool,"chat-A"));dc_shell_pool_close(store.shell_pool);CHECK(sqlite3_close(store.db)==SQLITE_OK);
 printf("PASS %d Desktop pool/actual SQLite approval controls; explicit base policy fixture; no model\n",checks);return 0;
}
