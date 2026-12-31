/* 并行分支没有清单工具。回答已返回不表示动作成功，只核对这个分支当次
 * 已结束运行的本地回执，不执行工具、不修改对话，不把文件内容交给父级。 */
static const char *child_write_path_key(const char *name){
    if(eq(name,"write")||eq(name,"edit"))return "file_path";
    if(eq(name,"write_file")||eq(name,"patch_file"))return "path";
    return NULL;
}
static int child_effect_repaired(dc_store *s,const char *chat,const char *run,
        sqlite3_int64 sequence,const char *name,const char *arguments){
    J *first=arguments?dunlin_json_parse(arguments,strlen(arguments)):NULL;
    if(!json_object_is_type(first,json_type_object)){json_object_put(first);return 0;}
    const char *key=child_write_path_key(name);
    int file=key&&str(first,key);
    if(file)json_object_object_del(first,"expected_sha256");
    sqlite3_stmt *q=prep(s,"SELECT arguments FROM tool_records WHERE chat=? AND run=? AND name=? "
        "AND result_sequence>? AND historical=0 AND stage='committed' AND outcome='completed'");
    int ok=q&&sqlite3_bind_text(q,1,chat,-1,SQLITE_STATIC)==SQLITE_OK&&
        sqlite3_bind_text(q,2,run,-1,SQLITE_STATIC)==SQLITE_OK&&
        sqlite3_bind_text(q,3,name,-1,SQLITE_STATIC)==SQLITE_OK&&
        sqlite3_bind_int64(q,4,sequence)==SQLITE_OK;
    int repaired=0,rc=SQLITE_ERROR;
    while(ok&&(rc=sqlite3_step(q))==SQLITE_ROW){
        const char *raw=(const char *)sqlite3_column_text(q,0);
        J *next=raw?dunlin_json_parse(raw,(size_t)sqlite3_column_bytes(q,0)):NULL;
        /* 重读、其他文件落盘、同一文件的另一项修改，都不能冲销原来的失败。 */
        if(file&&str(next,key))json_object_object_del(next,"expected_sha256");
        repaired=next&&json_object_equal(first,next);
        json_object_put(next);
        if(repaired)break;
    }
    sqlite3_finalize(q);
    json_object_put(first);
    return repaired?1:rc==SQLITE_DONE?0:-1;
}

/* 与恢复路径使用同一组逐动作核验，不能把丢失或拼错的回执视作成功。
 * 仅核对最后一个真实用户目标，分叉时继承的历史不属于本次子任务。 */
static int child_effect_owner(dc_store *s,const char *chat,char run[65],sqlite3_int64 *first){
    sqlite3_stmt *q=prep(s,"SELECT c.state FROM chats c JOIN run_records r ON r.chat=c.id "
        "AND r.id=json_extract(c.state,'$._dunlin_run') WHERE c.id=? "
        "AND json_type(c.state,'$._dunlin_job_turn')='true' AND json_extract(c.state,'$.active')=0 "
        "AND r.finished IS NOT NULL AND r.status='completed'");
    int found=q&&sqlite3_bind_text(q,1,chat,-1,SQLITE_STATIC)==SQLITE_OK&&sqlite3_step(q)==SQLITE_ROW;
    const char *raw=found?(const char *)sqlite3_column_text(q,0):NULL;
    J *state=raw?dunlin_json_parse(raw,(size_t)sqlite3_column_bytes(q,0)):NULL;
    sqlite3_finalize(q);
    const char *owner=str(state,"_dunlin_run");
    J *messages=get(state,"messages");
    int ok=owner&&strlen(owner)==64&&strspn(owner,"0123456789abcdef")==64&&
        json_object_is_type(messages,json_type_array)&&dc_chat_settled_receipts(s,chat,state);
    if(ok){
        memcpy(run,owner,65);
        *first=-1;
        for(size_t i=json_object_array_length(messages);i;i--){
            J *m=json_object_array_get_idx(messages,i-1);
            if(eq(str(m,"role"),"user")&&!get(m,AH_STEP_INPUT_MESSAGE_KEY)){
                *first=(sqlite3_int64)i-1;
                break;
            }
        }
        ok=*first>=0;
    }
    json_object_put(state);
    return ok;
}

/* 只读取宿主委派回执的外层状态。正文、插件输出和脚本的 value 都不是状态。 */
static const char *child_nested_failure(const char *name,const char *result){
    J *data=dunlin_json_parse(result,strlen(result));
    int single=eq(name,"delegate_agent"),workflow=eq(name,"workflow");
    J *entries=workflow?get(data,"childFailures"):data;
    int valid=single?json_object_is_type(data,json_type_object):
        json_object_is_type(entries,json_type_array)||(workflow&&!entries&&eq(str(data,"stopReason"),"completed"));
    size_t n=single?1:valid&&entries?json_object_array_length(entries):0;
    const char *reason=NULL;
    for(size_t i=0;valid&&i<n;i++){
        J *entry=single?data:json_object_array_get_idx(entries,i);
        const char *state=str(entry,"status"),*effect=str(entry,"effectFailure");
        if(!state||eq(state,"unknown")||eq(effect,"effect_unknown"))valid=0;
        else if(eq(effect,"file_version_conflict"))reason="file_version_conflict";
        else if(!reason&&eq(effect,"not_executed"))reason="not_executed";
        else if(!reason&&(!eq(state,"completed")||get(entry,"effectFailure")))reason="execution_failed";
    }
    json_object_put(data);
    return valid?reason:"effect_unknown";
}

