#ifdef __APPLE__
#include "../../desktop/chat_cleanup_macos.h"
#endif
/* 显式设置操作使用与 owner 相同的非阻塞单写者入口。等待用户输入时不持有租约。
 * 草稿在两步之间还要排除会触发启动恢复的未结授权。 */
static int acquire_identity(const cli_desktop_target *target,Json *snapshot,dc_identity_catalog **catalog){
    *catalog=dc_identity_open(target->root);
    return *catalog&&same_identity(target,snapshot);
}
static dc_store *acquire_store(Json *snapshot){
    dc_store *store=dc_open(json_object_get_string(field(snapshot,"directory")));
#ifdef DUNLIN_CLI_LANGUAGES
    if(store&&!dc_set_reply_language(store,cli_language_code())){
        dc_close(store);
        return NULL;
    }
#endif
    return store;
}
dc_store *cli_desktop_acquire(const cli_desktop_target *target,Json *snapshot,dc_identity_catalog **catalog){
    return acquire_identity(target,snapshot,catalog)?acquire_store(snapshot):NULL;
}
/* 草稿没有独立的递增版本。将原文与身份目录、选择代次和会话一起编码再取摘要，
 * 防止空草稿或相同正文的令牌在其他会话间通用。只有显式读取才返回正文。 */
