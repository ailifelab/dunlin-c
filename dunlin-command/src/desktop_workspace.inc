/* 所有操作只作用于已选身份。预览摘要仅用于核对用户看过的版本，
 * 不向模型签发授权，也不将任意输入解释成桌面请求。 */
#include <strings.h>

static const char *cli_workspace_help(void){
    return
        CLI_ORIGINAL_help_workspace_commands_require_identi_6748c05a
        CLI_ORIGINAL_help_session_migration_read_upgrade_bcd36cf4
        CLI_ORIGINAL_help_project_show_path_session_333fff53
        CLI_ORIGINAL_help_project_search_available_policy_16e5a08e
        CLI_ORIGINAL_help_session_search_project_pinned_9f90e18f
        CLI_ORIGINAL_help_title_messages_since_indexed_cd30a410
        CLI_ORIGINAL_help_both_searches_take_offset_e4eb1608
        CLI_ORIGINAL_help_project_references_project_previe_675de465
        CLI_ORIGINAL_help_project_preview_list_use_1cf66d6d
        CLI_ORIGINAL_help_project_changes_require_revision_8166d32f
        CLI_ORIGINAL_help_project_expanded_project_set_94224359
        CLI_ORIGINAL_help_project_set_model_project_0bb2f316
        CLI_ORIGINAL_help_project_set_policy_ask_979aeba0
        CLI_ORIGINAL_help_stdin_project_set_instructions_98a7a145
        CLI_ORIGINAL_help_project_set_instructions_clear_6fc10109
        CLI_ORIGINAL_help_project_set_pin_project_7aec15c9
        CLI_ORIGINAL_help_project_rebind_existing_chats_3299c290
        CLI_ORIGINAL_help_project_remove_keep_archive_f2bd5a45
        CLI_ORIGINAL_help_session_changes_use_revision_41294c7b
        CLI_ORIGINAL_help_revision_session_project_session_49687385
        CLI_ORIGINAL_help_session_bind_session_clear_884a4482
        CLI_ORIGINAL_help_session_edit_fork_the_7f114094
        CLI_ORIGINAL_help_session_delete_batch_all_910cd4c2
        CLI_ORIGINAL_help_session_delete_keep_memories_403b3ab3
#ifdef __APPLE__
        CLI_ORIGINAL_help_session_delete_stopped_keep_7c250355
        CLI_ORIGINAL_help_one_unarchived_chat_with_310822af
#endif
        CLI_ORIGINAL_help_preview_then_confirm_with_05b29b73
        CLI_ORIGINAL_help_for_stdin_pipe_the_bce8d668;
}

typedef enum {
    CLI_WS_SHOW,CLI_WS_BINDING,CLI_WS_PROJECTS,CLI_WS_SESSIONS,CLI_WS_REFS,CLI_WS_FILE,CLI_WS_LIST,
    CLI_WS_EXPAND,CLI_WS_SET,CLI_WS_REBIND,CLI_WS_REMOVE,CLI_WS_DELETE,CLI_WS_MOVE,CLI_WS_BIND,CLI_WS_CLEAR,CLI_WS_EDIT,CLI_WS_DROP,CLI_WS_BATCH,CLI_WS_MIGRATION,
#ifdef __APPLE__
    CLI_WS_STOPPED,
#endif
} cli_ws_action;

typedef struct {
    cli_ws_action action;
    const char *id,*key,*value,*sha,*chat,*digest,*query,*project,*policy,*model;
    int available,archived,pinned,active,messages,limit,offset,path,input;
    int64_t revision,since;
} cli_ws_args;

typedef struct {
    const cli_desktop_target *target;
    Json *identity;
    dc_store *store;
    dc_identity_catalog *catalog;
    int code;
    const char *error;
} cli_ws_host;

static int cli_ws_fail(cli_ws_host *h,int code,const char *error){
    h->code=code;h->error=error;
    return 0;
}
static int cli_ws_stale(cli_ws_host *h){
    return cli_ws_fail(h,69,CLI_ORIGINAL_notice_workspace_review_revision_changed_54cc30d1);
}
static int cli_ws_hash(const char *s){
    return s&&strlen(s)==64&&strspn(s,"0123456789abcdef")==64;
}
static int cli_ws_bool(const char *s){
    return !strcmp(s,"true")?1:!strcmp(s,"false")?0:-1;
}
static int cli_ws_mode(const char *s){
    return s&&(!strcmp(s,"ask")||!strcmp(s,"readOnly")||!strcmp(s,"noTools"));
}
static int cli_ws_number(Json *v,int minimum){
    return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>=minimum&&
        json_object_get_uint64(v)<=INT64_MAX;
}
static const char *cli_ws_text(Json *o,const char *key){
    Json *v=field(o,key);
    const char *s=json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;
    return s&&text_is(v,s)?s:NULL;
}
static int cli_ws_digest(Json *value,char hash[65]){
    const char *wire=value?json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN):NULL;
    if(!wire)return 0;
    dc_sha256(wire,strlen(wire),hash);
    return 1;
}
static int cli_ws_push(Json *array,Json *owned){
    if(array&&owned&&!json_object_array_add(array,owned))return 1;
    json_object_put(owned);
    return 0;
}
static int cli_ws_relative(const char *path){
    if(!path||!setting_label(path,1024)||strchr(path,'\\'))return 0;
    for(const char *part=path;;){
        size_t n=strcspn(part,"/");
        if(!n||n>NAME_MAX||(n==1&&*part=='.')||(n==2&&!memcmp(part,"..",2))||
           !strncmp(part,".dunlin-",8))return 0;
        if(!part[n])return 1;
        part+=n+1;
    }
}
/* GUI 选中的文件可以含私有内容。命令仅返回版本和大小，凭据路径连摘要也不公开。
 * 按组件比较，避免目录大小写或带环境后缀的文件名绕过过滤。 */
static int cli_ws_private(const char *path){
    static const char *const names[]={".env",".ssh",".gnupg",".aws",".kube",".azure",".docker",
        ".netrc",".npmrc",".pypirc","credentials.json","secrets.json","id_rsa","id_dsa",
        "id_ecdsa","id_ed25519",".git",NULL};
    static const char *const suffixes[]={".pem",".key",".p12",".pfx",NULL};
    for(const char *part=path;part&&*part;){
        size_t n=strcspn(part,"/");
        for(int i=0;names[i];i++)if(n==strlen(names[i])&&!strncasecmp(part,names[i],n))return 1;
        if(n>=5&&!strncasecmp(part,".env.",5))return 1;
        for(int i=0;n>=4&&suffixes[i];i++)if(!strncasecmp(part+n-4,suffixes[i],4))return 1;
        part=part[n]?part+n+1:NULL;
    }
    return 0;
}
static int cli_ws_filter(cli_ws_args *a,int n,char **v){
    int project=a->action==CLI_WS_PROJECTS;
    a->available=a->active=a->archived=a->pinned=-1;
    a->limit=25;
    if(n%2){
        a->query=*v++;n--;
        if(!setting_label(a->query,512))return 0;
    }
    for(int i=0;i<n;i+=2){
        const char *k=v[i],*value=v[i+1];
        for(int j=0;j<i;j+=2)if(!strcmp(v[j],k))return 0;
        if(!strcmp(k,"limit")){if((a->limit=(int)cli_desktop_number(value,100))<1)return 0;}
        else if(!strcmp(k,"offset")){if((a->offset=(int)cli_desktop_number(value,INT_MAX))<0)return 0;}
        else if(project&&!strcmp(k,"available")){if((a->available=cli_ws_bool(value))<0)return 0;}
        else if(project&&!strcmp(k,"policy")){if(!cli_ws_mode(a->policy=value))return 0;}
        else if(project&&!strcmp(k,"model")){a->model=value;if(*value&&!cli_desktop_id(value))return 0;}
        else if(!project&&!strcmp(k,"project")){a->project=value;if(*value&&!cli_desktop_id(value))return 0;}
        else if(!project&&!strcmp(k,"archived")){if((a->archived=cli_ws_bool(value))<0)return 0;}
        else if(!project&&!strcmp(k,"pinned")){if((a->pinned=cli_ws_bool(value))<0)return 0;}
        else if(!project&&!strcmp(k,"active")){if((a->active=cli_ws_bool(value))<0)return 0;}
        else if(!project&&!strcmp(k,"since")){if((a->since=cli_desktop_number(value,INT64_MAX))<0)return 0;}
        else if(!project&&!strcmp(k,"in")){
            if(strcmp(value,"messages")&&strcmp(value,"title"))return 0;
            a->messages=!strcmp(value,"messages");
        }else return 0;
    }
    return !a->messages||a->query;
}
static int cli_ws_parse(cli_ws_args *a,const char *cmd,int n,char **v){
    if(!strcmp(cmd,"session-migration")){
        a->action=CLI_WS_MIGRATION;
        return !a->input&&a->revision==-1&&n==0;
    }
    if(!strcmp(cmd,"session-delete-batch")){
        a->action=CLI_WS_BATCH;
        if(a->input||a->revision!=-1)return 0;
        if(n==1&&!strcmp(v[0],"preview"))return 1;
        if(n!=2||strcmp(v[0],"confirm")||!cli_ws_hash(v[1]))return 0;
        a->digest=v[1];
        return 1;
    }
    if(!strcmp(cmd,"project-search")||!strcmp(cmd,"session-search")){
        a->action=!strcmp(cmd,"project-search")?CLI_WS_PROJECTS:CLI_WS_SESSIONS;
        return !a->input&&a->revision==-1&&cli_ws_filter(a,n,v);
    }
    if(n<1||!cli_desktop_id(a->id=v[0]))return 0;
    if(!a->input&&a->revision==-1){
        if(!strcmp(cmd,"project-show")||!strcmp(cmd,"session-workspace")){
            a->action=!strcmp(cmd,"project-show")?CLI_WS_SHOW:CLI_WS_BINDING;
            a->path=n==2&&!strcmp(v[1],"path");
            return n==1||a->path;
        }
        if(!strcmp(cmd,"project-references")){
            a->action=CLI_WS_REFS;
            return n==1||(n==2&&cli_desktop_id(a->chat=v[1]));
        }
        if(!strcmp(cmd,"project-preview")&&n>=2&&n<=4){
            if(!strcmp(v[1],"list"))a->action=CLI_WS_LIST;
            else if(n>=3&&!strcmp(v[1],"file"))a->action=CLI_WS_FILE;
            else return 0;
            a->value=n>2?v[2]:"";
            return ((!*a->value&&a->action==CLI_WS_LIST)||cli_ws_relative(a->value))&&
                (n!=4||cli_desktop_id(a->chat=v[3]));
        }
    }
    if(!a->input&&!strcmp(cmd,"project-expanded")){
        a->action=CLI_WS_EXPAND;
        return n==2&&a->revision>0&&cli_ws_bool(a->value=v[1])>=0;
    }
    if(n>=2&&!strcmp(v[n-1],"preview"))n--;
    else if(n>=3&&!strcmp(v[n-2],"confirm")&&cli_ws_hash(v[n-1])){a->digest=v[n-1];n-=2;}
    else return 0;
    if(!strcmp(cmd,"project-set")){
        if(n<2||a->revision<1||a->revision==INT64_MAX)return 0;
        a->action=CLI_WS_SET;a->key=v[1];
        if(a->input)return n==2&&!strcmp(a->key,"instructions");
        if(n==2)return !strcmp(a->key,"model-default")||!strcmp(a->key,"instructions-clear")||
            !strcmp(a->key,"unpin-all");
        a->value=v[2];
        if(n==4)return !strcmp(a->key,"pin")&&cli_ws_relative(a->value)&&cli_ws_hash(a->sha=v[3]);
        return n==3&&((!strcmp(a->key,"name")&&setting_label(a->value,256))||
            (!strcmp(a->key,"model")&&cli_desktop_id(a->value))||
            (!strcmp(a->key,"policy")&&cli_ws_mode(a->value))||
            (!strcmp(a->key,"unpin")&&cli_ws_relative(a->value)));
    }
    if(a->input||n>2)return 0;
    if(n==2)a->value=v[1];
    if(!strcmp(cmd,"session-project")){
        a->action=CLI_WS_MOVE;
        return n==1?a->revision==-1:a->revision>0&&cli_desktop_id(a->value);
    }
    if(!strcmp(cmd,"project-rebind")||!strcmp(cmd,"session-bind")){
        a->action=!strcmp(cmd,"project-rebind")?CLI_WS_REBIND:CLI_WS_BIND;
        return n==2&&a->value[0]=='/'&&setting_label(a->value,PATH_MAX-1)&&
            (a->action==CLI_WS_REBIND?(a->revision>0&&a->revision<INT64_MAX):a->revision==-1);
    }
    if(!strcmp(cmd,"project-remove")){
        a->action=CLI_WS_REMOVE;
        return n==2&&a->revision>0&&(!strcmp(a->value,"keep")||!strcmp(a->value,"archive"));
    }
    if(!strcmp(cmd,"project-delete")){a->action=CLI_WS_DELETE;return n==1&&a->revision>0;}
    if(a->revision!=-1)return 0;
    if(!strcmp(cmd,"session-clear")){a->action=CLI_WS_CLEAR;return n==1;}
    if(!strcmp(cmd,"session-edit")){a->action=CLI_WS_EDIT;return n==2&&cli_desktop_id(a->value)&&strcmp(a->value,a->id);}
    if(!strcmp(cmd,"session-delete")){
        a->action=CLI_WS_DROP;
        return n==2&&(!strcmp(a->value,"keep-memories")||!strcmp(a->value,"delete-memories"));
    }
#ifdef __APPLE__
    if(!strcmp(cmd,"session-delete-stopped")){
        a->action=CLI_WS_STOPPED;
        return n==2&&(!strcmp(a->value,"keep-memories")||!strcmp(a->value,"delete-memories"));
    }
#endif
    return 0;
}

