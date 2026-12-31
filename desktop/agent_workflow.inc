enum { WORKFLOW_CHILD_LIMIT = 8, WORKFLOW_INPUT_LIMIT = 65536 };

typedef struct {
    char job[49];
    int executed, disposed;
#ifdef __APPLE__
    J *failure,*buffered;
#endif
    J *schema;
    J *route;
} workflow_child;

typedef struct {
    agent_tools *tools;
    const ah_hooks *hooks;
    dl_agent_scheduler *queue;
    int64_t generation;
    uint64_t deadline;
    size_t count;
    int unknown;
#ifdef __APPLE__
    unsigned project_slots;
#endif
    workflow_child children[WORKFLOW_CHILD_LIMIT];
} workflow_run;

static J *workflow_schema(void){
    return json_tokener_parse(
        "{\"type\":\"function\",\"function\":{\"name\":\"workflow\",\"description\":"
        "\"Run a JavaScript workflow when the user requests multi-agent orchestration. "
        "Use agent(prompt, {schema}) for a fresh child on the current project model, supplying an optional "
        "object-rooted JSON Schema for a typed result (type, properties, required, additionalProperties, "
        "items, enum, const and oneOf). Set provider or model in options to select a registered route; "
        "missing options inherit from the parent. Use parallel([thunks]), "
        "pipeline(items,...stages), phase(title), log(message) and args. "
#ifdef __APPLE__
        "For concurrent project file tasks set tools to project. Each child can read, search, propose "
        "version-checked writes and return structured results. No shell, plugins or further delegations "
        "in this mode. Omit tools for sequential execution with the usual tool policy. "
        "Every child requires separate approval. Return a JSON value. "
#else
        "Children in the same project run serially and require separate approval. Return a JSON value. "
#endif
        "Use run_in_background to submit an owned job and query it with the job tools.\","
        "\"parameters\":{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"script\",\"meta\"],"
        "\"properties\":{\"script\":{\"type\":\"string\",\"maxLength\":65536},"
        "\"meta\":{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"name\",\"description\"],"
        "\"properties\":{\"name\":{\"type\":\"string\"},\"description\":{\"type\":\"string\"},"
        "\"whenToUse\":{\"type\":\"string\"},\"phases\":{\"type\":\"array\",\"items\":{\"type\":\"object\","
        "\"additionalProperties\":false,\"required\":[\"title\"],\"properties\":{\"title\":{\"type\":\"string\"},"
        "\"detail\":{\"type\":\"string\"},\"provider\":{\"type\":\"string\"},\"model\":{\"type\":\"string\"}}}}}},"
#ifdef __APPLE__
        "\"tools\":{\"type\":\"string\",\"enum\":[\"project\"]},"
#endif
        "\"args\":{\"type\":\"object\"},\"run_in_background\":{\"type\":\"boolean\"}}}}}");
}

static int workflow_optional_string(J *o,const char *key){
    return !json_object_object_get_ex(o,key,NULL)||str(o,key)!=NULL;
}

static int workflow_meta_valid(J *meta){
    J *phases=get(meta,"phases");
    const char *name=str(meta,"name"),*description=str(meta,"description");
    int has_phases=json_object_object_get_ex(meta,"phases",NULL);
    int has_guidance=json_object_object_get_ex(meta,"whenToUse",NULL);
    if(!json_object_is_type(meta,json_type_object)||!name||!*name||!description||!*description||
       !workflow_optional_string(meta,"whenToUse")||json_object_object_length(meta)!=2+has_phases+has_guidance||
       (has_phases&&!json_object_is_type(phases,json_type_array)))return 0;
    size_t phase_count=has_phases?json_object_array_length(phases):0;
    for(size_t i=0;i<phase_count;i++){
        J *phase=json_object_array_get_idx(phases,i);
        const char *title=str(phase,"title");
        if(!json_object_is_type(phase,json_type_object)||!title||!*title)return 0;
        const char *fields[]={"detail","provider","model"};
        int members=1;
        for(size_t j=0;j<sizeof fields/sizeof fields[0];j++){
            if(!workflow_optional_string(phase,fields[j]))return 0;
            members+=json_object_object_get_ex(phase,fields[j],NULL);
        }
        if(json_object_object_length(phase)!=members)return 0;
    }
    return 1;
}

