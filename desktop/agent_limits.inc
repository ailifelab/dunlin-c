/* 每个身份有自己的数据库。保留通用调度器已记录的容量契约，变更只能由空闲的宿主发起。
 * 根调用取一次预算快照，子任务不得修改、刷新或跨根调用继承预算。 */
enum { DC_AGENT_MAX_CHILDREN=8, DC_AGENT_MAX_SECONDS=300 };

static int agent_limits_initialize(dc_store *s){
    return sqlite3_exec(s->db,
        "CREATE TABLE IF NOT EXISTS desktop_agent_limits("
        " singleton INTEGER PRIMARY KEY CHECK(singleton=1),"
        " concurrency INTEGER NOT NULL CHECK(concurrency BETWEEN 1 AND 8),"
        " children INTEGER NOT NULL CHECK(children BETWEEN concurrency AND 8),"
        " seconds INTEGER NOT NULL CHECK(seconds BETWEEN 1 AND 300));"
        "INSERT OR IGNORE INTO desktop_agent_limits VALUES(1,2,8,300);",NULL,NULL,NULL)==SQLITE_OK;
}

/* 后代在入队事务内继承根标识。即使入队后立刻退出，重启也能识别来源并停止未发出的任务。 */
static int agent_descendant_limits_initialize(dc_store *s){
    return sqlite3_exec(s->db,
        "CREATE TRIGGER IF NOT EXISTS agent_inherit_run AFTER INSERT ON agent_jobs"
        " WHEN NEW.parent<>'' AND EXISTS(SELECT 1 FROM agent_ordinary_delegations WHERE job=NEW.parent)"
        " BEGIN"
        " SELECT CASE WHEN (SELECT count(*) FROM agent_ordinary_delegations WHERE run="
        "   (SELECT run FROM agent_ordinary_delegations WHERE job=NEW.parent))"
        "   >=COALESCE((SELECT children FROM desktop_agent_limits WHERE singleton=1),0)"
        "   THEN RAISE(ABORT,'agent_quota_exhausted') END;"
        " INSERT INTO agent_ordinary_delegations(job,run)"
        "   SELECT NEW.id,run FROM agent_ordinary_delegations WHERE job=NEW.parent;"
        " END;",NULL,NULL,NULL)==SQLITE_OK;
}

static unsigned read_agent_limits(dc_store *s,delegation_budget *budget){
    sqlite3_stmt *q=prep(s,"SELECT concurrency,children,seconds FROM desktop_agent_limits"
        " WHERE singleton=1 AND typeof(concurrency)='integer' AND typeof(children)='integer'"
        " AND typeof(seconds)='integer' AND concurrency BETWEEN 1 AND 8"
        " AND children BETWEEN concurrency AND 8 AND seconds BETWEEN 1 AND 300");
    unsigned slots=0;
    if(q&&sqlite3_step(q)==SQLITE_ROW){
        slots=(unsigned)sqlite3_column_int(q,0);
        if(budget){
            budget->concurrency=slots;
            budget->remaining=(unsigned)sqlite3_column_int(q,1);
            budget->seconds=(unsigned)sqlite3_column_int(q,2);
            budget->deadline=now_ms()+1000u*budget->seconds;
        }
    }
    sqlite3_finalize(q);
    return slots;
}
unsigned dc_agent_capacity(dc_store *s){return read_agent_limits(s,NULL);}

/* 运行中用单调时钟。跨进程只按剩余墙钟时间缩短原预算，时钟异常不得重置名额或时限。 */
static int bind_foreground_limits(dc_store *s,const char *chat,delegation_budget *budget,
        const dc_hooks *observer,dc_delegation_scope *scope){
    struct timespec stamp;
    if(clock_gettime(CLOCK_REALTIME,&stamp)||stamp.tv_sec<=0)return 0;
    int64_t now=(int64_t)stamp.tv_sec*1000+stamp.tv_nsec/1000000;
    int64_t duration=1000*(int64_t)budget->seconds;
    sqlite3_stmt *q=prep(s,"SELECT json_extract(state,'$.active'),"
        " json_extract(state,'$._dunlin_delegate_root'),json_extract(state,'$._dunlin_delegate_end'),"
        " json_extract(state,'$._dunlin_run') FROM chats WHERE id=?");
    if(q)bind(q,1,chat);
    int ok=q&&sqlite3_step(q)==SQLITE_ROW;
    int resume=ok&&sqlite3_column_int(q,0);
    const char *root=budget->ordinary_run;
    int64_t expires=now+duration;
    if(resume){
        int legacy=sqlite3_column_type(q,1)==SQLITE_NULL&&sqlite3_column_type(q,2)==SQLITE_NULL;
        int column=legacy?3:1;
        root=(const char *)sqlite3_column_text(q,column);
        ok=sqlite3_column_bytes(q,column)==64;
        if(!legacy){
            expires=sqlite3_column_int64(q,2);
            ok=ok&&sqlite3_column_type(q,2)==SQLITE_INTEGER&&expires>0;
        }
    }
    ok=ok&&root&&strlen(root)==64&&strspn(root,"0123456789abcdef")==64;
    if(ok)memcpy(scope->root,root,65);
    sqlite3_finalize(q);
    if(!ok)return 0;
    scope->expires_ms=expires;
    budget->ordinary_run=scope->root;
    if(!resume)return 1;
    int64_t remaining=expires-now;
    budget->deadline=remaining>0&&remaining<=duration?now_ms()+(uint64_t)remaining:0;
    child_activity *activity=&budget->activity;
    activity->observer=observer;
    q=prep(s,"SELECT d.job FROM agent_ordinary_delegations d JOIN agent_jobs j ON j.id=d.job"
        " WHERE d.run=? ORDER BY j.seq LIMIT 9");
    if(q)bind(q,1,scope->root);
    int rc=SQLITE_ERROR;
    while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){
        const char *job=(const char *)sqlite3_column_text(q,0);
        if(!id(job)||strlen(job)>=sizeof activity->jobs[0]||
           activity->count>=DC_AGENT_MAX_CHILDREN)break;
        memcpy(activity->jobs[activity->count++],job,strlen(job)+1);
    }
    sqlite3_finalize(q);
    if(rc!=SQLITE_DONE)return 0;
    budget->remaining=activity->count>=budget->remaining?0:budget->remaining-activity->count;
    return 1;
}