static Json *draft_snapshot(Json *identity,const char *chat,int check_save){
    Json *query=json_object_new_object(),*data=NULL,*scope=NULL,*out=NULL;
    if(!add_text(query,"op","chats.draft")||!add_text(query,"id",chat)||
       (check_save&&!add_value(query,"checkSave",json_object_new_boolean(1))))goto done;
    data=read_desktop_data(identity,query);
    Json *text=field(data,"draft"),*editable=field(data,"canSave");
    if(!json_object_is_type(text,json_type_string)||json_object_get_string_len(text)>65536||
       !ah_utf8_text(json_object_get_string(text),(size_t)json_object_get_string_len(text))||
       (check_save&&(!json_object_is_type(editable,json_type_boolean)||!json_object_get_boolean(editable))))goto done;
    scope=json_object_new_object();
    if(!copy_field(scope,"directory",identity)||!copy_field(scope,"id",identity)||!copy_field(scope,"epoch",identity)||
       !add_text(scope,"chat",chat)||!copy_field(scope,"draft",data))goto done;
    const char *wire=json_object_to_json_string_ext(scope,JSON_C_TO_STRING_PLAIN);
    if(!wire)goto done;
    char etag[65];
    dc_sha256(wire,strlen(wire),etag);
    out=json_object_new_object();
    if(!add_value(out,"identity",json_object_get(field(identity,"id")))||!add_text(out,"chat",chat)||
       !add_text(out,"etag",etag)||!add_value(out,"bytes",json_object_new_int(json_object_get_string_len(text)))||
       !copy_field(out,"draft",data)){
        json_object_put(out);out=NULL;
    }
done:
    json_object_put(query);json_object_put(data);json_object_put(scope);
    return out;
}
static Json *desktop_draft(const cli_desktop_target *target,const char *chat,const char *etag,
                           int clear,int64_t revision,int *code,const char **error){
    *code=64;*error=CLI_ORIGINAL_notice_use_identity_with_draft_72bd4aab;
    if(!target->expected||revision>=0||!cli_desktop_id(chat)||
       (etag&&((!clear&&!target->read_draft)||strlen(etag)!=64||strspn(etag,"0123456789abcdef")!=64)))return NULL;
    Json *identity=cli_desktop_identity(target),*snapshot=NULL,*request=NULL,*response=NULL,*out=NULL;
    dc_identity_catalog *catalog=NULL;
    dc_store *store=NULL;
    char *input=NULL;
    const char *body="";
    if(!identity){*code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;return NULL;}
    if(etag){
        /* 清空必须由独立子命令明确表达，空管道或读取失败不能抹掉草稿。 */
        if(!clear){
            *error=CLI_ORIGINAL_notice_draft_requires_nonempty_non_190b4bdd;
            input=target->read_draft();
            if(!input)goto done;
            body=input;
        }
        if(!acquire_identity(target,identity,&catalog)){
            *code=69;*error=CLI_ORIGINAL_notice_desktop_identity_busy_changed_111070e2;goto done;
        }
    }
    *code=1;*error=CLI_ORIGINAL_notice_draft_unavailable_chat_not_3391203e;
    snapshot=draft_snapshot(identity,chat,etag!=NULL);
    if(!same_identity(target,identity)){*code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_changed_f4a78bd1;goto done;}
    if(!snapshot)goto done;
    if(!etag){out=snapshot;snapshot=NULL;goto done;}
    *error=CLI_ORIGINAL_notice_draft_changed_read_again_a8a79e20;
    if(!text_is(field(snapshot,"etag"),etag))goto done;
    /* 输入期间不占写租约。取得两份租约后重读并比较，直至保存和回读结束都不放锁。
     * 只调用草稿接口，不走发送、附件队列、权限设置或确认流程。 */
    store=acquire_store(identity);
    if(!store){*code=69;*error=CLI_ORIGINAL_notice_desktop_writer_unavailable_select_de37335d;goto done;}
    json_object_put(snapshot);
    snapshot=draft_snapshot(identity,chat,1);
    if(!snapshot||!text_is(field(snapshot,"etag"),etag))goto done;
    *error=CLI_ORIGINAL_notice_draft_save_unconfirmed_read_4be60430;
    request=json_object_new_object();
    if(!add_text(request,"op","chats.update")||!add_text(request,"id",chat)||
       !add_text(request,"field","draft")||!add_text(request,"value",body))goto done;
    const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
    if(!wire)goto done;
    response=desktop_response(dc_chat_draft_request(store,wire));
    if(!json_object_is_type(field(response,"ok"),json_type_boolean)||!json_object_get_boolean(field(response,"ok")))goto done;
    json_object_put(snapshot);
    snapshot=draft_snapshot(identity,chat,0);
    if(!text_is(field(snapshot,"draft"),body)||!same_identity(target,identity))goto done;
    json_object_object_del(snapshot,"draft");
    out=snapshot;snapshot=NULL;
done:
    dc_close(store);
    dc_identity_close(catalog);
    free(input);
    json_object_put(identity);json_object_put(snapshot);json_object_put(request);json_object_put(response);
    return out;
}
static int change_model(Json *model,const char *key,const char *value){
    if(!strcmp(key,"name"))return add_text(model,key,value);
    if(!strcmp(key,"chatVisible")){
        if(strcmp(value,"true")&&strcmp(value,"false"))return -1;
        return add_value(model,key,json_object_new_boolean(!strcmp(value,"true")));
    }
    int rounds=!strcmp(key,"maxRounds");
    int optional=rounds||!strcmp(key,"contextBudget")||!strcmp(key,"taskTimeoutMs")||
        !strcmp(key,"toolTimeoutMs")||!strcmp(key,"requestTimeoutMs");
    if(!optional&&strcmp(key,"maxOutput"))return -1;
    /* 只有可选的预算和时限支持删除覆盖值，具体范围由共享注册表校验。 */
    if(optional&&!strcmp(value,"default")){
        json_object_object_del(model,key);
        return 1;
    }
    int64_t n=cli_desktop_number(value,rounds?UINT_MAX:INT_MAX);
    return n<0?-1:add_value(model,key,json_object_new_int64(n));
}
static int setting_api_provider(Json *provider){
    Json *auth=field(provider,"authentication");
    return provider&&(!auth||text_is(auth,"none")||text_is(auth,"auto")||text_is(auth,"bearer"));
}
static int add_profile(Json *providers,Json *models,char **args){
    Json *provider=row_by_id(providers,args[0]);
    if(!provider||row_by_id(models,args[1]))return 0;
    int maximum=(int)cli_desktop_number(args[4],INT_MAX);
    if(maximum<0)return -1;
    Json *model=json_object_new_object();
    /* 只从已经保存的同一服务商继承连接和凭据引用，命令行不能注入或改写它们。 */
    static const char *const inherit[]={"endpoint","protocolName","authentication","keyEnvironment",
        "credentialID","credentialRevision",NULL};
    int ok=add_text(model,"providerID",args[0])&&add_text(model,"id",args[1])&&
        add_text(model,"model",args[2])&&add_text(model,"name",args[3])&&
        add_value(model,"maxOutput",json_object_new_int(maximum));
    for(size_t i=0;ok&&inherit[i];i++)
        if(field(provider,inherit[i]))ok=copy_field(model,inherit[i],provider);
    if(ok&&!json_object_array_add(models,model))return 1;
    json_object_put(model);return 0;
}
static int stage_setting(Json *registry,const char *cmd,char **args){
    Json *providers=field(registry,"providers"),*models=field(registry,"models");
    if(!json_object_is_type(providers,json_type_array)||!json_object_is_type(models,json_type_array))return 0;
    if(!strcmp(cmd,"model-add"))return add_profile(providers,models,args);
    if(!strcmp(cmd,"model-edit")){
        Json *model=row_by_id(models,args[0]);
        return model?change_model(model,args[1],args[2]):0;
    }
    Json *provider=row_by_id(providers,args[0]);
    if(!strcmp(cmd,"provider-rename"))return provider&&add_text(provider,"name",args[1]);
    if(strcmp(cmd,"provider-add")||provider)return 0;
    provider=json_object_new_object();
    if(add_text(provider,"id",args[0])&&add_text(provider,"name",args[1])&&
       add_text(provider,"protocolName",args[2])&&add_text(provider,"endpoint",args[3])&&
       add_text(provider,"authentication","none")&&!json_object_array_add(providers,provider))return 1;
    json_object_put(provider);return 0;
}
static int apply_confirmed(void){
    char answer[16];
    fputs(" [y/N] ",stderr);fflush(stderr);
    return fgets(answer,sizeof answer,stdin)&&(!strcmp(answer,"y\n")||!strcmp(answer,"yes\n"));
}
#ifdef __APPLE__
/* 一个终端可能预先排了多行。每次操作都在最后的确认提示前清空输入，
 * 只读规范模式下的一行，不能让 stdio 预读的下一行变成下一项的授权。 */