static void cli_ws_release(cli_ws_host *h){
    dc_close(h->store);h->store=NULL;
    dc_identity_close(h->catalog);h->catalog=NULL;
}
static Json *cli_ws_request(const char *op,const char *key,const char *id){
    Json *q=json_object_new_object();
    if(add_text(q,"op",op)&&(!key||add_text(q,key,id)))return q;
    json_object_put(q);
    return NULL;
}
static int cli_ws_success(Json *response){
    return json_object_is_type(field(response,"ok"),json_type_boolean)&&json_object_get_boolean(field(response,"ok"));
}
static Json *cli_ws_read(cli_ws_host *h,Json *q){
    const char *wire=q?json_object_to_json_string_ext(q,JSON_C_TO_STRING_PLAIN):NULL;
    if(!wire)return NULL;
    Json *response=desktop_response(dc_read_identity_view(cli_ws_text(h->identity,"directory"),h->target->expected,wire));
    Json *error=field(response,"error");
    if(text_is(error,"identity_access_denied")||text_is(error,"identity_not_bound")||text_is(error,"identity_storage_error"))
        cli_ws_fail(h,69,CLI_ORIGINAL_notice_workspace_store_not_bound_a9f4370c);
    /* 预览和检索始终走当前主体的只读连接，失败时不得触发写宿主恢复。 */
    Json *data=cli_ws_success(response)?json_object_get(field(response,"data")):NULL;
    json_object_put(response);
    return data;
}
static Json *cli_ws_get(cli_ws_host *h,const char *op,const char *key,const char *id){
    Json *q=cli_ws_request(op,key,id),*data=cli_ws_read(h,q);
    json_object_put(q);
    return data;
}
/* 打开普通写宿主会恢复全库待决授权。先用身份受限的只读接口排除这种
 * 副作用，只判断状态，不输出审批详情。 */
static int cli_ws_grants_idle(cli_ws_host *h){
    Json *q=cli_ws_request("grants.list","scope","active"),*rows=NULL;
    if(add_value(q,"limit",json_object_new_int(1)))rows=cli_ws_read(h,q);
    int ok=json_object_is_type(rows,json_type_array)&&!json_object_array_length(rows);
    json_object_put(q);json_object_put(rows);
    int64_t cursor=0;
    while(ok){
        Json *page=NULL;
        q=cli_ws_request("grants.platform.page",NULL,NULL);
        if(add_value(q,"before",json_object_new_int64(cursor)))page=cli_ws_read(h,q);
        Json *items=field(page,"items"),*next=field(page,"nextCursor");
        ok=json_object_is_type(items,json_type_array)&&json_object_array_length(items)<=200;
        for(size_t i=0;ok&&i<json_object_array_length(items);i++){
            Json *row=json_object_array_get_idx(items,i);
            const char *state=cli_ws_text(row,"state");
            ok=state&&strcmp(state,"active")&&strcmp(state,"revoking");
        }
        if(next)ok=ok&&cli_ws_number(next,1)&&(!cursor||json_object_get_int64(next)<cursor);
        cursor=json_object_get_int64(next);
        json_object_put(q);json_object_put(page);
        if(!cursor)break;
    }
    return ok;
}
static int cli_ws_acquire(cli_ws_host *h){
    if(!h->store){
        if(!cli_ws_grants_idle(h))
            return h->code==69?0:cli_ws_fail(h,1,CLI_ORIGINAL_notice_resolve_outstanding_grants_before_d782c43d);
        h->store=cli_desktop_acquire(h->target,h->identity,&h->catalog);
    }
    if(!h->store||dc_identity_access_error(h->store,h->target->expected))
        return cli_ws_fail(h,69,CLI_ORIGINAL_notice_desktop_writer_unavailable_identi_3131223e);
    return 1;
}
static Json *cli_ws_project(cli_ws_host *h,const char *id,int64_t revision){
    Json *rows=cli_ws_get(h,"projects.list",NULL,NULL),*p=row_by_id(rows,id);
    int ok=p&&text_is(field(p,"id"),id)&&cli_ws_number(field(p,"revision"),1)&&
        cli_ws_text(p,"name")&&cli_ws_text(p,"path")&&cli_ws_text(p,"model")&&cli_ws_text(p,"instructions")&&
        cli_ws_text(p,"bookmark")&&cli_ws_text(p,"device")&&cli_ws_text(p,"inode")&&
        cli_ws_mode(cli_ws_text(p,"policy"))&&json_object_is_type(field(p,"context"),json_type_array)&&
        json_object_array_length(field(p,"context"))<=24&&json_object_is_type(field(p,"available"),json_type_boolean)&&
        json_object_is_type(field(p,"expanded"),json_type_boolean)&&cli_ws_number(field(p,"chatCount"),0);
    for(size_t i=0;ok&&i<json_object_array_length(field(p,"context"));i++){
        Json *path=json_object_array_get_idx(field(p,"context"),i);
        ok=json_object_is_type(path,json_type_string)&&text_is(path,json_object_get_string(path))&&
            cli_ws_relative(json_object_get_string(path));
    }
    if(ok&&revision>0&&json_object_get_int64(field(p,"revision"))!=revision)ok=cli_ws_stale(h);
    Json *result=ok?json_object_get(p):NULL;
    json_object_put(rows);
    return result;
}
static int cli_ws_directory(cli_ws_host *h,const char *path,Json *record,Json *capture){
    struct stat st;
    if(!project_path(h->target,path)||cli_ws_private(path)||lstat(path,&st)||!S_ISDIR(st.st_mode)||access(path,R_OK|X_OK))
        return cli_ws_fail(h,1,CLI_ORIGINAL_notice_choose_accessible_canonical_direc_298f7578);
    char dev[32],ino[32];
    snprintf(dev,sizeof dev,"%llu",(unsigned long long)st.st_dev);
    snprintf(ino,sizeof ino,"%llu",(unsigned long long)st.st_ino);
    if(record&&(!available(record)||!text_is(field(record,"device"),dev)||!text_is(field(record,"inode"),ino)))
        return cli_ws_stale(h);
    return !capture||(add_text(capture,"device",dev)&&add_text(capture,"inode",ino));
}
static Json *cli_ws_binding(cli_ws_host *h,const char *id){
    Json *b=cli_ws_get(h,"chats.workspace.get","chat",id);
    const char *project=cli_ws_text(b,"project");
    if(project&&(!*project||cli_desktop_id(project))&&cli_ws_text(b,"path")&&cli_ws_text(b,"device")&&
       cli_ws_text(b,"inode")&&cli_ws_number(field(b,"revision"),1)&&cli_ws_number(field(b,"projectRevision"),0)&&
       json_object_is_type(field(b,"available"),json_type_boolean))return b;
    json_object_put(b);
    return NULL;
}

