static char *workflow_engine_pin(dc_store *s){
    sqlite3_stmt *q=prep(s,"SELECT identity FROM compatibility_engine_identity WHERE singleton=1");
    char *pin=q&&sqlite3_step(q)==SQLITE_ROW?strdup((const char *)sqlite3_column_text(q,0)):NULL;
    sqlite3_finalize(q);
    return pin;
}

#ifdef __APPLE__
/* 后台任务恢复时宿主可能已经更换。只持久化已准入的范围和上限，
 * 不保存完整模型配置、凭据或任何一次性授权。旧记录不补授文件工具。 */
static int workflow_restore_policy(J *cfg,J *basis,J *descriptor,unsigned *slots){
    const char *policy=str(descriptor,"policy"),*current=str(basis,"desktop_tools");
    J *budget=get(descriptor,"budget");
    if(!policy||(current&&strcmp(current,"ask")&&strcmp(current,"readOnly"))||
       !json_object_is_type(budget,json_type_int)||json_object_get_int64(budget)<1||
       json_object_get_int64(budget)>=DC_AGENT_MAX_CHILDREN||
       json_object_get_boolean(get(basis,"desktop_ptc_only")))return 0;
    J *scope=NULL;
    unsigned limit=1;
    int dsh=0,review=0;
    if(strcmp(policy,"ask")&&strcmp(policy,"readOnly")){
        scope=dunlin_json_parse(policy,strlen(policy));
        J *version=get(scope,"v"),*count=get(scope,"slots");
        policy=str(scope,"tools");
        if(!policy||(strcmp(policy,"ask")&&strcmp(policy,"readOnly"))||
           json_object_object_length(scope)!=5||!json_object_is_type(version,json_type_int)||
           json_object_get_int64(version)!=1||!json_object_is_type(count,json_type_int)||
           json_object_get_int64(count)<1||json_object_get_int64(count)>DC_AGENT_MAX_CHILDREN||
           !json_object_is_type(get(scope,"dsh"),json_type_boolean)||
           !json_object_is_type(get(scope,"review"),json_type_boolean)){
            json_object_put(scope);
            return 0;
        }
        dsh=json_object_get_boolean(get(scope,"dsh"));
        review=json_object_get_boolean(get(scope,"review"));
        limit=(unsigned)json_object_get_int(count);
    }
    if(current&&!strcmp(current,"readOnly"))policy=current;
    review=review||json_object_get_boolean(get(basis,"desktop_terminal_review"));
    *slots=limit;
    text(cfg,"desktop_tools",policy);
    if(dsh)text(cfg,"desktop_file_profile","dsh-rc3");
    if(review)json_object_object_add(cfg,"desktop_terminal_review",json_object_new_boolean(1));
    int ok=str(cfg,"desktop_tools")&&!strcmp(str(cfg,"desktop_tools"),policy)&&
        (!dsh||str(cfg,"desktop_file_profile"))&&(!review||json_object_get_boolean(get(cfg,"desktop_terminal_review")));
    json_object_put(scope);
    return ok;
}
#endif