static ah_status workflow_check(agent_tools *t,J *args,int *approval,int *effect,char *error,size_t cap){
    if(t->workflow_generation<=0||dc_extensions_workflow_generation(t->store)!=t->workflow_generation){
        snprintf(error,cap,"workflow_engine_unavailable");return AH_DENIED;
    }
    const char *script=str(args,"script");
    int has_input=json_object_object_get_ex(args,"args",NULL);
    int has_background=json_object_object_get_ex(args,"run_in_background",NULL);
    int fields=2+has_input+has_background;
#ifdef __APPLE__
    if(json_object_object_get_ex(args,"tools",NULL)){
        if(!eq(str(args,"tools"),"project")||t->parent->ordinary||
           !t->parent->budget->concurrency||t->parent->budget->concurrency>WORKFLOW_CHILD_LIMIT){
            snprintf(error,cap,"invalid_workflow_tool_scope");return AH_INVALID_ARGUMENTS;
        }
        fields++;
    }
#endif
    J *background=get(args,"run_in_background");
    if(!json_object_is_type(args,json_type_object)||!script||!*script||!workflow_meta_valid(get(args,"meta"))||
       strlen(json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN))>WORKFLOW_INPUT_LIMIT||
       json_object_object_length(args)!=fields||
       (has_input&&!json_object_is_type(get(args,"args"),json_type_object))||
       (has_background&&!json_object_is_type(background,json_type_boolean))){
        snprintf(error,cap,"invalid_workflow_arguments");return AH_INVALID_ARGUMENTS;
    }
    if(!t->parent->budget->remaining||now_ms()>=t->parent->budget->deadline){
        snprintf(error,cap,"shared delegation budget exhausted");return AH_BUDGET;
    }
    if(json_object_get_boolean(background)&&t->parent->budget->remaining<2){
        snprintf(error,cap,"remaining delegation budget cannot admit a background Workflow");return AH_BUDGET;
    }
    *approval=*effect=1;
    return AH_DONE;
}

static int workflow_cancelled(void *raw){
    workflow_run *run=raw;
    return run->unknown||now_ms()>=run->deadline||
        (run->hooks&&run->hooks->cancelled&&run->hooks->cancelled(run->hooks->user))||
        dc_extensions_workflow_generation(run->tools->store)!=run->generation;
}

static dl_sched_status workflow_resume(workflow_run *run){
    delivery *parent=run->tools->parent;
#ifdef __APPLE__
    /* 子任务交还的槽可能已被其他根任务取得。只等待当前代次恢复执行，
     * 不重新派发子任务。工作流本身的截止时间可能早于父任务的预算。 */
    dc_hooks watch={.user=run,.cancelled=workflow_cancelled};
    delivery lease=*parent;
    lease.hooks=&watch;
    return parallel_resume(run->queue,&lease);
#else
    return dl_agent_wake(run->queue,parent->job,parent->generation);
#endif
}

static void workflow_child_event(void *raw,const char *name,const char *data){
    workflow_run *run=raw;
    child_event(run->tools->parent,name,data);
}

static int workflow_child_approve(void *raw,const char *name,const char *args){
    workflow_run *run=raw;
    return !workflow_cancelled(run)&&child_approve(run->tools->parent,name,args)&&!workflow_cancelled(run);
}