static int cli_review_boundary(void){
    struct stat input,output;
    struct termios mode;
    return !ferror(stderr)&&isatty(STDIN_FILENO)&&isatty(STDERR_FILENO)&&
        !fstat(STDIN_FILENO,&input)&&!fstat(STDERR_FILENO,&output)&&input.st_rdev==output.st_rdev&&
        !tcgetattr(STDIN_FILENO,&mode)&&(mode.c_lflag&ICANON)&&(mode.c_lflag&ISIG)&&
        !tcflush(STDIN_FILENO,TCIFLUSH);
}
static int cli_review_read(char *line,size_t capacity){
    if(fflush(stderr)||ferror(stderr))return 0;
    ssize_t n=read(STDIN_FILENO,line,capacity);
    if(!cli_review_boundary()||n<1||(size_t)n>=capacity||line[n-1]!='\n'||
       memchr(line,0,(size_t)n)||memchr(line,'\n',(size_t)n-1))return 0;
    line[n]=0;
    return 1;
}
static int cli_sensitive_confirmed(void){
    char answer[16];
    return cli_review_boundary()&&fputs(" [y/N] ",stderr)>=0&&cli_review_read(answer,sizeof answer)&&
        (!strcmp(answer,"y\n")||!strcmp(answer,"yes\n"));
}
#else
#define cli_sensitive_confirmed apply_confirmed
#endif
static Json *chat_binding(Json *identity,const char *chat){
    Json *query=json_object_new_object(),*binding=NULL;
    if(add_text(query,"op","chats.workspace.get")&&add_text(query,"chat",chat))
        binding=read_desktop_data(identity,query);
    json_object_put(query);
    return binding;
}
static int available(Json *row){
    Json *value=field(row,"available");
    return json_object_is_type(value,json_type_boolean)&&json_object_get_boolean(value);
}
static int setting_label(const char *text,size_t limit){
    size_t size=strlen(text);
    if(!size||size>limit||!ah_utf8_text(text,size))return 0;
    for(const unsigned char *p=(const unsigned char *)text;*p;p++)
        if(*p<32||*p==127)return 0;
    return text[strspn(text," ")]!=0;
}
/* 只在当前版本的内存快照中追加。任何一项失败都丢弃整份快照，
 * 不进入 discover、凭据读取或逐条保存流程。 */