static Json *cli_ws_project_summary(Json *p){
    static const char *const names[]={"id","name","revision","model","policy","expanded","available","chatCount",NULL};
    if(!desktop_id_value(field(p,"id"))||!cli_ws_text(p,"name")||!cli_ws_text(p,"model")||
       !cli_ws_mode(cli_ws_text(p,"policy"))||!cli_ws_number(field(p,"revision"),1)||
       !json_object_is_type(field(p,"expanded"),json_type_boolean)||
       !json_object_is_type(field(p,"available"),json_type_boolean)||!cli_ws_number(field(p,"chatCount"),0))return NULL;
    return public_row(p,names);
}
static Json *cli_ws_chat_summary(Json *row){
    static const char *const names[]={"id","title","model","project","archived","pinned","active","updated",NULL};
    const char *project=cli_ws_text(row,"project");
    if(!desktop_id_value(field(row,"id"))||!cli_ws_text(row,"title")||!cli_ws_text(row,"model")||
       !project||(*project&&!cli_desktop_id(project))||!cli_ws_number(field(row,"updated"),0)||
       !json_object_is_type(field(row,"archived"),json_type_boolean)||
       !json_object_is_type(field(row,"pinned"),json_type_boolean)||
       !json_object_is_type(field(row,"active"),json_type_boolean))return NULL;
    return public_row(row,names);
}
static int cli_ws_show(cli_ws_host *h,const cli_ws_args *a,Json *out){
    int project=a->action==CLI_WS_SHOW;
    Json *v=project?cli_ws_project(h,a->id,-1):cli_ws_binding(h,a->id);
    if(!v)return 0;
    static const char *const binding[]={"project","revision","projectRevision","available",NULL};
    Json *summary=project?cli_ws_project_summary(v):public_row(v,binding);
    int ok=summary!=NULL;
    if(project)ok=ok&&add_value(summary,"instructionBytes",json_object_new_int(json_object_get_string_len(field(v,"instructions"))))&&
        add_value(summary,"referenceCount",json_object_new_int64((int64_t)json_object_array_length(field(v,"context"))));
    else ok=ok&&add_text(out,"chat",a->id)&&add_value(summary,"bound",json_object_new_boolean(*cli_ws_text(v,"path")!=0));
    if(ok&&a->path){
        fprintf(stderr,CLI_UI(label_identity_print_the_local_33a2cb14),h->target->expected,project?"project":"chat",a->id);
        ok=!ferror(stderr)&&apply_confirmed()&&!ferror(stderr)&&same_identity(h->target,h->identity);
        if(ok){
            Json *latest=project?cli_ws_project(h,a->id,-1):cli_ws_binding(h,a->id);
            ok=latest&&json_object_equal(v,latest)?copy_field(summary,"path",latest):cli_ws_stale(h);
            json_object_put(latest);
        }
    }
    if(ok)ok=add_value(out,project?"project":"workspace",json_object_get(summary));
    json_object_put(summary);json_object_put(v);
    return ok;
}
static int cli_ws_contains(const char *s,const char *term){
    if(!term)return 1;
    size_t n=strlen(term);
    for(;s&&*s;s++)if(!strncasecmp(s,term,n))return 1;
    return 0;
}
static int cli_ws_matches(const cli_ws_args *a,Json *row){
    if(!a->messages&&!cli_ws_contains(cli_ws_text(row,"id"),a->query)&&
       !cli_ws_contains(cli_ws_text(row,a->action==CLI_WS_PROJECTS?"name":"title"),a->query))return 0;
    if(a->action==CLI_WS_PROJECTS)return (!a->policy||text_is(field(row,"policy"),a->policy))&&
        (!a->model||text_is(field(row,"model"),a->model))&&
        (a->available<0||available(row)==a->available);
    /* 侧栏更新时间按秒保存，历史命中的时间已由检索服务按毫秒筛选。 */
    return (!a->project||text_is(field(row,"project"),a->project))&&
        (a->pinned<0||json_object_get_boolean(field(row,"pinned"))==a->pinned)&&
        (a->active<0||json_object_get_boolean(field(row,"active"))==a->active)&&
        (a->archived<0||json_object_get_boolean(field(row,"archived"))==a->archived)&&
        (a->messages||json_object_get_int64(field(row,"updated"))>=a->since/1000+(a->since%1000!=0));
}
static Json *cli_ws_page(cli_ws_host *h,int64_t *offset,int *more){
    Json *q=cli_ws_request("chats.list",NULL,NULL),*data=NULL,*rows=NULL;
    if(*offset<=INT_MAX&&add_value(q,"offset",json_object_new_int64(*offset))&&
       add_value(q,"limit",json_object_new_int(100)))data=cli_ws_read(h,q);
    Json *chats=field(data,"chats"),*next=field(data,"next_offset"),*flag=field(data,"has_more");
    if(json_object_is_type(chats,json_type_array)&&json_object_array_length(chats)<=100&&
       cli_ws_number(next,0)&&json_object_get_int64(next)==*offset+(int64_t)json_object_array_length(chats)&&
       json_object_is_type(flag,json_type_boolean)&&(!json_object_get_boolean(flag)||json_object_array_length(chats))){
        *more=json_object_get_boolean(flag);
        *offset=json_object_get_int64(next);
        rows=json_object_get(chats);
    }
    json_object_put(data);json_object_put(q);
    return rows;
}
static Json *cli_ws_hits(cli_ws_host *h,const cli_ws_args *a){
    Json *q=cli_ws_request("chats.search","query",a->query),*rows=NULL;
    if((!a->project||add_text(q,"project",a->project))&&add_value(q,"since",json_object_new_int64(a->since)))
        rows=cli_ws_read(h,q);
    json_object_put(q);
    if(json_object_is_type(rows,json_type_array)&&json_object_array_length(rows)<=50)return rows;
    json_object_put(rows);
    return NULL;
}
/* 索引使用底层角色。资料引用在底层也可标成 user，须以同一序号的
 * 聊天显示记录为准，跳过引用及在两次读取之间已变更的命中。 */
static int cli_ws_visible_hit(cli_ws_host *h,const char *chat,Json *hit){
    Json *q=cli_ws_request("chat.messages","chat",chat),*messages=NULL;
    if(add_value(q,"through",json_object_get(field(hit,"sequence"))))messages=cli_ws_read(h,q);
    json_object_put(q);
    if(!json_object_is_type(messages,json_type_array)){json_object_put(messages);return -1;}
    size_t n=json_object_array_length(messages);
    Json *row=n?json_object_array_get_idx(messages,n-1):NULL;
    int visible=row&&json_object_equal(field(row,"sequence"),field(hit,"sequence"))&&
        json_object_equal(field(row,"role"),field(hit,"role"))&&
        (!field(hit,"text")||json_object_equal(field(row,"content"),field(hit,"text")));
    json_object_put(messages);
    return visible;
}
static int cli_ws_search(cli_ws_host *h,const cli_ws_args *a,Json *out){
    int projects=a->action==CLI_WS_PROJECTS,more=0,extra=0,ok=0;
    int64_t pos=0,matched=0;
    Json *result=json_object_new_array(),*rows=NULL,*row=NULL;
    if(!result)return 0;
    do{
        rows=projects?cli_ws_get(h,"projects.list",NULL,NULL):a->messages?cli_ws_hits(h,a):cli_ws_page(h,&pos,&more);
        if(!json_object_is_type(rows,json_type_array))goto done;
        for(size_t i=0;i<json_object_array_length(rows);i++){
            Json *item=json_object_array_get_idx(rows,i);
            if(a->messages){
                const char *chat=desktop_id_value(field(item,"chat"));
                if(!chat||!cli_ws_number(field(item,"sequence"),0))goto done;
                if(!text_is(field(item,"role"),"user")&&!text_is(field(item,"role"),"assistant"))continue;
                int visible=cli_ws_visible_hit(h,chat,item);
                if(visible<0)goto done;
                if(!visible)continue;
                Json *source=cli_ws_get(h,"chats.summary","id",chat);
                row=cli_ws_chat_summary(source);json_object_put(source);
                if(!text_is(field(row,"id"),chat)||!copy_field(row,"sequence",item)||!copy_field(row,"role",item)||
                   (field(item,"time")&&(!cli_ws_number(field(item,"time"),1)||!copy_field(row,"time",item))))goto done;
            }else row=projects?cli_ws_project_summary(item):cli_ws_chat_summary(item);
            if(!row)goto done;
            if(cli_ws_matches(a,row)&&matched++>=a->offset){
                if(json_object_array_length(result)==(size_t)a->limit){extra=1;break;}
                if(!cli_ws_push(result,json_object_get(row)))goto done;
            }
            json_object_put(row);row=NULL;
        }
        json_object_put(rows);rows=NULL;
    }while(more&&!extra);
    ok=add_value(out,projects?"projects":a->messages?"hits":"chats",json_object_get(result))&&
        add_value(out,"next_offset",json_object_new_int64(a->offset+(int64_t)json_object_array_length(result)))&&
        add_value(out,"has_more",json_object_new_boolean(extra));
done:
    json_object_put(row);json_object_put(rows);json_object_put(result);
    return ok;
}

/* file 和 list 只投影相对路径、类型、长度及版本，不复制文件正文。
 * 指定聊天时资料目录必须来自该聊天，不能回退到同名项目默认目录。 */