static const char *child_effect_failure(dc_store *s,const char *chat,int structured){
    char owner[65];
    sqlite3_int64 first=0;
    if(!child_effect_owner(s,chat,owner,&first))return "effect_unknown";
    sqlite3_stmt *q=prep(s,"SELECT t.run,t.result_sequence,t.name,t.arguments,t.result,t.stage,t.outcome,"
        "t.historical,o.kind,o.capability,t.grant_id,g.id,g.allowed FROM tool_records t "
        "LEFT JOIN tool_record_origins o ON o.record=t.id "
        "LEFT JOIN grant_records g ON g.id=t.grant_id AND g.chat=t.chat AND g.tool=t.name AND g.args=t.arguments "
        "WHERE t.chat=? AND (t.run=? OR t.proposal>=?) ORDER BY t.result_sequence");
    int ok=q&&sqlite3_bind_text(q,1,chat,-1,SQLITE_STATIC)==SQLITE_OK&&
        sqlite3_bind_text(q,2,owner,-1,SQLITE_STATIC)==SQLITE_OK&&sqlite3_bind_int64(q,3,first)==SQLITE_OK;
    const char *reason=NULL;
    int rc=SQLITE_ERROR;
    while(ok&&(rc=sqlite3_step(q))==SQLITE_ROW){
        const char *run=(const char *)sqlite3_column_text(q,0);
        const char *name=(const char *)sqlite3_column_text(q,2);
        const char *args=(const char *)sqlite3_column_text(q,3);
        const char *result=(const char *)sqlite3_column_text(q,4);
        const char *stage=(const char *)sqlite3_column_text(q,5);
        const char *outcome=(const char *)sqlite3_column_text(q,6);
        if(!eq(run,owner)||sqlite3_column_bytes(q,0)!=64||!name||!args||!result||
           sqlite3_column_type(q,1)!=SQLITE_INTEGER||sqlite3_column_int(q,7))break;
        /* 只读动作不必有授权记录。若声明了授权，或本次项目写入已经派发，
         * 必须能核对原聊天、工具和完整参数；其他任务的授权不能为它作证。 */
        if(sqlite3_column_type(q,10)!=SQLITE_NULL&&sqlite3_column_type(q,11)!=SQLITE_INTEGER)break;
        if(eq(stage,"committed")&&child_write_path_key(name)&&
           (!eq((const char *)sqlite3_column_text(q,8),"host")||
            !eq((const char *)sqlite3_column_text(q,9),name)||sqlite3_column_int(q,12)!=1))break;
        /* 原生命令非零退出和扩展协议 isError 均由执行器映射为失败。
         * 不在命令输出、模型文字或插件正文里猜测这些字段。 */
        if(eq(stage,"committed")&&eq(outcome,"completed")){
            if(eq(name,"delegate_agent")||eq(name,"delegate_parallel")||eq(name,"workflow")){
                if(!eq((const char *)sqlite3_column_text(q,8),"host")||
                   !eq((const char *)sqlite3_column_text(q,9),name))break;
                const char *nested=child_nested_failure(name,result);
                if(eq(nested,"effect_unknown"))break;
                if(!reason)reason=nested;
            }
            continue;
        }
        int unrun=eq(stage,"not_executed")||eq(stage,"denied")||eq(outcome,"denied");
        if(!unrun&&!(eq(stage,"committed")&&(eq(outcome,"failed")||eq(outcome,"execution_failed")||
           eq(outcome,"read_failed")||eq(outcome,"cancelled"))))break;
        /* 成功的结构化终态已核对并提交唯一结果，不追究之前未派发的格式更正。 */
        if(structured&&unrun&&eq(name,"structured_output"))continue;
        int repaired=child_effect_repaired(s,chat,owner,sqlite3_column_int64(q,1),name,args);
        if(repaired<0)break;
        if(repaired)continue;
        if(!reason)reason=unrun?"not_executed":"execution_failed";
        if(!unrun&&child_write_path_key(name)){
            J *receipt=dunlin_json_parse(result,strlen(result));
            J *applied=get(receipt,"effectApplied");
            if(eq(str(receipt,"error"),"file_version_conflict")&&
               json_object_is_type(applied,json_type_boolean)&&!json_object_get_boolean(applied))
                reason="file_version_conflict";
            json_object_put(receipt);
        }
    }
    sqlite3_finalize(q);
    return rc==SQLITE_DONE?reason:"effect_unknown";
}