static int stage_batch(Json *registry,int count,char **args,const char **error){
    Json *providers=field(registry,"providers"),*models=field(registry,"models");
    Json *tests=field(registry,"connectionTests"),*provider=row_by_id(providers,args[0]);
    *error=CLI_ORIGINAL_notice_select_saved_provider_ba757017;
    if(!setting_api_provider(provider))return 0;
    *error=CLI_ORIGINAL_notice_batch_exceeds_the_limit_6801a14a;
    if(!json_object_is_type(models,json_type_array)||json_object_array_length(models)+(size_t)(count-1)/4>1000)return 0;
    /* 写者启动会恢复中断的连接测试。当前配置仍显示测试运行时不打开写者。 */
    *error=CLI_ORIGINAL_notice_connection_test_progress_status_ee524a71;
    if(!json_object_is_type(tests,json_type_array))return 0;
    for(size_t i=0;i<json_object_array_length(tests);i++){
        Json *status=field(json_object_array_get_idx(tests,i),"status");
        if(!json_object_is_type(status,json_type_string)||text_is(status,"running"))return 0;
    }
    for(int i=1;i<count;i+=4){
        char *item[]={args[0],args[i],args[i+1],args[i+2],args[i+3]};
        *error=CLI_ORIGINAL_notice_expected_for_each_selection_3fc2f4e8;
        if(!cli_desktop_id(item[1])||!setting_label(item[2],512)||!setting_label(item[3],256))return -1;
        /* 同一服务商下 ID、上游模型和显示名都是精确路由键。用共享解析器
         * 核对既有项和本批前面的选择，不能让已有路由变得有歧义。 */
        *error=CLI_ORIGINAL_notice_duplicate_model_conflicting_provi_328f100f;
        for(int k=1;k<=3;k++){
            Json *match=NULL;
            if(dc_provider_catalog_find(providers,models,item[0],item[k],&match)!=DC_CATALOG_MODEL_MISSING)return 0;
        }
        int staged=add_profile(providers,models,item);
        if(staged<0)*error=CLI_ORIGINAL_notice_invalid_af2d360c;
        if(staged!=1)return staged;
    }
    return 1;
}
static int batch_receipt(Json *out,Json *result,Json *staged,int count,const char *provider){
    Json *next=field(result,"revision"),*saved=field(result,"models"),*expected=field(staged,"models");
    int64_t revision=json_object_get_int64(field(staged,"revision"));
    size_t total=json_object_array_length(expected),added=(size_t)(count-1)/4;
    if(!json_object_is_type(next,json_type_int)||revision==INT64_MAX||json_object_get_int64(next)!=revision+1||
       total<added||!json_object_is_type(saved,json_type_array)||json_object_array_length(saved)!=total||
       !copy_field(out,"revision",result)||!add_text(out,"providerID",provider))return 0;
    Json *ids=json_object_new_array();
    if(!ids)return 0;
    /* 只确认本次追加的条目，从同一次提交的返回值取 ID，不输出私有连接字段。 */
    for(size_t i=total-added;i<total;i++){
        Json *row=json_object_array_get_idx(saved,i);
        if(!json_object_equal(row,json_object_array_get_idx(expected,i))){json_object_put(ids);return 0;}
        Json *id=json_object_get(field(row,"id"));
        if(!id||json_object_array_add(ids,id)){json_object_put(id);json_object_put(ids);return 0;}
    }
    return add_value(out,"ids",ids);
}
static int path_contains(const char *parent,const char *path){
    size_t n=strlen(parent);
    return !strncmp(parent,path,n)&&(n==1||!path[n]||path[n]=='/');
}
/* 不接受别名或整个桌面数据树中的路径，其他身份的目录也不应成为项目。 */
static int project_path(const cli_desktop_target *target,const char *path){
    if(!path||*path!='/')return 0;
    char *root=realpath(target->root,NULL),*resolved=realpath(path,NULL);
    int ok=root&&resolved&&!strcmp(path,resolved)&&!path_contains(root,path)&&!path_contains(path,root);
    free(root);free(resolved);
    return ok;
}
static int save_project(dc_store *store,Json *query,Json *out,Json *project,char **args){
    const char *path=project?json_object_get_string(field(project,"path")):args[2];
    int64_t previous=project?json_object_get_int64(field(project,"revision")):0;
    if(previous==INT64_MAX)return 0;
    if(!add_text(query,"op",project?"projects.update":"projects.create")||
       !add_text(query,"id",args[0])||!add_text(query,"name",args[1])||!add_text(query,"path",path))return 0;
    if(project){
        /* 共享更新要求完整属性。省略书签沿用原值，不传 relink 或新的目录参数。 */
        const char *const keep[]={"revision","instructions","model","policy","context",NULL};
        for(size_t i=0;keep[i];i++)if(!copy_field(query,keep[i],project))return 0;
    }else if(!add_text(query,"instructions","")||!add_text(query,"model","")||
             !add_text(query,"policy","ask")||!add_value(query,"context",json_object_new_array()))return 0;
    const char *wire=json_object_to_json_string_ext(query,JSON_C_TO_STRING_PLAIN);
    Json *result=wire?reply(dc_workspace_request(store,wire)):NULL;
    int ok=result&&json_object_equal(field(result,"id"),field(query,"id"))&&
        json_object_equal(field(result,"name"),field(query,"name"))&&
        json_object_equal(field(result,"path"),field(query,"path"))&&
        json_object_is_type(field(result,"revision"),json_type_int)&&
        json_object_get_int64(field(result,"revision"))==previous+1&&
        copy_field(out,"id",result)&&copy_field(out,"revision",result);
    json_object_put(result);
    return ok;
}
static int add_session(dc_store *store,Json *identity,Json *query,Json *out,Json *project,
                       char **args,const char **error){
    const char *path=project?json_object_get_string(field(project,"path")):"";
    /* 提交后只读回身份下的实际权限和绑定。读回失败也不能重放创建。 */
    if(!add_text(query,"op","permissions.get")||!add_text(query,"chat",args[0])||
       !add_text(out,"mode","request")||!add_text(out,"project",project?args[2]:"")||
       !add_text(out,"title",args[1]))return 0;
    if(!dc_add_chat_with_request_mode(store,args[0],args[1],path))return 0;
    *error=CLI_ORIGINAL_notice_session_created_check_permissions_397e33f7;
    Json *saved=read_desktop_data(identity,query);
    Json *binding=chat_binding(identity,args[0]);
    const char *actual=json_object_get_string(field(binding,"path"));
    int ok=saved&&json_object_equal(field(saved,"mode"),field(out,"mode"))&&actual&&!strcmp(actual,path)&&
        json_object_equal(field(binding,"project"),field(out,"project"))&&
        (!project||(available(binding)&&json_object_equal(field(binding,"projectRevision"),field(project,"revision"))));
    json_object_put(binding);json_object_put(saved);
    return ok;
}
static int set_session_flag(dc_store *store,Json *query,Json *out,const char *cmd,const char *id){
    int pin=!strcmp(cmd,"session-pin"),archive=!strcmp(cmd,"session-archive");
    const char *key=NULL;
    if(pin||!strcmp(cmd,"session-unpin"))key="pinned";
    else if(archive||!strcmp(cmd,"session-unarchive"))key="archived";
    else return 0;
    if(!add_text(query,"op","chats.update")||!add_text(query,"id",id)||!add_text(query,"field",key)||
       !add_value(query,"value",json_object_new_boolean(pin||archive))||
       !add_value(out,key,json_object_get(field(query,"value"))))return 0;
    const char *wire=json_object_to_json_string_ext(query,JSON_C_TO_STRING_PLAIN);
    /* chats.update 成功时没有 data，不能把缺少 data 当成失败后重试。 */
    Json *result=wire?desktop_response(dc_workspace_request(store,wire)):NULL;
    int ok=json_object_is_type(field(result,"ok"),json_type_boolean)&&json_object_get_boolean(field(result,"ok"));
    json_object_put(result);
    return ok;
}
static Json *edit_workspace(const cli_desktop_target *target,dc_store *store,Json *identity,Json *query,
                            const char *cmd,char **args,int64_t revision,const char **error){
    Json *projects=NULL,*project=NULL,*out=json_object_new_object();
    int ok=0;
    *error=CLI_ORIGINAL_notice_workspace_change_unconfirmed_chec_28bc3a52;
    if(!add_value(out,"identity",json_object_get(field(identity,"id"))))goto done;
    if(revision>=0){
        /* 取到双租约后才按项目 ID 和版本解析目录，不能把失败当作普通对话。 */
        const char *id=!strcmp(cmd,"session-add")?args[2]:args[0];
        projects=reply(dc_workspace_request(store,"{\"op\":\"projects.list\"}"));
        project=row_by_id(projects,id);
        if(!available(project)||!json_object_is_type(field(project,"revision"),json_type_int)||
           json_object_get_int64(field(project,"revision"))!=revision||
           !project_path(target,json_object_get_string(field(project,"path")))){
            *error=CLI_ORIGINAL_notice_project_unavailable_changed_refre_42f4c215;goto done;
        }
    }
    if(!strcmp(cmd,"project-add")||!strcmp(cmd,"project-rename")){
        if(!project&&!project_path(target,args[2])){
            *error=CLI_ORIGINAL_notice_expected_existing_canonical_proje_85e94226;goto done;
        }
        ok=save_project(store,query,out,project,args);
    }else if(add_text(out,"chat",args[0])){
        if(!strcmp(cmd,"session-add"))ok=add_session(store,identity,query,out,project,args,error);
        else if(!strcmp(cmd,"session-rename"))
            ok=add_text(out,"title",args[1])&&dc_rename_chat(store,args[0],args[1]);
        else ok=set_session_flag(store,query,out,cmd,args[0]);
    }
done:
    json_object_put(projects);
    if(!ok){json_object_put(out);out=NULL;}
    return out;
}
static int confirm_mode(Json *identity,Json *query,const char *mode,Json **before){
    *before=read_desktop_data(identity,query);
    const char *old=json_object_get_string(field(*before,"mode"));
    if(!old)return 0;
    fputs(CLI_UI(label_change_saved_permissions_for_95f2533c),stderr);
    print_review_arguments(json_object_get_string(field(identity,"id")));
    fputs(CLI_UI(label_chat_08c4c84e),stderr);print_review_arguments(json_object_get_string(field(query,"chat")));
    fprintf(stderr,CLI_UI(label_from_1d6c370d),old,mode);
    return apply_confirmed();
}
static int confirm_switch(Json *identity,Json *query){
    Json *plan=read_desktop_data(identity,query);
    const char *policy=json_object_get_string(field(plan,"currentImagePolicy"));
    /* 默认预览采用 images，必须保留已选择的仅文本模式。 */
    if(policy&&!strcmp(policy,"textOnly")){
        json_object_put(plan);
        if(!add_text(query,"imagePolicy","textOnly"))return 0;
        plan=read_desktop_data(identity,query);
    }
    const char *from=json_object_get_string(field(plan,"currentID"));
    int ok=from&&json_object_get_boolean(field(plan,"canSwitch"))&&
        json_object_equal(field(plan,"currentImagePolicy"),field(plan,"imagePolicy"));
    const char *const keys[]={"currentID","historyHash","pendingID","currentImagePolicy","imagePolicy",NULL};
    for(size_t i=0;ok&&keys[i];i++)ok=copy_field(query,keys[i],plan);
    if(ok){
        fputs(CLI_UI(label_switch_next_turn_for_702d86d6),stderr);
        print_review_arguments(json_object_get_string(field(identity,"id")));
        fputs(CLI_UI(label_chat_08c4c84e),stderr);print_review_arguments(json_object_get_string(field(query,"chat")));
        fputs(CLI_UI(label_from_ed4c06d4),stderr);print_review_arguments(*from?from:"(unset)");
        fputs(CLI_UI(label_87721689),stderr);print_review_arguments(json_object_get_string(field(query,"target")));
        fprintf(stderr,CLI_UI(label_original_history_stays_saved_39f2c5df),
                (long long)json_object_get_int64(field(plan,"messageCount")),
                (long long)json_object_get_int64(field(plan,"toolResults")),
                (long long)json_object_get_int64(field(plan,"fileReceipts")));
        /* 可压缩的历史不阻止切换。发送前仍须连同受保护输入重新检查。 */
        if(text_is(field(plan,"estimateKind"),"unmeasured")){
            fputs(CLI_UI(label_history_unmeasured_media_attachme_077a490e),stderr);
        }else if(!json_object_get_boolean(field(plan,"contextKnown"))){
            fputs(CLI_UI(label_target_context_window_unconfirmed_d9a858fb),stderr);
        }else{
            fprintf(stderr,CLI_UI(label_estimated_history_lld_tokens_fc69357f),
                    (long long)json_object_get_int64(field(plan,"historyEstimateTokens")),
                    (long long)json_object_get_int64(field(plan,"inputBudget")));
            if(text_is(field(plan,"contextFit"),"requires_compaction"))
                fputs(CLI_UI(label_compact_history_raise_the_2f607e13),stderr);
        }
        if(text_is(field(plan,"imagePolicy"),"textOnly"))
            fputs(CLI_UI(label_text_only_saved_images_055639a1),stderr);
        else if(json_object_get_int64(field(plan,"imageCount"))>0)
            fputs(CLI_UI(label_image_token_costs_are_61f14311),stderr);
        if(json_object_get_int64(field(plan,"pendingImageCount"))>0)
            fputs(CLI_UI(label_pending_images_are_retained_75bd75c6),stderr);
        fputs(CLI_UI(label_check_the_full_input_0da9c9bb),stderr);
        ok=apply_confirmed()&&add_text(query,"op","chats.model.apply");
    }
    json_object_put(plan);
    return ok;
}
/* 目标的激活状态只在持有写租约的宿主进程中有效。这里用只读快照核对落盘结果，
 * 回执不声称已开始执行，也不把目标内容带入普通查询。 */
