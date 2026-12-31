#define _POSIX_C_SOURCE 200809L
/* 在独立进程内直接验证私有投影，使用真实调度器，无需模型和网络。 */
#include <json-c/json.h>
static int drop_summary;
static struct json_object *make_summary(void){
    return drop_summary?NULL:json_object_new_object();
}
#define json_object_new_object make_summary
#include "../desktop/agents.c"
#undef json_object_new_object
#include <assert.h>

static unsigned emitted;
static void capture(void *unused,const char *name,const char *payload){
    (void)unused;
    if(!strcmp(name,"agent.children.states")){
        assert(!strstr(payload,"PRIVATE"));
        if(emitted==3)assert(!strcmp(payload,"[\"waiting\",\"running\"]"));
        return;
    }
    assert(!strcmp(name,"agent.children")&&!strstr(payload,"PRIVATE"));
    puts(payload);
    emitted++;
}
static J *empty_schema(void *unused){(void)unused;return json_object_new_array();}
int main(void){
    workflow_run run={.count=2};
    J *failure=json_tokener_parse("{\"child\":\"a\",\"status\":\"failed\",\"text\":\"fixture error\"}");
    run.children[0].failure=failure;
    J *data=json_tokener_parse("{\"stopReason\":\"completed\"}");
    workflow_feedback(&run,data,4096);
    J *errors=get(data,"childFailures");
    assert(json_object_array_length(errors)==1);
    assert(!strcmp(str(json_object_array_get_idx(errors,0),"text"),"fixture error"));
    assert(!strcmp(str(data,"stopReason"),"completed"));
    workflow_feedback(&run,data,64);
    J *brief=json_object_array_get_idx(get(data,"childFailures"),0);
    assert(!get(brief,"text")&&!strcmp(str(brief,"status"),"failed"));
    json_object_put(data);
    json_object_put(failure);
    sqlite3 *db=NULL;
    assert(sqlite3_open(":memory:",&db)==SQLITE_OK);
    dl_agent_scheduler *q=dl_agent_scheduler_open(db,"fixture",1);
    assert(q);
    dc_store desktop={.db=db};
    assert(sqlite3_exec(db,"CREATE TABLE agent_job_results(job TEXT PRIMARY KEY,status TEXT NOT NULL);"
        "CREATE TABLE agent_job_failures(job TEXT PRIMARY KEY,reason TEXT NOT NULL);",NULL,NULL,NULL)==SQLITE_OK);
    dc_hooks hooks={.event=capture};
    delegation_budget b={.activity={.observer=&hooks,.jobs={"a","b"}},.ordinary_run="root"};
    ah_tool_service base={.schema=empty_schema};
    delivery parent={.budget=&b};
    agent_tools tools={.base=&base,.parent=&parent};
    for(int ordinary=1;ordinary>=0;ordinary--){
        b.ordinary_run=ordinary?"root":NULL;
        J *schema=agent_schema(&tools);
        const char *desc=str(get(json_object_array_get_idx(schema,0),"function"),"description");
        assert(desc&&strstr(desc,"多 Agent")&&strstr(desc,"sequentially")&&strstr(desc,"approval"));
        json_object_put(schema);
    }
    dl_agent_job first={.id="a",.project="p",.chat="c",.model="m",.resource="r",.task="PRIVATE"};
    dl_agent_job second={.id="b",.parent="a",.project="p",.chat="d",.model="m",.resource="r",.task="PRIVATE"};
    dl_agent_job a={0},c={0};
    assert(dl_agent_enqueue(q,&first)==DL_SCHED_OK);
    b.activity.count=1;
    drop_summary=1;
    child_snapshot(&b,&desktop,NULL);
    drop_summary=0;
    child_snapshot(&b,&desktop,NULL);
    child_snapshot(&b,&desktop,NULL);
    assert(emitted==1);
    assert(dl_agent_claim(q,&a)==DL_SCHED_OK);
    child_snapshot(&b,&desktop,NULL);
    assert(dl_agent_enqueue(q,&second)==DL_SCHED_OK);
    b.activity.count=2;
    assert(dl_agent_park(q,a.id,a.generation)==DL_SCHED_OK);
    assert(dl_agent_claim(q,&c)==DL_SCHED_OK);
    child_snapshot(&b,&desktop,NULL);
    assert(dl_agent_finish(q,c.id,c.generation,"failed")==DL_SCHED_OK);
    assert(dl_agent_wake(q,a.id,a.generation)==DL_SCHED_OK);
    child_snapshot(&b,&desktop,NULL);
    assert(dl_agent_finish(q,a.id,a.generation,"succeeded")==DL_SCHED_OK);
    child_snapshot(&b,&desktop,NULL);
    child_snapshot(&b,&desktop,"b");
    assert(emitted==6);
    dl_agent_job_clear(&a);
    dl_agent_job_clear(&c);
    dl_agent_scheduler_close(q);
    assert(sqlite3_close(db)==SQLITE_OK);
}
