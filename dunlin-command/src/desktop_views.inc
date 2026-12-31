/* 仅由桌面版 desktop_providers.c 引入，普通 Compact 不链接桌面服务。
 * 每个公开视图逐字段构造，配置增加字段时不能顺带输出凭据或私有设置。 */
static int add_value(Json *object,const char *name,Json *owned){
    if(!object||!owned||json_object_object_add(object,name,owned)){
        json_object_put(owned);
        return 0;
    }
    return 1;
}
static int add_text(Json *object,const char *key,const char *text){
    return text&&add_value(object,key,json_object_new_string(text));
}
static int copy_field(Json *object,const char *key,Json *source){
    return add_value(object,key,json_object_get(field(source,key)));
}
static char *read_desktop_raw(Json *identity,Json *request){
    const char *directory=json_object_get_string(field(identity,"directory"));
    const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
    return wire?dc_read_view(directory,wire):NULL;
}
static Json *read_desktop_data(Json *identity,Json *request){
    return reply(read_desktop_raw(identity,request));
}
static Json *row_by_id(Json *rows,const char *id){
    if(!json_object_is_type(rows,json_type_array))return NULL;
    for(size_t i=0;i<(size_t)json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i);
        const char *key=json_object_get_string(field(row,"id"));
        if(key&&!strcmp(key,id))return row;
    }
    return NULL;
}
static Json *public_row(Json *source,const char *const *names){
    if(!json_object_is_type(source,json_type_object))return NULL;
    Json *row=json_object_new_object();
    if(!row)return NULL;
    for(size_t n=0;names[n];n++){
        Json *value=field(source,names[n]);
        if(!value)continue;
        if(json_object_is_type(value,json_type_object))goto fail;
        if(json_object_is_type(value,json_type_array)){
            if(strcmp(names[n],"inputModalities")&&strcmp(names[n],"reasoningCapabilities"))goto fail;
            for(size_t i=0;i<(size_t)json_object_array_length(value);i++)
                if(!json_object_is_type(json_object_array_get_idx(value,i),json_type_string))goto fail;
        }
        if(!copy_field(row,names[n],source))goto fail;
    }
    return row;
fail:
    json_object_put(row);
    return NULL;
}
static Json *public_rows(Json *rows,const char *const *names,size_t offset,size_t limit){
    if(!json_object_is_type(rows,json_type_array))return NULL;
    Json *result=json_object_new_array();
    if(!result)return NULL;
    size_t count=json_object_array_length(rows);
    for(size_t i=offset;i<count&&i-offset<limit;i++){
        Json *row=public_row(json_object_array_get_idx(rows,i),names);
        if(!row||json_object_array_add(result,row)){
            json_object_put(row);
            json_object_put(result);
            return NULL;
        }
    }
    return result;
}
Json *cli_desktop_catalog(Json *registry,Json *projects){
    static const char *const providers[]={"id","name","routeID",NULL};
    static const char *const models[]={"id","name","providerID","model",NULL};
    static const char *const project[]={"id","name","available",NULL};
    Json *catalog=json_object_new_object();
    if(!add_value(catalog,"providers",public_rows(field(registry,"providers"),providers,0,SIZE_MAX))||
       !add_value(catalog,"models",public_rows(field(registry,"models"),models,0,SIZE_MAX))||
       !add_value(catalog,"projects",public_rows(projects,project,0,SIZE_MAX))){
        json_object_put(catalog);
        return NULL;
    }
    /* 旧配置允许空的 providerID，在线目录将未绑定路由表示为省略此键。 */
    Json *profiles=field(catalog,"models");
    for(size_t i=0;i<(size_t)json_object_array_length(profiles);i++){
        Json *profile=json_object_array_get_idx(profiles,i);
        Json *provider=field(profile,"providerID");
        if(json_object_is_type(provider,json_type_string)&&!json_object_get_string_len(provider))
            json_object_object_del(profile,"providerID");
    }
    return catalog;
}
static int add_page(Json *out,const char *key,Json *rows,const char *const *names,int offset,int limit){
    Json *page=public_rows(rows,names,(size_t)offset,(size_t)limit);
    if(!page)return 0;
    int64_t next=(int64_t)offset+json_object_array_length(page);
    return add_value(out,key,page)&&add_value(out,"next_offset",json_object_new_int64(next))&&
        add_value(out,"has_more",json_object_new_boolean(next<(int64_t)json_object_array_length(rows)));
}
static int config_view(Json *out,Json *data,const char *command,const char *exact,int offset,int limit){
    static const char *const providers[]={"id","name","protocolName","authentication",NULL};
    static const char *const routes[]={"id","name","protocolName","authentication","routeID",NULL};
    static const char *const models[]={"id","name","model","providerID","protocolName","chatVisible",NULL};
    static const char *const settings[]={"id","name","model","providerID","protocolName","chatVisible",
        "authentication","maxOutput","maxRounds","taskTimeoutMs","requestTimeoutMs","toolTimeoutMs",
        "contextLimit","inputLimit","deploymentLimit","outputLimit","advertisedOutputLimit",
        "contextBudget","contextReserve","compactionStrategy","temperature","inputModalities",
        "reasoningCapabilities","reasoningEffort","reasoningSupported","enableThinking","thinkingToggleSupported",NULL};
    if(!json_object_is_type(field(data,"revision"),json_type_int)||!copy_field(out,"revision",data))return 0;
    if(!strcmp(command,"model")){
        Json *profile=exact?row_by_id(field(data,"models"),exact):field(data,"profile");
        return add_value(out,"profile",public_row(profile,settings));
    }
    if(!strcmp(command,"models"))return add_page(out,"models",field(data,"models"),models,offset,limit);
    if(limit)return add_page(out,"providers",field(data,"providers"),routes,offset,limit);
    /* 保留无参数 providers 原有的一次性输出契约。 */
    return add_value(out,"providers",public_rows(field(data,"providers"),providers,0,SIZE_MAX))&&
        add_value(out,"models",public_rows(field(data,"models"),models,0,SIZE_MAX));
}
/* 这些视图的原始行含有文件路径、审批参数和用户正文。只复制具备确定类型的
 * 标量，嵌套对象仅取已知枚举。缺字段或游标不前进时整页拒绝。 */