static Json *goal_snapshot(Json *identity,const char *chat){
    Json *query=json_object_new_object(),*result=NULL;
    if(add_text(query,"op","goal.get")&&add_text(query,"chat",chat))
        result=desktop_response(read_desktop_raw(identity,query));
    json_object_put(query);
    return result;
}
static int goal_editable(Json *identity,const char *chat){
    /* 与草稿共用同一空闲检查，排除未决授权、未定效果、归档和仍在使用中的会话。 */
    Json *request=json_object_new_object(),*state=NULL;
    if(add_text(request,"op","chats.draft")&&add_text(request,"id",chat)&&
       add_value(request,"checkSave",json_object_new_boolean(1)))state=read_desktop_data(identity,request);
    Json *editable=field(state,"canSave");
    int ok=json_object_is_type(editable,json_type_boolean)&&json_object_get_boolean(editable);
    json_object_put(request);json_object_put(state);
    return ok;
}
static Json *desktop_goal(const cli_desktop_target *target,const char *cmd,int count,char **args,
                          int64_t revision,int *code,const char **error){
    int detail=!strcmp(cmd,"goal-detail"),create=!strcmp(cmd,"goal-create"),edit=!strcmp(cmd,"goal-edit");
    int limit=!strcmp(cmd,"goal-limit"),pause=!strcmp(cmd,"goal-pause"),resume=!strcmp(cmd,"goal-resume");
    int fields=create||detail?1:2;
    *code=64;*error=CLI_ORIGINAL_notice_use_identity_and_chat_847fe321;
    if(!(detail||create||edit||limit||pause||resume)||!target->expected||count<fields||count>fields+1||
       !cli_desktop_id(args[0])||(fields==2&&(!cli_desktop_id(args[1])||revision<1||revision>DL_GOAL_MAX_COUNT))||
       (fields==1&&revision>=0)||(limit&&count!=3)||((detail||pause||resume)&&count!=fields))return NULL;
    int64_t rounds=0;
    if(count>fields){
        rounds=cli_desktop_number(args[fields],DL_GOAL_MAX_COUNT);
        if(rounds<1){*error=CLI_ORIGINAL_notice_expected_positive_goal_round_34885309;return NULL;}
    }
    if((create||edit)&&!target->read_goal){*error=CLI_ORIGINAL_notice_goal_text_requires_stdin_e5faa687;return NULL;}
    Json *identity=cli_desktop_identity(target),*request=NULL,*saved=NULL,*snapshot=NULL,*result=NULL,*out=NULL;
    dc_identity_catalog *catalog=NULL;
    dc_store *store=NULL;
    char *body=NULL;
    if(!identity){*code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;return NULL;}
    if(create||edit){
        *error=CLI_ORIGINAL_notice_expected_nonblank_goal_text_2b413299;
        body=target->read_goal();
        if(!body)goto done;
    }
    const char *chat=args[0];
    if(!detail){
        /* 等待输入期间不阻挡其他写者。先核实身份和空闲条件，再持有两个写租约直到回读完成。 */
        *code=69;*error=CLI_ORIGINAL_notice_selected_identity_busy_changed_040e74cd;
        if(!acquire_identity(target,identity,&catalog))goto done;
        *code=1;*error=CLI_ORIGINAL_notice_goal_unavailable_chat_not_4ae95558;
        if(!goal_editable(identity,chat))goto done;
        store=acquire_store(identity);
        if(!store||!same_identity(target,identity)){*code=69;*error=CLI_ORIGINAL_notice_desktop_writer_busy_identity_ae55c440;goto done;}
        if(!goal_editable(identity,chat))goto done;
        const char *op=create?"goal.create":pause?"goal.pause":resume?"goal.resume":"goal.edit";
        request=json_object_new_object();
        if(!add_text(request,"op",op)||!add_text(request,"chat",chat)||
           (!create&&(!add_text(request,"id",args[1])||!add_value(request,"revision",json_object_new_int64(revision))))||
           (body&&!add_text(request,"objective",body))||
           (rounds&&!add_value(request,"maxGoalRounds",json_object_new_int64(rounds))))goto done;
        const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
        if(!wire)goto done;
        *error=CLI_ORIGINAL_notice_goal_change_unconfirmed_read_e3f89e78;
        saved=desktop_response(dc_workspace_request(store,wire));
        if(text_is(field(saved,"error"),"goal_stale_revision"))*error=CLI_ORIGINAL_notice_goal_changed_check_goal_859ef883;
        else if(text_is(field(saved,"error"),"goal_exists"))*error=CLI_ORIGINAL_notice_this_chat_already_has_abf97a0f;
        else if(text_is(field(saved,"error"),"goal_invalid_transition"))*error=CLI_ORIGINAL_notice_invalid_change_for_current_88813b95;
        else if(text_is(field(saved,"error"),"goal_round_budget"))*error=CLI_ORIGINAL_notice_check_started_rounds_and_4dbffaa3;
        if(!json_object_is_type(field(saved,"ok"),json_type_boolean)||!json_object_get_boolean(field(saved,"ok"))||
           !json_object_is_type(field(saved,"data"),json_type_object))goto done;
        json_object_object_del(field(saved,"data"),"activation");
    }else{*code=1;*error=CLI_ORIGINAL_notice_goal_information_unavailable_efc0053c;}
    snapshot=goal_snapshot(identity,chat);
    if(!same_identity(target,identity)){*code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_changed_f4a78bd1;goto done;}
    Json *current=field(snapshot,"data");
    if(saved&&(!current||!json_object_equal(field(saved,"data"),current)))goto done;
    result=json_object_new_object();
    if(!add_text(result,"identity",target->expected)||!add_text(result,"chat",chat)||!goal_summary(result,snapshot))goto done;
    Json *item=field(result,"goal");
    if(current&&(!desktop_id_value(field(current,"id"))||!copy_field(item,"id",current)))goto done;
    if(detail&&current){
        if(!json_object_is_type(field(current,"objective"),json_type_string)||!copy_field(item,"objective",current))goto done;
        Json *reason=field(current,"blockedReason");
        if(reason){
            Json *block=json_object_new_object();
            if(!add_value(item,"blockedReason",block)||!json_object_is_type(field(reason,"code"),json_type_string)||
               !json_object_is_type(field(reason,"message"),json_type_string)||
               !copy_field(block,"code",reason)||!copy_field(block,"message",reason))goto done;
        }
    }else if(!detail&&!add_value(result,"scheduled",json_object_new_boolean(0)))goto done;
    out=result;result=NULL;*code=0;
done:
    dc_close(store);dc_identity_close(catalog);free(body);
    json_object_put(identity);json_object_put(request);json_object_put(snapshot);
    json_object_put(saved);json_object_put(result);
    return out;
}
Json *cli_desktop_update(const cli_desktop_target *target,const char *cmd,int count,char **args,int64_t revision,
                         int *code,const char **error){
    if(!strncmp(cmd,"goal-",5))return desktop_goal(target,cmd,count,args,revision,code,error);
    if(!strcmp(cmd,"draft")||!strcmp(cmd,"draft-save")||!strcmp(cmd,"draft-clear")){
        int clear=!strcmp(cmd,"draft-clear"),save=clear||!strcmp(cmd,"draft-save");
        if(count!=(save?2:1)){*code=64;*error=CLI_ORIGINAL_notice_invalid_draft_arguments_15b539d7;return NULL;}
        return desktop_draft(target,args[0],save?args[1]:NULL,clear,revision,code,error);
    }
    int mode=!strcmp(cmd,"permissions"),change=!strcmp(cmd,"switch-model"),batch=!strcmp(cmd,"model-add-batch");
    int workspace=!strncmp(cmd,"project-",8)||!strncmp(cmd,"session-",8);
    dc_identity_catalog *catalog=NULL;
    dc_store *store=NULL;
    Json *identity=NULL,*query=NULL,*before=NULL,*binding=NULL,*result=NULL,*out=NULL;
    *code=64;*error=CLI_ORIGINAL_notice_desktop_changes_require_identity_ac826fd9;
    if(batch&&(count<5||(count-1)%4||!cli_desktop_id(args[0]))){
        *error=CLI_ORIGINAL_notice_expected_and_one_more_019600a1;return NULL;
    }
    if(workspace){
        int bound=!strcmp(cmd,"session-add")&&count==3;
        int versioned=bound||!strcmp(cmd,"project-rename");
        *error=CLI_ORIGINAL_notice_use_identity_and_supply_04c09d8e;
        if(!target->expected||(versioned?revision<1:revision>=0))return NULL;
        *error=CLI_ORIGINAL_notice_invalid_name_title_absolute_029765b1;
        if(!cli_desktop_id(args[0])||(count>=2&&!setting_label(args[1],256))||(bound&&!cli_desktop_id(args[2]))||
           (!strcmp(cmd,"project-add")&&(args[2][0]!='/'||!ah_utf8_text(args[2],strlen(args[2])))))return NULL;
    }else if(!target->expected||(mode?revision>=0:revision<0))return NULL;
    if((mode||change)&&(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO))){
        *error=CLI_ORIGINAL_notice_saved_permissions_and_chat_d85b5819;return NULL;
    }