static ah_status workflow_background_submit(agent_tools *t,J *args,size_t cap,char **out){
    if(cap<256)return AH_BUDGET;
    dc_store *s=t->store;
    delivery *d=t->parent;
    uint64_t now=now_ms();
    time_t wall=time(NULL);
    if(wall<0||d->budget->deadline<=now||d->budget->deadline-now<1000)return AH_TIMEOUT;
    J *settings=dunlin_json_parse(d->settings,strlen(d->settings));
    const char *policy=str(settings,"desktop_tools");
    if(!policy|| (strcmp(policy,"ask")&&strcmp(policy,"readOnly"))){
        json_object_put(settings);*out=strdup("Workflow background requires an admitted project tool policy.");return AH_DENIED;
    }
#ifdef __APPLE__
    char scope[128];
    const char *files=str(settings,"desktop_file_profile");
    int length=snprintf(scope,sizeof scope,
        "{\"v\":1,\"tools\":\"%s\",\"dsh\":%s,\"review\":%s,\"slots\":%u}",policy,
        files&&!strcmp(files,"dsh-rc3")?"true":"false",
        json_object_get_boolean(get(settings,"desktop_terminal_review"))?"true":"false",d->budget->concurrency);
    if(length<0||(size_t)length>=sizeof scope||!d->budget->concurrency||
       d->budget->concurrency>DC_AGENT_MAX_CHILDREN){
        json_object_put(settings);*out=strdup("Workflow policy unavailable.");return AH_DENIED;
    }
    policy=scope;
#endif
    J *registry=agent_registry(s),*revision=get(get(registry,"data"),"revision");
    char *pin=workflow_engine_pin(s);
    unsigned char random[24];
    sqlite3_randomness(sizeof random,random);
    char id[65],job[49];
    dc_sha256(random,sizeof random,id);
    snprintf(job,sizeof job,"workflow-%.32s",id);
    J *result=json_object_new_object();
    text(result,"kind","background");text(result,"jobId",id);text(result,"runId",id);
    const char *receipt=json_object_to_json_string_ext(result,JSON_C_TO_STRING_PLAIN);
    char *copy=strdup(receipt);
    sqlite3_stmt *q=pin&&copy&&revision?prep(s,"INSERT INTO agent_workflow_jobs "
        "(id,job,owner,chat,registry_revision,engine,deadline,budget,policy,request,receipt) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?)"):NULL;
    if(q){
        bind(q,1,id);bind(q,2,job);bind(q,3,d->job);bind(q,4,d->chat);
        sqlite3_bind_int64(q,5,json_object_get_int64(revision));bind(q,6,pin);
        sqlite3_bind_int64(q,7,(int64_t)wall+(int64_t)((d->budget->deadline-now)/1000));
        sqlite3_bind_int(q,8,(int)d->budget->remaining-1);bind(q,9,policy);
        bind(q,10,json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN));bind(q,11,receipt);
    }
    int staged=q&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    int admitted=0;
    if(staged){
        memcpy(d->workflow_stage,id,sizeof d->workflow_stage);
        J *request=json_object_new_object();
        text(request,"op","agents.create");text(request,"id",job);text(request,"project",d->project);
        text(request,"model",d->model);text(request,"parent",d->job);
        text(request,"task","后台 Workflow");
        json_object_object_add(request,"revision",json_object_get(revision));
        J *created=create(s,request,NULL,0);
        admitted=json_object_get_boolean(get(created,"ok"));
        json_object_put(created);json_object_put(request);
    }
    json_object_put(result);json_object_put(registry);json_object_put(settings);free(pin);
    if(!admitted){
        free(copy);*out=strdup("Workflow job admission failed.");return staged?AH_UNKNOWN:AH_FAILED;
    }
    /* Transfer the unspent shared allowance to the detached scheduler job. */
    d->budget->remaining=0;
    *out=copy;
    return AH_DONE;
}

static int workflow_receipt_call(J *messages,size_t index,J *message,J *expected){
    const char *paired=str(message,"tool_call_id");
    if(!paired||get(message,"_dunlin_result_failure"))return 0;
    while(index){
        J *candidate=json_object_array_get_idx(messages,--index);
        const char *role=str(candidate,"role");
        if(!role||strcmp(role,"assistant"))continue;
        J *calls=get(candidate,"tool_calls");
        if(!json_object_is_type(calls,json_type_array))return 0;
        for(size_t i=0;i<json_object_array_length(calls);i++){
            J *call=json_object_array_get_idx(calls,i),*function=get(call,"function");
            const char *call_id=str(call,"id"),*name=str(function,"name"),*raw=str(function,"arguments");
            if(!call_id||strcmp(call_id,paired)||!name||strcmp(name,"workflow")||!raw)continue;
            J *arguments=dunlin_json_parse(raw,strlen(raw));
            int same=arguments&&json_object_equal(arguments,expected);
            json_object_put(arguments);
            return same;
        }
        return 0;
    }
    return 0;
}