static int copy_numbers(Json *out,Json *row,const char *const *keys){
    for(size_t i=0;keys[i];i++){
        Json *v=field(row,keys[i]);
        if(!json_object_is_type(v,json_type_int)||!copy_field(out,keys[i],row))return 0;
    }
    return 1;
}
static int grant_summary(Json *out,Json *row,const char *chat){
    static const char *const numbers[]={"id","started","decided","ended","waitMs",NULL};
    static const char *const states[]={"awaiting","issued_once","denied","expired","interrupted",NULL};
    static const char *const kinds[]={"host","extension","mcp","unrecorded",NULL};
    static const char *const via[]={"manual","turn_class","host_policy","model_review",NULL};
    static const char *const outcomes[]={"completed","failed","cancelled","denied","budget","unknown",
        "busy","timeout","invalid_arguments","execution_failed","round_paused","concluded","concludes_batch",
        "tool_unavailable","not_started","not_executed","running","settling","interrupted","unconfirmed","unrecorded",NULL};
    Json *origin=field(field(row,"origin"),"kind"),*execution=field(row,"execution"),*audit=field(row,"audit");
    Json *status=field(execution,"status"),*record=field(execution,"recordID");
    if(!text_is(field(row,"chat"),chat)||!copy_numbers(out,row,numbers)||
       !known_value(field(row,"status"),states)||!copy_field(out,"status",row)||
       !json_object_is_type(field(row,"allowed"),json_type_boolean)||!copy_field(out,"allowed",row)||
       !known_value(origin,kinds)||!add_value(out,"originKind",json_object_get(origin))||
       !known_value(status,outcomes)||!add_value(out,"executionStatus",json_object_get(status)))return 0;
    if(record&&(!json_object_is_type(record,json_type_int)||!copy_field(out,"recordID",execution)))return 0;
    return !audit||(known_value(field(audit,"via"),via)&&copy_field(out,"via",audit));
}
static int receipt_summary(Json *out,Json *row){
    static const char *const numbers[]={"cursor","grant","revision","created","finished",NULL};
    static const char *const states[]={"prepared","applied","failed","unknown",NULL};
    return copy_numbers(out,row,numbers)&&known_value(field(row,"state"),states)&&copy_field(out,"state",row);
}
static int audit_page(Json *out,Json *data,const char *command,const char *chat,int64_t before){
    int grants=!strcmp(command,"grants");
    Json *rows=grants?data:field(data,"items");
    if(!json_object_is_type(rows,json_type_array))return 0;
    size_t count=json_object_array_length(rows);
    /* 回执由共享层返回下一游标，授权多取一行判断末页，不能把多取的行跳过。 */
    if(count>(grants?51u:50u))return 0;
    int more=grants?count>50:json_object_get_boolean(field(data,"more"));
    Json *items=json_object_new_array();
    if(!add_value(out,command,items))return 0;
    int64_t next=0;
    for(size_t i=0;i<count&&i<50;i++){
        Json *row=json_object_array_get_idx(rows,i),*item=json_object_new_object();
        if(!item||json_object_array_add(items,item)){json_object_put(item);return 0;}
        if(!(grants?grant_summary(item,row,chat):receipt_summary(item,row)))return 0;
        next=json_object_get_int64(field(item,grants?"id":"cursor"));
        if(next<=0||(before&&next>=before))return 0;
        before=next;
    }
    if(!grants&&(!json_object_is_type(field(data,"more"),json_type_boolean)||
       !json_object_is_type(field(data,"nextCursor"),json_type_int)||
       json_object_get_int64(field(data,"nextCursor"))!=next||(more&&count!=50)))return 0;
    return add_value(out,"next_before",json_object_new_int64(next))&&
        add_value(out,"has_more",json_object_new_boolean(more));
}
static int goal_summary(Json *out,Json *response){
    static const char *const numbers[]={"revision","roundsStarted","maxGoalRounds","createdAt","updatedAt",NULL};
    static const char *const phases[]={"active","paused","blocked","complete",NULL};
    Json *data=NULL,*ok=field(response,"ok");
    if(!json_object_is_type(ok,json_type_boolean)||!json_object_get_boolean(ok)||
       !json_object_object_get_ex(response,"data",&data))return 0;
    /* 没有目标是成功的空快照。只读视图没有写宿主的 activation，不推测是否会自动执行。 */
    if(!data)return !json_object_object_add(out,"goal",NULL);
    Json *item=json_object_new_object();
    return add_value(out,"goal",item)&&copy_numbers(item,data,numbers)&&
        known_value(field(data,"phase"),phases)&&copy_field(item,"phase",data);
}
static int schedule_page(Json *out,Json *data,const char *chat,int64_t target,const char *after){
    static const char *const numbers[]={"revision","targetMs",NULL};
    static const char *const kinds[]={"at","after","every","daily","weekly","cron",NULL};
    Json *rows=field(data,"items"),*next=field(data,"next");
    if(!json_object_is_type(rows,json_type_array)||json_object_array_length(rows)>64)return 0;
    Json *items=json_object_new_array();
    if(!add_value(out,"schedules",items))return 0;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i),*item=json_object_new_object();
        if(!item||json_object_array_add(items,item)){json_object_put(item);return 0;}
        Json *timing=field(row,"timing");
        const char *key=desktop_id_value(field(row,"id"));
        if(!key||!text_is(field(row,"chat"),chat)||!copy_field(item,"id",row)||
           !text_is(field(row,"state"),"active")||!copy_field(item,"state",row)||
           !known_value(field(timing,"kind"),kinds)||!copy_field(item,"kind",timing)||
           !copy_numbers(item,row,numbers))return 0;
        int64_t ms=json_object_get_int64(field(item,"targetMs"));
        if(after&&(ms<target||(ms==target&&strcmp(key,after)<=0)))return 0;
        target=ms;after=key;
    }
    if(next){
        Json *cursor=json_object_new_object();
        if(!add_value(out,"next",cursor)||json_object_array_length(rows)!=64||
           !text_is(field(next,"id"),after)||!json_object_is_type(field(next,"targetMs"),json_type_int)||
           json_object_get_int64(field(next,"targetMs"))!=target||
           !copy_field(cursor,"id",next)||!copy_field(cursor,"targetMs",next))return 0;
    }
    return add_value(out,"has_more",json_object_new_boolean(next!=NULL));
}
static int chat_view(Json *out,Json *data,const char *command,const char *id,int offset,int limit){
    if(!strcmp(command,"sessions")||!strcmp(command,"session")){
        static const char *const names[]={"id","title","model","project","active","archived","pinned","updated",NULL};
        if(id)return text_is(field(data,"id"),id)&&add_value(out,"session",public_row(data,names));
        Json *chats=field(data,"chats");
        if(!json_object_is_type(chats,json_type_array)||(int64_t)json_object_array_length(chats)>limit||
           !json_object_is_type(field(data,"next_offset"),json_type_int)||
           !json_object_is_type(field(data,"has_more"),json_type_boolean))return 0;
        return add_value(out,"chats",public_rows(chats,names,0,limit))&&copy_field(out,"next_offset",data)&&
               copy_field(out,"has_more",data);
    }
    if(!add_text(out,"chat",id))return 0;
    if(!strcmp(command,"permissions"))return json_object_is_type(field(data,"mode"),json_type_string)&&
        copy_field(out,"mode",data);
    if(!strcmp(command,"progress")){
        static const char *const fields[]={"active","runStatus","hasHistory","sourceSequence",NULL};
        static const char *const counts[]={"pending","inProgress","completed",NULL};
        static const char *const todo[]={"content","status",NULL};
        Json *progress=public_row(data,fields);
        if(!progress||!add_value(progress,"counts",public_row(field(data,"counts"),counts))||
           !add_value(progress,"todos",public_rows(field(data,"todos"),todo,0,SIZE_MAX))){
            json_object_put(progress);return 0;
        }
        return add_value(out,"progress",progress);
    }
    if(!strcmp(command,"actions")){
        static const char *const fields[]={"id","run","name","stage","outcome","sourceSequence",
            "resultSequence","waitMs","executionMs","committedMs","created","historical",NULL};
        Json *items=field(data,"items"),*cursor=field(data,"nextCursor"),*more=field(data,"more");
        if(!json_object_is_type(items,json_type_array)||json_object_array_length(items)>50||
           !json_object_is_type(cursor,json_type_int)||!json_object_is_type(more,json_type_boolean))return 0;
        return add_value(out,"actions",public_rows(items,fields,0,50))&&
            add_value(out,"next_before",json_object_get(cursor))&&add_value(out,"has_more",json_object_get(more));
    }
    /* 原消息视图包含工具、思考和附件。仅保留当前页可见正文，多读一项判断末页。 */
    if(!json_object_is_type(data,json_type_array))return 0;
    static const char *const names[]={"sequence","role","content","modelName",NULL};
    Json *messages=json_object_new_array();
    if(!messages)return 0;
    int64_t visible=0;
    int more=0;
    for(size_t i=0;i<(size_t)json_object_array_length(data);i++){
        Json *msg=json_object_array_get_idx(data,i);
        const char *role=json_object_get_string(field(msg,"role"));
        if(!role||(strcmp(role,"assistant")&&strcmp(role,"user")))continue;
        if(visible++<offset)continue;
        if((int)json_object_array_length(messages)==limit){more=1;break;}
        Json *row=public_row(msg,names);
        if(!row||json_object_array_add(messages,row)){
            json_object_put(row);json_object_put(messages);return 0;
        }
    }
    int64_t next=(int64_t)offset+json_object_array_length(messages);
    return add_value(out,"messages",messages)&&add_value(out,"next_offset",json_object_new_int64(next))&&
        add_value(out,"has_more",json_object_new_boolean(more));
}
Json *cli_desktop_view(const cli_desktop_target *target,const char *command,const char *id,
                       const char *selector,int64_t offset,int limit,int *code){
    static const char *const project_fields[]={"id","name","model","policy","available","revision","chatCount",NULL};
    Json *identity=cli_desktop_identity(target),*query=NULL,*data=NULL,*out=NULL;
    *code=target->expected?69:64;
    if(!identity)return NULL;
    *code=1;
    const char *operation=NULL;
    if(!strcmp(command,"providers")||!strcmp(command,"models"))operation="config.list";
    else if(!strcmp(command,"model"))operation=selector?"config.resolve":"config.list";
    else if(!strcmp(command,"projects")||!strcmp(command,"project"))operation="projects.list";
    else if(!strcmp(command,"sessions"))operation="chats.list";
    else if(!strcmp(command,"session"))operation="chats.summary";
    else if(!strcmp(command,"permissions"))operation="permissions.get";
    else if(!strcmp(command,"progress"))operation="chat.progress";
    else if(!strcmp(command,"actions"))operation="tools.list";
    else if(!strcmp(command,"receipts"))operation="receipts.list";
    else if(!strcmp(command,"grants"))operation="grants.list";
    else if(!strcmp(command,"goal"))operation="goal.get";
    else if(!strcmp(command,"schedules"))operation="schedule.listPage";
    else if(!strcmp(command,"messages"))operation="chat.messages";
    if(!operation)goto finish;
    query=json_object_new_object();
    if(!add_text(query,"op",operation))goto finish;
    int grants=!strcmp(command,"grants"),audit=grants||!strcmp(command,"receipts");
    int goal=!strcmp(command,"goal"),schedules=!strcmp(command,"schedules");
    if((audit||goal||schedules)&&!cli_desktop_id(id))goto finish;
    if((!strcmp(command,"actions")||audit)&&offset){
        if(!add_value(query,"before",json_object_new_int64(offset)))goto finish;
        if(!audit)offset=0;
    }
    if(schedules&&selector){
        Json *after=json_object_new_object();
        if(!add_value(query,"after",after)||!add_text(after,"id",selector)||
           !add_value(after,"targetMs",json_object_new_int64(offset)))goto finish;
    }
    if(grants){
        /* grants.list 的空聊天是全库通配符，未知聊天也会返回空页。先核对聊天存在。 */
        Json *check=json_object_new_object(),*mode=NULL;
        if(add_text(check,"op","permissions.get")&&add_text(check,"chat",id))
            mode=read_desktop_data(identity,check);
        json_object_put(check);
        if(!mode)goto finish;
        json_object_put(mode);
        if(!add_value(query,"limit",json_object_new_int(51)))goto finish;
    }
    if(!strcmp(command,"sessions")&&(!add_value(query,"offset",json_object_new_int64(offset))||
       !add_value(query,"limit",json_object_new_int(limit))))goto finish;
    if(!strcmp(command,"model")){
        if(selector&&(!add_text(query,"provider",id)||!add_text(query,"model",selector)))goto finish;
    }else if(!strcmp(command,"session")){
        if(!cli_desktop_id(id)||!add_text(query,"id",id))goto finish;
    }else if(id&&strcmp(command,"project")&&!add_text(query,"chat",id))goto finish;
    if(goal)data=desktop_response(read_desktop_raw(identity,query));
    else data=read_desktop_data(identity,query);
    if(!data)goto finish;
    out=json_object_new_object();
    int ok=add_value(out,"identity",json_object_get(field(identity,"id")));
    if(ok&&!strncmp(operation,"config.",7))ok=config_view(out,data,command,selector?NULL:id,(int)offset,limit);
    else if(ok&&!strcmp(command,"projects"))ok=add_page(out,"projects",data,project_fields,offset,limit);
    else if(ok&&!strcmp(command,"project"))ok=add_value(out,"project",public_row(row_by_id(data,id),project_fields));
    else if(ok&&(audit||goal||schedules)){
        ok=add_text(out,"chat",id);
        if(ok&&audit)ok=audit_page(out,data,command,id,offset);
        else if(ok&&goal)ok=goal_summary(out,data);
        else if(ok)ok=schedule_page(out,data,id,offset,selector);
    }
    else if(ok)ok=chat_view(out,data,command,id,offset,limit);
    if(!same_identity(target,identity)){ok=0;*code=69;}
    if(!ok){json_object_put(out);out=NULL;}
finish:
    json_object_put(data);
    json_object_put(query);
    json_object_put(identity);
    return out;
}
