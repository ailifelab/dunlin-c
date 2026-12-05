/* Independent public-API host. Real macOS files; injected admission proof is
 * a labelled fixture, not a real target meter or Desktop integration. */
#define _DARWIN_C_SOURCE 1
#include <dunlin/result_capture.h>
#include <dunlin/content_hash.h>
#include <json-c/json.h>
#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <stdarg.h>
#include "result_capture_faults.h"
#ifdef RESULT_CAPTURE_FAULT_HOST
static const char *fault_mode;
static int fault_active;
static unsigned fault_hits;
ssize_t result_capture_test_pwrite(int fd,const void *p,size_t n,off_t at){
 if(fault_active&&(!strcmp(fault_mode,"raw-enospc")?at>=DL_RESULT_CAPTURE_DATA_OFFSET:1)){fault_hits++;errno=!strcmp(fault_mode,"raw-enospc")?ENOSPC:EIO;return -1;}
 return pwrite(fd,p,n,at);
}
int result_capture_test_fcntl(int fd,int cmd,...){
 va_list ap;va_start(ap,cmd);
 if(cmd==F_DUPFD_CLOEXEC){int low=va_arg(ap,int);va_end(ap);return fcntl(fd,cmd,low);}
 if(cmd==F_PREALLOCATE){fstore_t *p=va_arg(ap,fstore_t *);va_end(ap);if(!strcmp(fault_mode,"allocation-enospc")){fault_hits++;errno=ENOSPC;return -1;}return fcntl(fd,cmd,p);}
 va_end(ap);assert(cmd==F_FULLFSYNC);return fcntl(fd,cmd);
}
#endif
typedef struct json_object J;
typedef struct {int coordinator,route_ok,target_ok;ah_status stop;unsigned routes,targets,releases,stop_calls;size_t bound;const char *mode;} host;
static int coordinator(void *u){return ((host *)u)->coordinator;}
static ah_status stop(void *u){host *h=u;h->stop_calls++;return !strcmp(h->mode,"cancel-after-allocate")&&h->stop_calls>1?AH_CANCELLED:h->stop;}
static ah_status route(void *u,const ah_tool_reservation_view_v1 *v,dl_result_capture_route_bound *b){
 host *h=u;(void)v;h->routes++;if(!h->route_ok)return AH_DENIED;
 b->raw_bytes=128;b->paired_json_bytes=h->bound;b->complete_enforced=1;b->pending_operation_enforced=1;
 b->text_only_no_external_artifacts=1;b->hold=h;
 if(!strcmp(h->mode,"unknown-bound"))b->complete_enforced=0;
 if(!strcmp(h->mode,"missing-route-hold"))b->hold=NULL;
 if(!strcmp(h->mode,"artifacts"))b->text_only_no_external_artifacts=0;
 if(!strcmp(h->mode,"missing-pending-proof"))b->pending_operation_enforced=0;dc_sha256("fixture-route",13,b->generation);return AH_DONE;
}
static ah_status target(void *u,const ah_tool_reservation_view_v1 *v,const dl_result_capture_route_bound *b,const char *key,void **hold,char hash[65]){
 host *h=u;(void)v;(void)b;assert(strlen(key)==64);h->targets++;if(!h->target_ok)return AH_DENIED;
 *hold=!strcmp(h->mode,"missing-target-hold")?NULL:h;dc_sha256("fixture-target",14,hash);return AH_DONE;
}
static void release(void *u,void *hold){assert(u==hold);((host *)u)->releases++;}
static ah_status evaluate(void *u,const J *row){size_t max=*(size_t *)u;return strlen(json_object_to_json_string_ext((J *)row,JSON_C_TO_STRING_PLAIN))<=max?AH_DONE:AH_BUDGET;}
static void id(char out[65],const char *text){dc_sha256(text,strlen(text),out);}
static J *pair(void){return json_tokener_parse("{\"role\":\"tool\",\"tool_call_id\":\"call-A\",\"content\":\"receipt\"}");}
static J *pending(const char *op){J *s=json_tokener_parse("{\"pending\":\"call-A\",\"pending_arguments\":\"{}\",\"messages\":[{\"tool_calls\":[{\"id\":\"call-A\"}]}]}");assert(s);json_object_object_add(s,AH_PENDING_OPERATION_KEY,json_object_new_string(op));return s;}
static void *wrong_thread(void *p){assert(!dl_result_capture_close(p));return NULL;}
#ifdef RESULT_CAPTURE_HOST_ENTRY
int result_capture_host_run(int argc,char **argv){
#else
int main(int argc,char **argv){
#endif
 assert(argc==3);const char *mode=argv[2];
#ifdef RESULT_CAPTURE_FAULT_HOST
 fault_mode=mode;
#endif
 int fd=open(argv[1],O_RDONLY|O_DIRECTORY);assert(fd>=0);
 host h={.coordinator=1,.route_ok=1,.target_ok=1,.stop=AH_DONE,.bound=1024,.mode=mode};
 dl_result_capture_options o={.rootfd=fd,.quota_bytes=1024*1024,.quota_files=64,
  .host={.user=&h,.is_coordinator=coordinator,.stop=stop,.route_acquire=route,.route_release=release,.next_request_acquire=target,.next_request_release=release}};
 id(o.scope,"scope");id(o.run,"run");id(o.principal,"principal");
 dl_result_capture *c=NULL;
 if(!strcmp(mode,"missing-provider")){o.host.next_request_acquire=NULL;assert(dl_result_capture_open(&o,&c)==AH_FAILED&&!c);close(fd);puts("missing-provider refused");return 0;}
 if(!strcmp(mode,"bad-root")){assert(!fchmod(fd,0755));assert(dl_result_capture_open(&o,&c)==AH_FAILED&&!c);assert(!fchmod(fd,0700));close(fd);puts("bad-root refused");return 0;}
 assert(dl_result_capture_open(&o,&c)==AH_DONE);dl_result_capture *other=NULL;assert(dl_result_capture_open(&o,&other)==AH_FAILED&&!other);
 pthread_t thread;assert(!pthread_create(&thread,NULL,wrong_thread,c));assert(!pthread_join(thread,NULL));
 size_t max=16000;J *envelope=pair();ah_tool_reservation_view_v1 v={.abi_version=1,.struct_size=sizeof v,.session_id="owned-session",.call_id="call-A",.name="owned-marker",.exact_arguments="{}",.paired_envelope=envelope,.limits=ah_default_limits(),.proposal_sequence_known=1,.approval=1,.effect=1,.evaluate=evaluate,.evaluation_context=&max};
 const ah_tool_reservation_v1 *svc=dl_result_capture_service(c);assert(ah_tool_reservation_valid(svc));
 if(!strcmp(mode,"multi-revoke")){
  void *tickets[2]={0};char keys[2][65],ops[2][65],err[128];J *sources[2];
  for(unsigned i=0;i<2;i++){
   v.call_id=i?"call-B":"call-A";json_object_object_add(envelope,"tool_call_id",json_object_new_string(v.call_id));
   assert(svc->prepare(svc->user,&v,&tickets[i],err,sizeof err)==AH_DONE&&tickets[i]);assert(dl_result_capture_active_key(c,0,v.call_id,keys[i]));
   id(ops[i],v.call_id);sources[i]=pending(ops[i]);json_object_object_add(sources[i],"pending",json_object_new_string(v.call_id));
   J *messages=json_tokener_parse("[{\"tool_calls\":[{\"id\":\"call-A\"},{\"id\":\"call-B\"}]}]");assert(messages);json_object_object_add(sources[i],"messages",messages);
   char hash[65];id(hash,json_object_to_json_string_ext(sources[i],JSON_C_TO_STRING_PLAIN));assert(dl_result_capture_bind_pending(c,sources[i],hash,7+i,DL_RESULT_CAPTURE_PENDING_ACKED)==AH_DONE);
  }
  for(unsigned i=0;i<2;i++)assert(dl_result_capture_dispatch_ready(c,keys[i],ops[i])==AH_DONE);
  char wrong[65];id(wrong,"conflict");assert(dl_result_capture_bind_pending(c,sources[0],wrong,7,DL_RESULT_CAPTURE_PENDING_ACKED)==AH_FAILED);
  for(unsigned i=0;i<2;i++){
   assert(dl_result_capture_dispatch_ready(c,keys[i],ops[i])==AH_DENIED);dl_result_capture_cold_record cold;assert(dl_result_capture_cold_read(c,keys[i],&cold)==AH_DONE&&!(cold.flags&DL_RESULT_CAPTURE_PENDING_ACK)&&(cold.flags&DL_RESULT_CAPTURE_PENDING_UNCERTAIN_FLAG));
   ah_tool_reservation_finish_v1 f={.disposition=AH_RESERVATION_NOT_DISPATCHED};svc->finish(svc->user,tickets[i],&f);json_object_put(sources[i]);
  }
  assert(h.releases==4&&dl_result_capture_close(c));json_object_put(envelope);close(fd);puts("multi-ticket revocation/cleanup PASS");return 0;
 }
 if(!strcmp(mode,"cancel"))h.stop=AH_CANCELLED;
 if(!strcmp(mode,"timeout"))h.stop=AH_TIMEOUT;
 if(!strcmp(mode,"route"))h.route_ok=0;
 if(!strcmp(mode,"target"))h.target_ok=0;
 if(!strcmp(mode,"loop-budget"))max=128;
 if(!strcmp(mode,"quota")) {assert(dl_result_capture_close(c));o.quota_bytes=4096;assert(dl_result_capture_open(&o,&c)==AH_DONE);svc=dl_result_capture_service(c);}
 if(!strcmp(mode,"coordinator"))h.coordinator=0;
 void *ticket=NULL;char error[128];ah_status rc=svc->prepare(svc->user,&v,&ticket,error,sizeof error);
 int veto=!strcmp(mode,"cancel-after-allocate")||!strcmp(mode,"allocation-enospc")||!strcmp(mode,"unknown-bound")||!strcmp(mode,"missing-route-hold")||!strcmp(mode,"missing-target-hold")||!strcmp(mode,"missing-pending-proof")||!strcmp(mode,"artifacts")||!strcmp(mode,"cancel")||!strcmp(mode,"timeout")||!strcmp(mode,"route")||!strcmp(mode,"target")||!strcmp(mode,"loop-budget")||!strcmp(mode,"quota")||!strcmp(mode,"coordinator");
 if(veto){assert(rc!=AH_DONE);
#ifdef RESULT_CAPTURE_FAULT_HOST
 if(!strcmp(mode,"allocation-enospc"))assert(rc==AH_FAILED&&fault_hits);
#endif
 h.coordinator=1;if(ticket){ah_tool_reservation_finish_v1 f={.disposition=AH_RESERVATION_NOT_DISPATCHED};svc->finish(svc->user,ticket,&f);}assert(dl_result_capture_close(c));close(fd);json_object_put(envelope);printf("%s veto before effect\n",mode);return 0;}
 assert(rc==AH_DONE&&ticket);assert(!dl_result_capture_close(c));char key[65],op[65],hash[65];assert(dl_result_capture_active_key(c,0,"call-A",key));char filename[80];snprintf(filename,sizeof filename,"cap-%s",key);struct stat physical;assert(!fstatat(fd,filename,&physical,AT_SYMLINK_NOFOLLOW));assert((physical.st_mode&0777)==0600&&physical.st_blocks*512>=DL_RESULT_CAPTURE_DATA_OFFSET+128);printf("physical allocated=%lld logical=%lld mode=0600\n",(long long)physical.st_blocks*512,(long long)physical.st_size);
 id(op,"owned-operation");J *source=pending(op);id(hash,json_object_to_json_string_ext(source,JSON_C_TO_STRING_PLAIN));
 assert(dl_result_capture_dispatch_ready(c,key,op)==AH_DENIED);
 assert(dl_result_capture_bind_pending(c,source,hash,7,DL_RESULT_CAPTURE_PENDING_ACKED)==AH_DONE);
 assert(dl_result_capture_bind_pending(c,source,hash,7,DL_RESULT_CAPTURE_PENDING_ACKED)==AH_DONE);
 assert(dl_result_capture_dispatch_ready(c,key,op)==AH_DONE);
 int rebind=!strncmp(mode,"rebind-",7);
 if(rebind){dl_result_capture_pending_outcome outcome=DL_RESULT_CAPTURE_PENDING_ACKED;uint64_t tx=7;
  if(!strcmp(mode,"rebind-failed"))outcome=DL_RESULT_CAPTURE_PENDING_FAILED;
  else if(!strcmp(mode,"rebind-uncertain"))outcome=DL_RESULT_CAPTURE_PENDING_UNCERTAIN;
  else if(!strcmp(mode,"rebind-tx"))tx++;
  else if(!strcmp(mode,"rebind-source"))id(hash,"different-source");
  else if(!strcmp(mode,"rebind-args"))json_object_object_add(source,"pending_arguments",json_object_new_string("{\"x\":1}"));
  else if(!strcmp(mode,"rebind-op")){id(op,"different-operation");json_object_object_add(source,AH_PENDING_OPERATION_KEY,json_object_new_string(op));}
  else assert(0);
  assert(dl_result_capture_bind_pending(c,source,hash,tx,outcome)==AH_FAILED);assert(dl_result_capture_dispatch_ready(c,key,op)==AH_DENIED);
  void *next=NULL;assert(svc->prepare(svc->user,&v,&next,error,sizeof error)==AH_FAILED&&!next);
 }
 const char invalid[]={(char)0xff,(char)0x80,0};const char *raw=!strcmp(mode,"null")?NULL:!strcmp(mode,"invalid-utf8")?invalid:"raw receipt";
 ah_tool_reservation_return_v1 ret={.status=AH_UNKNOWN,.output=raw,.max_output_bytes=128};
#ifdef RESULT_CAPTURE_FAULT_HOST
 fault_active=!strcmp(mode,"raw-enospc");
#endif
 svc->returned(svc->user,ticket,&ret);
#ifdef RESULT_CAPTURE_FAULT_HOST
 fault_active=0;
#endif
 dl_result_capture_cold_record cold;assert(dl_result_capture_cold_read(c,key,&cold)==AH_DONE&&cold.raw_status==AH_UNKNOWN&&cold.replay_forbidden);
 if(!strcmp(mode,"raw-enospc")){assert(!cold.raw_bytes&&(cold.flags&DL_RESULT_CAPTURE_CAPTURE_FAILED)&&!(cold.flags&DL_RESULT_CAPTURE_HAS_RAW));}
 else {assert(cold.raw_bytes==(raw?strlen(raw):0));char rawhash[65];dc_sha256(raw,raw?strlen(raw):0,rawhash);assert(!strcmp(rawhash,cold.raw_hash));}
 J *row=pair();dl_result_capture_source_pair p={.proposal_sequence=0,.source_sequence=1,.transaction=8,.loop_pair=row,.canonical_pair=row};memcpy(p.key,key,65);
 int postcommit=0;
 if(rebind||!strcmp(mode,"raw-enospc")){assert(dl_result_capture_save_check(c,8,&p,1)==AH_FAILED);assert(dl_result_capture_save_check(c,42,NULL,0)==AH_DONE);assert(dl_result_capture_save_ack(c,42,NULL,0,1));}
 else {
  assert(dl_result_capture_save_check(c,8,&p,1)==AH_DONE);
  if(!strcmp(mode,"commit-metadata-eio")){
#ifdef RESULT_CAPTURE_FAULT_HOST
   fault_active=1;assert(!dl_result_capture_save_ack(c,8,&p,1,1)&&fault_hits);fault_active=0;postcommit=1;
   assert(dl_result_capture_dispatch_ready(c,key,op)==AH_DENIED);
   assert(dl_result_capture_save_ack(c,42,NULL,0,1)); /* no false SQL rollback or unrelated-save latch */
#else
   assert(0);
#endif
  }
  else if(!strcmp(mode,"batch-change")){json_object_object_add(row,"content",json_object_new_string("changed"));assert(dl_result_capture_save_check(c,8,&p,1)==AH_FAILED);assert(!dl_result_capture_save_ack(c,8,&p,1,1));postcommit=1;}
  else if(!strcmp(mode,"batch-subset")){assert(!dl_result_capture_save_ack(c,8,NULL,0,1));postcommit=1;}
  else if(!strcmp(mode,"abort")){assert(!dl_result_capture_save_abort(c,9));assert(dl_result_capture_save_abort(c,8));assert(dl_result_capture_save_check(c,8,&p,1)==AH_DONE);assert(dl_result_capture_save_ack(c,8,&p,1,0));}
  else {assert(dl_result_capture_save_ack(c,9,NULL,0,1));assert(dl_result_capture_save_ack(c,8,&p,1,1));}
 }
 ah_tool_reservation_finish_v1 f={.disposition=rebind||postcommit||!strcmp(mode,"raw-enospc")||!strcmp(mode,"abort")?AH_RESERVATION_DISPATCHED_UNPAIRED:AH_RESERVATION_PAIRED_COMMITTED,.loop_status=AH_UNKNOWN,.message=row,.sequence=1};svc->finish(svc->user,ticket,&f);assert(h.releases==2);
 assert(dl_result_capture_cold_read(c,key,&cold)==AH_DONE&&cold.replay_forbidden);
 if(!strcmp(mode,"cold-corrupt")){int damaged=openat(fd,filename,O_WRONLY|O_NOFOLLOW);assert(damaged>=0);assert(pwrite(damaged,"!",1,DL_RESULT_CAPTURE_DATA_OFFSET)==1&&!fsync(damaged)&&!close(damaged));assert(dl_result_capture_cold_read(c,key,&cold)==AH_FAILED);assert(dl_result_capture_close(c));json_object_put(source);json_object_put(row);json_object_put(envelope);close(fd);puts("cold raw corruption refused/retained PASS");return 0;}
 assert(dl_result_capture_close(c));
 assert(dl_result_capture_open(&o,&c)==AH_DONE);assert(dl_result_capture_cold_read(c,key,&cold)==AH_DONE);assert(dl_result_capture_dispatch_ready(c,key,op)==AH_DENIED);
 svc=dl_result_capture_service(c);ticket=NULL;assert(svc->prepare(svc->user,&v,&ticket,error,sizeof error)==AH_DENIED&&ticket);f.disposition=AH_RESERVATION_NOT_DISPATCHED;svc->finish(svc->user,ticket,&f);
 assert(dl_result_capture_close(c));json_object_put(source);json_object_put(row);json_object_put(envelope);close(fd);printf("%s physical/raw/pending/source/cold PASS\n",mode);return 0;
}