static int workflow_publish(dc_store *s,delivery *d,J *messages,size_t before){
    sqlite3_stmt *q=prep(s,"SELECT receipt,request FROM agent_workflow_jobs WHERE id=? AND owner=? AND ready=0");
    if(!q)return 0;
    bind(q,1,d->workflow_stage);bind(q,2,d->job);
    int rc=sqlite3_step(q), matched=0;
    if(rc==SQLITE_ROW){
        const char *receipt=(const char *)sqlite3_column_text(q,0),*raw=(const char *)sqlite3_column_text(q,1);
        J *expected=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
        for(size_t i=before;expected&&receipt&&i<json_object_array_length(messages);i++){
            J *m=json_object_array_get_idx(messages,i);
            const char *role=str(m,"role"),*body=str(m,"content");
            if(role&&!strcmp(role,"tool")&&body&&!strcmp(body,receipt)&&
               workflow_receipt_call(messages,i,m,expected)){matched=1;break;}
        }
        json_object_put(expected);
    }
    sqlite3_finalize(q);
    if(!matched)return rc==SQLITE_ROW||rc==SQLITE_DONE;
    q=prep(s,"UPDATE agent_workflow_jobs SET ready=1 WHERE id=? AND owner=? AND ready=0");
    if(q){bind(q,1,d->workflow_stage);bind(q,2,d->job);}
    int saved=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
    sqlite3_finalize(q);
    return saved;
}

static int workflow_job_load(dc_store *s,const char *job,J **out){
    *out=NULL;
    sqlite3_stmt *q=prep(s,"SELECT w.ready AND o.state IS NOT NULL AND o.state NOT IN('queued','running','waiting','cancel_requested'),"
        "w.registry_revision,w.engine,w.deadline,w.budget,w.policy,w.request "
        "FROM agent_workflow_jobs w LEFT JOIN agent_jobs o ON o.id=w.owner WHERE w.job=?");
    if(!q)return 0;
    bind(q,1,job);
    int rc=sqlite3_step(q);
    if(rc==SQLITE_ROW){
        J *value=json_object_new_object();
        json_object_object_add(value,"dispatchable",json_object_new_boolean(sqlite3_column_int(q,0)));
        json_object_object_add(value,"revision",json_object_new_int64(sqlite3_column_int64(q,1)));
        text(value,"engine",(const char *)sqlite3_column_text(q,2));
        json_object_object_add(value,"deadline",json_object_new_int64(sqlite3_column_int64(q,3)));
#ifdef __APPLE__
        /* 不允许损坏的持久额度经 32 位截断或负数转无符号后重新获得预算。 */
        if(sqlite3_column_type(q,4)==SQLITE_INTEGER)
            json_object_object_add(value,"budget",json_object_new_int64(sqlite3_column_int64(q,4)));
#else
        json_object_object_add(value,"budget",json_object_new_int(sqlite3_column_int(q,4)));
#endif
        text(value,"policy",(const char *)sqlite3_column_text(q,5));
        text(value,"request",(const char *)sqlite3_column_text(q,6));
        *out=value;
    }
    sqlite3_finalize(q);
    return rc==SQLITE_ROW||rc==SQLITE_DONE;
}

static void background_workflow_event(void *raw,const char *name,const char *data,size_t size){
    (void)size;
    event(raw,name,data);
}

