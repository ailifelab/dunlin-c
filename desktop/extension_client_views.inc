/* 工作台的只读投影同时用于已有写者和独立读者。调用方持有传入对象；
 * 失败的输出可能不完整，必须整体丢弃。 */
static int client_view_integer(PublicJSON *out,PublicJSON *row,const char *key){
    PublicJSON *v=get(row,key);
    return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>=0&&
        json_object_get_uint64(v)<=INT64_MAX&&put(out,key,json_object_get(v));
}
static int client_view_flag(PublicJSON *out,PublicJSON *row,const char *key){
    PublicJSON *v=get(row,key);
    return json_object_is_type(v,json_type_boolean)&&put(out,key,json_object_get(v));
}
static int client_view_session(const char *name){
    return name&&*name&&strlen(name)<=64&&
        !name[strspn(name,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")];
}
static int client_view_messages(PublicJSON *out,PublicJSON *messages){
    if(!dc_public_array(messages))return 0;
    const char *raw=json_object_to_json_string_ext(messages,JSON_C_TO_STRING_PLAIN);
    if(!raw)return 0;
    char hash[65];
    dc_sha256(raw,strlen(raw),hash);
    return public_add_text(out,"messagesHash",hash)&&
        put(out,"messages",json_object_new_int64((int64_t)json_object_array_length(messages)));
}
/* 工作台快照包含会话标题、路径和插件上下文。只导出定位所需的 ID、
 * 分页和状态，不复制整行，也不经命令输出转交消息、任务或草稿正文。 */
static int client_view_context(PublicJSON *out,PublicJSON *snapshot){
    PublicJSON *sessions=get(snapshot,"sessions"),*ids=get(sessions,"ids"),*by_id=get(sessions,"byId");
    PublicJSON *workspaces=get(get(snapshot,"workspaces"),"items");
    if(!dc_public_array(ids)||!dc_public_array(workspaces)||
       !put(out,"sessions",json_object_new_array())||!put(out,"workspaces",json_object_new_array()))return 0;
    for(size_t i=0;i<json_object_array_length(ids);i++){
        const char *id=dc_public_text(json_object_array_get_idx(ids,i));
        if(!client_view_session(id))return 0;
        PublicJSON *row=get(by_id,id),*view=json_object_new_object();
        if(!dc_public_append(get(out,"sessions"),view)||!public_text_is(get(row,"id"),id)||
           !public_add_text(view,"id",id)||!client_view_flag(view,row,"archived")||!client_view_flag(view,row,"running"))return 0;
    }
    for(size_t i=0;i<json_object_array_length(workspaces);i++){
        PublicJSON *row=json_object_array_get_idx(workspaces,i),*members=get(row,"sessionIds");
        if(!dc_public_id(dc_public_text(get(row,"workspaceId")))||!dc_public_array(members))continue;
        PublicJSON *view=json_object_new_object();
        if(!dc_public_append(get(out,"workspaces"),view)||!put(view,"workspaceId",json_object_get(get(row,"workspaceId")))||
           !put(view,"sessions",json_object_new_int64((int64_t)json_object_array_length(members)))||
           (get(row,"revision")&&!client_view_integer(view,row,"revision")))return 0;
    }
    return 1;
}
static int client_view_state(PublicJSON *row,const char *const *states){
    for(size_t i=0;states[i];i++)if(eq(str(row,"status"),states[i]))return 1;
    return 0;
}
static int client_view_jobs(PublicJSON *out,PublicJSON *value,const char *method,const char *chat,const char *job){
    if(!strcmp(method,"jobs.list")){
        PublicJSON *rows=get(value,"rows");
        if(!dc_public_array(rows)||!put(out,"jobs",json_object_new_array()))return 0;
        static const char *const states[]={"running","stopping","killed","completed","failed",NULL};
        for(size_t i=0;i<json_object_array_length(rows);i++){
            PublicJSON *row=json_object_array_get_idx(rows,i),*view=json_object_new_object();
            if(!dc_public_append(get(out,"jobs"),view)||!public_text_is(get(row,"owner"),chat)||
               !dc_public_id(str(row,"id"))||!public_add_text(view,"id",str(row,"id"))||!client_view_state(row,states)||
               !put(view,"status",json_object_get(get(row,"status")))||!client_view_integer(view,row,"startedAt"))return 0;
        }
        return !get(value,"next")||client_view_integer(out,value,"next");
    }
    if(!public_add_text(out,"job",job))return 0;
    if(!strcmp(method,"jobs.kill"))
        return json_object_is_type(value,json_type_boolean)&&json_object_get_boolean(value)&&
               dc_public_add_bool(out,"cancelRequested",1);
    if(strcmp(method,"jobs.observe"))return 0;
    const char *text=dc_public_text(get(value,"text"));
    if(!text)return 0;
    char hash[65];dc_sha256(text,strlen(text),hash);
    return client_view_flag(out,value,"streaming")&&client_view_flag(out,value,"gapBefore")&&
        dc_public_add_bool(out,"failed",get(value,"error")!=NULL)&&public_add_text(out,"outputHash",hash)&&
        put(out,"outputBytes",json_object_new_int64((int64_t)strlen(text)));
}