static int cli_ws_files(cli_ws_host *h,const cli_ws_args *a,Json *out){
    const char *op=a->action==CLI_WS_REFS?"files.references":a->action==CLI_WS_LIST?"files.list":"files.read";
    Json *q=cli_ws_request(op,"project",a->id),*rows=NULL,*items=NULL,*current=NULL,*b=NULL;
    Json *p=cli_ws_project(h,a->id,-1);
    int ok=0;
    if(!p||!q||!add_text(out,"id",a->id)||!copy_field(out,"revision",p))goto done;
    if(a->chat){
        b=cli_ws_binding(h,a->chat);
        if(!text_is(field(b,"project"),a->id)||!json_object_equal(field(b,"projectRevision"),field(p,"revision"))||
           !add_text(q,"chat",a->chat)||!add_text(out,"chat",a->chat))goto done;
    }
    Json *root=b?b:p;
    if((a->action!=CLI_WS_REFS||available(root))&&!cli_ws_directory(h,cli_ws_text(root,"path"),root,NULL))goto done;
    if(a->value&&(cli_ws_private(a->value)||!add_text(q,"path",a->value)))goto done;
    if(a->action==CLI_WS_REFS){
        Json *paths=field(p,"context");
        for(size_t i=0;i<json_object_array_length(paths);i++){
            Json *item=json_object_array_get_idx(paths,i);
            if(cli_ws_private(json_object_get_string(item)))goto done;
        }
    }
    rows=cli_ws_read(h,q);
    if(!rows)goto done;
    if(a->action==CLI_WS_FILE){
        const char *text=cli_ws_text(rows,"text");
        if(!text||strlen(text)>65536||!text_is(field(rows,"path"),a->value))goto done;
        char digest[65];dc_sha256(text,strlen(text),digest);
        if(!text_is(field(rows,"sha256"),digest)||!copy_field(out,"sha256",rows)||
           !add_value(out,"bytes",json_object_new_int64((int64_t)strlen(text))))goto done;
    }else{
        int refs=a->action==CLI_WS_REFS;
        static const char *const ref_fields[]={"path","baselineSHA","currentSHA","state",NULL};
        static const char *const entry_fields[]={"path","directory","size",NULL};
        static const char *const states[]={"current","changed","unverified","unavailable",NULL};
        if(!json_object_is_type(rows,json_type_array)||json_object_array_length(rows)>(refs?24u:1000u)||
           (refs&&json_object_array_length(rows)!=json_object_array_length(field(p,"context"))))goto done;
        items=json_object_new_array();
        if(!items)goto done;
        for(size_t i=0;i<json_object_array_length(rows);i++){
            Json *item=json_object_array_get_idx(rows,i);
            const char *path=cli_ws_text(item,"path");
            if(!cli_ws_relative(path))goto done;
            if(!refs&&cli_ws_private(path))continue;
            if(refs){
                if(!text_is(json_object_array_get_idx(field(p,"context"),i),path)||
                   !known_value(field(item,"state"),states)||
                   (field(item,"baselineSHA")&&!cli_ws_hash(cli_ws_text(item,"baselineSHA")))||
                   (field(item,"currentSHA")&&!cli_ws_hash(cli_ws_text(item,"currentSHA"))))goto done;
            }else if(!json_object_is_type(field(item,"directory"),json_type_boolean)||
                     !cli_ws_number(field(item,"size"),0))goto done;
            if(!cli_ws_push(items,public_row(item,refs?ref_fields:entry_fields)))goto done;
        }
        if(!add_value(out,refs?"references":"files",json_object_get(items)))goto done;
    }
    current=cli_ws_project(h,a->id,-1);
    if(!current||!json_object_equal(current,p)){cli_ws_stale(h);goto done;}
    if(b){
        json_object_put(current);
        current=cli_ws_binding(h,a->chat);
        if(!current||!json_object_equal(current,b)){cli_ws_stale(h);goto done;}
    }
    ok=1;
done:
    json_object_put(current);json_object_put(b);json_object_put(p);
    json_object_put(q);json_object_put(rows);json_object_put(items);
    return ok;
}
static int cli_ws_changed_context(Json *q,Json *old,const cli_ws_args *a){
    Json *paths=json_object_new_array();
    if(!add_value(q,"context",paths))return 0;
    if(!strcmp(a->key,"unpin-all"))return 1;
    int found=0;
    for(size_t i=0;i<json_object_array_length(old);i++){
        Json *path=json_object_array_get_idx(old,i);
        if(text_is(path,a->value)){
            found=1;
            if(!a->sha)continue;
        }
        if(!cli_ws_push(paths,json_object_get(path)))return 0;
    }
    if(!a->sha)return found;
    if(!found&&(json_object_array_length(paths)>=24||!cli_ws_push(paths,json_object_new_string(a->value))))return 0;
    Json *versions=json_object_new_object();
    return add_value(q,"contextVersions",versions)&&add_text(versions,a->value,a->sha);
}
static int cli_ws_settings(cli_ws_host *h,const cli_ws_args *a,Json *p,Json *plan,Json *q){
    const char *const keep[]={"id","revision","name","instructions","model","policy","context","path",NULL};
    if(!add_text(q,"op","projects.update"))return 0;
    for(int i=0;keep[i];i++)if(!copy_field(q,keep[i],p))return 0;
    if(a->action==CLI_WS_REBIND){
        /* 新目录不能继承原目录的 macOS 书签。服务端按物理目录决定哪些聊天跟随。 */
        return cli_ws_directory(h,a->value,NULL,plan)&&add_text(q,"path",a->value)&&
            add_value(q,"relink",json_object_new_boolean(1))&&add_text(q,"bookmark","")&&
            add_text(q,"expectedDevice",cli_ws_text(plan,"device"))&&add_text(q,"expectedInode",cli_ws_text(plan,"inode"));
    }
    if(!cli_ws_directory(h,cli_ws_text(p,"path"),p,NULL))return 0;
    if(!strcmp(a->key,"model")||!strcmp(a->key,"model-default")){
        Json *registry=cli_ws_get(h,"config.list",NULL,NULL);
        Json *models=field(registry,"models");
        int ok=json_object_is_type(models,json_type_array)&&
            (!a->value||text_is(field(row_by_id(models,a->value),"id"),a->value))&&
            cli_ws_number(field(registry,"revision"),0)&&add_value(plan,"configRevision",json_object_get(field(registry,"revision")))&&
            add_text(q,"model",a->value?a->value:"");
        json_object_put(registry);
        return ok;
    }
    if(!strcmp(a->key,"instructions-clear"))return add_text(q,"instructions","");
    if(!strcmp(a->key,"pin")||!strcmp(a->key,"unpin")||!strcmp(a->key,"unpin-all")){
        if(a->sha){
            cli_ws_args preview={.action=CLI_WS_FILE,.id=a->id,.value=a->value};
            Json *doc=json_object_new_object();
            int ok=cli_ws_files(h,&preview,doc)&&text_is(field(doc,"sha256"),a->sha);
            json_object_put(doc);
            if(!ok)return h->code==69?0:cli_ws_stale(h);
        }
        return cli_ws_changed_context(q,field(p,"context"),a);
    }
    return add_text(q,a->key,a->value);
}

/* 项目版本不会随归档、增删聊天或修改草稿递增。把实际受影响的聊天和
 * 各自绑定纳入预览，删除前还需核对同长度替换的正文和草稿。 */
static int cli_ws_history(cli_ws_host *h,const char *id,Json *plan,Json **source){
    Json *messages=cli_ws_get(h,"chat.messages","chat",id);
    char hash[65];
    int ok=json_object_is_type(messages,json_type_array)&&cli_ws_digest(messages,hash)&&
        add_text(plan,"history",hash);
    if(ok&&source)*source=json_object_get(messages);
    json_object_put(messages);
    return ok;
}
static int cli_ws_cleanup(cli_ws_host *h,const char *id,Json *plan){
    if(!cli_ws_history(h,id,plan,NULL))return 0;
    Json *draft=cli_ws_get(h,"chats.draft","id",id);
    char hash[65];
    int ok=cli_ws_text(draft,"draft")&&cli_ws_digest(draft,hash)&&add_text(plan,"draftVersion",hash);
    json_object_put(draft);
    if(!ok)return 0;
    Json *summary=cli_ws_get(h,"chats.cleanup.preview","id",id);
    static const char *const keys[]={"messages","memories","preservable","exclusiveBytes",NULL};
    for(int i=0;ok&&keys[i];i++)ok=cli_ws_number(field(summary,keys[i]),0);
    if(ok)ok=add_value(plan,"cleanup",public_row(summary,keys));
    json_object_put(summary);
    return ok;
}
/* 列表的 active 位不能辨别待决工具、未结束的执行或未结算的外部效果。
 * 在非归档会话复用同一只读空闲判断，归档会话由工作区预览和删除服务复核。 */
static int cli_ws_idle(cli_ws_host *h,const cli_ws_args *a,const char *id,Json *row,Json *binding){
    int archived=json_object_get_boolean(field(row,"archived"));
    Json *q=NULL,*preview=NULL;
    if(archived){
        const char *path=cli_ws_text(binding,"path"),*project=cli_ws_text(binding,"project");
        Json *fallback=NULL;
        /* 旧目录失效也不跳过待决检查。只用本次选定的新目录或所属项目
         * 仍有效的目录做只读预览，绝不将预览目录当作已保存的聊天绑定。 */
        if(!*project)path="";
        else if(!available(binding)){
            if(a->action==CLI_WS_REBIND||a->action==CLI_WS_BIND)path=a->value;
            else{
                fallback=cli_ws_project(h,a->action==CLI_WS_MOVE&&a->value?a->value:project,-1);
                path=available(fallback)?cli_ws_text(fallback,"path"):NULL;
            }
            if(!path||!project_path(h->target,path)){
                json_object_put(fallback);
                return cli_ws_fail(h,1,CLI_ORIGINAL_notice_rebind_the_missing_archived_18a140f5);
            }
        }
        q=cli_ws_request("chats.workspace.preview","chat",id);
        if(add_text(q,"path",path))preview=cli_ws_read(h,q);
        json_object_put(fallback);
    }else{
        q=cli_ws_request("chats.draft","id",id);
        if(add_value(q,"checkSave",json_object_new_boolean(1)))preview=cli_ws_read(h,q);
    }
    Json *ready=field(preview,archived?"canApply":"canSave");
    int ok=json_object_is_type(ready,json_type_boolean)&&json_object_get_boolean(ready);
    json_object_put(q);json_object_put(preview);
    if(!ok&&h->code!=69)cli_ws_fail(h,1,CLI_ORIGINAL_notice_finish_pending_chat_turns_3444db62);
    return ok;
}
static int cli_ws_member(cli_ws_host *h,const cli_ws_args *a,Json *row,Json *entry){
    const char *id=desktop_id_value(field(row,"id"));
#ifdef __APPLE__
    if(id&&(a->action==CLI_WS_DROP||a->action==CLI_WS_BATCH)){
        /* 已归档子集也要检查未结算的工具与授权。此检查只收紧原门槛，保留下方所有复核。 */
        Json *q=cli_ws_request("chats.cleanup.preview","id",id),*review=NULL;
        if(add_value(q,"review",json_object_new_boolean(1)))review=cli_ws_read(h,q);
        const char *stamp=cli_ws_text(review,"review");
        int ready=stamp&&strlen(stamp)==64&&json_object_is_type(field(review,"canDelete"),json_type_boolean)&&
            json_object_get_boolean(field(review,"canDelete"))&&add_text(entry,"cleanupReview",stamp);
        int stopped=json_object_get_boolean(field(review,"stoppedSchedule"));
        json_object_put(q);json_object_put(review);
        if(!ready)return h->code==69?0:cli_ws_fail(h,1,stopped?
            CLI_ORIGINAL_notice_stopped_schedule_review_this_c0ed8938:
            CLI_ORIGINAL_notice_finish_pending_chat_turns_3444db62);
    }
#endif
    if(!id||!json_object_is_type(field(row,"active"),json_type_boolean)||json_object_get_boolean(field(row,"active")))
        return cli_ws_fail(h,1,CLI_ORIGINAL_notice_finish_pending_chat_turns_3444db62);
    Json *binding=cli_ws_binding(h,id),*mode=cli_ws_get(h,"permissions.get","chat",id);
    static const char *const modes[]={"request","agent","full-access",NULL};
    int ok=binding&&json_object_is_type(field(row,"archived"),json_type_boolean)&&
        json_object_equal(field(binding,"project"),field(row,"project"))&&known_value(field(mode,"mode"),modes)&&
        cli_ws_idle(h,a,id,row,binding)&&
        add_value(entry,"chat",cli_ws_chat_summary(row))&&add_value(entry,"binding",json_object_get(binding))&&
        copy_field(entry,"mode",mode);
    json_object_put(binding);json_object_put(mode);
    return ok;
}
static int cli_ws_members(cli_ws_host *h,const cli_ws_args *a,Json *p,Json *plan){
    Json *members=json_object_new_object();
    if(!add_value(plan,"members",members))return 0;
    int64_t pos=0,visible=0;
    int more=0;
    do{
        Json *rows=cli_ws_page(h,&pos,&more);
        if(!rows)return 0;
        int ok=1;
        for(size_t i=0;ok&&i<json_object_array_length(rows);i++){
            Json *row=json_object_array_get_idx(rows,i);
            if(!text_is(field(row,"project"),a->id))continue;
            const char *id=desktop_id_value(field(row,"id"));
            Json *entry=json_object_new_object();
            ok=id&&!field(members,id)&&entry&&cli_ws_member(h,a,row,entry)&&
                json_object_equal(field(field(entry,"binding"),"projectRevision"),field(p,"revision"))&&
                add_value(members,id,json_object_get(entry));
            json_object_put(entry);
            if(!json_object_get_boolean(field(row,"archived")))visible++;
        }
        json_object_put(rows);
        if(!ok)return 0;
    }while(more);
    if(visible!=json_object_get_int64(field(p,"chatCount")))return cli_ws_stale(h);
    /* 先排除任一成员的未完成操作，再统计所有聊天的删除范围。 */
    if(a->action==CLI_WS_DELETE){
        json_object_object_foreach(members,id,entry){
            if(!cli_ws_cleanup(h,id,entry))return 0;
        }
    }
    return 1;
}
static int cli_ws_project_plan(cli_ws_host *h,const cli_ws_args *a,Json *plan,Json *q){
    Json *p=cli_ws_project(h,a->id,a->revision);
    if(!p||!add_value(plan,"project",p))return 0;
    if(a->action==CLI_WS_EXPAND)return add_text(q,"op","projects.expanded")&&add_text(q,"id",a->id)&&
        add_value(q,"value",json_object_new_boolean(cli_ws_bool(a->value)));
    if(!cli_ws_members(h,a,p,plan))return 0;
    if(a->action==CLI_WS_SET||a->action==CLI_WS_REBIND)return cli_ws_settings(h,a,p,plan,q);
    return add_text(q,"op","projects.remove")&&copy_field(q,"id",p)&&copy_field(q,"revision",p)&&
        add_text(q,"mode",a->action==CLI_WS_DELETE?"delete":a->value);
}
static int cli_ws_edit_plan(cli_ws_host *h,const cli_ws_args *a,Json *plan,Json *q){
    Json *b=field(plan,"binding"),*messages=NULL,*latest=NULL;
    const char *path=cli_ws_text(b,"path");
    if(*path&&!available(b))return 0;
    /* 独立绑定的目录可能恰好属于另一项目。沿用服务内的父归属校验，
     * 生成分支后再次比对原绑定，禁止按路径推断项目。 */
    if(!cli_ws_history(h,a->id,plan,&messages))return 0;
    for(size_t i=json_object_array_length(messages);i;i--){
        Json *item=json_object_array_get_idx(messages,i-1);
        if(text_is(field(item,"role"),"user")){latest=item;break;}
    }
    const char *content=cli_ws_text(latest,"content");
    char hash[65];
    int ok=content&&strlen(content)<=65536&&content[strspn(content," \t\n\r")]&&
        !field(latest,"source")&&cli_ws_number(field(latest,"sequence"),0);
    if(ok){
        dc_sha256(content,strlen(content),hash);
        ok=text_is(field(latest,"sourceHash"),hash)&&add_text(q,"op","chat.editLatest")&&
            add_text(q,"chat",a->id)&&add_text(q,"child",a->value)&&copy_field(q,"sequence",latest)&&
            copy_field(q,"sourceHash",latest);
    }
    json_object_put(messages);
    return ok;
}