static char *workflow_job_execute(dc_store *s,delivery *d,J *descriptor){
    char *output=NULL;
    ah_status status=AH_DENIED;
    int64_t generation=dc_extensions_workflow_generation(s);
    char *pin=workflow_engine_pin(s);
    const char *expected=str(descriptor,"engine");
    const char *payload=str(descriptor,"request");
    J *request=payload?dunlin_json_parse(payload,strlen(payload)):NULL;
    J *configuration=json_object_new_object();
    text(configuration,"op","config.model");text(configuration,"id",d->model);
    json_object_object_add(configuration,"revision",json_object_get(get(descriptor,"revision")));
    J *registered=dc_config_request(s,configuration);
    json_object_put(configuration);
    J *cfg=json_object_get_boolean(get(registered,"ok"))?get(registered,"data"):NULL;
    J *basis=dunlin_json_parse(d->settings,strlen(d->settings));
#ifdef __APPLE__
    unsigned slots=0;
    if(cfg&&basis)inherit_child_settings(cfg,basis);
    int policy_ok=cfg&&basis&&workflow_restore_policy(cfg,basis,descriptor,&slots);
#endif
#ifdef __APPLE__
    int64_t expires=json_object_get_int64(get(descriptor,"deadline")),wall=(int64_t)time(NULL);
    int64_t remaining=wall>=0&&expires>wall?expires-wall:0;
#else
    int64_t remaining=json_object_get_int64(get(descriptor,"deadline"))-(int64_t)time(NULL);
#endif
    if(remaining<=0){
        status=AH_TIMEOUT;
        output=strdup("Background Workflow deadline expired before execution.");
    }else if(pin&&expected&&!strcmp(pin,expected)&&generation>0&&request&&cfg&&basis&&
#ifdef __APPLE__
            policy_ok&&
#endif
            workflow_route_current(s,descriptor)){
#ifndef __APPLE__
        inherit_child_settings(cfg,basis);
        text(cfg,"desktop_tools",str(descriptor,"policy"));
#endif
        const char *run_settings=d->settings;
        d->settings=json_object_to_json_string_ext(cfg,JSON_C_TO_STRING_PLAIN);
        delegation_budget admitted={.remaining=(unsigned)json_object_get_int(get(descriptor,"budget")),
            .deadline=now_ms()+1000*(uint64_t)(remaining<300?remaining:300),.vault=d->budget->vault};
#ifdef __APPLE__
        /* 当前身份若已收紧资源预算，重启不得恢复为更大的旧额度。 */
        admitted.concurrency=slots<d->budget->concurrency?slots:d->budget->concurrency;
        admitted.seconds=d->budget->seconds;
        if(admitted.deadline>d->budget->deadline)admitted.deadline=d->budget->deadline;
        if(admitted.remaining>=d->budget->remaining)
            admitted.remaining=d->budget->remaining?d->budget->remaining-1:0;
#endif
        delegation_budget *shared=d->budget;d->budget=&admitted;
        json_object_object_del(request,"run_in_background");
        observer origin={.delivery=d,.outer=d->hooks,.store=s};
        ah_hooks hooks={.user=&origin,.cancelled=cancelled,.event=background_workflow_event};
        agent_tools tools={.store=s,.parent=d,.workflow_generation=generation};
        s->agent_delivery=d;
        status=workflow_call(&tools,request,&hooks,65536,120000,&output);
        s->agent_delivery=NULL;
        d->settings=run_settings;d->budget=shared;
    }else output=strdup("Background Workflow configuration or engine changed.");
    J *result=json_object_new_object();
    text(result,"status",ah_status_name(status));text(result,"text",output);
    char *encoded=strdup(json_object_to_json_string_ext(result,JSON_C_TO_STRING_PLAIN));
    json_object_put(result);json_object_put(request);json_object_put(registered);json_object_put(basis);free(output);free(pin);
    return encoded;
}

static int workflow_job_finish(dc_store *s,const char *job,const char *result){
    sqlite3_stmt *q=prep(s,"UPDATE agent_workflow_jobs SET result=? WHERE job=? AND ready=1 AND result=''");
    if(q){bind(q,1,result);bind(q,2,job);}
    int ok=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
    sqlite3_finalize(q);
    return ok&&workflow_record_notices(s,job);
}

static int workflow_record_notices(dc_store *s,const char *job){
    sqlite3_stmt *q=prep(s,"INSERT OR IGNORE INTO agent_settlement_reports(job,parent,chat,recipient,project,body) "
        "SELECT w.job,w.owner,j.chat,w.chat,j.project,"
        "'[后台 Workflow · '||w.id||' · '||"
        "CASE WHEN j.state='interrupted' OR r.status='unknown' THEN '结果待核对' "
        "WHEN j.state='cancelled' THEN '已取消' WHEN j.state='succeeded' THEN '已完成' ELSE '未完成' END"
        "||']'||char(10)||'来源聊天：'||j.chat||"
        "CASE WHEN j.state='succeeded' AND json_valid(w.result) "
        "THEN char(10)||COALESCE(substr(json_extract(w.result,'$.text'),1,1200),'') ELSE '' END "
        "FROM agent_workflow_jobs w JOIN agent_jobs j ON j.id=w.job "
        "JOIN agent_jobs owner ON owner.id=w.owner AND owner.chat=w.chat "
        "LEFT JOIN agent_job_results r ON r.job=w.job "
        "WHERE w.ready=1 AND (?1='' OR w.job=?1) AND j.state IN('succeeded','failed','cancelled','interrupted') "
        "AND NOT EXISTS(SELECT 1 FROM agent_settlement_reports notice WHERE notice.job=w.job)");
    if(q)bind(q,1,job);
    int ok=q&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    return ok;
}

