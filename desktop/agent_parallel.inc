#include <pthread.h>
#include <stdatomic.h>

/* 父线程按身份配置分配执行槽、管理宿主回调和总预算，工作线程各用独立连接。
 * 父线程在全部 join 之后才归还模型配置和凭据。受管分支可以交出租约等待一个纯文本子任务。 */
typedef struct {
    dc_store *store;
    char job[49];
    const char *settings,*secret;
    delegation_budget budget;
    pthread_t thread;
    atomic_int stop,done,claimed;
    atomic_int pending;
    atomic_int nested_pending;
    const delivery *branch;
    const char *subtask;
    char nested_job[49];
    int nested_admitted;
    const char *name,*args;
    char *origin,*audit;
    void *approval;
    int allowed,audit_ok;
    J *schema; /* 借用至所有工作线程退出，结构化回执仍由执行路径核对。 */
    char *answer;
} parallel_slot;

static int parallel_stopped(void *raw){
    parallel_slot *slot=raw;
    return atomic_load(&slot->stop)||now_ms()>=slot->budget.deadline;
}

/* 只有根线程能扣除总名额和修改进度列表。请求方在收到应答前保持参数不变。
 * 重新检查直接上级的代次，已取消或过期的分支不得借用其他分支的许可。 */
static void parallel_admit_nested(agent_tools *t,parallel_slot *slot,int stopped){
    if(!atomic_load(&slot->nested_pending))return;
    const delivery *branch=slot->branch;
    delegation_budget *budget=t->parent->budget;
    if(!stopped&&!parallel_stopped(slot)&&budget->remaining&&branch&&slot->subtask&&
       !strcmp(branch->job,slot->job)&&dl_agent_job_live(t->store->db,slot->job,branch->generation,0)){
        delivery parent={.job=branch->job,.project=branch->project,.model=branch->model,
            .budget=budget,.hooks=t->parent->hooks};
        if(admit_with_access(t->store,&parent,slot->subtask,0,branch->model,NULL,slot->nested_job,0)){
            budget->remaining--;
            slot->nested_admitted=1;
        }
    }
    atomic_store(&slot->nested_pending,0);
}

static dl_sched_status parallel_resume(dl_agent_scheduler *q,delivery *d){
    dl_sched_status status=dl_agent_wake(q,d->job,d->generation);
    while(status==DL_SCHED_LIMIT&&!child_cancelled(d)){
        nanosleep(&(struct timespec){.tv_nsec=10000000},NULL);
        status=dl_agent_wake(q,d->job,d->generation);
    }
    return status;
}

static int nested_cancelled(void *raw){
    const ah_hooks *hooks=raw;
    return hooks&&hooks->cancelled&&hooks->cancelled(hooks->user);
}

/* 每次取得租约都通知父线程，包括交出原槽后新取得租约的孙任务。
 * 不持有数据库事务。若父线程停在人工审批，不能让无关任务一直等进度回调。 */
static void parallel_claimed(void *raw){
    parallel_slot *slot=raw;
    uint64_t start=now_ms();
    atomic_store(&slot->claimed,1);
    while(atomic_load(&slot->claimed)&&!parallel_stopped(slot)&&now_ms()-start<250)
        nanosleep(&(struct timespec){.tv_nsec=1000000},NULL);
}