#ifdef __APPLE__
/* 只接受最后一条用户输入对应的整批终止回执。历史列表按决策时间倒序，
 * 不能从旧回执借用一次停止状态，也不能用同一回执顶替同批的另一条。 */
static int cli_ws_stopped_receipts(Json *messages,Json *rows,Json *plan){
    if(!json_object_is_type(messages,json_type_array)||!json_object_is_type(rows,json_type_array))return 0;
    Json *message=NULL;
    for(size_t n=json_object_array_length(messages);n>0;n--){
        Json *row=json_object_array_get_idx(messages,n-1);
        if(text_is(field(row,"role"),"user")){message=row;break;}
    }
    Json *source=field(message,"source"),*occurrences=field(source,"occurrences"),*seq=field(message,"sequence");
    if(!text_is(field(source,"kind"),"schedule")||!cli_ws_number(seq,0)||
       !json_object_is_type(occurrences,json_type_array))return 0;
    size_t count=json_object_array_length(occurrences),length=json_object_array_length(rows);
    if(!count||count>length||length>64)return 0;
    Json *first=json_object_array_get_idx(rows,0),*receipts=json_object_new_object();
    static const char *const terminal[]={"failed","stopped","interrupted",NULL};
    int ok=receipts&&desktop_id_value(field(first,"run"))&&known_value(field(first,"state"),terminal)&&
        cli_ws_number(field(first,"decisionMs"),1);
    for(size_t i=0;ok&&i<length;i++){
        Json *row=json_object_array_get_idx(rows,i);
        int same=json_object_equal(field(row,"run"),field(first,"run"));
        if(i>=count){ok=!same;continue;}
        const char *id=desktop_id_value(field(row,"id"));
        ok=same&&id&&!field(receipts,id)&&json_object_equal(field(row,"sourceSequence"),seq)&&
            json_object_equal(field(row,"state"),field(first,"state"))&&
            json_object_equal(field(row,"decisionMs"),field(first,"decisionMs"))&&
            cli_ws_number(field(row,"revision"),1)&&cli_ws_number(field(row,"occurrenceMs"),1)&&
            add_value(receipts,id,json_object_get(row));
    }
    for(size_t i=0;ok&&i<count;i++){
        Json *item=json_object_array_get_idx(occurrences,i);
        const char *id=desktop_id_value(field(item,"id"));
        Json *row=id?field(receipts,id):NULL;
        ok=row&&json_object_equal(field(row,"revision"),field(item,"revision"))&&
            json_object_equal(field(row,"occurrenceMs"),field(item,"scheduledAtMs"));
        if(ok)json_object_object_del(receipts,id);
    }
    json_object_put(receipts);
    if(!ok)return 0;
    /* 保存核对所需的终止来源，不将聊天正文、路径或草稿放入公开回执。 */
    return copy_field(plan,"run",first)&&copy_field(plan,"state",first)&&copy_field(plan,"sourceSequence",first)&&
        copy_field(plan,"decisionMs",first)&&copy_field(plan,"occurrences",source);
}
static int cli_ws_stopped_plan(cli_ws_host *h,const cli_ws_args *a,Json *plan,Json *request){
    if(!cli_ws_grants_idle(h))return h->code==69?0:cli_ws_fail(h,1,CLI_ORIGINAL_notice_resolve_outstanding_grants_before_3422edfa);
    Json *q=cli_ws_request("chats.cleanup.preview","id",a->id),*view=NULL;
    if(add_value(q,"review",json_object_new_boolean(1)))view=cli_ws_read(h,q);
    json_object_put(q);
    const char *stamp=cli_ws_text(view,"review");
    int stopped=cli_ws_hash(stamp)&&json_object_is_type(field(view,"canDelete"),json_type_boolean)&&
        !json_object_get_boolean(field(view,"canDelete"))&&json_object_is_type(field(view,"stoppedSchedule"),json_type_boolean)&&
        json_object_get_boolean(field(view,"stoppedSchedule"))&&add_text(plan,"cleanupReview",stamp);
    json_object_put(view);
    if(!stopped)return h->code==69?0:cli_ws_fail(h,1,CLI_ORIGINAL_notice_select_one_stopped_scheduled_247dcef9);
    Json *row=cli_ws_get(h,"chats.summary","id",a->id);
    /* 调度历史只允许非归档根聊天。不得由删除命令代用户解除归档。 */
    if(json_object_get_boolean(field(row,"archived"))){
        json_object_put(row);
        return cli_ws_fail(h,1,CLI_ORIGINAL_notice_use_session_unarchive_explicitly_eb5534f1);
    }
    Json *binding=cli_ws_binding(h,a->id);
    Json *mode=cli_ws_get(h,"permissions.get","chat",a->id),*messages=cli_ws_get(h,"chat.messages","chat",a->id);
    Json *history=cli_ws_get(h,"schedule.history","chat",a->id);
    char source_hash[65];
    static const char *const modes[]={"request","agent","full-access",NULL};
    int ok=text_is(field(row,"id"),a->id)&&binding&&json_object_equal(field(binding,"project"),field(row,"project"))&&
        (available(binding)||(!*cli_ws_text(binding,"path")&&!*cli_ws_text(binding,"project")))&&
        known_value(field(mode,"mode"),modes)&&copy_field(plan,"mode",mode)&&add_value(plan,"chat",cli_ws_chat_summary(row))&&
        add_value(plan,"binding",json_object_get(binding))&&cli_ws_stopped_receipts(messages,field(history,"items"),plan)&&
        cli_ws_digest(messages,source_hash)&&cli_ws_cleanup(h,a->id,plan)&&text_is(field(plan,"history"),source_hash)&&
        add_text(request,"chat",a->id)&&add_text(request,"mode",a->value);
    json_object_put(history);json_object_put(messages);json_object_put(mode);json_object_put(binding);json_object_put(row);
    return ok;
}
#endif
static int cli_ws_session_plan(cli_ws_host *h,const cli_ws_args *a,Json *plan,Json *q){
#ifdef __APPLE__
    if(a->action==CLI_WS_STOPPED)return cli_ws_stopped_plan(h,a,plan,q);
#endif
    Json *row=cli_ws_get(h,"chats.summary","id",a->id);
    int ok=text_is(field(row,"id"),a->id)&&cli_ws_member(h,a,row,plan);
    json_object_put(row);
    if(!ok)return 0;
    Json *b=field(plan,"binding");
    const char *path=cli_ws_text(b,"path"),*project=cli_ws_text(b,"project");
    if(a->action==CLI_WS_DROP)return cli_ws_cleanup(h,a->id,plan)&&add_text(q,"chat",a->id)&&add_text(q,"mode",a->value);
    if(a->action==CLI_WS_EDIT)return cli_ws_edit_plan(h,a,plan,q);
    if(a->action==CLI_WS_MOVE){
        if(a->value){
            Json *p=cli_ws_project(h,a->value,a->revision);
            if(!p||!add_value(plan,"target",p))return 0;
            path=cli_ws_text(p,"path");
            if(!cli_ws_directory(h,path,p,NULL))return 0;
        }else if(!*project)return 0;
        if(!add_text(q,"op","chats.update")||!add_text(q,"id",a->id)||!add_text(q,"field","project")||
           !add_text(q,"value",a->value?a->value:""))return 0;
        if(!a->value&&!available(b))return cli_ws_history(h,a->id,plan,NULL);
    }else if(a->action==CLI_WS_CLEAR){
        if(*project||!*path)return cli_ws_fail(h,1,CLI_ORIGINAL_notice_detach_the_chat_from_7242e58b);
        path="";
    }else{
        path=a->value;
        if(!cli_ws_directory(h,path,NULL,NULL))return 0;
    }
    Json *request=cli_ws_request("chats.workspace.preview","chat",a->id),*review=NULL;
    if(add_text(request,"path",path))review=cli_ws_read(h,request);
    json_object_put(request);
    if(!review||!add_value(plan,"review",review))return 0;
    if(!json_object_is_type(field(review,"canApply"),json_type_boolean)||!json_object_get_boolean(field(review,"canApply"))||
       !text_is(field(review,"chat"),a->id)||!text_is(field(review,"path"),path)||
       !text_is(field(review,"project"),project)||!cli_ws_number(field(review,"messageCount"),0)||
       !cli_ws_hash(cli_ws_text(review,"historyHash"))||!json_object_equal(field(b,"revision"),field(review,"bindingRevision"))||
       !json_object_equal(field(b,"projectRevision"),field(review,"projectRevision"))||
       !json_object_equal(field(b,"path"),field(review,"currentPath"))||
       !json_object_equal(field(b,"device"),field(review,"currentDevice"))||
       !json_object_equal(field(b,"inode"),field(review,"currentInode")))return 0;
    if(a->action==CLI_WS_MOVE){
        Json *source=a->value?field(plan,"target"):b;
        return json_object_equal(field(source,"device"),field(review,"device"))&&
               json_object_equal(field(source,"inode"),field(review,"inode"));
    }
    static const char *const keep[]={"chat","path","device","inode","project","bindingRevision","projectRevision","historyHash",NULL};
    if(!add_text(q,"op","chats.workspace.apply"))return 0;
    for(int i=0;keep[i];i++)if(!copy_field(q,keep[i],review))return 0;
    return 1;
}
/* 在终端确认前只读遍历全部页。不可确认空闲的聊天只计入保护范围，
 * 不能因另一个聊天可删除而跳过本聊天的状态检查。 */