int dc_agents_save_scope(const dc_delegation_scope *scope,J *checkpoint){
    json_object_object_del(checkpoint,"_dunlin_delegate_root");
    json_object_object_del(checkpoint,"_dunlin_delegate_end");
    if(!*scope->root||!json_object_get_boolean(get(checkpoint,"active")))return 1;
    J *root=json_object_new_string(scope->root);
    if(!root||json_object_object_add(checkpoint,"_dunlin_delegate_root",root)){
        json_object_put(root);return 0;
    }
    J *end=json_object_new_int64(scope->expires_ms);
    if(!end||json_object_object_add(checkpoint,"_dunlin_delegate_end",end)){
        json_object_put(end);return 0;
    }
    return 1;
}

/* 子任务结束时，原租约可能已交给其他根任务。此时仅允许原执行者在自己的
 * 结算事务内结束同代的等待或确认已取消。不能复活任务、占用新槽或写入成功状态。 */
static dl_sched_status finish_parked_job(dc_store *s,const char *job,int64_t generation,const char *outcome){
    if(sqlite3_txn_state(s->db,"main")!=SQLITE_TXN_WRITE||generation<=0)return DL_SCHED_STALE;
    int success=outcome&&!strcmp(outcome,"completed");
    int cancelled=outcome&&!strcmp(outcome,"cancelled");
    sqlite3_stmt *q=prep(s,"UPDATE agent_jobs SET state=CASE WHEN state='cancelled' OR ?3 OR"
        " EXISTS(SELECT 1 FROM agent_interrupts WHERE job=?1 AND generation=?2)"
        " THEN 'cancelled' ELSE 'failed' END"
        " WHERE id=?1 AND generation=?2 AND (state='cancelled' OR (state='waiting' AND NOT ?4))"
        " AND NOT EXISTS(SELECT 1 FROM agent_job_results WHERE job=?1)");
    if(q){
        bind(q,1,job);
        sqlite3_bind_int64(q,2,generation);
        sqlite3_bind_int(q,3,cancelled);
        sqlite3_bind_int(q,4,success);
    }
    int rc=q?sqlite3_step(q):SQLITE_ERROR;
    int changed=sqlite3_changes(s->db);
    sqlite3_finalize(q);
    return rc!=SQLITE_DONE?DL_SCHED_STORAGE:changed==1?DL_SCHED_OK:DL_SCHED_STALE;
}

static J *agent_limits_request(dc_store *s,J *r,int update){
    const char *keys[]={"concurrency","maxChildren","timeoutSeconds"};
    if(json_object_object_length(r)!=(update?4:1))return reply(NULL,"invalid_agent_limits");
    if(update){
        if(s->agent_worker||s->agent_delivery||s->guest_revision)return reply(NULL,"agent_limits_owner_required");
        int64_t values[3];
        for(int i=0;i<3;i++){
            J *v=get(r,keys[i]);
            if(!json_object_is_type(v,json_type_int))return reply(NULL,"invalid_agent_limits");
            values[i]=json_object_get_int64(v);
        }
        if(values[0]<1||values[0]>values[1]||values[1]>DC_AGENT_MAX_CHILDREN||
           values[2]<1||values[2]>DC_AGENT_MAX_SECONDS)return reply(NULL,"invalid_agent_limits");
        if(!sqlite3_get_autocommit(s->db)||sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)
            return reply(NULL,"agent_limits_busy");
        sqlite3_stmt *q=prep(s,"UPDATE agent_scheduler_meta SET capacity=? WHERE id=1 AND principal='local'"
            " AND capacity=(SELECT concurrency FROM desktop_agent_limits WHERE singleton=1)"
            " AND NOT EXISTS(SELECT 1 FROM chats WHERE json_extract(state,'$.active')=1"
            " AND json_extract(state,'$._dunlin_delegate_root') IS NOT NULL)"
            " AND NOT EXISTS(SELECT 1 FROM agent_jobs WHERE state IN('running','waiting','cancel_requested'))"
            " AND NOT EXISTS(SELECT 1 FROM model_helper_jobs WHERE state IN('running','cancel_requested'))");
        if(q)sqlite3_bind_int64(q,1,values[0]);
        int ok=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
        sqlite3_finalize(q);
        q=ok?prep(s,"UPDATE desktop_agent_limits SET concurrency=?,children=?,seconds=? WHERE singleton=1"):NULL;
        if(q)for(int i=0;i<3;i++)sqlite3_bind_int64(q,i+1,values[i]);
        ok=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
        sqlite3_finalize(q);
        if(!ok||sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)!=SQLITE_OK){
            sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
            return reply(NULL,"agent_limits_busy");
        }
    }
    delegation_budget b={0};
    if(!read_agent_limits(s,&b))return reply(NULL,"agent_limits_unavailable");
    J *data=json_object_new_object();
    json_object_object_add(data,keys[0],json_object_new_int((int)b.concurrency));
    json_object_object_add(data,keys[1],json_object_new_int((int)b.remaining));
    json_object_object_add(data,keys[2],json_object_new_int((int)b.seconds));
    return reply(data,NULL);
}