static void inherit_child_settings(J *settings,J *basis){
    const char *inherited[]={"show_reasoning","desktop_tools","desktop_project_context","desktop_knowledge",
#ifdef __APPLE__
        /* 普通委派和工作流切换模型时都沿用父级已核验的文件工具配置。
         * 未显式选用时不补授，读写策略和每个动作的审批仍独立生效。 */
        "desktop_file_profile",
#endif
        "desktop_terminal_review","task_timeout_ms","tool_timeout_ms","max_rounds","max_calls"};
    for(size_t i=0;i<sizeof inherited/sizeof inherited[0];i++){
        J *value=get(basis,inherited[i]);
        if(value)json_object_object_add(settings,inherited[i],json_object_get(value));
    }
    if(!get(settings,"stream")&&get(basis,"stream"))
        json_object_object_add(settings,"stream",json_object_get(get(basis,"stream")));
    J *tokens=get(basis,"max_tokens");
    if(json_object_is_type(tokens,json_type_int)&&json_object_get_int64(tokens)>0&&
       json_object_get_int64(tokens)<json_object_get_int64(get(settings,"max_tokens")))
        json_object_object_add(settings,"max_tokens",json_object_get(tokens));
}

static J *workflow_route(dc_store *store,delivery *parent,const char *provider,const char *model){
    J *basis=dunlin_json_parse(parent->settings,strlen(parent->settings));
    if(!basis)return NULL;
    const char *group=str(basis,"desktop_provider_id");
    J *resolved=dc_config_workflow_route(store,provider?provider:group?group:"",model?model:str(basis,"model"));
    J *route=json_object_get_boolean(get(resolved,"ok"))?json_object_get(get(resolved,"data")):NULL;
    J *settings=get(route,"settings");
    if(settings)inherit_child_settings(settings,basis);
    json_object_put(resolved);
    json_object_put(basis);
    return route;
}

static J *workflow_start_child(workflow_run *run,J *args,const char **error){
    const char *task=str(args,"prompt");
    const char *provider=str(args,"provider"),*model=str(args,"model");
    J *schema=get(args,"schema");
    int has_schema=json_object_object_get_ex(args,"schema",NULL);
    int has_provider=json_object_object_get_ex(args,"provider",NULL);
    int has_model=json_object_object_get_ex(args,"model",NULL);
    delivery *parent=run->tools->parent;
    if(!task||!*task||strlen(task)>16384||!ah_utf8_text(task,strlen(task))||
       (has_provider&&(!provider||!*provider))||(has_model&&(!model||!*model))||
       json_object_object_length(args)!=1+has_schema+has_provider+has_model){
        *error="invalid_workflow_child_request";return NULL;
    }
    if(has_schema&&(!dl_agent_schema_valid(schema)||
            strlen(json_object_to_json_string_ext(schema,JSON_C_TO_STRING_PLAIN))>WORKFLOW_INPUT_LIMIT)){
        *error="invalid_workflow_child_schema";return NULL;
    }
    int full=run->count&&!run->children[run->count-1].disposed;
    int writing=1;
#ifdef __APPLE__
    if(run->project_slots){
        unsigned active=0;
        for(size_t i=0;i<run->count;i++)if(!run->children[i].disposed)active++;
        full=active>=run->project_slots;
        writing=0;
    }
#endif
    if(run->count>=WORKFLOW_CHILD_LIMIT||!parent->budget->remaining||full){
        *error="workflow_child_budget_exhausted";return NULL;
    }
    dc_store *store=run->tools->store;
    J *route=provider||model?workflow_route(store,parent,provider,model):NULL;
    if((provider||model)&&!route){
        *error="workflow_child_route_unavailable";return NULL;
    }
    J *settings=get(route,"settings");
    const char *profile=route?str(settings,"desktop_profile_id"):parent->model;
    if(route&&(!profile||!json_object_is_type(get(route,"revision"),json_type_int))){
        json_object_put(route);
        *error="workflow_child_route_unavailable";return NULL;
    }
    J *approval=json_object_new_object();
    text(approval,"task",task);
    text(approval,"context","fresh");
#ifdef __APPLE__
    if(run->project_slots)text(approval,"tools","project");
#endif
    if(schema)json_object_object_add(approval,"schema",json_object_get(schema));
    if(route){
        text(approval,"model",str(settings,"model"));
        text(approval,"profile",profile);
        const char *resolved_provider=str(settings,"desktop_provider_id");
        if(resolved_provider)text(approval,"provider",resolved_provider);
    }
    const char *exact=json_object_to_json_string_ext(approval,JSON_C_TO_STRING_PLAIN);
    long long grant=dc_grant_begin(store,parent->chat,"delegate_agent",exact);
    dl_grant_registration *registration=grant&&store->grant_cancellation?
        dl_grant_cancellation_begin(store->grant_cancellation,(uint64_t)grant):NULL;
    int control_ready=!store->grant_cancellation||registration!=NULL;
    /* Reverse calls need their own grant and must not replace the outer
       tool's grant or its authorization snapshot. */
    observer origin={.delivery=parent,.outer=parent->hooks,.store=store};
    uint64_t began=now_ms();
    int allowed=grant&&control_ready&&approve(&origin,"delegate_agent",exact)&&!workflow_cancelled(run);
    json_object_put(approval);
    if(!grant||!dc_grant_decide(store,grant,allowed,now_ms()-began)||!allowed){
        dl_grant_cancellation_end(registration);
        json_object_put(route);
        *error="workflow_child_admission_denied";return NULL;
    }
    workflow_child *child=&run->children[run->count];
    int admitted=!workflow_cancelled(run)&&
        admit_with_access(store,parent,task,0,profile,get(route,"revision"),child->job,writing);
    if(admitted){
        child->schema=json_object_get(schema);
        child->route=route;
        parent->budget->remaining--;
        run->count++;
        child_snapshot(parent->budget,store,NULL);
    }else json_object_put(route);
    dl_grant_cancellation_end(registration);
    if(!dc_grant_end(store,grant)&&admitted)run->unknown=1;
    if(!admitted||run->unknown){
        *error="workflow_child_admission_failed";return NULL;
    }
    J *data=json_object_new_object();
    json_object_object_add(data,"callId",json_object_new_int64((int64_t)run->count));
    text(data,"childId",child->job);
    return data;
}