static int cli_ws_batch_plan(cli_ws_host *h,const cli_ws_args *a,Json *plan){
    Json *members=json_object_new_object();
    if(!add_value(plan,"members",members))return 0;
    int64_t offset=0,eligible=0,archived=0;
    int more=0;
    do{
        Json *rows=cli_ws_page(h,&offset,&more);
        if(!rows)return 0;
        int ok=1;
        for(size_t i=0;ok&&i<json_object_array_length(rows);i++){
            Json *row=json_object_array_get_idx(rows,i);
            const char *id=desktop_id_value(field(row,"id"));
            Json *entry=json_object_new_object();
            ok=id&&!field(members,id)&&add_value(entry,"summary",cli_ws_chat_summary(row));
            if(ok){
                if(json_object_get_boolean(field(row,"archived")))archived++;
                cli_ws_host probe=*h;
                int idle=cli_ws_member(&probe,a,row,entry);
                if(probe.code==69)ok=cli_ws_stale(h);
                else if(idle){
                    ok=cli_ws_cleanup(h,id,entry);
                    if(ok)eligible++;
                }
                if(ok)ok=add_value(members,id,json_object_get(entry));
            }
            json_object_put(entry);
        }
        json_object_put(rows);
        if(!ok)return 0;
    }while(more);
    if(!offset)return cli_ws_fail(h,1,CLI_ORIGINAL_notice_chats_review_f0c63fe1);
    return add_value(plan,"sessions",json_object_new_int64(offset))&&
        add_value(plan,"archived",json_object_new_int64(archived))&&
        add_value(plan,"eligible",json_object_new_int64(eligible))&&
        add_value(plan,"protected",json_object_new_int64(offset-eligible));
}

static Json *cli_ws_plan(cli_ws_host *h,const cli_ws_args *a,const char *cmd){
    Json *plan=json_object_new_object(),*q=json_object_new_object();
    if(!add_value(plan,"request",q)||!add_text(plan,"command",cmd)||!copy_field(plan,"id",h->identity)||
       !copy_field(plan,"epoch",h->identity)||!copy_field(plan,"directory",h->identity)||
       (a->key&&!add_text(plan,"field",a->key))||
       !(a->action==CLI_WS_BATCH?cli_ws_batch_plan(h,a,plan):
         a->action<=CLI_WS_DELETE?cli_ws_project_plan(h,a,plan,q):cli_ws_session_plan(h,a,plan,q))){
        json_object_put(plan);
        return NULL;
    }
    return plan;
}
static int cli_ws_review(const cli_ws_args *a,Json *plan,const char *digest,Json *out){
    Json *p=field(plan,"project"),*q=field(plan,"request"),*b=field(plan,"binding");
    if(a->action==CLI_WS_BATCH)return add_text(out,"digest",digest)&&copy_field(out,"command",plan)&&
        copy_field(out,"sessions",plan)&&copy_field(out,"archived",plan)&&
        copy_field(out,"eligible",plan)&&copy_field(out,"protected",plan);
    if(!add_text(out,"digest",digest)||!copy_field(out,"command",plan)||!add_text(out,p?"id":"chat",a->id))return 0;
    if(p){
        Json *members=field(plan,"members");
        int archived=0,higher=0,follow=0;
        int64_t messages=0,memories=0;
        json_object_object_foreach(members,id,member){
            (void)id;
            if(json_object_get_boolean(field(field(member,"chat"),"archived")))archived++;
            if(!text_is(field(member,"mode"),"request"))higher++;
            if(a->action==CLI_WS_DELETE){
                Json *cleanup=field(member,"cleanup");
                int64_t count=json_object_get_int64(field(cleanup,"messages"));
                int64_t linked=json_object_get_int64(field(cleanup,"memories"));
                if(count>INT64_MAX-messages||linked>INT64_MAX-memories)return 0;
                messages+=count;
                memories+=linked;
            }
            Json *binding=field(member,"binding");
            if(a->action==CLI_WS_REBIND&&json_object_equal(field(binding,"device"),field(plan,"device"))&&
               json_object_equal(field(binding,"inode"),field(plan,"inode")))follow++;
        }
        if(!copy_field(out,"revision",p)||!copy_field(out,"policy",p)||
           !add_value(out,"sessions",json_object_new_int(json_object_object_length(members)))||
           !add_value(out,"archived",json_object_new_int(archived))||
           !add_value(out,"elevatedSessions",json_object_new_int(higher)))return 0;
        if(a->action==CLI_WS_REBIND)return add_value(out,"relocated",json_object_new_int(follow));
        if(a->action==CLI_WS_DELETE)return copy_field(out,"mode",q)&&
            add_value(out,"messages",json_object_new_int64(messages))&&add_value(out,"memories",json_object_new_int64(memories));
        if(a->action==CLI_WS_REMOVE)return copy_field(out,"mode",q);
        return add_text(out,"field",a->key)&&
            add_value(out,"instructionBytes",json_object_new_int(json_object_get_string_len(field(q,"instructions"))))&&
            add_value(out,"referenceCount",json_object_new_int64((int64_t)json_object_array_length(field(q,"context"))))&&
            add_text(out,"newPolicy",cli_ws_text(q,"policy"))&&copy_field(out,"model",q);
    }
    if(!copy_field(out,"mode",plan)||!copy_field(out,"project",b)||!copy_field(out,"projectRevision",b)||
       !add_value(out,"bindingRevision",json_object_get(field(b,"revision"))))return 0;
    if(a->action==CLI_WS_EDIT)return copy_field(out,"sequence",q)&&copy_field(out,"child",q);
#ifdef __APPLE__
    if(a->action==CLI_WS_STOPPED)return add_value(out,"stoppedSchedule",json_object_new_boolean(1))&&
        copy_field(out,"state",plan)&&copy_field(out,"sourceSequence",plan)&&copy_field(out,"decisionMs",plan)&&
        copy_field(out,"cleanup",plan)&&add_text(out,"memories",a->value);
#endif
    if(a->action==CLI_WS_DROP)return copy_field(out,"cleanup",plan)&&add_text(out,"memories",a->value);
    if(a->action==CLI_WS_MOVE&&!add_text(out,"target",a->value?a->value:""))return 0;
    return !field(plan,"review")||copy_field(out,"messageCount",field(plan,"review"));
}
static void cli_ws_print_path(const char *label,const char *path){
    fputs(label,stderr);
    print_review_arguments(path&&*path?path:"(none)");
}
static int cli_ws_confirm(const cli_ws_args *a,Json *plan,Json *review){
    Json *p=field(plan,"project"),*b=field(plan,"binding");
    if(a->action==CLI_WS_BATCH){
        fprintf(stderr,CLI_UI(label_identity_lld_chats_including_2991b7d3),
            cli_ws_text(plan,"id"),(long long)json_object_get_int64(field(plan,"sessions")),
            (long long)json_object_get_int64(field(plan,"archived")),
            (long long)json_object_get_int64(field(plan,"protected")));
        if(ferror(stderr)||!apply_confirmed())return 0;
        fprintf(stderr,CLI_UI(label_permanently_delete_lld_reviewed_03763cf4),
            (long long)json_object_get_int64(field(plan,"eligible")));
        return !ferror(stderr)&&apply_confirmed()&&!ferror(stderr);
    }
    fprintf(stderr,CLI_UI(label_identity_e8b95dd3),cli_ws_text(plan,"id"),cli_ws_text(plan,"command"),a->id);
#ifdef __APPLE__
    if(a->action==CLI_WS_STOPPED){
        Json *summary=field(plan,"cleanup");
        fprintf(stderr,CLI_UI(label_chat_permissions_scheduled_run_0ddfa28c),
            cli_ws_text(plan,"mode"),cli_ws_text(plan,"run"),cli_ws_text(plan,"state"),
            (long long)json_object_get_int64(field(plan,"sourceSequence")));
        if(ferror(stderr)||!apply_confirmed())return 0;
        fprintf(stderr,CLI_UI(label_project_files_and_prior_e2856287),
            (long long)json_object_get_int64(field(summary,"memories")));
        if(!strcmp(a->value,"keep-memories"))fprintf(stderr,CLI_UI(label_keep_lld_eligible_memories_77d83a4d),
            (long long)json_object_get_int64(field(summary,"preservable")));
        else fputs(CLI_UI(label_delete_linked_memories_e8042214),stderr);
        fprintf(stderr,CLI_UI(label_permanently_delete_chat_lld_b3262295),
            a->id,(long long)json_object_get_int64(field(summary,"messages")));
        return !ferror(stderr)&&apply_confirmed()&&!ferror(stderr);
    }
#endif
    if(p){
        print_review_arguments(cli_ws_text(p,"name"));
        cli_ws_print_path(CLI_UI(label_current_project_folder_48d95e9f),cli_ws_text(p,"path"));
        fprintf(stderr,CLI_UI(label_policy_chats_archived_with_369e1e13),
            cli_ws_text(p,"policy"),json_object_get_int(field(review,"sessions")),
            json_object_get_int(field(review,"archived")),json_object_get_int(field(review,"elevatedSessions")));
        if(a->action==CLI_WS_DELETE)fprintf(stderr,
            CLI_UI(label_permanently_delete_project_all_13db703a),
            (long long)json_object_get_int64(field(review,"messages")),(long long)json_object_get_int64(field(review,"memories")));
        else if(a->action==CLI_WS_REMOVE)fprintf(stderr,
            CLI_UI(label_remove_this_project_and_aa3d3d98),a->value);
        else if(a->action==CLI_WS_REBIND){
            cli_ws_print_path(CLI_UI(label_new_default_folder_02a280e8),a->value);
            fprintf(stderr,CLI_UI(label_relink_chats_the_same_cba9cfa4),json_object_get_int(field(review,"relocated")));
        }else{
            fprintf(stderr,CLI_UI(label_apply_fb6a9d6f),a->key);
            if(a->input)fprintf(stderr,CLI_UI(label_bytes_28407717),json_object_get_int(field(review,"instructionBytes")));
            else if(a->value)cli_ws_print_path(" ",a->value);
            if(a->sha)fprintf(stderr,CLI_UI(label_0c6ac4ff),a->sha);
            fputs(CLI_UI(label_for_future_turns_under_04252492),stderr);
        }
    }else{
        fprintf(stderr,CLI_UI(label_chat_permissions_c403ffa9),cli_ws_text(plan,"mode"));
        if(a->action==CLI_WS_DROP){
            Json *summary=field(plan,"cleanup");
            fprintf(stderr,CLI_UI(label_permanently_delete_this_chat_8e05ff4d),
                (long long)json_object_get_int64(field(summary,"messages")),(long long)json_object_get_int64(field(summary,"memories")));
            if(!strcmp(a->value,"keep-memories"))fprintf(stderr,CLI_UI(label_retain_only_lld_eligible_2535e67e),
                (long long)json_object_get_int64(field(summary,"preservable")));
            else fputs(CLI_UI(label_delete_linked_memories_659679c1),stderr);
        }else if(a->action==CLI_WS_EDIT)fprintf(stderr,CLI_UI(label_fork_into_with_the_60d5614a),a->value);
        else{
            cli_ws_print_path(CLI_UI(label_current_folder_927afb72),cli_ws_text(b,"path"));
            if(a->action==CLI_WS_MOVE&&!a->value)fputs(CLI_UI(label_detach_from_the_project_dbb66287),stderr);
            else{
                cli_ws_print_path(CLI_UI(label_new_folder),cli_ws_text(field(plan,"review"),"path"));
                if(a->action==CLI_WS_MOVE)fprintf(stderr,CLI_UI(label_move_project_policy_b16e11c0),a->value,cli_ws_text(field(plan,"target"),"policy"));
                else fputs(CLI_UI(label_change_this_workspace_keeping_50505363),stderr);
            }
        }
    }
    if(!a->input)return !ferror(stderr)&&apply_confirmed()&&!ferror(stderr);
    /* 指令通过管道读到 EOF，不能把正文最后一行当作同意，也不打开其他终端。
     * 仅向显示了本次操作的可读写终端取回答。 */
    char answer[16];
    fputs(" [y/N] ",stderr);
    if(fflush(stderr)||ferror(stderr))return 0;
    ssize_t length=read(STDERR_FILENO,answer,sizeof answer);
    return (length==2&&!memcmp(answer,"y\n",2))||(length==4&&!memcmp(answer,"yes\n",4));
}