#ifdef __APPLE__
    /* 只投递本回合收窄请求。无宿主或回执丢失时，绝不回落到持久设置。 */
    if(mode&&!strncmp(args[1],"request@",8)){
        const char *ticket=args[1]+8;
        *error=CLI_ORIGINAL_notice_copy_the_temporary_request_019bcf72;
        if(!cli_desktop_id(args[0])||strlen(ticket)!=32||strspn(ticket,"0123456789abcdef")!=32)return NULL;
        identity=cli_desktop_identity(target);
        if(!identity){*code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;return NULL;}
        *code=1;*error=CLI_ORIGINAL_notice_live_review_unavailable_declined_acca3b7b;
        fprintf(stderr,CLI_UI(label_identity_chat_ask_the_9c092031),target->expected,args[0]);
        if(!apply_confirmed()||!same_identity(target,identity))goto done;
        query=json_object_new_object();
        if(!query||!add_text(query,"action","narrow")||!add_text(query,"chat",args[0])||
           !add_text(query,"id",ticket)||!add_text(query,"identity",target->expected)||!copy_field(query,"epoch",identity))goto done;
        result=cli_desktop_command(target,"permissions.narrow",query);
        if(!json_object_get_boolean(field(result,"ok"))||!json_object_is_type(field(result,"data"),json_type_boolean)||
           !json_object_get_boolean(field(result,"data")))goto done;
        out=json_object_new_object();
        if(!out||!add_text(out,"status","submitted_for_desktop_review")||!add_text(out,"chat",args[0])){
            json_object_put(out);out=NULL;goto done;
        }
        *code=0;goto done;
    }
