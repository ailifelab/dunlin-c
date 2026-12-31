/* 只把固定的错误分类送到任务列表。模型正文、命令输出和凭据留在原回合的受控记录中。 */
static const char *agent_failure_key(const char *status,const char *detail){
    if(!status)return "execution_failed";
    if(!strcmp(status,"completed"))return NULL;
    if(!strcmp(status,"cancelled"))return "cancelled";
    if(!strcmp(status,"denied"))return "denied";
    if(!strcmp(status,"unknown"))return "effect_unknown";
    if(!strcmp(status,"timeout"))return "timeout";
    if(!strcmp(status,"budget")||!strcmp(status,"budget_exhausted"))return "budget";
    if(!strcmp(status,"busy"))return "busy";
    if(!strcmp(status,"tool_unavailable"))return "tool_unavailable";
    if(!strcmp(status,"invalid_arguments"))return "invalid_arguments";
    if(detail){
        if(!strncmp(detail,"model HTTP ",11))return "model_http";
        if(!strncmp(detail,"model connection",16))return "model_connection";
        if(!strncmp(detail,"model ",6)||!strncmp(detail,"invalid model",13))return "model_response";
        if(!strncmp(detail,"The child completed without a committed structured result",56))return "structured_output";
        if(!strncmp(detail,"cannot checkpoint",17))return "checkpoint";
    }
    return "execution_failed";
}
static int record_agent_failure(dc_store *s,const char *job,const char *status,const char *detail,const char *effect){
    const char *reason=effect?effect:agent_failure_key(status,detail);
    /* 再次成功结算不能遗留上一次运行的原因。 */
    sqlite3_stmt *q=prep(s,reason?"INSERT OR REPLACE INTO agent_job_failures(job,reason) VALUES(?,?)":
                                  "DELETE FROM agent_job_failures WHERE job=?");
    if(q){bind(q,1,job);if(reason)bind(q,2,reason);}
    int ok=q&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    return ok;
}
static void project_agent_failure(dc_store *s,J *job){
    const char *state=str(job,"state");
    int completed=eq(state,"succeeded")&&eq(str(job,"outcome"),"completed");
    if(!state||(!completed&&strcmp(state,"failed")&&strcmp(state,"cancelled")&&strcmp(state,"interrupted")))return;
    const char *reason=!strcmp(state,"cancelled")?"cancelled":!strcmp(state,"interrupted")?
        "interrupted":agent_failure_key(str(job,"outcome"),NULL);
    sqlite3_stmt *q=prep(s,"SELECT reason FROM agent_job_failures WHERE job=?");
    if(q)bind(q,1,str(job,"id"));
    if(q&&sqlite3_step(q)==SQLITE_ROW){
        const char *stored=(const char *)sqlite3_column_text(q,0);
        if(stored&&*stored&&strlen(stored)<32&&strspn(stored,"_abcdefghijklmnopqrstuvwxyz")==strlen(stored))
            reason=stored;
    }
    if(reason)text(job,completed?"effectFailure":"failureReason",reason);
    sqlite3_finalize(q);
}