static int cli_ws_absent(cli_ws_host *h,const char *id){
    Json *q=cli_ws_request("chats.summary","id",id);
    const char *wire=q?json_object_to_json_string_ext(q,JSON_C_TO_STRING_PLAIN):NULL;
    Json *response=wire?desktop_response(dc_read_identity_view(cli_ws_text(h->identity,"directory"),h->target->expected,wire)):NULL;
    int ok=json_object_is_type(field(response,"ok"),json_type_boolean)&&!json_object_get_boolean(field(response,"ok"))&&
        text_is(field(response,"error"),"chat_not_found");
    json_object_put(response);json_object_put(q);
    return ok;
}
static int cli_ws_same_directory(Json *left,Json *right){
    return left&&right&&json_object_equal(field(left,"path"),field(right,"path"))&&
        json_object_equal(field(left,"device"),field(right,"device"))&&json_object_equal(field(left,"inode"),field(right,"inode"));
}
static int cli_ws_check_members(cli_ws_host *h,const cli_ws_args *a,Json *plan,Json *result){
    Json *members=field(plan,"members"),*deleted=field(result,"deletedChats");
    if(a->action==CLI_WS_DELETE){
        if(!json_object_is_type(deleted,json_type_array)||
           json_object_array_length(deleted)!=(size_t)json_object_object_length(members))return 0;
        for(size_t i=0;i<json_object_array_length(deleted);i++){
            const char *key=desktop_id_value(json_object_array_get_idx(deleted,i));
            if(!key||!field(members,key)||field(field(members,key),"seen")||
               !add_value(field(members,key),"seen",json_object_new_boolean(1)))return 0;
        }
    }
    json_object_object_foreach(members,id,entry){
        if(a->action==CLI_WS_DELETE){
            if(!cli_ws_absent(h,id))return 0;
            continue;
        }
        Json *before=field(entry,"binding"),*actual=cli_ws_binding(h,id);
        int relocated=a->action==CLI_WS_REBIND&&json_object_equal(field(before,"device"),field(plan,"device"))&&
            json_object_equal(field(before,"inode"),field(plan,"inode"));
        int64_t rev=json_object_get_int64(field(before,"revision"));
        int ok=actual&&(!relocated||rev<INT64_MAX)&&json_object_get_int64(field(actual,"revision"))==rev+relocated&&
            text_is(field(actual,"project"),a->action==CLI_WS_REMOVE?"":a->id)&&
            (relocated?(available(actual)&&text_is(field(actual,"path"),a->value)&&
                        json_object_equal(field(actual,"device"),field(plan,"device"))&&
                        json_object_equal(field(actual,"inode"),field(plan,"inode"))):cli_ws_same_directory(actual,before));
        if(ok&&a->action==CLI_WS_REMOVE){
            Json *row=cli_ws_get(h,"chats.summary","id",id);
            int archived=!strcmp(a->value,"archive")||json_object_get_boolean(field(field(entry,"chat"),"archived"));
            ok=text_is(field(row,"project"),"")&&json_object_is_type(field(row,"archived"),json_type_boolean)&&
                json_object_get_boolean(field(row,"archived"))==archived;
            json_object_put(row);
        }
        json_object_put(actual);
        if(!ok)return 0;
    }
    return 1;
}
static int cli_ws_saved_project(cli_ws_host *h,const cli_ws_args *a,Json *plan,Json *result,Json *out){
    Json *old=field(plan,"project"),*q=field(plan,"request");
    if(!add_text(out,"id",a->id))return 0;
    if(a->action==CLI_WS_DELETE||a->action==CLI_WS_REMOVE){
        Json *list=cli_ws_get(h,"projects.list",NULL,NULL);
        int ok=json_object_is_type(list,json_type_array)&&!row_by_id(list,a->id);
        json_object_put(list);
        return ok&&cli_ws_check_members(h,a,plan,result)&&copy_field(out,"mode",q)&&
            add_value(out,"sessions",json_object_new_int(json_object_object_length(field(plan,"members"))))&&
            add_value(out,"removed",json_object_new_boolean(1));
    }
    Json *current=cli_ws_project(h,a->id,-1);
    if(!current)return 0;
    int64_t next=a->revision+(a->action!=CLI_WS_EXPAND);
    int ok=json_object_get_int64(field(current,"revision"))==next;
    if(a->action==CLI_WS_EXPAND){
        ok=ok&&json_object_equal(field(current,"expanded"),field(q,"value"))&&copy_field(out,"expanded",current);
    }else{
        const char *const changed[]={"id","path","model","name","policy","instructions","context",NULL};
        ok=ok&&available(current)&&json_object_equal(result,current)&&
            json_object_equal(field(current,"expanded"),field(old,"expanded"))&&
            json_object_equal(field(current,"bookmark"),field(a->action==CLI_WS_REBIND?q:old,"bookmark"));
        for(int i=0;ok&&changed[i];i++)ok=json_object_equal(field(current,changed[i]),field(q,changed[i]));
        if(ok&&a->action==CLI_WS_REBIND)ok=json_object_equal(field(current,"device"),field(plan,"device"))&&
            json_object_equal(field(current,"inode"),field(plan,"inode"))&&cli_ws_check_members(h,a,plan,result);
        if(ok&&a->action==CLI_WS_SET)ok=cli_ws_same_directory(old,current)&&add_text(out,"field",a->key);
    }
    if(ok)ok=copy_field(out,"revision",current);
    json_object_put(current);
    return ok;
}
static int cli_ws_saved_session(cli_ws_host *h,const cli_ws_args *a,Json *plan,Json *result,Json *out){
    Json *before=field(plan,"binding"),*q=field(plan,"request");
    if(!add_text(out,"chat",a->id))return 0;
    if(a->action==CLI_WS_DROP)return cli_ws_absent(h,a->id)&&add_value(out,"deleted",json_object_new_boolean(1))&&
        add_text(out,"memories",a->value);
    int forked=a->action==CLI_WS_EDIT,move=a->action==CLI_WS_MOVE;
    const char *id=forked?a->value:a->id;
    Json *after=cli_ws_binding(h,id),*mode=cli_ws_get(h,"permissions.get","chat",id);
    int ok=after&&known_value(field(mode,"mode"),(const char *const[]){"request","agent","full-access",NULL})&&
        (json_object_equal(field(mode,"mode"),field(plan,"mode"))||(forked&&text_is(field(mode,"mode"),"request")));
    if(ok&&forked){
        Json *draft=cli_ws_get(h,"chats.draft","id",id);
        const char *body=cli_ws_text(draft,"draft");
        char hash[65];
        if(body)dc_sha256(body,strlen(body),hash);
        ok=body&&text_is(field(q,"sourceHash"),hash)&&text_is(field(result,"id"),id)&&
            text_is(field(result,"parentId"),a->id)&&json_object_is_type(field(result,"through"),json_type_int)&&
            json_object_get_int64(field(result,"through"))==json_object_get_int64(field(q,"sequence"))-1&&
            cli_ws_same_directory(after,before)&&json_object_equal(field(before,"project"),field(after,"project"))&&
            add_text(out,"child",id)&&copy_field(out,"through",result)&&add_value(out,"sent",json_object_new_boolean(0));
        json_object_put(draft);
    }else if(ok){
        Json *expected=move?(a->value?field(plan,"target"):before):q;
        int64_t rev=json_object_get_int64(field(before,"revision"));
        int changed=!move||a->value;
        ok=(!changed||rev<INT64_MAX)&&json_object_get_int64(field(after,"revision"))==rev+changed&&
           cli_ws_same_directory(after,expected)&&
           text_is(field(after,"project"),move?(a->value?a->value:""):cli_ws_text(before,"project"))&&
           (move||json_object_equal(result,field(plan,"review")))&&
           (!changed||a->action==CLI_WS_CLEAR||available(after))&&
           (!move||!a->value||json_object_get_int64(field(after,"projectRevision"))==a->revision);
    }
    ok=ok&&copy_field(out,"project",after)&&copy_field(out,"revision",after)&&copy_field(out,"mode",mode)&&
        copy_field(out,"available",after);
    json_object_put(mode);json_object_put(after);
    return ok;
}
#ifndef __APPLE__
/* 只清理已确认消失的聊天对应的本机变更记录。目录不能跟随符号链接。 */
static int cli_ws_remove_changes(cli_ws_host *h,const char *id){
    int root=open(cli_ws_text(h->identity,"directory"),O_RDONLY|O_DIRECTORY|O_NOFOLLOW);
    if(root<0)return 0;
    int dir=openat(root,"changes",O_RDONLY|O_DIRECTORY|O_NOFOLLOW);
    int missing=errno==ENOENT;
    close(root);
    if(dir<0)return missing;
    char file[70];
    snprintf(file,sizeof file,"%s.json",id);
    int ok=unlinkat(dir,file,0)==0||errno==ENOENT;
    close(dir);
    return ok;
}