#endif
    dunlin_permission_mode parsed;
    if(mode&&!dunlin_permission_mode_parse(args[1],&parsed)){
        *error=CLI_ORIGINAL_notice_expected_request_agent_full_63c1e921;return NULL;
    }
    identity=cli_desktop_identity(target);
    if(!identity){*code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;return NULL;}
    *code=1;*error=CLI_ORIGINAL_notice_desktop_setting_unavailable_chang_95bf3d8d;
    query=json_object_new_object();
    if(!query)goto done;
    if(mode){
        if(parsed!=DUNLIN_PERMISSION_REQUEST){
            binding=chat_binding(identity,args[0]);
            if(!available(binding)){*error=CLI_ORIGINAL_notice_higher_permissions_require_bound_ed97eb23;goto done;}
        }
        if(!add_text(query,"op","permissions.get")||!add_text(query,"chat",args[0])||
           !confirm_mode(identity,query,args[1],&before))goto done;
    }else if(change){
        if(!add_text(query,"op","chats.model.preview")||!add_text(query,"chat",args[0])||
           !add_text(query,"target",args[1])||!add_value(query,"revision",json_object_new_int64(revision))||
           !confirm_switch(identity,query))goto done;
    }else if(!workspace){
        if(!add_text(query,"op","config.list"))goto done;
        before=read_desktop_data(identity,query);
        if(!json_object_is_type(field(before,"revision"),json_type_int)||
           json_object_get_int64(field(before,"revision"))!=revision){
            *error=CLI_ORIGINAL_notice_configuration_changed_unavailable_7826c549;goto done;
        }
        /* 两个普通添加入口都不能为套餐账号写入任意模型名。账号入口先确认在线目录。 */
        if((batch||!strcmp(cmd,"model-add"))&&!setting_api_provider(row_by_id(field(before,"providers"),args[0]))){
            *error=CLI_ORIGINAL_notice_select_saved_provider_confirm_36ae4d7c;goto done;
        }
        int staged=batch?stage_batch(before,count,args,error):stage_setting(before,cmd,args);
        if(staged<1){
            *code=staged<0?64:1;
            if(!batch)*error=CLI_ORIGINAL_notice_invalid_setting_missing_provider_a9f5b6fc;
            goto done;
        }
        if(batch)*error=CLI_ORIGINAL_notice_could_not_prepare_batch_ef73c73d;
        if(!add_text(query,"op","config.save")||!copy_field(query,"revision",before)||
           !copy_field(query,"providers",before)||!copy_field(query,"models",before))goto done;
    }
