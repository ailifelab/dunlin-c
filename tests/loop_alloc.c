/* Fault the real Loop JSON constructors/attachments, not the fixture services. */
#define main dunlin_existing_contracts_main
#include "agent_contracts.c"
#include "dunlin/compact/json.h"
#include "dunlin/compact/local_action.h"
#undef main
static size_t attempt,fail_at;static int triggered;
#ifdef DUNLIN_LOOP_COMPARE_FAULTS
static fixture *comparison_fixture;
static int comparison_fail,comparison_triggered,reply_fail;
J *dunlin_loop_test_parse(const char *text,size_t size){
 if(comparison_fail&&comparison_fixture&&comparison_fixture->calls==2&&!--comparison_fail){comparison_triggered=1;return NULL;}
 return dunlin_json_parse(text,size);
}
void *dunlin_loop_test_malloc(size_t size){if(reply_fail){reply_fail=0;return NULL;}return malloc(size);}
static ah_status unknown_with_reply_oom(void *user,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 (void)call_tool(user,name,args,hooks,cap,timeout,out);reply_fail=1;return AH_UNKNOWN;
}
static void compare_allocation_case(int position){
 fixture f;begin_fixture(&f,"comparison allocation failure settles and preserves the third-failure limit");
 f.tools.check=recovery_check;f.tools.call=recovery_call;f.recoverable_failures=4;f.recoverable_status=AH_EXEC_FAILED;
 const step steps[]={
  {.user="recover",.users=1,.response=RECOVERY_CALL("one","get","{\\\"a\\\":1,\\\"b\\\":2}")},
  {.user="recover",.users=1,.response=RECOVERY_CALL("two","get","{\\\"b\\\":2,\\\"a\\\":1}")},
  {.user="recover",.users=1,.response=RECOVERY_CALL("three","get","{\\\"b\\\":2,\\\"a\\\":1}")}
 };
 script(&f,steps,3);f.current_session="compare-oom";comparison_fixture=&f;comparison_fail=position;comparison_triggered=0;
 ah_result r=dunlin_turn(ak_root(f.kernel),&f.limits,&f.observer,"compare-oom","recover");
 /* Comparison is advisory bookkeeping: a transient parse allocation failure
  * settles the second receipt. The next comparable failure still reaches the
  * original three-call limit, rather than terminating at two or resetting it. */
 CHECK(comparison_triggered&&r.status==AH_FAILED&&f.calls==3&&f.requests==3);
 CHECK(r.text&&strstr(r.text,"3 consecutive times"));free(r.text);
 J *state=checkpoint(&f,"compare-oom");CHECK(equal(string(field(state,"repair"),"id"),"one")&&!field(state,"pending"));json_object_put(state);
 unsigned calls=f.calls,requests=f.requests;
 r=dunlin_turn(ak_root(f.kernel),&f.limits,&f.observer,"compare-oom",NULL);
 CHECK(r.status==AH_FAILED&&f.calls==calls&&f.requests==requests);free(r.text);
 comparison_fixture=NULL;end_fixture(&f);
}
static void changed_compare_allocation_case(int position,int cold){
 fixture f;begin_fixture(&f,cold?"changed failure after comparison OOM survives durable second receipt and cold resume":
     "changed failure after comparison OOM stops on the third B, not a fourth B");
 f.tools.check=recovery_check;f.tools.call=recovery_call;f.recoverable_failures=5;f.recoverable_status=AH_EXEC_FAILED;
 const step steps[]={
  {.user="recover",.users=1,.response=RECOVERY_CALL("one","get","{\\\"offset\\\":-1}")},
  {.user="recover",.users=1,.pair="one",.result="fixture known failure",.response=RECOVERY_CALL("two","get","{\\\"offset\\\":-2}")},
  {.user="recover",.users=1,.pair="two",.result="fixture known failure",.response=RECOVERY_CALL("three","get","{\\\"offset\\\":-2}")},
  {.user="recover",.users=1,.pair="three",.result="fixture known failure",.response=RECOVERY_CALL("four","get","{\\\"offset\\\":-2}")},
  {.user="recover",.users=1,.pair="four",.result="fixture known failure",.response=RECOVERY_CALL("five","get","{\\\"offset\\\":-2}")}
 };
 script(&f,steps,5);f.current_session="changed-compare-oom";comparison_fixture=&f;comparison_fail=position;comparison_triggered=0;
 if(cold){f.fail_phase="result";f.fail_call_id="two";f.commit_before_failure=1;}
 ah_result r=dunlin_turn(ak_root(f.kernel),&f.limits,&f.observer,"changed-compare-oom","recover");
 CHECK(comparison_triggered);
 if(cold){
  CHECK(r.status==AH_UNKNOWN&&f.calls==2&&f.requests==2);free(r.text);
  J *saved=checkpoint(&f,"changed-compare-oom"),*rows=field(saved,"messages");
  CHECK(json_object_get_boolean(field(saved,"active"))&&json_object_array_length(rows)==5);
  CHECK(equal(string(field(saved,"repair"),"id"),"one"));
  CHECK(!field(saved,"pending")&&!field(saved,"pending_arguments")&&!field(saved,AH_PENDING_OPERATION_KEY));
  J *second=json_object_array_get_idx(rows,4);
  CHECK(equal(string(second,"tool_call_id"),"two")&&equal(string(second,"content"),"fixture known failure"));
  fprintf(stderr,"durable second receipt: calls=2 requests=2 anchor=one pending=clear pair=two\n");
  json_object_put(saved);restart_app(&f);f.tools.check=recovery_check;f.tools.call=recovery_call;
  script(&f,steps+2,3);r=dunlin_turn(ak_root(f.kernel),&f.limits,&f.observer,"changed-compare-oom",NULL);
 }
 fprintf(stderr,"A/B/B/B compare OOM position=%d cold=%d: calls=%u requests=%u\n",position,cold,f.calls,f.requests);
 CHECK(r.status==AH_FAILED&&f.calls==4&&f.requests==4);
 CHECK(r.text&&strstr(r.text,"3 consecutive times"));free(r.text);
 J *state=checkpoint(&f,"changed-compare-oom");
 CHECK(equal(string(field(state,"repair"),"id"),"two")&&!field(state,"pending"));json_object_put(state);
 unsigned calls=f.calls,requests=f.requests;
 r=dunlin_turn(ak_root(f.kernel),&f.limits,&f.observer,"changed-compare-oom",NULL);
 CHECK(r.status==AH_FAILED&&f.calls==calls&&f.requests==requests);free(r.text);
 comparison_fixture=NULL;end_fixture(&f);
}
static void compare_allocation_regression(void){
 for(int i=1;i<=4;i++)compare_allocation_case(i);
 for(int cold=1;cold>=0;cold--)for(int i=1;i<=2;i++)changed_compare_allocation_case(i,cold);
}
static void unknown_reply_allocation_regression(void){
 fixture f;begin_fixture(&f,"reply text allocation failure preserves unknown and pending without replay");
 f.tools.call=unknown_with_reply_oom;script(&f,write_steps,1);f.current_session="unknown-oom";
 ah_result r=dunlin_turn(ak_root(f.kernel),&f.limits,&f.observer,"unknown-oom","store seven");
 CHECK(r.status==AH_UNKNOWN&&!r.text&&f.writes==1&&f.requests==1);
 J *state=checkpoint(&f,"unknown-oom");CHECK(equal(string(state,"pending"),"put-1"));json_object_put(state);
 unsigned calls=f.calls,requests=f.requests;reply_fail=1;
 r=dunlin_turn(ak_root(f.kernel),&f.limits,&f.observer,"unknown-oom",NULL);
 CHECK(r.status==AH_UNKNOWN&&!r.text&&calls==f.calls&&requests==f.requests);
 end_fixture(&f);
}
#endif
static int fail(void){if(++attempt==fail_at){triggered=1;return 1;}return 0;}
J *dunlin_loop_test_object(void){return fail()?NULL:json_object_new_object();}
J *dunlin_loop_test_array(void){return fail()?NULL:json_object_new_array();}
J *dunlin_loop_test_string(const char *s){return fail()?NULL:json_object_new_string(s);}
J *dunlin_loop_test_string_len(const char *s,int n){return fail()?NULL:json_object_new_string_len(s,n);}
J *dunlin_loop_test_int(int value){return fail()?NULL:json_object_new_int(value);}
J *dunlin_loop_test_bool(json_bool value){return fail()?NULL:json_object_new_boolean(value);}
int dunlin_loop_test_add(J *o,const char *k,J *v){return fail()?-1:json_object_object_add(o,k,v);}
int dunlin_loop_test_push(J *o,J *v){return fail()?-1:json_object_array_add(o,v);}
static ah_status fail_first_execution(void *user,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 ah_status status=call_tool(user,name,args,hooks,cap,timeout,out);
 fixture *f=user;
 if(f->calls<=(f->recoverable_failures?f->recoverable_failures:1)){free(*out);*out=strdup("fixture execution error");CHECK(*out);return AH_EXEC_FAILED;}
 return status;
}
static size_t once(size_t failure,int write){
 fixture f;begin_fixture(&f,"Loop checked JSON allocation and ownership");
 const step hello[]={{.user="hello",.users=1,.response=FINAL}};
 const step repair_steps[]={
  {.user="store seven",.users=1,.response=PUT},
  {.user="store seven",.users=1,.pair="put-1",.result="fixture execution error",.response="{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"put-2\",\"type\":\"function\",\"function\":{\"name\":\"put\",\"arguments\":\"{\\\"value\\\":7}\"}}]}"},
  {.user="store seven",.users=1,.pair="put-2",.result="7",.response=FINAL}
 };
 const step repeated[]={
  {.user="store seven",.users=1,.response=RECOVERY_CALL("one","put","{\\\"value\\\":7}")},
  {.user="store seven",.users=1,.response=RECOVERY_CALL("two","put","{\\\"value\\\":7}")},
  {.user="store seven",.users=1,.response=RECOVERY_CALL("three","put","{\\\"value\\\":7}")},
  {.user="store seven",.users=1,.response=FINAL}
 };
 const step invalid[]={
  {.user="store seven",.users=1,.response=RECOVERY_CALL("one","get","{bad")},
  {.user="store seven",.users=1,.response=RECOVERY_CALL("two","get","{bad")},
  {.user="store seven",.users=1,.response=RECOVERY_CALL("three","get","{bad")}
 };
 if(write>=3){f.tools.call=fail_first_execution;f.recoverable_failures=write==3?2:3;script(&f,write==5?invalid:repeated,write==3?4:3);}
 else if(write==2){f.tools.call=fail_first_execution;script(&f,repair_steps,3);}
 else script(&f,write?write_steps:hello,write?2:1);
 f.current_session="fault";
 attempt=triggered=0;fail_at=failure;
 ah_result result=dunlin_turn(ak_root(f.kernel),&f.limits,&f.observer,"fault",write?"store seven":"hello");
 size_t total=attempt;fail_at=0;
 if(triggered){CHECK(result.status==AH_FAILED || result.status==AH_UNKNOWN);CHECK(f.writes<=(unsigned)(write>=3?3:write==2?2:1));}
 else CHECK(result.status==(write>=4?AH_FAILED:AH_DONE));
 ah_status outcome=result.status;
 free(result.text);
 CHECK(!f.active_leases && f.opens==f.closes);
 /* If an effect's result could not be checkpointed, its durable pending ID
  * must still prevent automatic replay. */
 void *l=NULL;J *state=NULL;CHECK(f.disk.open(f.disk.ctx,"fault",&l,&state)==AH_DONE);int pending=string(state,"pending")!=NULL;json_object_put(state);f.disk.close(l);
 if(pending){CHECK(!f.writes || outcome==AH_UNKNOWN);unsigned calls=f.calls,requests=f.requests;result=dunlin_turn(ak_root(f.kernel),&f.limits,&f.observer,"fault",NULL);CHECK(result.status==AH_UNKNOWN && calls==f.calls && requests==f.requests);free(result.text);}
 script(&f,hello,1);turn(&f,"recovery","hello",AH_DONE,"observed 7");end_fixture(&f);return total;
}
#if defined(__APPLE__) || defined(__linux__)
/* 复用原来的磁盘会话、本人审批和批准效果断言，逐个打断本机提案的构造与结算。 */
static int local_valid(void *user,const char *owner,const char *chat,const char *id,
                       const char *name,const char *args) {
 return user&&equal(owner,"alice")&&equal(chat,"fault")&&equal(id,"put-1")&&
     equal(name,"put")&&equal(args,"{\"value\":7}");
}
static ah_status local_prepare(void *user,const ah_tool_reservation_view_v1 *v,
                               void **ticket,char *error,size_t n) {
 (void)error;(void)n;
 CHECK(v->approval&&v->effect&&!v->parallel);
 *ticket=user;
 return AH_DONE;
}
static void local_returned(void *user,void *ticket,const ah_tool_reservation_return_v1 *v) {
 CHECK(user==ticket&&v->status==AH_DONE);
}
static void local_finish(void *user,void *ticket,const ah_tool_reservation_finish_v1 *v) {
 CHECK(user==ticket);
 if(!((fixture *)user)->writes)CHECK(v->disposition==AH_RESERVATION_NOT_DISPATCHED);
 else CHECK(v->disposition==(v->loop_status==AH_DONE?
     AH_RESERVATION_PAIRED_COMMITTED:AH_RESERVATION_DISPATCHED_UNPAIRED));
}
static size_t local_fault(size_t failure) {
 fixture f;begin_fixture(&f,"local action allocation fault");
 f.limits.tool_timeout_ms=100;
 ah_agent agent={NULL,NULL,&f.tools,&f.sessions.service,{&f,cancelled,approve,observe,now},f.limits};
 ah_tool_reservation_v2 window={{AH_TOOL_RESERVATION_ABI_V2,sizeof window,&f,
     local_prepare,local_returned,local_finish},AH_RESERVE_EFFECT_WINDOW};
 ah_approved_effects_v1 effects={&f,operation_entropy,execute_approved};
 ah_local_action_v1 local={AH_LOCAL_ACTION_ABI_V1,sizeof local,&agent,&window,&effects,local_valid};
 const char args[]="{\"value\":7}";
 attempt=triggered=0;fail_at=failure;
 ah_result r=ah_local_action_run_v1(&local,"alice","fault","put-1","put",args,sizeof args-1);
 size_t total=attempt;fail_at=0;
 CHECK(!!failure==!!triggered&&!f.requests&&f.writes<=1&&f.effect_dispatches==f.writes);
 CHECK(r.status==(!failure?AH_DONE:f.writes?AH_UNKNOWN:AH_FAILED));
 free(r.text);
 restart_app(&f);
 char id[65],operation[65];
 ah_status pending=ah_local_action_pending_v1(&f.disk,"alice","fault",id,operation);
 CHECK(pending==(failure&&f.writes?AH_UNKNOWN:AH_DONE));
 if(f.writes) {
  if(failure)CHECK(equal(id,"put-1")&&equal(operation,f.saved_operation));
  r=ah_local_action_run_v1(&local,"alice","fault","put-1","put",args,sizeof args-1);
  CHECK(r.status==(failure?AH_UNKNOWN:AH_BUSY)&&f.writes==1&&f.approvals==1);
  free(r.text);
 }
 end_fixture(&f);
 return total;
}
#endif
int main(void){
#ifdef DUNLIN_LOOP_COMPARE_FAULTS
 const char *which=getenv("DUNLIN_LOOP_HEAP_CASE");
 if(!which||!strcmp(which,"comparison"))compare_allocation_regression();
 if(!which||!strcmp(which,"unknown"))unknown_reply_allocation_regression();
 return 0;
#endif
 size_t hello=once(0,0),write=once(0,1),repair=once(0,2);
 for(size_t i=1;i<=hello;i++)once(i,0);
 for(size_t i=1;i<=write;i++)once(i,1);
 for(size_t i=1;i<=repair;i++)once(i,2);
 size_t continued=once(0,3),stopped=once(0,4),invalid=once(0,5);
 for(size_t i=1;i<=continued;i++)once(i,3);
 for(size_t i=1;i<=stopped;i++)once(i,4);
 for(size_t i=1;i<=invalid;i++)once(i,5);
#if defined(__APPLE__) || defined(__linux__)
 size_t actions=local_fault(0);
 for(size_t i=1;i<=actions;i++)local_fault(i);
 printf("PASS local action JSON allocation faults at %zu positions, no replay after reopen\n",actions);
#endif
 printf("PASS Loop JSON fault injection: %zu greeting + %zu effect + %zu repair + %zu continued + %zu repeated-stop + %zu invalid positions; no crash, closed leases, tracked kernel frees, recovery and durable unknown non-replay\n",hello,write,repair,continued,stopped,invalid);return 0;
}