static int workflow_discard_unpublished(dc_store *s,const char *owner){
    sqlite3_stmt *q=prep(s,"UPDATE agent_jobs SET state='cancelled' WHERE state='queued' "
        "AND id IN(SELECT job FROM agent_workflow_jobs WHERE owner=? AND ready=0)");
    if(q)bind(q,1,owner);
    int ok=q&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    return ok;
}

int dc_agents_workflow_job(dc_store *s,const char *chat,const char *id,int cancel,J **info,char **output){
    *info=NULL;
    if(output)*output=NULL;
    sqlite3_stmt *q=prep(s,"SELECT w.job,j.state,COALESCE(r.status,''),w.result FROM agent_workflow_jobs w "
        "LEFT JOIN agent_jobs j ON j.id=w.job LEFT JOIN agent_job_results r ON r.job=j.id "
        "WHERE w.id=? AND w.chat=? AND w.ready=1");
    if(!q)return -1;
    bind(q,1,id);bind(q,2,chat);
    int rc=sqlite3_step(q);
    char job[65]="",state[24]="",outcome[24]="";
    char *body=NULL;
    if(rc==SQLITE_ROW&&sqlite3_column_type(q,1)==SQLITE_TEXT&&
       sqlite3_column_type(q,3)==SQLITE_TEXT){
        snprintf(job,sizeof job,"%s",sqlite3_column_text(q,0));
        snprintf(state,sizeof state,"%s",sqlite3_column_text(q,1));
        snprintf(outcome,sizeof outcome,"%s",sqlite3_column_text(q,2));
        const char *raw=(const char*)sqlite3_column_text(q,3);
        size_t bytes=(size_t)sqlite3_column_bytes(q,3);
        if(raw&&strlen(raw)==bytes){
            if(!bytes){
                /* A queued or interrupted job may never have produced a result. */
                if(strcmp(state,"succeeded"))body=strdup("");
            }else{
                J *result=dunlin_json_parse(raw,bytes);
                const char *message=str(result,"text");
                if(message)body=strdup(message);
                json_object_put(result);
            }
        }
    }
    sqlite3_finalize(q);
    if(rc!=SQLITE_ROW)return rc==SQLITE_DONE?0:-1;
    if(!body)return -1;
    if(cancel){
        free(body);
        dl_agent_scheduler *queue=scheduler(s);
        dl_sched_status stopped=queue?dl_agent_cancel(queue,job):DL_SCHED_STORAGE;
        if(stopped==DL_SCHED_OK&&workflow_record_notices(s,job))flush_reports(s,queue);
        dl_agent_scheduler_close(queue);
        return stopped==DL_SCHED_OK?dc_agents_workflow_job(s,chat,id,0,info,output):-1;
    }
    const char *display=!strcmp(state,"succeeded")?"completed":!strcmp(state,"interrupted")||
        !strcmp(outcome,"unknown")?"unknown":!strcmp(state,"cancel_requested")?"cancelling":
        !strcmp(state,"waiting")?"running":state;
    J *response=json_object_new_object();
    text(response,"job_id",id);text(response,"kind","workflow");text(response,"state",display);
    json_object_object_add(response,"first_offset",json_object_new_int(0));
    json_object_object_add(response,"next_offset",json_object_new_uint64(strlen(body)));
    *info=response;
    if(output)*output=body;else free(body);
    return 1;
}