#ifdef __APPLE__
    if(workspace&&(!strcmp(cmd,"session-archive")||!strcmp(cmd,"session-unarchive")||
                   !strcmp(cmd,"session-pin")||!strcmp(cmd,"session-unpin")||!strcmp(cmd,"session-rename"))){
        /* 只维护当前会话的元数据，不让打开写者时的崩溃恢复先改掉任何聊天的待决授权。 */
        if(acquire_identity(target,identity,&catalog))
            store=dc_macos_chat_metadata_writer(json_object_get_string(field(identity,"directory")),target->expected);
    }else
#endif
    store=cli_desktop_acquire(target,identity,&catalog);
    if(!store){*code=69;*error=CLI_ORIGINAL_notice_desktop_writer_unavailable_identi_8054f5db;goto done;}
    if(workspace){
        out=edit_workspace(target,store,identity,query,cmd,args,revision,error);
        goto done;
    }
    if(mode){
        Json *current=read_desktop_data(identity,query);
        int unchanged=current&&json_object_equal(current,before);
        json_object_put(current);
        if(binding){
            Json *now=chat_binding(identity,args[0]);
            unchanged=unchanged&&now&&json_object_equal(now,binding);
            json_object_put(now);
        }
        if(!unchanged){*error=CLI_ORIGINAL_notice_permission_workspace_changed_sinc_0cbadff9;goto done;}
        if(!add_text(query,"op","permissions.set")||!add_text(query,"mode",args[1]))goto done;
    }
    const char *wire=json_object_to_json_string_ext(query,JSON_C_TO_STRING_PLAIN);
    *error=CLI_ORIGINAL_notice_desktop_change_unconfirmed_check_c2371d64;
    if(!wire)goto done;
    char *raw=dc_workspace_request(store,wire);
    if(batch){
        /* 仅把共享注册表明确的提交前拒绝翻译成固定提示。存储故障和回执缺失仍需核对。 */
        Json *response=desktop_response(raw),*reason=field(response,"error");
        if(json_object_get_boolean(field(response,"ok")))result=json_object_get(field(response,"data"));
        else if(text_is(reason,"configuration_invalid"))
            *error=CLI_ORIGINAL_notice_batch_rejected_check_model_4b601823;
        else if(text_is(reason,"configuration_revision_conflict"))
            *error=CLI_ORIGINAL_notice_batch_rejected_configuration_chan_1265f0a4;
        else if(text_is(reason,"configuration_active_route"))
            *error=CLI_ORIGINAL_notice_batch_rejected_active_model_418190ea;
        json_object_put(response);
    }else result=reply(raw);
    if(!result)goto done;
    out=json_object_new_object();
    int ok=add_value(out,"identity",json_object_get(field(identity,"id")));
    if(mode)ok=ok&&add_text(out,"chat",args[0])&&copy_field(out,"mode",result);
    else if(change)ok=ok&&copy_field(out,"chat",result)&&add_value(out,"model",json_object_get(field(result,"targetID")));
    else if(batch)ok=ok&&batch_receipt(out,result,before,count,args[0]);
    else ok=ok&&copy_field(out,"revision",result)&&add_text(out,"id",args[!strcmp(cmd,"model-add")?1:0]);
    if(!ok){json_object_put(out);out=NULL;}
done:
    dc_close(store);
    dc_identity_close(catalog);
    json_object_put(identity);json_object_put(query);json_object_put(before);json_object_put(binding);json_object_put(result);
    return out;
}