static int workflow_route_current(dc_store *store,J *route){
    if(!route)return 1;
    J *registry=agent_registry(store);
    int current=json_object_get_boolean(get(registry,"ok"))&&
        json_object_equal(get(get(registry,"data"),"revision"),get(route,"revision"));
    json_object_put(registry);
    return current;
}

static char *workflow_child_credential(workflow_run *run,workflow_child *child){
    delivery *parent=run->tools->parent;
    dc_store *store=run->tools->store;
    J *cfg=get(child->route,"settings");
    const char *auth=str(cfg,"desktop_auth");
    if(auth&&workflow_route_current(store,child->route)){
        const char *reference=str(cfg,"desktop_credential_id");
        return dc_account_model_credential(store->directory,auth,reference?reference:str(cfg,"desktop_profile_id"),
            parent->budget->vault,NULL);
    }
    return NULL;
}

static int workflow_child_ready(dc_store *store,workflow_child *child,const char *secret){
    if(!child->route)return 1;
    const char *auth=str(get(child->route,"settings"),"desktop_auth");
    return auth&&secret&&(*secret||strcmp(auth,"bearer"))&&workflow_route_current(store,child->route);
}

static J *workflow_child_output(workflow_run *,workflow_child *,J *,int);

static J *workflow_child_result(workflow_run *run,workflow_child *child){
    delivery *parent=run->tools->parent;
    dc_store *store=run->tools->store;
    J *result=NULL,*cfg=get(child->route,"settings");
    char *secret=workflow_child_credential(run,child);
    int uncertain=0;
    int ready=workflow_child_ready(store,child,secret);
    if(ready&&!workflow_cancelled(run)&&dl_agent_park(run->queue,parent->job,parent->generation)==DL_SCHED_OK){
        dc_hooks hooks={run,workflow_child_event,workflow_child_approve,workflow_cancelled};
        store->agent_delivery=NULL;
        int started=!workflow_cancelled(run);
        char *answer=started?
            execute(store,child->job,cfg?json_object_to_json_string_ext(cfg,JSON_C_TO_STRING_PLAIN):parent->settings,
                cfg?secret:parent->secret,&hooks,parent->budget,child->schema):NULL;
        store->agent_delivery=parent;
        if(answer){
            result=dunlin_json_parse(answer,strlen(answer));
            free(answer);
            const char *status=str(result,"status");
            if(!status||!strcmp(status,"unknown"))uncertain=run->unknown=1;
        }else if(started)uncertain=run->unknown=1;
#ifdef __APPLE__
        if(eq(str(result,"effectFailure"),"effect_unknown"))uncertain=run->unknown=1;
        /* 已结算的子任务先对外呈现。父任务等待执行槽或中止不能抹掉它的回执。 */
        child_snapshot(parent->budget,store,uncertain?child->job:NULL);
#endif
        if(workflow_resume(run)!=DL_SCHED_OK){
            parent->budget->deadline=0;
            run->unknown=1;
        }
    }
    free_child_secret(secret);
    return workflow_child_output(run,child,result,uncertain);
}