static ah_status parallel_nested(agent_tools *t,const char *task,const ah_hooks *hooks,size_t cap,char **out){
    delivery *d=t->parent;
    parallel_slot *slot=d->budget->claim_context;
    *out=NULL;
    if(!slot||!d->job||!d->budget->managed||!d->budget->remaining)return AH_DENIED;
    if(child_cancelled(d)||nested_cancelled((void *)hooks))return AH_CANCELLED;
    dl_agent_scheduler *q=scheduler(t->store);
    if(!q)return AH_FAILED;
    /* 每个分支最多消费一次，错误和取消均不能触发自动补派。 */
    d->budget->remaining=0;
    slot->branch=d;
    slot->subtask=task;
    atomic_store(&slot->nested_pending,1);
    while(atomic_load(&slot->nested_pending))
        nanosleep(&(struct timespec){.tv_nsec=1000000},NULL);
    slot->branch=NULL;
    slot->subtask=NULL;
    if(!slot->nested_admitted){
        dl_agent_scheduler_close(q);
        *out=strdup("Nested task not admitted. Check shared quota and cancellation. No child request sent.");
        return child_cancelled(d)?AH_CANCELLED:AH_FAILED;
    }
    dc_store *worker=dc_open_agent_worker(t->store);
    int parked=worker&&!child_cancelled(d)&&dl_agent_park(q,d->job,d->generation)==DL_SCHED_OK;
    /* 叶子不继承工具、工作区写权限、委派能力、凭据仓库或前台续跑游标。 */
    delegation_budget leaf={.deadline=d->budget->deadline,.wait_for_slot=1,
        .on_claim=parallel_claimed,.claim_context=slot,
        .ordinary_run=d->budget->ordinary_run};
    dc_hooks watch={.user=(void *)hooks,.cancelled=nested_cancelled};
    char *answer=parked&&!nested_cancelled((void *)hooks)?
        execute(worker,slot->nested_job,d->settings,d->secret,&watch,&leaf,NULL):NULL;
    if(worker)dc_close(worker);
    dl_sched_status cancelled=dl_agent_cancel_queued(q,slot->nested_job);
    dl_sched_status resumed=parked?parallel_resume(q,d):DL_SCHED_OK;
    dl_agent_scheduler_close(q);
    J *receipt=answer?dunlin_json_parse(answer,strlen(answer)):NULL;
    free(answer);
    const char *state=str(receipt,"status");
    if(resumed!=DL_SCHED_OK||(cancelled!=DL_SCHED_STALE&&cancelled!=DL_SCHED_OK)||
       (!state&&cancelled!=DL_SCHED_OK)||(state&&!strcmp(state,"unknown"))){
        json_object_put(receipt);
        *out=strdup("Nested settlement uncertain. Inspect the original child chat. Do not repeat.");
        return AH_UNKNOWN;
    }
    if(!state){json_object_put(receipt);return child_cancelled(d)?AH_CANCELLED:AH_FAILED;}
    J *response=json_object_new_object();
    text(response,"child",slot->nested_job);
    text(response,"status",state);
    text(response,"text",str(receipt,"text"));
    json_object_put(receipt);
    const char *encoded=json_object_to_json_string_ext(response,JSON_C_TO_STRING_PLAIN);
    if(strlen(encoded)>cap){
        json_object_object_del(response,"text");
        text(response,"note","Inspect the child chat. Do not repeat.");
        encoded=json_object_to_json_string_ext(response,JSON_C_TO_STRING_PLAIN);
    }
    *out=strlen(encoded)<=cap?strdup(encoded):NULL;
    json_object_put(response);
    return *out?AH_DONE:AH_BUDGET;
}

/* 只在父线程交互。请求发布到应答之间，工作线程保持参数、授权上下文有效。 */
static void parallel_event(void *raw,const char *name,const char *data){
    parallel_slot *slot=raw;
    if(strcmp(name,"agent.approval"))return;
    free(slot->origin);
    slot->origin=strdup(data);
}
static int parallel_approve(void *raw,const char *name,const char *args){
    parallel_slot *slot=raw;
    if(!slot->origin||parallel_stopped(slot))return 0;
    slot->name=name;
    slot->args=args;
    slot->approval=dc_pair_swap_approval(NULL);
    atomic_store(&slot->pending,1);
    while(atomic_load(&slot->pending))
        nanosleep(&(struct timespec){.tv_nsec=1000000},NULL);
    dc_pair_swap_approval(slot->approval);
    free(slot->origin);
    slot->origin=NULL;
    return slot->allowed&&!parallel_stopped(slot);
}
static int parallel_audit(void *raw,const char *name,const char *args,char **out){
    parallel_slot *slot=raw;
    (void)name;(void)args;
    *out=slot->audit;
    slot->audit=NULL;
    return slot->audit_ok;
}
static void parallel_prompt(agent_tools *t,parallel_slot *slot,int stopped){
    if(!atomic_load(&slot->pending))return;
    const dc_hooks *host=t->parent->hooks;
    dc_approval_audit_provider audit=t->store->approval_audit;
    void *previous=dc_pair_swap_approval(slot->approval);
    slot->allowed=0;
    slot->audit_ok=1;
    if(!stopped&&!parallel_stopped(slot)&&host&&host->approve){
        if(host->event)host->event(host->user,"agent.approval",slot->origin);
        slot->allowed=host->approve(host->user,slot->name,slot->args);
        /* Swift 的单次审计缓存必须在下一次提示之前按原参数取出。 */
        if(audit.take)slot->audit_ok=audit.take(audit.user,slot->name,slot->args,&slot->audit);
        if(!slot->audit_ok)slot->allowed=0;
    }
    dc_pair_swap_approval(previous);
    atomic_store(&slot->pending,0);
}