static int cli_ws_delete_reviewed(cli_ws_host *h,const char *id,int preserve,Json *entry){
    (void)entry;
    return dc_delete_chat_preserving_memories(h->store,id,preserve);
}
#endif
static int cli_ws_batch_commit(cli_ws_host *h,Json *plan,Json *out){
    int deleted=0,remaining=0,failed=0,unknown=0,cacheErrors=0;
    Json *members=field(plan,"members");
    json_object_object_foreach(members,id,entry){
        int eligible=field(entry,"cleanup")!=NULL;
#ifdef __APPLE__
        dc_chat_removal removal=eligible?dc_commit_reviewed_chat(h->store,h->target->expected,id,0,
            cli_ws_text(entry,"cleanupReview"),0):DC_CHAT_RETAINED;
        if(removal==DC_CHAT_REMOVAL_UNKNOWN){unknown++;continue;}
        if(removal==DC_CHAT_REMOVED||removal==DC_CHAT_CACHE_PENDING){
            deleted++;
            if(removal==DC_CHAT_CACHE_PENDING)cacheErrors++;
#else
        int removed=eligible&&cli_ws_delete_reviewed(h,id,0,entry);
        /* 逐笔事务可能部分提交。只有服务确认和明确的不存在回执同时成立才计为删除。 */
        if(removed&&cli_ws_absent(h,id)){
            deleted++;
            if(!cli_ws_remove_changes(h,id))cacheErrors++;
#endif
        }else{
            Json *row=cli_ws_get(h,"chats.summary","id",id);
            if(text_is(field(row,"id"),id)){
                remaining++;
                if(eligible)failed++;
            }else unknown++;
            json_object_put(row);
        }
    }
    return copy_field(out,"sessions",plan)&&copy_field(out,"protected",plan)&&
        add_value(out,"deleted",json_object_new_int(deleted))&&
        add_value(out,"remaining",json_object_new_int(remaining))&&
        add_value(out,"failed",json_object_new_int(failed))&&
        add_value(out,"unknown",json_object_new_int(unknown))&&
        add_value(out,"cacheErrors",json_object_new_int(cacheErrors))&&
        add_value(out,"complete",json_object_new_boolean(!remaining&&!unknown&&!cacheErrors));
}

static int cli_ws_commit(cli_ws_host *h,const cli_ws_args *a,Json *plan,Json *out){
    Json *request=field(plan,"request"),*response=NULL;
    if(!h->store||dc_identity_access_error(h->store,h->target->expected)||!same_identity(h->target,h->identity))
        return cli_ws_stale(h);
    h->error=CLI_ORIGINAL_notice_workspace_change_unconfirmed_chec_d64c599a;
    if(a->action==CLI_WS_BATCH)return cli_ws_batch_commit(h,plan,out);
#ifdef __APPLE__
    if(a->action==CLI_WS_STOPPED||a->action==CLI_WS_DROP){
        const char *stamp=cli_ws_text(plan,"cleanupReview");
        int stopped=a->action==CLI_WS_STOPPED;
        if(!cli_ws_hash(stamp))return 0;
        dc_chat_removal removal=dc_commit_reviewed_chat(h->store,h->target->expected,a->id,
            !strcmp(a->value,"keep-memories"),stamp,stopped);
        if(removal==DC_CHAT_RETAINED)return 0;
        h->error=CLI_ORIGINAL_notice_chat_deletion_committed_verificat_e910da01;
        if(removal!=DC_CHAT_REMOVED&&removal!=DC_CHAT_CACHE_PENDING)return 0;
        return add_text(out,"chat",a->id)&&add_text(out,"memories",a->value)&&
            (!stopped||add_value(out,"stoppedSchedule",json_object_new_boolean(1)))&&
            add_value(out,"deleted",json_object_new_boolean(1))&&add_value(out,"cacheCleared",json_object_new_boolean(removal==DC_CHAT_REMOVED));
    }
#else
    if(a->action==CLI_WS_DROP){
        if(!cli_ws_delete_reviewed(h,a->id,!strcmp(a->value,"keep-memories"),plan))return 0;
    }else
#endif
    {
        if(a->action==CLI_WS_DELETE&&!add_value(request,"confirmed",json_object_new_boolean(1)))return 0;
        const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
        if(!wire)return 0;
        response=desktop_response(dc_workspace_request(h->store,wire));
        if(!cli_ws_success(response)){
            Json *reason=field(response,"error");
            if(text_is(reason,"revision_conflict")||text_is(reason,"workspace_review_stale")||
               text_is(reason,"duplicate_name_or_directory_or_revision_conflict")||
               text_is(reason,"reference_version_conflict")||text_is(reason,"directory_identity_changed")||
               text_is(reason,"edit_source_changed")||text_is(reason,"native_fork_source_changed"))cli_ws_stale(h);
            json_object_put(response);
            return 0;
        }
    }
    /* 服务已提交。读回中断时只提示核查，不补发或补偿原操作。 */
    h->error=CLI_ORIGINAL_notice_workspace_change_committed_verifi_70e875d7;
    Json *result=field(response,"data");
    int ok=a->action<=CLI_WS_DELETE?cli_ws_saved_project(h,a,plan,result,out):cli_ws_saved_session(h,a,plan,result,out);
    json_object_put(response);
    return ok;
}

/* 升级记录属于当前身份。只展示系统生成的相对文件名，不读取备份正文或触发迁移。 */
static int cli_ws_migration(cli_ws_host *h,Json *out){
    Json *row=cli_ws_get(h,"chats.workspace.migration",NULL,NULL);
    if(!row)return 0;
    const char *backup=cli_ws_text(row,"backup");
    Json *kind=field(row,"kind"),*exists=field(row,"backupExists");
    int valid=backup&&cli_ws_number(field(row,"version"),1)&&cli_ws_number(field(row,"created"),0)&&
        cli_ws_number(field(row,"backupBytes"),0)&&json_object_is_type(exists,json_type_boolean);
    if(valid&&text_is(kind,"upgrade_backup")){
        const char *prefix="Backups/before-chat-workspaces-v1-";
        size_t n=strlen(prefix);
        valid=!strncmp(backup,prefix,n)&&strlen(backup)==n+13&&
            strspn(backup+n,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")==6&&
            !strcmp(backup+n+6,".sqlite")&&cli_ws_number(field(row,"backupBytes"),1);
    }else if(valid){
        valid=(text_is(kind,"initial_format")||text_is(kind,"prior_guard_record_missing"))&&
            !*backup&&!json_object_get_boolean(exists)&&!json_object_get_int64(field(row,"backupBytes"));
    }
    int ok=valid&&copy_field(out,"version",row)&&copy_field(out,"created",row)&&
        copy_field(out,"kind",row)&&copy_field(out,"backup",row)&&copy_field(out,"backupBytes",row)&&
        copy_field(out,"backupExists",row);
    json_object_put(row);
    if(!ok)return cli_ws_fail(h,1,CLI_ORIGINAL_notice_workspace_migration_record_unavai_bcc338af);
    return 1;
}

static Json *cli_workspace_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                                  int64_t revision,int from_stdin,int *code,const char **error){
    cli_ws_args a={.revision=revision,.input=from_stdin};
    *code=64;*error=CLI_ORIGINAL_notice_invalid_workspace_command_review_4eb39699;
    if(!cli_desktop_id(target->expected)||!cli_ws_parse(&a,cmd,count,args))return NULL;
    int interactive=a.path||a.digest;
    if(interactive&&(!isatty(STDERR_FILENO)||(from_stdin?
       (fcntl(STDERR_FILENO,F_GETFL)&O_ACCMODE)!=O_RDWR:!isatty(STDIN_FILENO)))){
        *error=CLI_ORIGINAL_notice_this_workspace_action_requires_8046d16b;return NULL;
    }
#ifdef __APPLE__
    if(a.action==CLI_WS_STOPPED&&a.digest){
        struct stat input,display;
        if(fstat(STDIN_FILENO,&input)||fstat(STDERR_FILENO,&display)||input.st_rdev!=display.st_rdev){
            *error=CLI_ORIGINAL_notice_read_both_confirmations_from_16029156;return NULL;
        }
    }
#endif
    cli_ws_host h={.target=target,.identity=cli_desktop_identity(target),.code=1,
        .error=CLI_ORIGINAL_notice_workspace_request_failed_check_e537864c};
    if(!h.identity){*code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;return NULL;}
    Json *out=json_object_new_object(),*plan=NULL,*review=NULL,*current=NULL;
    char *body=NULL,hash[65];
    int ok=0;
    if(!add_text(out,"identity",target->expected))goto done;
    if(from_stdin){
        /* 等待 EOF 前已核对主体和项目版本。正文只作为字符串使用，不能借管道回答交互确认。 */
        Json *p=cli_ws_project(&h,a.id,revision);
        if(!p)goto done;
        json_object_put(p);
        body=desktop_input(16384);
        if(!body){cli_ws_fail(&h,64,CLI_ORIGINAL_notice_expected_nonempty_project_instruc_f1d108c9);goto done;}
        a.value=body;
        if(!same_identity(target,h.identity)){cli_ws_stale(&h);goto done;}
    }
    if(a.action==CLI_WS_MIGRATION)ok=cli_ws_migration(&h,out);
    else if(a.action==CLI_WS_SHOW||a.action==CLI_WS_BINDING)ok=cli_ws_show(&h,&a,out);
    else if(a.action==CLI_WS_PROJECTS||a.action==CLI_WS_SESSIONS)ok=cli_ws_search(&h,&a,out);
    else if(a.action==CLI_WS_FILE||a.action==CLI_WS_LIST||a.action==CLI_WS_REFS)ok=cli_ws_files(&h,&a,out);
    else{
        plan=cli_ws_plan(&h,&a,cmd);
        if(!plan)goto done;
        cli_ws_release(&h);
        if(a.action!=CLI_WS_EXPAND){
            if(!cli_ws_digest(plan,hash))goto done;
            if(!a.digest){ok=cli_ws_review(&a,plan,hash,out);goto done;}
            if(strcmp(a.digest,hash)||!same_identity(target,h.identity)){cli_ws_stale(&h);goto done;}
            review=json_object_new_object();
            if(!review||!cli_ws_review(&a,plan,hash,review))goto done;
            if(interactive&&!cli_ws_confirm(&a,plan,review)){
                cli_ws_fail(&h,1,CLI_ORIGINAL_notice_workspace_change_declined_6d5112d5);goto done;
            }
        }
#ifdef __APPLE__
        /* 等待两次确认时没有写租约。先只读核对，避免启动恢复先改变用户未确认的回执。 */
        if(a.action==CLI_WS_STOPPED){
            if(!same_identity(target,h.identity)){cli_ws_stale(&h);goto done;}
            Json *before=cli_ws_plan(&h,&a,cmd);
            int unchanged=before&&json_object_equal(before,plan);
            json_object_put(before);
            if(!unchanged){cli_ws_stale(&h);goto done;}
        }
#endif
        if(!cli_ws_acquire(&h))goto done;
        current=cli_ws_plan(&h,&a,cmd);
        if(!current||!json_object_equal(current,plan)){cli_ws_stale(&h);goto done;}
        ok=cli_ws_commit(&h,&a,current,out);
    }
done:
    if(!same_identity(target,h.identity))ok=cli_ws_fail(&h,69,CLI_ORIGINAL_notice_selected_desktop_identity_changed_f4a78bd1);
    cli_ws_release(&h);
    json_object_put(current);json_object_put(review);json_object_put(plan);json_object_put(h.identity);
    free(body);
    if(!ok){json_object_put(out);out=NULL;}
    *code=ok?0:h.code;
    *error=ok?NULL:h.error;
    return out;
}