static J *workflow_child_output(workflow_run *run,workflow_child *child,J *result,int uncertain){
    delivery *parent=run->tools->parent;
    child->executed=1;
    child_snapshot(parent->budget,run->tools->store,uncertain?child->job:NULL);
    const char *status=str(result,"status"),*body=str(result,"text");
    J *structured=get(result,"structured");
    J *data=json_object_new_object(),*output=json_object_new_array();
    int ok=status&&!strcmp(status,"completed")&&(child->schema?
        json_object_is_type(structured,json_type_object):body&&strlen(body)<=WORKFLOW_INPUT_LIMIT);
#ifdef __APPLE__
    if(uncertain)ok=0;
    /* 子回合有有效返回值时原样交给脚本。动作没有落盘的原因单独送给父级，
     * 不依赖子模型自述，也不把正常的结构化结果或文本改成 null。 */
    const char *effect=str(result,"effectFailure");
    if(!ok||effect){
        const char *outcome=uncertain?"unknown":status&&(ok||strcmp(status,"completed"))?status:"failed";
        child->failure=json_object_new_object();
        if(!put(child->failure,"child",json_object_new_string(child->job))||
           !put(child->failure,"status",json_object_new_string(outcome))||
           (effect&&!put(child->failure,"effectFailure",json_object_new_string(effect))))
            run->unknown=1;
        else if(!uncertain&&body&&status&&strcmp(status,"completed")&&strlen(body)<=WORKFLOW_INPUT_LIMIT)
            text(child->failure,"text",body);
    }
#endif
    text(data,"stopReason",ok?"completed":"error");
    json_object_object_add(data,"output",output);
    if(ok){
        if(child->schema)json_object_object_add(data,"structured",json_object_get(structured));
        else{
            J *part=json_object_new_object();
            text(part,"type","text");
            text(part,"text",body);
            json_object_array_add(output,part);
        }
    }
    json_object_put(result);
    return data;
}

#ifdef __APPLE__
/* 固定 Guest 在等待首个结果前会逐个请求准入。只启动本批已经逐项获批的任务，
 * 结果依 callId 交付一次，后续流水线阶段仍需新一轮准入。父线程独占凭据和审批。 */