static void *parallel_run(void *raw){
    parallel_slot *slot=raw;
    dc_hooks hooks={.user=slot,.cancelled=parallel_stopped};
    if(slot->budget.pair){
        hooks.event=parallel_event;
        hooks.approve=parallel_approve;
        slot->store->approval_audit=(dc_approval_audit_provider){slot,parallel_audit};
    }
    if(!parallel_stopped(slot))
        slot->answer=execute(slot->store,slot->job,slot->settings,slot->secret,&hooks,&slot->budget,slot->schema);
    atomic_store(&slot->done,1);
    return NULL;
}

/* 同步借用已准入的任务和独立连接。调用方负责挂起、唤醒、结算和释放资源。
 * 线程创建失败时先停止其他槽，所有返回路径都等待已创建的线程退出。 */
static int parallel_execute_slots(agent_tools *t,parallel_slot *slots,
        unsigned count,int (*cancel)(void *),void *user){
    if(!count||count>DC_AGENT_MAX_CHILDREN)return 0;
    delivery *d=t->parent;
    unsigned started=0;
    for(;started<count;started++){
        parallel_slot *slot=&slots[started];
        atomic_init(&slot->pending,0);
        atomic_init(&slot->nested_pending,0);
        slot->audit_ok=1;
        slot->budget.wait_for_slot=1;
        slot->budget.on_claim=parallel_claimed;
        slot->budget.claim_context=slot;
        atomic_init(&slot->claimed,0);
        atomic_init(&slot->stop,0);
        atomic_init(&slot->done,0);
        if(pthread_create(&slot->thread,NULL,parallel_run,slot))break;
    }
    /* 不从并发线程调用 Swift、终端或父连接，也不在等待时持有数据库事务。 */
    int released=0;
    uint64_t launch=now_ms();
    while(started){
        int finished=1;
        int stop=started!=count||(cancel&&cancel(user));
        if(!released){
            int ready=1;
            for(unsigned i=0;i<started;i++)
                if(!atomic_load(&slots[i].done)&&!atomic_load(&slots[i].claimed))ready=0;
            /* 其他根任务占有部分容量时先让已取得租约的分支运行，避免相互等待。 */
            if(!stop&&(ready||now_ms()-launch>=50))released=1;
        }
        /* 必须先记下已到达的槽，再取同一份数据库快照。采样过程中取得租约的
         * 线程留到下一轮通知，避免短任务在两次轮询之间无声结束。 */
        unsigned arrived=0;
        if(released)for(unsigned i=0;i<started;i++)
            if(atomic_load(&slots[i].claimed))arrived|=1u<<i;
        if(arrived){
            child_snapshot(d->budget,t->store,NULL);
            for(unsigned i=0;i<started;i++)if(arrived&(1u<<i))atomic_store(&slots[i].claimed,0);
        }
        for(unsigned i=0;i<started;i++){
            if(stop)atomic_store(&slots[i].stop,1);
            parallel_prompt(t,&slots[i],stop);
            parallel_admit_nested(t,&slots[i],stop);
            if(!atomic_load(&slots[i].done))finished=0;
        }
        child_snapshot(d->budget,t->store,NULL);
        if(finished)break;
        nanosleep(&(struct timespec){.tv_nsec=10000000},NULL);
    }
    for(unsigned i=0;i<started;i++)pthread_join(slots[i].thread,NULL);
    return started==count;
}

