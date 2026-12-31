/* 附件内容和待发正文不写入服务日志。主进程只持有用户选中版本的摘要，
 * 实际提交仍在原聊天事务中完成。老的纯文本 followup 不读取任何待发内容。 */
#include "../modules/native_task_service/delivery.h"

static const char *delivery_string(J *value){
    if(!json_object_is_type(value,json_type_string))return NULL;
    const char *text=json_object_get_string(value);
    return text&&strlen(text)==(size_t)json_object_get_string_len(value)?text:NULL;
}

static int64_t delivery_model(dc_store *s,J *cfg){
    sqlite3_stmt *q=prepare(s,"SELECT revision FROM configuration_registry WHERE singleton=1");
    int64_t revision=q&&sqlite3_step(q)==SQLITE_ROW?sqlite3_column_int64(q,0):-1;
    sqlite3_finalize(q);
    if(revision<0)return -1;
    J *query=json_object_new_object(),*reply=NULL;
    if(query){
        json_object_object_add(query,"op",json_object_new_string("config.model"));
        json_object_object_add(query,"id",json_object_get(get(cfg,"desktop_profile_id")));
        json_object_object_add(query,"revision",json_object_new_int64(revision));
        reply=dc_config_request(s,query);
    }
    J *current=get(reply,"data");
    int same=current&&json_object_get_boolean(get(reply,"ok"));
    const char *const keys[]={"desktop_profile_id","protocol","model","base_url"};
    for(size_t i=0;same&&i<sizeof keys/sizeof *keys;i++)
        same=delivery_string(get(cfg,keys[i]))&&json_object_equal(get(cfg,keys[i]),get(current,keys[i]));
    json_object_put(reply);
    json_object_put(query);
    return same?revision:-1;
}

static char *native_delivery(dc_store *s,const char *chat,J *cfg,const char *input,
    const dc_hooks *hooks,const char *secret,int *committed,const dc_model_vault *embedding_vault){
    const char *token=delivery_string(get(cfg,"desktop_delivery"));
    const char *basis=delivery_string(get(cfg,"desktop_followup_basis"));
    const char *profile=delivery_string(get(cfg,"desktop_profile_id"));
    if(!input||!basis||!profile||!dc_delivery_valid(token)||get(cfg,"desktop_attachment_queue"))return NULL;
    int queue=token[0]=='q';
    int64_t revision=delivery_model(s,cfg);
    if(revision<0||(queue&&strcmp(input,"[queued]")))return NULL;
    J *query=json_object_new_object(),*answer=NULL,*check=NULL,*prepared=NULL;
    dc_store *worker=NULL;
    char *out=NULL;
    if(!query)return NULL;
    json_object_object_add(query,"op",json_object_new_string(queue?"chat.followups.list":"attachments.pendingList"));
    json_object_object_add(query,"chat",json_object_new_string(chat));
    answer=queue?dc_chat_followups_request(s,query):dc_attachments_request(s,query);
    J *data=get(answer,"data"),*rows=get(data,"items");
    if(!json_object_get_boolean(get(answer,"ok"))||!json_object_is_type(rows,json_type_array)||
       !json_object_array_length(rows))goto cleanup;
    J *item=json_object_array_get_idx(rows,0);
    const char *id=queue?delivery_string(get(item,"id")):NULL;
    const char *receipt=queue?delivery_string(get(item,"receipt")):NULL;
    const char *digest=delivery_string(queue?get(item,"version"):get(data,"revision"));
    const char *text=queue?delivery_string(get(item,"text")):input;
    const char *single=queue?NULL:delivery_string(get(data,"singleID"));
    char actual[66];
    if(!text||!*text||!dc_delivery_token(actual,chat,basis,revision,digest,id,receipt)||strcmp(actual,token))goto cleanup;
    /* 下游不接收传输层选择标记。附件队列在写聊天记录的同一事务内再次核对。 */
    json_object_object_del(cfg,"desktop_delivery");
    if(!queue&&json_object_object_add(cfg,"desktop_attachment_queue",json_object_get(get(data,"revision"))))goto cleanup;
    if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))goto cancelled;
    prepared=dc_prepare_turn_knowledge(s,chat,text,cfg,hooks,embedding_vault);
    if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))goto cancelled;
    check=native_run_basis(s,chat,get(cfg,"desktop_profile_id"));
    if(!check||!json_object_equal(check,get(cfg,"desktop_followup_basis"))||
       delivery_model(s,cfg)!=revision)goto cleanup;
    const char *settings=json_object_to_json_string_ext(cfg,JSON_C_TO_STRING_PLAIN);
    if(!settings)goto cleanup;
    if(queue){
        /* GUI 可已持有前台工作连接。普通宿主使用独立连接，不能在主连接上
         * 冒领队首或把它作为普通正文重发。保留原草稿和手工目标激活。 */
        if(!s->goal_owner)worker=dc_open_chat_worker(s,chat);
        if(!s->goal_owner&&!worker)goto cleanup;
        const char *raw=prepared?json_object_to_json_string_ext(prepared,JSON_C_TO_STRING_PLAIN):NULL;
        out=dc_run_chat_followup(worker?worker:s,chat,profile,id,settings,text,hooks,secret,
            committed,NULL,raw,NULL);
    }else{
        out=run_with_secret(s,chat,settings,text,hooks,secret,single,committed,NULL,prepared,NULL);
    }
    goto cleanup;
cancelled:
    out=strdup("{\"status\":\"cancelled\",\"text\":\"Native delivery stopped before dispatch\"}");
cleanup:
    dc_close(worker);
    json_object_put(check);json_object_put(prepared);json_object_put(answer);json_object_put(query);
    return out?out:strdup("{\"status\":\"busy\",\"text\":\"Selection changed or unavailable. Review the saved chat before submitting again.\"}");
}