static void workflow_project_batch(workflow_run *run){
    parallel_slot slots[WORKFLOW_CHILD_LIMIT]={0};
    parallel_slot *selected[WORKFLOW_CHILD_LIMIT]={0};
    char *secrets[WORKFLOW_CHILD_LIMIT]={0};
    delivery *parent=run->tools->parent;
    dc_store *store=run->tools->store;
    dc_project_pair *pair=dc_project_pair_open();
    unsigned count=0;
    for(size_t i=0;pair&&i<run->count&&!workflow_cancelled(run);i++){
        workflow_child *child=&run->children[i];
        if(!child->executed&&!child->disposed)
            secrets[i]=workflow_child_credential(run,child);
    }
    /* 钥匙串回调可能替换配置，在全部凭据读取完成后再逐个核对路由版本。 */
    for(size_t i=0;pair&&i<run->count&&count<run->project_slots;i++){
        workflow_child *child=&run->children[i];
        if(child->executed||child->disposed||!workflow_child_ready(store,child,secrets[i]))continue;
        parallel_slot *slot=&slots[count];
        slot->store=dc_open_agent_worker(store);
        if(!slot->store)continue;
        J *cfg=get(child->route,"settings");
        memcpy(slot->job,child->job,sizeof slot->job);
        slot->settings=cfg?json_object_to_json_string_ext(cfg,JSON_C_TO_STRING_PLAIN):parent->settings;
        slot->secret=cfg?secrets[i]:parent->secret;
        slot->schema=child->schema;
        slot->budget.pair=pair;
        slot->budget.deadline=run->deadline;
        selected[i]=slot;
        count++;
    }
    int parked=count&&!workflow_cancelled(run)&&
        dl_agent_park(run->queue,parent->job,parent->generation)==DL_SCHED_OK;
    int started=parked&&parallel_execute_slots(run->tools,slots,count,workflow_cancelled,run);
    dc_project_pair_close(pair);
    for(size_t i=0;i<run->count;i++){
        workflow_child *child=&run->children[i];
        if(child->executed||child->disposed)continue;
        parallel_slot *slot=selected[i];
        char *answer=slot?slot->answer:NULL;
        J *result=answer?dunlin_json_parse(answer,strlen(answer)):NULL;
        const char *status=str(result,"status");
        dl_sched_status cancelled=dl_agent_cancel_queued(run->queue,child->job);
        int uncertain=(cancelled!=DL_SCHED_STALE&&cancelled!=DL_SCHED_OK)||
            (!status&&cancelled!=DL_SCHED_OK)||eq(status,"unknown")||
            eq(str(result,"effectFailure"),"effect_unknown");
        if(uncertain)run->unknown=1;
        if(!status&&!uncertain){
            json_object_put(result);
            result=json_object_new_object();
            text(result,"status",workflow_cancelled(run)?"cancelled":"failed");
            text(result,"text",!slot?"Child configuration or worker unavailable.":
                !started?"Workflow worker batch did not start.":"Child was cancelled before execution.");
        }
        child->buffered=workflow_child_output(run,child,result,uncertain);
        if(!child->buffered)run->unknown=1;
        free_child_secret(secrets[i]);
        if(slot){
            free(slot->answer);
            free(slot->origin);
            free(slot->audit);
            dc_close(slot->store);
        }
    }
    if(parked&&workflow_resume(run)!=DL_SCHED_OK){
        parent->budget->deadline=0;
        run->unknown=1;
    }
}
#endif

static int workflow_dispose(workflow_run *run,workflow_child *child){
    if(child->disposed)return 1;
    dl_agent_job job={0};
    dl_sched_status status=dl_agent_job_get(run->queue,child->job,&job);
    int queued=status==DL_SCHED_OK&&!strcmp(job.state,"queued");
    int finished=status==DL_SCHED_OK&&(!strcmp(job.state,"succeeded")||!strcmp(job.state,"failed")||
        !strcmp(job.state,"cancelled")||!strcmp(job.state,"interrupted"));
    dl_agent_job_clear(&job);
    if(!finished&&(!queued||dl_agent_cancel_queued(run->queue,child->job)!=DL_SCHED_OK)){
        child_snapshot(run->tools->parent->budget,run->tools->store,child->job);
        run->unknown=1;return 0;
    }
    child->disposed=1;
    child_snapshot(run->tools->parent->budget,run->tools->store,NULL);
    return 1;
}

