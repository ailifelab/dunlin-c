/* Actual unchanged public Loop/approved-effects + real owned disk source/spool.
 * No model/HTTP/App/SQLite copy. Faults explicitly labelled below. */
#define main retained_parent_marker_main
#include "result_capture_loop_fixture.h"
#undef main
#include <dunlin/result_capture.h>
#include <dunlin/content_hash.h>
#include <errno.h>
#include <pthread.h>
static int bind_fault;
static int revoke_fault;
static unsigned revoke_fault_hits;
static unsigned bind_fault_hits;
static const char *rebind_mode;
#include "result_capture_faults.h"
typedef struct {
 host marker;dl_result_capture *capture;dl_result_capture_options options;int async_owned;pthread_t caller;unsigned async_opens,async_closes;ah_session_service disk,service;ah_tool_service tools;const char *mode;
 char key[65],operation[65],pending_hash[65];J *pending_copy;
 uint64_t pending_tx;unsigned transactions,entropy,dispatches,body,pending_attempts,pair_commits,source_faults;
 unsigned order,prepare_order,approval_order,entropy_order,pending_order,bind_order,body_order;
 void *source_inner;ah_status repeat_status,ready_after;int closed_after,durable_revoked;
 char repeat_hash[65],repeat_op[65];unsigned revocation_io_hits;
} phost;
typedef struct {phost *host;void *inner;} please;
static ah_status psopen(void *u,const char *id,void **out,J **state){
 phost *h=u;if(h->async_owned){assert(!pthread_equal(h->caller,pthread_self()));assert(dl_result_capture_open(&h->options,&h->capture)==AH_DONE);h->async_opens++;}please *l=calloc(1,sizeof *l);assert(l);l->host=h;ah_status rc=h->disk.open(h->disk.ctx,id,&l->inner,state);
 if(rc!=AH_DONE){free(l);return rc;}h->source_inner=l->inner;*out=l;return rc;
}
static int pssave(void *u,J *state){
 please *l=u;phost *h=l->host;uint64_t tx=++h->transactions;
 J *messages=get(state,"messages");size_t n=json_object_array_length(messages),count=0;
 size_t before=n&&get(json_object_array_get_idx(messages,n-1),"tool_call_id")?n-1:n;
 dl_result_capture_source_pair pairs[DL_RESULT_CAPTURE_MAX_LIVE];if(dl_result_capture_save_collect(h->capture,state,state,before,tx,pairs,&count)!=AH_DONE)return -1;
 if(count&&!strcmp(h->mode,"result-source-fail")){h->source_faults++;assert(dl_result_capture_save_abort(h->capture,tx));return -1;}
 int pending=get(state,"pending")&&!h->pending_attempts;
 if(pending){
  h->pending_attempts++;h->pending_tx=tx;
  const char *raw=json_object_to_json_string_ext(state,JSON_C_TO_STRING_PLAIN);dc_sha256(raw,strlen(raw),h->pending_hash);
  assert(!json_object_deep_copy(state,&h->pending_copy,NULL));
  assert(!strcmp(json_object_get_string(get(state,"pending")),"reservation-before-call"));
  assert(strlen(json_object_get_string(get(state,AH_PENDING_OPERATION_KEY)))==64);
  if(!strcmp(h->mode,"pending-source-fail")){
   h->source_faults++;assert(dl_result_capture_bind_pending(h->capture,state,h->pending_hash,tx,DL_RESULT_CAPTURE_PENDING_FAILED)==AH_FAILED);assert(dl_result_capture_save_abort(h->capture,tx));return -1;
  }
 }
 int status=h->disk.save(l->inner,state);
 if(status){assert(dl_result_capture_save_abort(h->capture,tx));return status;}
 if(pending){
  h->pending_order=++h->order;
  if(!strcmp(h->mode,"pending-commit-uncertain")){
   h->source_faults++;assert(dl_result_capture_bind_pending(h->capture,state,h->pending_hash,tx,DL_RESULT_CAPTURE_PENDING_UNCERTAIN)==AH_FAILED);return -1;
  }
  if(!strcmp(h->mode,"bind-fsync-fail")){
   bind_fault=1;ah_status bound=dl_result_capture_bind_pending(h->capture,state,h->pending_hash,tx,DL_RESULT_CAPTURE_PENDING_ACKED);bind_fault=0;
   assert(bound==AH_FAILED&&bind_fault_hits);return -1;
  }
  if(!strcmp(h->mode,"pending-args-mismatch")){
   J *wrong=NULL;assert(!json_object_deep_copy(state,&wrong,NULL));assert(!json_object_object_add(wrong,"pending_arguments",json_object_new_string("{\"wrong\":1}")));
   assert(dl_result_capture_bind_pending(h->capture,wrong,h->pending_hash,tx,DL_RESULT_CAPTURE_PENDING_ACKED)==AH_FAILED);json_object_put(wrong);return -1;
  }
  assert(dl_result_capture_bind_pending(h->capture,state,h->pending_hash,tx,DL_RESULT_CAPTURE_PENDING_ACKED)==AH_DONE);
  assert(dl_result_capture_bind_pending(h->capture,state,h->pending_hash,tx,DL_RESULT_CAPTURE_PENDING_ACKED)==AH_DONE); /* exact repeat */
  h->bind_order=++h->order;
 }
 assert(dl_result_capture_save_ack(h->capture,tx,pairs,count,1));h->pair_commits+=(unsigned)count;return 0;
}
static void psclose(void *u){please *l=u;if(l->host->async_owned){assert(dl_result_capture_close(l->host->capture));l->host->capture=NULL;l->host->async_closes++;}l->host->source_inner=NULL;l->host->disk.close(l->inner);free(l);}
static int pcoord(void *u){(void)u;return 1;}
static ah_status pstop(void *u){(void)u;return AH_DONE;}
static int papprove(void *u,const char *name,const char *args){phost *h=u;h->approval_order=++h->order;return approve(&h->marker,name,args);}
static int pentropy(void *u,void *bytes,size_t n){phost *h=u;assert(n==32);arc4random_buf(bytes,n);h->entropy++;h->entropy_order=++h->order;return 1;}
static ah_status proute(void *u,const ah_tool_reservation_view_v1 *v,dl_result_capture_route_bound *b){
 phost *h=u;h->prepare_order=++h->order;assert(v->tools==&h->tools&&v->effect&&v->approval&&!strcmp(v->name,"write_marker"));
 int large=!strcmp(h->mode,"large-budget");b->raw_bytes=large?7000:512;b->paired_json_bytes=large?7900:1024;
 b->complete_enforced=1;b->pending_operation_enforced=1;b->text_only_no_external_artifacts=1;b->hold=h;
 dc_sha256(large?"owned-large-bound":"owned-small-bound",17,b->generation);return AH_DONE;
}
static ah_status pnext(void *u,const ah_tool_reservation_view_v1 *v,const dl_result_capture_route_bound *b,const char key[65],void **hold,char digest[65]){
 phost *h=u;(void)v;(void)b;memcpy(h->key,key,65);*hold=h;dc_sha256("target-fixture",14,digest);return AH_DONE;
}
static void prelease(void *u,void *hold){assert(u==hold);}
static ah_status pcall(void *u,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 (void)u;(void)name;(void)args;(void)hooks;(void)cap;(void)timeout;(void)out;assert(0);return AH_FAILED;
}
static void do_rebind(phost *h,const char *operation){
 J *source=NULL;assert(!json_object_deep_copy(h->pending_copy,&source,NULL));
 memcpy(h->repeat_op,operation,65);uint64_t tx=h->pending_tx;dl_result_capture_pending_outcome outcome=DL_RESULT_CAPTURE_PENDING_ACKED;
 int changed=!strcmp(h->mode,"source")||!strcmp(h->mode,"args")||!strcmp(h->mode,"operation")||
  !strcmp(h->mode,"transaction")||strstr(h->mode,"fault");
 if(!strcmp(h->mode,"args"))assert(!json_object_object_add(source,"pending_arguments",json_object_new_string("{\"different\":1}")));
 else if(!strcmp(h->mode,"operation")){
  h->repeat_op[0]=h->repeat_op[0]=='0'?'1':'0';assert(!json_object_object_add(source,AH_PENDING_OPERATION_KEY,json_object_new_string(h->repeat_op)));
 }else if(strcmp(h->mode,"exact")&&strcmp(h->mode,"failed")&&strcmp(h->mode,"uncertain")&&strcmp(h->mode,"transaction"))
  assert(!json_object_object_add(source,"_capture_source_revision",json_object_new_int(1)));
 if(!strcmp(h->mode,"transaction"))tx+=1000;
 if(!strcmp(h->mode,"failed"))outcome=DL_RESULT_CAPTURE_PENDING_FAILED;
 if(!strcmp(h->mode,"uncertain"))outcome=DL_RESULT_CAPTURE_PENDING_UNCERTAIN;
 const char *raw=json_object_to_json_string_ext(source,JSON_C_TO_STRING_PLAIN);dc_sha256(raw,strlen(raw),h->repeat_hash);
 /* A changed acknowledged source really goes through the unchanged public
  * disk store. FAILED/UNCERTAIN repeat ACKs are explicit boundary injections. */
 if(changed)assert(h->source_inner&&!h->disk.save(h->source_inner,source));
 if(strstr(h->mode,"fault"))revoke_fault=1;
 h->repeat_status=dl_result_capture_bind_pending(h->capture,source,h->repeat_hash,tx,outcome);
 h->revocation_io_hits=revoke_fault_hits;
 if(!strcmp(h->mode,"exact"))h->closed_after=0;
 else {void *ticket=NULL;char error[64];ah_tool_reservation_view_v1 v={.proposal_sequence_known=1};
 const ah_tool_reservation_v1 *svc=dl_result_capture_service(h->capture);
 h->closed_after=svc->prepare(svc->user,&v,&ticket,error,sizeof error)==AH_FAILED&&!ticket;
 if(ticket){ah_tool_reservation_finish_v1 f={.disposition=AH_RESERVATION_NOT_DISPATCHED};svc->finish(svc->user,ticket,&f);}}

 h->ready_after=dl_result_capture_dispatch_ready(h->capture,h->key,operation);
 dl_result_capture_cold_record cold;assert(dl_result_capture_cold_read(h->capture,h->key,&cold)==AH_DONE&&cold.replay_forbidden);
 h->durable_revoked=!(cold.flags&DL_RESULT_CAPTURE_PENDING_ACK)&&(cold.flags&DL_RESULT_CAPTURE_PENDING_UNCERTAIN_FLAG)&&cold.phase==DL_RESULT_CAPTURE_QUARANTINE;
 json_object_put(source);
}
static ah_status pexecute(void *u,const ah_tool_service *tools,const char *operation,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 phost *h=u;(void)args;(void)hooks;(void)timeout;h->dispatches++;assert(tools==&h->tools&&!strcmp(name,"write_marker")&&cap>=512);
 assert(h->prepare_order<h->approval_order&&h->approval_order<h->entropy_order&&h->entropy_order<h->pending_order&&h->pending_order<h->bind_order);
 assert(dl_result_capture_dispatch_ready(h->capture,h->key,operation)==AH_DONE);
 do_rebind(h,operation);
 if(h->ready_after==AH_DONE){
  h->body++;h->body_order=++h->order;memcpy(h->operation,operation,65);
  int fd=openat(h->marker.directory,"effect-marker",O_WRONLY|O_CREAT|O_EXCL,0600);assert(fd>=0);
  assert(write(fd,operation,64)==64&&!fsync(fd)&&!close(fd));
 }
 char receipt[192];int n=snprintf(receipt,sizeof receipt,"{\"operation\":\"%s\",\"bodyApplied\":%s}",operation,h->body?"true":"false");assert(n>0&&(size_t)n<sizeof receipt);
 *out=strdup(receipt);assert(*out);return !strcmp(h->mode,"exact")?AH_TOOL_CONCLUDE:AH_UNKNOWN;
}
static ah_status proxy_prepare(void *u,const ah_tool_reservation_view_v1 *v,void **t,char *e,size_t n){phost *h=u;const ah_tool_reservation_v1 *s=dl_result_capture_service(h->capture);assert(s);return s->prepare(s->user,v,t,e,n);}
static void proxy_returned(void *u,void *t,const ah_tool_reservation_return_v1 *v){phost *h=u;const ah_tool_reservation_v1 *s=dl_result_capture_service(h->capture);s->returned(s->user,t,v);}
static void proxy_finish(void *u,void *t,const ah_tool_reservation_finish_v1 *v){phost *h=u;const ah_tool_reservation_v1 *s=dl_result_capture_service(h->capture);s->finish(s->user,t,v);}
int main(int argc,char **argv){
 assert(argc==5);setvbuf(stdout,NULL,_IONBF,0);rebind_mode=argv[4];
 int async=!strcmp(argv[4],"async-exact");phost h={.marker={.directory=open(argv[1],O_RDONLY|O_DIRECTORY)},.mode=async?"exact":argv[4],.async_owned=async,.caller=pthread_self()};assert(h.marker.directory>=0);
 assert(!ah_linux_sessions(&h.disk,argv[2]));h.service=(ah_session_service){&h,psopen,pssave,psclose};h.tools=(ah_tool_service){&h,schema,check,pcall};
 int root=open(argv[3],O_RDONLY|O_DIRECTORY|O_NOFOLLOW);assert(root>=0);
 dl_result_capture_options o={.rootfd=root,.quota_bytes=1024*1024,.quota_files=8,.host={.user=&h,.is_coordinator=pcoord,.stop=pstop,.route_acquire=proute,.route_release=prelease,.next_request_acquire=pnext,.next_request_release=prelease}};
 dc_sha256("rebind-scope",12,o.scope);dc_sha256(h.mode,strlen(h.mode),o.run);dc_sha256("rebind-principal",16,o.principal);h.options=o;if(!async)assert(dl_result_capture_open(&o,&h.capture)==AH_DONE);
 dunlin_http_v1 transport={.user=&h.marker};dunlin_model_config cfg={.base_url="https://not-called.invalid",.model="scripted-rebind",.http=&transport};
 ah_agent_v2 agent={.base={.model=model,.model_config=&cfg,.tools=&h.tools,.sessions=&h.service,
 .hooks={.user=&h,.approve=papprove,.now_ms=now},.limits=ah_default_limits()}};
 agent.base.limits.max_context_bytes=4096;agent.base.limits.max_message_bytes=2048;agent.base.limits.max_output_bytes=8192;
 ah_approved_effects_v1 effects={&h,pentropy,pexecute};ah_reserved_options_v1 opts={.abi_version=1,.struct_size=sizeof opts,.run={.agent=&agent,.effects=&effects},.reservation=dl_result_capture_service(h.capture)};
 ah_result result;
 if(async){ah_tool_reservation_v1 proxy={1,sizeof proxy,&h,proxy_prepare,proxy_returned,proxy_finish};opts.reservation=&proxy;ah_async_run *run=NULL;
 assert(ah_async_start_reserved(&opts,"reservation-before","Exercise only the owned marker effect.",&run)==AH_DONE);
 result=ah_async_wait(run);ah_async_free(run);assert(h.async_opens==1&&h.async_closes==1&&!h.capture);h.async_owned=0;
 assert(dl_result_capture_open(&o,&h.capture)==AH_DONE);printf("async coordinator-owned open/finish/close joined before host release PASS\n");
 }else result=ah_agent_run_reserved(&opts,"reservation-before","Exercise only the owned marker effect.",NULL);
 if(!strcmp(h.mode,"large-budget")){
 assert(result.status==AH_BUDGET&&h.marker.requests==1&&!h.marker.approvals&&!h.entropy&&!h.dispatches&&!h.body);free(result.text);
 assert(faccessat(h.marker.directory,"effect-marker",F_OK,0));assert(dl_result_capture_close(h.capture));ah_linux_sessions_close(&h.disk);close(root);close(h.marker.directory);puts("7000B raw / 4096 context / 2048 message: actual Loop byte evaluator veto, zero approval/body PASS");return 0;
 }
 int exact=!strcmp(h.mode,"exact"),fault=strstr(h.mode,"fault")!=NULL;
 assert(result.status==(exact?AH_DONE:AH_UNKNOWN)&&h.marker.requests==1&&h.marker.approvals==1&&h.entropy==1&&h.dispatches==1);free(result.text);
 int ok=exact?(h.repeat_status==AH_DONE&&h.ready_after==AH_DONE&&h.body==1):
  (h.repeat_status==AH_FAILED&&h.ready_after==AH_DENIED&&h.closed_after&&h.body==0&&(fault?h.revocation_io_hits>0:h.durable_revoked));
 if(!exact){
  void *newticket=NULL;char error[128];ah_tool_reservation_view_v1 v={.proposal_sequence_known=1};
  ah_status status=dl_result_capture_service(h.capture)->prepare(h.capture,&v,&newticket,error,sizeof error);
  int had_ticket=newticket!=NULL;
  ok=ok&&status==AH_FAILED&&!had_ticket;
  if(newticket){ah_tool_reservation_finish_v1 f={.disposition=AH_RESERVATION_NOT_DISPATCHED,.loop_status=status};dl_result_capture_service(h.capture)->finish(h.capture,newticket,&f);}
  /* Retire even the old bug's unexpected cleanup ticket; its later close must
   * not obscure the recorded readiness/effect failure. */
 }
 printf("case=%s repeat=%d ready_after=%d closed=%d actual_body=%u durable_revoked=%d revoke_io_fault_hits=%u feature_ok=%d\n",h.mode,h.repeat_status,h.ready_after,h.closed_after,h.body,h.durable_revoked,h.revocation_io_hits,ok);
 assert(dl_result_capture_close(h.capture));assert(dl_result_capture_open(&o,&h.capture)==AH_DONE);
 dl_result_capture_cold_record cold;assert(dl_result_capture_cold_read(h.capture,h.key,&cold)==AH_DONE&&cold.replay_forbidden);
 char op_hash[65];const char *original_op=json_object_get_string(get(h.pending_copy,AH_PENDING_OPERATION_KEY));dc_sha256(original_op,64,op_hash);
 assert(!strcmp(cold.operation_hash,op_hash)&&!strcmp(cold.pending_source_hash,h.pending_hash)&&(cold.flags&DL_RESULT_CAPTURE_COMMIT_OBSERVED));
 /* Every cold record is historical evidence. No API resurrects its hot ticket. */
 assert(dl_result_capture_dispatch_ready(h.capture,h.key,original_op)==AH_DENIED&&dl_result_capture_dispatch_ready(h.capture,h.key,h.repeat_op)==AH_DENIED);
 if(!exact&&!fault)ok=ok&&!(cold.flags&DL_RESULT_CAPTURE_PENDING_ACK)&&(cold.flags&DL_RESULT_CAPTURE_PENDING_UNCERTAIN_FLAG);
 if(fault)printf("cold_flags=%u phase=%u replay_forbidden=1 stale_header_allowed_only_asUNKNOWN=true\n",cold.flags,cold.phase);
 revoke_fault=0;
 J *source=NULL;assert(ah_session_read_snapshot(&h.disk,"reservation-before",&source)==AH_DONE&&source);
 if(!exact)assert(get(source,"pending"));json_object_put(source);
 opts.reservation=dl_result_capture_service(h.capture);result=ah_agent_run_reserved(&opts,"reservation-before",NULL,NULL);
 assert(result.status==(exact?AH_DONE:AH_UNKNOWN)&&h.body==(unsigned)(h.ready_after==AH_DONE)&&h.entropy==1&&h.marker.requests==1);free(result.text);
 if(h.body)assert(!faccessat(h.marker.directory,"effect-marker",F_OK,0));else assert(faccessat(h.marker.directory,"effect-marker",F_OK,0));
 json_object_put(h.pending_copy);assert(dl_result_capture_close(h.capture));ah_linux_sessions_close(&h.disk);close(root);close(h.marker.directory);
 puts(ok?"PASS rebind guard, actual Loop/owned marker/disk/cold; no App/SQLite/target proof":"FEATURE FAIL: stale live readiness or missing durable revocation after failed rebind; exact evidence retained");return ok?0:1;
}

#include <stdarg.h>
ssize_t result_capture_test_pwrite(int fd,const void *p,size_t n,off_t at){
 if(revoke_fault&&!strcmp(rebind_mode,"revoke-write-fault")&&at<DL_RESULT_CAPTURE_DATA_OFFSET){revoke_fault_hits++;errno=EIO;return -1;}
 return pwrite(fd,p,n,at);
}
int result_capture_test_fcntl(int fd,int cmd,...){
 va_list ap;va_start(ap,cmd);
 if(cmd==F_DUPFD_CLOEXEC){int low=va_arg(ap,int);va_end(ap);return fcntl(fd,cmd,low);}
 if(cmd==F_PREALLOCATE){fstore_t *p=va_arg(ap,fstore_t *);va_end(ap);return fcntl(fd,cmd,p);}
 va_end(ap);assert(cmd==F_FULLFSYNC);
 if(revoke_fault&&!strcmp(rebind_mode,"revoke-sync-fault")){revoke_fault_hits++;errno=EIO;return -1;}
 if(bind_fault){bind_fault_hits++;errno=EIO;return -1;}return fcntl(fd,cmd);
}