static ah_status parallel_pair(agent_tools *t,J *tasks,int project,size_t cap,char **out){
    delivery *d=t->parent;
    dl_agent_scheduler *q=scheduler(t->store);
    int count=(int)json_object_array_length(tasks);
    parallel_slot slots[DC_AGENT_MAX_CHILDREN]={0};
    int admitted=0,started=0,parked=0,unknown=0;
    *out=NULL;
    if(!q)return AH_FAILED;
    if(count<2||count>DC_AGENT_MAX_CHILDREN||(unsigned)count>d->budget->concurrency||
       (unsigned)count>d->budget->remaining){
        dl_agent_scheduler_close(q);
        return AH_BUDGET;
    }
    dc_project_pair *pair=project?dc_project_pair_open():NULL;
    if(project&&!pair){dl_agent_scheduler_close(q);return AH_FAILED;}
    for(int i=0;i<count;i++){
        parallel_slot *slot=&slots[i];
        slot->budget.pair=pair;
        slot->budget.managed=project==2;
        slot->settings=d->settings;
        slot->secret=d->secret;
        slot->budget.deadline=d->budget->deadline;
        slot->budget.ordinary_run=d->budget->ordinary_run;
        slot->budget.review_user=d->budget->review_user;
        slot->budget.review_model=d->budget->review_model;
        slot->store=dc_open_agent_worker(t->store);
        const char *task=json_object_get_string(json_object_array_get_idx(tasks,i));
        if(!slot->store||child_cancelled(d)||
           !admit_with_access(t->store,d,task,0,d->model,NULL,slot->job,0))break;
        admitted++;
        d->budget->remaining--;
        child_snapshot(d->budget,t->store,NULL);
    }
    if(admitted==count&&!child_cancelled(d)){
        for(int i=0;i<count;i++)slots[i].budget.remaining=slots[i].budget.managed&&d->budget->remaining;
        if(d->job)parked=dl_agent_park(q,d->job,d->generation)==DL_SCHED_OK;
        if(!d->job||parked)
            started=parallel_execute_slots(t,slots,(unsigned)count,child_cancelled,d);
    }
    dc_project_pair_close(pair);
    for(int i=0;i<count;i++){
        free(slots[i].origin);
        free(slots[i].audit);
        if(slots[i].store)dc_close(slots[i].store);
    }
    J *results=json_object_new_array();
    for(int i=0;i<admitted;i++){
        parallel_slot *slot=&slots[i];
        dl_sched_status cancelled=dl_agent_cancel_queued(q,slot->job);
        J *answer=slot->answer?dunlin_json_parse(slot->answer,strlen(slot->answer)):NULL;
        const char *state=str(answer,"status");
        const char *effect=str(answer,"effectFailure");
        int uncertain=(cancelled!=DL_SCHED_OK&&cancelled!=DL_SCHED_STALE)||
            (!state&&cancelled!=DL_SCHED_OK)||(state&&!strcmp(state,"unknown"))||eq(effect,"effect_unknown");
        if(uncertain)unknown=1;
        child_snapshot(d->budget,t->store,uncertain?slot->job:NULL);
        J *entry=json_object_new_object();
        text(entry,"child",slot->job);
        text(entry,"status",uncertain?"unknown":state?state:"cancelled");
        text(entry,"text",str(answer,"text"));
        if(effect&&!put(entry,"effectFailure",json_object_new_string(effect)))unknown=1;
        json_object_array_add(results,entry);
        json_object_put(answer);
        free(slot->answer);
    }
    if(parked&&parallel_resume(q,d)!=DL_SCHED_OK)unknown=1;
    dl_agent_scheduler_close(q);
    if(unknown)d->budget->deadline=0;
    const char *encoded=json_object_to_json_string_ext(results,JSON_C_TO_STRING_PLAIN);
    if(strlen(encoded)>cap){
        for(int i=0;i<admitted;i++){
            J *entry=json_object_array_get_idx(results,i);
            json_object_object_del(entry,"text");
            text(entry,"note","Inspect the child chat. Do not repeat.");
        }
        encoded=json_object_to_json_string_ext(results,JSON_C_TO_STRING_PLAIN);
    }
    *out=strlen(encoded)<=cap?strdup(encoded):NULL;
    json_object_put(results);
    if(unknown)return AH_UNKNOWN;
    if(!started)return AH_FAILED;
    return *out?AH_DONE:AH_BUDGET;
}