static char *workflow_native(void *raw,const char *request,const dc_hooks *hooks){
    (void)hooks;
    workflow_run *run=raw;
    J *frame=dunlin_json_parse(request,strlen(request)),*args=get(frame,"arguments"),*data=NULL;
    const char *method=str(frame,"method"),*error=NULL;
    if(!method||!json_object_is_type(args,json_type_object)||workflow_cancelled(run))error="workflow_stopped";
    else if(!strcmp(method,"workflow.startChild"))data=workflow_start_child(run,args,&error);
    else if(!strcmp(method,"workflow.progress")&&json_object_object_length(args)==1&&
            json_object_is_type(get(args,"events"),json_type_array)){
        if(run->hooks&&run->hooks->event){
            const char *payload=json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN);
            size_t size=strlen(payload);
            if(size<=8192)run->hooks->event(run->hooks->user,"agent.workflow.progress",payload,size);
        }
    }else{
        J *call=get(args,"callId");
        int64_t index=json_object_is_type(call,json_type_int)?json_object_get_int64(call):0;
        if(json_object_object_length(args)!=1||index<1||(uint64_t)index>run->count)error="unknown_workflow_child";
        else{
            workflow_child *child=&run->children[index-1];
            if(!strcmp(method,"workflow.childResult")&&!child->disposed){
#ifdef __APPLE__
                if(run->project_slots){
                    if(!child->executed)workflow_project_batch(run);
                    data=child->buffered;
                    child->buffered=NULL;
                    if(!data)error="workflow_child_transition_unavailable";
                }else
#endif
                if(!child->executed)data=workflow_child_result(run,child);
                else error="workflow_child_transition_unavailable";
            }
            else if(strcmp(method,"workflow.disposeChild")||!workflow_dispose(run,child))
                error="workflow_child_transition_unavailable";
        }
    }
    J *response=reply(data,error);
    char *encoded=strdup(json_object_to_json_string_ext(response,JSON_C_TO_STRING_PLAIN));
    json_object_put(response);
    json_object_put(frame);
    return encoded;
}

#ifdef __APPLE__
static void workflow_feedback(workflow_run *run,J *data,size_t cap){
    J *failures=NULL;
    for(size_t i=0;i<run->count;i++){
        J *failure=run->children[i].failure;
        if(!failure)continue;
        if(!failures){
            failures=json_object_new_array();
            json_object_object_add(data,"childFailures",failures);
        }
        json_object_array_add(failures,json_object_get(failure));
    }
    if(failures&&strlen(json_object_to_json_string_ext(data,JSON_C_TO_STRING_PLAIN))>cap)
        for(size_t i=0;i<json_object_array_length(failures);i++)
            json_object_object_del(json_object_array_get_idx(failures,i),"text");
}
#endif

