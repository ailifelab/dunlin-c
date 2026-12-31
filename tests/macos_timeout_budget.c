/* Native Loop + disk, scripted provider/clock, actual owned marker file.
 * This does not claim a signed executor or real-provider acceptance. */
#define main existing_contracts_main
#include "agent_contracts.c"
#undef main

static unsigned observed_timeout;
static int timeout_effect;
static J *timeout_schema(void *user) {
    J *out=schema(user),*fn=field(json_object_array_get_idx(out,0),"function");
    json_object_object_add(fn,"name",json_object_new_string("exec"));
    J *props=field(field(fn,"parameters"),"properties");
    json_object_object_add(props,"timeout_ms",json_tokener_parse("{\"type\":\"integer\"}"));
    return out;
}
static ah_status timeout_check(void *user,const char *name,J *args,int *approval,int *effect,char *error,size_t n) {
    if(equal(name,"exec")){*approval=*effect=1;return AH_DONE;}
    return check_tool(user,name,args,approval,effect,error,n);
}
static int timeout_approve(void *user,const char *name,const char *arguments) {
    fixture *f=user;(void)arguments;CHECK(equal(name,"exec"));f->approvals++;
    if(f->timeout_on_approval)f->milliseconds+=200;
    return 1;
}
static ah_status timeout_call(void *user,const char *name,J *args,const ah_hooks *hooks,
    size_t cap,unsigned timeout,char **out) {
    fixture *f=user;observed_timeout=timeout;
    if(equal(name,"get"))return call_tool(user,name,args,hooks,cap,timeout,out);
    CHECK(equal(name,"exec")&&timeout>0);f->calls++;f->writes++;
    char path[1100];snprintf(path,sizeof path,"%s/effect",f->directory);
    FILE *file=fopen(path,"a");CHECK(file);CHECK(fputs("executed\n",file)>=0);CHECK(!fclose(file));
    *out=timeout_effect?NULL:strdup("7");
    return timeout_effect?AH_TIMEOUT:AH_DONE;
}
static void configure(fixture *f,unsigned task,unsigned tool) {
    f->limits.task_timeout_ms=task;f->limits.tool_timeout_ms=tool;
    f->tools.schema=timeout_schema;f->tools.check=timeout_check;f->tools.call=timeout_call;
    f->permission.approve=timeout_approve;observed_timeout=0;timeout_effect=0;
}
static void finish(fixture *f,int executed) {
    char path[1100];snprintf(path,sizeof path,"%s/effect",f->directory);
    if(executed){FILE *file=fopen(path,"r");CHECK(file);char text[32];CHECK(fgets(text,sizeof text,file));
        CHECK(!strcmp(text,"executed\n")&&fgetc(file)==EOF);CHECK(!fclose(file));CHECK(!unlink(path));}
    else CHECK(access(path,F_OK)!=0);
    end_fixture(f);
}
static const char reserved[]="turn_budget_reserved: allow the full tool timeout plus time for model responses and approval";
int main(void) {
    fixture f;
    CHECK(ah_default_limits().tool_timeout_ms==120000&&ah_default_limits().task_timeout_ms==0);
    const step effect[]={
        {.user="run",.users=1,.response=RECOVERY_CALL("exec-1","exec","{\\\"value\\\":7}")},
        {.user="run",.users=1,.pair="exec-1",.result="7",.response="{\"role\":\"assistant\",\"content\":\"done\"}"}};
    const step read[]={
        {.user="run",.users=1,.advance_ms=200,.response=RECOVERY_CALL("get-1","get","{}")},
        {.user="run",.users=1,.pair="get-1",.result="0",.response="{\"role\":\"assistant\",\"content\":\"done\"}"}};
    begin_fixture(&f,"effect reservation rejects before approval/pending/dispatch");configure(&f,1000,2000);
    script(&f,effect,1);turn(&f,"reserved","run",AH_BUDGET,reserved);
    CHECK(!f.calls&&!f.approvals&&locate(&f,"save.pending","exec-1")==SIZE_MAX);
    CHECK(!occurrences(&f,"tool.outcome_unknown")&&!occurrences(&f,"tool.pre_execute"));
    J *state=checkpoint(&f,"reserved");CHECK(!field(state,"pending")&&!field(state,"pending_arguments"));json_object_put(state);finish(&f,0);
    begin_fixture(&f,"approval time is rechecked before writing pending");configure(&f,1000,900);
    f.timeout_on_approval=1;script(&f,effect,1);turn(&f,"approval","run",AH_BUDGET,reserved);
    CHECK(f.approvals==1&&!f.calls&&locate(&f,"save.pending","exec-1")==SIZE_MAX);finish(&f,0);
    begin_fixture(&f,"read-only window clips to remaining budget");configure(&f,1000,2000);
    script(&f,read,2);turn(&f,"read","run",AH_DONE,"done");CHECK(f.calls==1&&observed_timeout==800);finish(&f,0);
    for(int effects=0;effects<2;effects++){
        begin_fixture(&f,effects?"unlimited turn dispatches full effect window":"unlimited turn dispatches full read window");
        configure(&f,0,120000);script(&f,effects?effect:read,2);turn(&f,"unlimited","run",AH_DONE,"done");
        CHECK(f.calls==1&&observed_timeout==120000);finish(&f,effects);
    }
    begin_fixture(&f,"cancelled turn does not dispatch or create pending");configure(&f,1000,2000);
    step cancelled_step=effect[0];cancelled_step.cancel=1;script(&f,&cancelled_step,1);
    turn(&f,"cancel","run",AH_CANCELLED,NULL);CHECK(!f.calls&&locate(&f,"save.pending","exec-1")==SIZE_MAX);finish(&f,0);
    begin_fixture(&f,"per-call short window fits effect reservation");configure(&f,1000,2000);
    step short_steps[2]={effect[0],effect[1]};
    short_steps[0].response=RECOVERY_CALL("exec-1","exec","{\\\"value\\\":7,\\\"timeout_ms\\\":500}");
    script(&f,short_steps,2);turn(&f,"short","run",AH_DONE,"done");CHECK(f.calls==1&&observed_timeout==500);finish(&f,1);
    const char *invalid[]={"0","-1","2001","true","1.5","\\\"500\\\""};
    for(size_t i=0;i<sizeof invalid/sizeof *invalid;i++){
        begin_fixture(&f,"invalid per-call timeout rejected without dispatch");configure(&f,0,2000);
        char args[100],response[512];snprintf(args,sizeof args,"{\\\"value\\\":7,\\\"timeout_ms\\\":%s}",invalid[i]);
        snprintf(response,sizeof response,"{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"exec-1\",\"type\":\"function\",\"function\":{\"name\":\"exec\",\"arguments\":\"%s\"}}]}",args);
        step bad=effect[0];bad.response=response;script(&f,&bad,1);
        /* One model request permits the precise rejection receipt, then stops
         * correction; no second scripted model response is supplied. */
        f.limits.max_rounds=1;turn(&f,"invalid","run",AH_BUDGET,NULL);
        CHECK(!f.calls&&!f.approvals&&locate(&f,"save.pending","exec-1")==SIZE_MAX);
        state=checkpoint(&f,"invalid");J *messages=field(state,"messages");int precise=0;
        for(size_t j=0;j<json_object_array_length(messages);j++){
            J *m=json_object_array_get_idx(messages,j);const char *content=string(m,"content");
            if(equal(string(m,"role"),"tool")&&content&&strstr(content,"timeout_ms must be an integer within 1..tool_timeout_ms"))precise=1;
        }
        CHECK(precise);json_object_put(state);finish(&f,0);
    }
    begin_fixture(&f,"dispatched timed-out effect remains unknown across cold restart");configure(&f,0,120000);
    timeout_effect=1;script(&f,effect,1);turn(&f,"unknown","run",AH_UNKNOWN,NULL);
    CHECK(f.calls==1&&occurrences(&f,"tool.outcome_unknown")==1);
    state=checkpoint(&f,"unknown");CHECK(equal(string(state,"pending"),"exec-1"));json_object_put(state);
    restart_app(&f);configure(&f,0,120000);script(&f,NULL,0);
    turn(&f,"unknown",NULL,AH_UNKNOWN,NULL);CHECK(f.calls==1);finish(&f,1);
    return 0;
}
