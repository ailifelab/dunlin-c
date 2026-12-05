#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "dunlin/desktop.h"
#include "../dunlin-compact/platform/macos/workspace_local_bundle.h"
#include <json-c/json.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
static const char first_script[]="P2_ENTRY_VALUE=kept; cd nested; builtin printf 'first=%s\\n' \"$P2_ENTRY_VALUE\"; builtin pwd";
static const char second_script[]="builtin printf 'second=%s\\n' \"$P2_ENTRY_VALUE\"; builtin pwd";
static unsigned checks;
#define CHECK(x) do{checks++;if(!(x)){fprintf(stderr,"FAIL entry line %d: %s\n",__LINE__,#x);exit(1);}}while(0)
static J *get(J *o,const char *k){J *v=NULL;if(o)json_object_object_get_ex(o,k,&v);return v;}
static const char *text(J *o,const char *k){return json_object_get_string(get(o,k));}
static J *take(char *raw){CHECK(raw);J *v=json_tokener_parse(raw);dc_free(raw);CHECK(v);return v;}
typedef struct {int step,calls,unexpected;char sid[65];} approval_state;
static int approve(void *raw,const char *name,const char *wire){
 approval_state *s=raw;s->calls++;
 J *args=wire?json_tokener_parse(wire):NULL;
 const char *script=text(args,"command"),*sid=text(args,"session_id");
 int ok=name&&!strcmp(name,"shell_session_run")&&script&&
  !strcmp(script,s->step?second_script:first_script)&&
  json_object_object_length(args)==(s->step?2:1)&&
  (s->step?(sid&&!strcmp(sid,s->sid)):!sid);
 if(!ok)s->unexpected++;
 printf("approval step=%d allowed_fixed_script=%d\n",s->step,ok);fflush(stdout);
 json_object_put(args);return ok;
}
static void event(void *u,const char *kind,const char *detail){(void)u;(void)kind;(void)detail;}
static int cancelled(void *u){(void)u;return 0;}
static void request(dc_store *s,const char *wire){J *v=take(dc_workspace_request(s,wire));if(!json_object_get_boolean(get(v,"ok")))fprintf(stderr,"API %s: %s\n",wire,json_object_to_json_string_ext(v,0));CHECK(json_object_get_boolean(get(v,"ok")));json_object_put(v);}
static J *receipt(sqlite3 *db,const char *chat,int expected_count){
 sqlite3_stmt *q=NULL;CHECK(sqlite3_prepare_v2(db,"SELECT state FROM chats WHERE id=?",-1,&q,NULL)==SQLITE_OK);sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT);CHECK(sqlite3_step(q)==SQLITE_ROW);
 J *state=json_tokener_parse((const char*)sqlite3_column_text(q,0));sqlite3_finalize(q);CHECK(state);
 J *messages=get(state,"messages"),*last=NULL;int count=0;
 for(size_t i=0;i<json_object_array_length(messages);i++){J *row=json_object_array_get_idx(messages,i);const char *role=text(row,"role");if(role&&!strcmp(role,"tool")){last=row;count++;}}
 CHECK(count==expected_count&&last);const char *content=text(last,"content");CHECK(content);J *r=json_tokener_parse(content);CHECK(r);json_object_put(state);return r;
}
int main(int argc,char **argv){
 CHECK(argc==4);workspace_local_bundle helper;CHECK(workspace_local_bundle_resolve(&helper));
 dc_store *s=dc_open(argv[1]);CHECK(s);sqlite3 *db=NULL;char path[4096];snprintf(path,sizeof path,"%s/conversations.sqlite",argv[1]);CHECK(sqlite3_open_v2(path,&db,SQLITE_OPEN_READONLY,NULL)==SQLITE_OK);
 const char *modes[]={"request","agent","full-access"};char prior[3][65]={{0}};
 char settings[2048];snprintf(settings,sizeof settings,"{\"base_url\":\"http://127.0.0.1:%s/v1\",\"model\":\"fixture\",\"protocol\":\"chat\",\"stream\":false,\"desktop_auth\":\"none\",\"desktop_tools\":\"ask\",\"desktop_persistent_shell\":true,\"max_rounds\":6,\"max_tokens\":256}",argv[3]);
 for(int mode=0;mode<3;mode++){
  char chat[64],wire[512];snprintf(chat,sizeof chat,"entry-%s",modes[mode]);CHECK(dc_add_chat(s,chat,chat,argv[2]));
  snprintf(wire,sizeof wire,"{\"op\":\"chats.update\",\"id\":\"%s\",\"field\":\"model\",\"value\":\"fixture\"}",chat);request(s,wire);
  snprintf(wire,sizeof wire,"{\"op\":\"permissions.set\",\"chat\":\"%s\",\"mode\":\"%s\"}",chat,modes[mode]);request(s,wire);
  approval_state a={0};dc_hooks hooks={&a,event,approve,cancelled};
  for(int step=0;step<2;step++){
   a.step=step;int committed=0;char prompt[128];snprintf(prompt,sizeof prompt,"P2_ENTRY_%s_%s",modes[mode],step?"second":"first");
   J *result=take(dc_run_message_with_secret(s,chat,settings,prompt,&hooks,NULL,NULL,&committed));
   printf("result mode=%s step=%d %s\n",modes[mode],step,json_object_to_json_string_ext(result,0));fflush(stdout);
   CHECK(committed);CHECK(text(result,"status")&&!strcmp(text(result,"status"),"completed"));json_object_put(result);
   J *r=receipt(db,chat,step+1);printf("actual_receipt mode=%s step=%d %s\n",modes[mode],step,json_object_to_json_string_ext(r,0));
   CHECK(text(r,"state")&&!strcmp(text(r,"state"),"completed"));CHECK(json_object_get_int(get(r,"exit_code"))==0);
   const char *sid=text(r,"session_id"),*output=text(r,"output");CHECK(sid&&strlen(sid)==64&&output);
   char expected[8192];snprintf(expected,sizeof expected,"%s=kept\n%s/nested\n",step?"second":"first",argv[2]);CHECK(!strcmp(output,expected));
   if(!step)snprintf(a.sid,sizeof a.sid,"%s",sid);else CHECK(!strcmp(a.sid,sid));
   CHECK(a.calls==step+1&&a.unexpected==0);json_object_put(r);
  }
  for(int i=0;i<mode;i++)CHECK(strcmp(a.sid,prior[i]));snprintf(prior[mode],65,"%s",a.sid);
  sqlite3_stmt *q=NULL;CHECK(sqlite3_prepare_v2(db,"SELECT count(*),sum(allowed),sum(tool='shell_session_run') FROM grant_records WHERE chat=?",-1,&q,NULL)==SQLITE_OK);sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT);CHECK(sqlite3_step(q)==SQLITE_ROW);CHECK(sqlite3_column_int(q,0)==2&&sqlite3_column_int(q,1)==2&&sqlite3_column_int(q,2)==2);sqlite3_finalize(q);
  printf("PASS ordinary dc_run_message mode=%s two real exchanges, exact session reuse and two forced-REQUEST callbacks/grants\n",modes[mode]);fflush(stdout);
 }
 sqlite3_close(db);dc_close(s);printf("PASS %u ordinary-entry integration checks\n",checks);return 0;
}