static ah_status workflow_call(agent_tools *t,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
    int approval=0,effect=0;
    char error[128];
    ah_status status=workflow_check(t,args,&approval,&effect,error,sizeof error);
    *out=NULL;
    if(status!=AH_DONE){*out=strdup(error);return status;}
    if(json_object_get_boolean(get(args,"run_in_background")))
        return workflow_background_submit(t,args,cap,out);
    if(timeout>120000)timeout=120000;
    uint64_t now=now_ms();
    if(t->parent->budget->deadline<=now||!timeout)return AH_TIMEOUT;
    if(t->parent->budget->deadline-now<timeout)timeout=(unsigned)(t->parent->budget->deadline-now);
    workflow_run run={.tools=t,.hooks=hooks,.generation=t->workflow_generation,
        .deadline=now+timeout,.queue=scheduler(t->store)};
    if(!run.queue)return AH_FAILED;
    unsigned concurrency=1;
#ifdef __APPLE__
    if(get(args,"tools")){
        concurrency=t->parent->budget->concurrency;
        if(concurrency>t->parent->budget->remaining)concurrency=t->parent->budget->remaining;
        run.project_slots=concurrency;
    }
#endif
    dc_hooks owner={.user=&run,.cancelled=workflow_cancelled};
    char *home=NULL,*failure=NULL;
    dc_worker *worker=dc_extensions_workflow_open(t->store,run.generation,timeout,run.deadline,&owner,&home,&failure);
    J *result=NULL;
    if(worker){
        J *init=json_object_new_object(),*limits=json_object_new_object(),*input=get(args,"args");
        json_object_object_add(init,"meta",json_object_get(get(args,"meta")));
        json_object_object_add(init,"body",json_object_get(get(args,"script")));
        json_object_object_add(init,"args",input?json_object_get(input):json_object_new_object());
        json_object_object_add(init,"limits",limits);
        json_object_object_add(limits,"maxConcurrentAgents",json_object_new_int((int)concurrency));
        json_object_object_add(limits,"maxTotalAgents",json_object_new_int((int)t->parent->budget->remaining));
        json_object_object_add(limits,"maxItemsPerCall",json_object_new_int(WORKFLOW_CHILD_LIMIT));
        json_object_object_add(limits,"syncTimeoutMs",json_object_new_int(timeout<1000?(int)timeout:1000));
        char *encoded=dc_worker_call_native(worker,"workflow.run",json_object_to_json_string_ext(init,
            JSON_C_TO_STRING_PLAIN),&owner,workflow_native,&run);
        result=encoded?dunlin_json_parse(encoded,strlen(encoded)):NULL;
        free(encoded);
        json_object_put(init);
        dc_worker_close(worker);
    }
    for(size_t i=0;i<run.count;i++){
        workflow_dispose(&run,&run.children[i]);
#ifdef __APPLE__
        json_object_put(run.children[i].buffered);
#endif
        json_object_put(run.children[i].schema);
        json_object_put(run.children[i].route);
    }
    dl_agent_scheduler_close(run.queue);
    int cleaned=dc_extensions_workflow_cleanup(home);
    J *data=get(result,"data");
    const char *state=str(result,"effectState"),*stop=str(data,"stopReason");
    int ok=json_object_get_boolean(get(result,"ok"));
    if(run.unknown||(run.count&&(!state||!strcmp(state,"unknown")))){
        *out=strdup("Workflow outcome unknown. Inspect the original Agent and its child jobs before continuing.");
        status=AH_UNKNOWN;
    }else if(!cleaned){
        *out=strdup("workflow_home_cleanup_failed");status=AH_FAILED;
    }else if(dl_grant_cancellation_requested(t->store->grant_cancellation)){
        /* The exact owned grant was stopped. Preserve unknown child effects
         * and failed cleanup above instead of hiding them as cancellation. */
        *out=strdup("cancelled");status=AH_CANCELLED;
    }else if(ok&&stop){
        J *children=json_object_new_array();
        text(data,"kind","foreground");
        json_object_object_add(data,"children",children);
        for(size_t i=0;i<run.count;i++)json_object_array_add(children,json_object_new_string(run.children[i].job));
#ifdef __APPLE__
        workflow_feedback(&run,data,cap);
#endif
        const char *encoded=json_object_to_json_string_ext(data,JSON_C_TO_STRING_PLAIN);
        status=!strcmp(stop,"completed")?AH_DONE:AH_FAILED;
        if(strlen(encoded)>cap){
            *out=strdup("Workflow result exceeded the tool budget. Child outputs remain in their source chats.");
            status=AH_BUDGET;
        }else *out=strdup(encoded);
    }else{
        const char *reason=str(result,"error");
        *out=strdup(reason?reason:failure?failure:"workflow_worker_failed");
        status=now_ms()>=run.deadline?AH_TIMEOUT:AH_FAILED;
    }
#ifdef __APPLE__
    for(size_t i=0;i<run.count;i++)json_object_put(run.children[i].failure);
#endif
    free(failure);
    json_object_put(result);
    return status;
}
