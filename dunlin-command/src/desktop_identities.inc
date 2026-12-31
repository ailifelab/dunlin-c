/* 选择哪个身份属于可信宿主。--identity 只核对现有选择，切换另走带代次的显式操作。
 * 展示名称和预留成员可以读回，绝不输出目录、钥匙串引用或其他身份的私有内容。 */
#include "dunlin/knowledge.h"
#include <dirent.h>

static const char *cli_identities_help(void){
    return
    CLI_ORIGINAL_help_desktop_identities_use_identity_124d62bc
    CLI_ORIGINAL_help_identity_current_identity_list_b3727f26
    CLI_ORIGINAL_help_identity_local_identity_init_479b88d4
    CLI_ORIGINAL_help_identity_add_shared_members_5b4fc422
    CLI_ORIGINAL_help_revision_identity_switch_identity_7d8e4b2b
    CLI_ORIGINAL_help_switch_interactively_remove_hides_10127435
#ifdef __APPLE__
    CLI_ORIGINAL_help_revision_identity_purge_permanent_37e31f53
    CLI_ORIGINAL_help_identity_guest_add_revision_ba34515f
    CLI_ORIGINAL_help_revision_identity_guest_promote_8dcea85d
#endif
    ;
}
static int identity_kind(Json *row){
    return text_is(field(row,"kind"),"person")||text_is(field(row,"kind"),"shared");
}
static Json *identity_rows(const cli_desktop_target *target){
    if(!desktop_profile_available(target->root))return NULL;
    Json *rows=reply(dc_identity_snapshot(target->root)),*current=selected(rows);
    if(!identity_kind(current)||json_object_get_int64(field(current,"epoch"))<1||
       (target->expected&&!text_is(field(current,"id"),target->expected))){
        json_object_put(rows);return NULL;
    }
    return rows;
}
static Json *identity_summary(Json *row){
    Json *out=json_object_new_object(),*members=field(row,"members"),*name=field(row,"name");
    if(!out||!json_object_is_type(name,json_type_string)||
       !ah_utf8_text(json_object_get_string(name),(size_t)json_object_get_string_len(name))||
       (!identity_kind(row)&&!text_is(field(row,"kind"),"guest"))||
       !json_object_is_type(members,json_type_array)||json_object_array_length(members)>32)goto fail;
    for(size_t i=0;i<(size_t)json_object_array_length(members);i++){
        Json *id=json_object_array_get_idx(members,i);
        if(!json_object_is_type(id,json_type_string)||!cli_desktop_id(json_object_get_string(id))||
           strlen(json_object_get_string(id))!=(size_t)json_object_get_string_len(id))goto fail;
    }
    if(!copy_field(out,"id",row)||!copy_field(out,"name",row)||!copy_field(out,"kind",row)||
       !copy_field(out,"selected",row)||!copy_field(out,"hidden",row)||
       !copy_field(out,"members",row)||(field(row,"guestRevision")&&!copy_field(out,"guestRevision",row))||
       (field(row,"deletionPending")&&!copy_field(out,"deletionPending",row)))goto fail;
    return out;
fail:
    json_object_put(out);return NULL;
}
static Json *identity_result(Json *rows,int offset,int limit,const char *changed){
    Json *current=selected(rows),*out=json_object_new_object(),*page=NULL;
    if(!out||!current||!copy_field(out,"epoch",current)||!add_value(out,"identity",json_object_get(field(current,"id")))||
       !add_value(out,"current",identity_summary(current))||(changed&&!add_text(out,"target",changed)))goto fail;
    if(!limit)return out;
    size_t total=json_object_array_length(rows),next=(size_t)offset;
    page=json_object_new_array();
    if(!page)goto fail;
    while(next<total&&limit-->0){
        Json *entry=identity_summary(json_object_array_get_idx(rows,next++));
        if(!entry||json_object_array_add(page,entry)){json_object_put(entry);goto fail;}
    }
    if(!add_value(out,"identities",json_object_get(page))||
       !add_value(out,"has_more",json_object_new_boolean(next<total))||
       !add_value(out,"next_offset",json_object_new_int64((int64_t)next)))goto fail;
    json_object_put(page);
    return out;
fail:
    json_object_put(page);json_object_put(out);return NULL;
}
/* 先验证目标根、归属和配置能读，再提交选择。启动出错必须保留先前的选择。 */
static dc_store *identity_open_profile(Json *profile){
    const char *dir=json_object_get_string(field(profile,"directory"));
    const char *id=json_object_get_string(field(profile,"id"));
    if(!dir||!id||!identity_kind(profile)||json_object_get_boolean(field(profile,"hidden")))return NULL;
    char *resolved=realpath(dir,NULL);
    int ok=resolved&&!strcmp(dir,resolved);
    free(resolved);
    if(!ok)return NULL;
    dc_store *store=dc_open(dir);
    Json *config=store&&dc_bind_identity(store,id)?
        reply(dc_workspace_request(store,"{\"op\":\"config.list\"}")):NULL;
    ok=json_object_is_type(field(config,"models"),json_type_array)&&
        json_object_is_type(field(config,"providers"),json_type_array)&&
        json_object_is_type(field(config,"revision"),json_type_int);
    json_object_put(config);
    if(!ok){dc_close(store);return NULL;}
    return store;
}
static Json *identity_init(const cli_desktop_target *target,int *code,const char **error){
    if(!target->expected||strcmp(target->expected,"local"))return NULL;
    *code=69;*error=CLI_ORIGINAL_notice_initialization_requires_empty_pri_752c27c8;
    DIR *dir=opendir(target->root);
    if(!dir)return NULL;
    struct dirent *item;
    errno=0;
    while((item=readdir(dir)))if(strcmp(item->d_name,".")&&strcmp(item->d_name,".."))break;
    int empty=!item&&!errno;
    closedir(dir);
    if(!empty)return NULL;
    dc_identity_catalog *catalog=dc_identity_open(target->root);
    Json *rows=catalog?identity_rows(target):NULL;
    dc_store *store=rows?identity_open_profile(selected(rows)):NULL;
    Json *out=store?identity_result(rows,0,0,NULL):NULL;
    if(out)*code=0;
    else if(catalog){
        *code=1;*error=CLI_ORIGINAL_notice_desktop_initialization_incomplete_ff5d23e9;
    }
    dc_close(store);dc_identity_close(catalog);json_object_put(rows);
    return out;
}
static int identity_add_fields(Json *query,int count,char **args){
    int shared=count>=4;
    if((count!=2&&!shared)||count>35||!setting_label(args[1],128)||
       (shared&&strcmp(args[2],"shared")))return 0;
    Json *members=json_object_new_array();
    if(!members||!add_value(query,"members",members))return 0;
    for(int i=3;i<count;i++){
        if(!cli_desktop_id(args[i]))return 0;
        for(int j=3;j<i;j++)if(!strcmp(args[i],args[j]))return 0;
        Json *id=json_object_new_string(args[i]);
        if(!id||json_object_array_add(members,id)){json_object_put(id);return 0;}
    }
    return add_text(query,"name",args[1])&&add_text(query,"kind",shared?"shared":"person");
}
static int identity_review(Json *current,Json *target,int purge){
    if(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO))return 0;
    fputs(purge?CLI_UI(label_permanently_delete_this_removed_3efeef3e):CLI_UI(label_switch_from_f399d8f4),stderr);
    if(!purge){
        print_review_arguments(json_object_get_string(field(current,"id")));
        fputs(CLI_UI(label_87721689),stderr);
    }
    print_review_arguments(json_object_get_string(field(target,"id")));
    fputs(" (",stderr);
    const char *name=json_object_get_string(field(target,"name"));
    if(!name)return 0;
    print_review_arguments(name);
    fputs(")",stderr);
    if(!purge)return cli_sensitive_confirmed();
    char line[132];
    size_t size=strlen(name);
    if(!size||size>128)return 0;
#ifdef __APPLE__
    if(!cli_review_boundary())return 0;
#endif
    fputs(CLI_UI(label_type_the_full_profile_3f15a1ac),stderr);
#ifdef __APPLE__
    if(!cli_review_read(line,sizeof line))return 0;
#else
    fflush(stderr);
    if(!fgets(line,sizeof line,stdin))return 0;
#endif
    return strlen(line)==size+1&&
        line[size]=='\n'&&!memcmp(line,name,size);
}
#ifdef __APPLE__
#include <Security/Authorization.h>
/* 与原生管理员验证的密码分支使用同一个系统权限。终端确认不能代替管理员验证。 */
static int identity_admin(void *context){
    (void)context;
    AuthorizationRef auth=NULL;
    if(AuthorizationCreate(NULL,kAuthorizationEmptyEnvironment,kAuthorizationFlagDefaults,&auth)!=errAuthorizationSuccess||!auth)
        return 0;
    AuthorizationItem item={"system.privilege.admin",0,NULL,0};
    AuthorizationRights rights={1,&item};
    OSStatus status=AuthorizationCopyRights(auth,&rights,kAuthorizationEmptyEnvironment,
        kAuthorizationFlagInteractionAllowed|kAuthorizationFlagExtendRights,NULL);
    AuthorizationFree(auth,kAuthorizationFlagDestroyRights);
    return status==errAuthorizationSuccess;
}
static Json *identity_guest_manage(const cli_desktop_target *target,Json *rows,const char *cmd,int count,
                                   char **args,int64_t revision,int *code,const char **error){
    int create=!strcmp(cmd,"identity-guest-add"),promote=!strcmp(cmd,"identity-guest-promote");
    if(!create&&!promote&&strcmp(cmd,"identity-guest-rename"))return NULL;
    *code=64;*error=CLI_ORIGINAL_notice_use_interactive_mac_terminal_ae8912ba;
    if(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO)||
       (create?(count>1||revision>=0):(count!=2||revision<1||!cli_desktop_id(args[0]))))return NULL;
    const char *id=create?NULL:args[0],*name=count?args[count-1]:"";
    if((*name&&!setting_label(name,128))||(promote&&!*name))return NULL;
    if(!create){
        Json *guest=row_by_id(rows,id);
        if(!text_is(field(guest,"kind"),"guest")||json_object_get_boolean(field(guest,"hidden"))||
           json_object_get_int64(field(guest,"guestRevision"))!=revision){
            *code=69;*error=CLI_ORIGINAL_notice_guest_changed_unavailable_7cd478b6;return NULL;
        }
    }
    *code=1;*error=CLI_ORIGINAL_notice_guest_change_declined_mac_fa59e469;
    fputs(promote?CLI_UI(label_promote_this_guest_regular_d0a35da9):create?CLI_UI(label_create_guest_ff84b73d):CLI_UI(label_rename_guest_f445241f),stderr);
    if(id){print_review_arguments(id);fputs(" ",stderr);}
    print_review_arguments(name);
    if(!cli_sensitive_confirmed())return NULL;
    dc_identity_catalog *catalog=dc_identity_open(target->root);
    Json *latest=catalog?identity_rows(target):NULL,*saved=NULL,*out=NULL;
    if(!latest||!json_object_equal(rows,latest)){
        *code=69;*error=CLI_ORIGINAL_notice_desktop_identity_busy_changed_111070e2;goto done;
    }
    saved=reply(dc_guest_manage(catalog,create?"create":promote?"promote":"rename",id,
        create?0:revision,name,promote,identity_admin,NULL));
    if(!saved)goto done;
    if(create){
        for(size_t i=0;i<(size_t)json_object_array_length(saved);i++){
            Json *entry=json_object_array_get_idx(saved,i);
            const char *candidate=json_object_get_string(field(entry,"id"));
            if(candidate&&text_is(field(entry,"kind"),"guest")&&!row_by_id(rows,candidate)){id=candidate;break;}
        }
    }
    if(id&&row_by_id(saved,id))out=identity_result(saved,0,0,id);
    if(out)*code=0;
done:
    json_object_put(saved);json_object_put(latest);dc_identity_close(catalog);
    return out;
}
#endif
static Json *cli_identities_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                                   int64_t revision,int from_stdin,int *code,const char **error){
    int list=!strcmp(cmd,"identity-list"),current=!strcmp(cmd,"identity-current"),init=!strcmp(cmd,"identity-init");
    int add=!strcmp(cmd,"identity-add"),change=!strcmp(cmd,"identity-switch");
    int remove=!strcmp(cmd,"identity-remove"),restore=!strcmp(cmd,"identity-restore"),purge=0,guest=0;
#ifdef __APPLE__
    purge=!strcmp(cmd,"identity-purge");
    guest=!strncmp(cmd,"identity-guest-",15);
#endif
    *code=64;*error=CLI_ORIGINAL_notice_invalid_identity_command_supply_034977eb;
    if(from_stdin||(!list&&!current&&!target->expected))return NULL;
    if(init)return !count&&revision<0?identity_init(target,code,error):NULL;
    int64_t offset=0,limit=25;
    if(list||current){
        if(revision>=0||count>(list?2:0))return NULL;
        if(count)offset=cli_desktop_number(args[0],INT_MAX);
        if(count==2)limit=cli_desktop_number(args[1],100);
        if(offset<0||limit<1)return NULL;
    }else if(!guest){
        if(!change&&!remove&&!restore&&!purge&&!add)return NULL;
        if((add?(count<2||revision>=0):(count!=1||revision<1))||!cli_desktop_id(args[0]))return NULL;
        if((purge||change)&&(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO))){
            *error=CLI_ORIGINAL_notice_identity_switch_and_permanent_7908735f;return NULL;
        }
    }
    Json *rows=identity_rows(target),*identity=cli_desktop_identity(target),*query=NULL,*out=NULL,*updated=NULL,*latest=NULL;
    dc_identity_catalog *catalog=NULL;
    dc_store *destination=NULL;
    *code=69;*error=CLI_ORIGINAL_notice_desktop_identity_unavailable_chan_1487b108;
    if(!rows||!identity||!json_object_equal(selected(rows),identity))goto done;
    if(current||list){
        out=identity_result(rows,(int)offset,list?(int)limit:0,NULL);
        if(out&&same_identity(target,identity))*code=0;
        else{json_object_put(out);out=NULL;}
        goto done;
    }
#ifdef __APPLE__
    if(guest){
        out=identity_guest_manage(target,rows,cmd,count,args,revision,code,error);
        goto done;
    }
#endif
    if(!add&&revision!=json_object_get_int64(field(identity,"epoch")))goto done;
    const char *id=args[0];
    Json *row=row_by_id(rows,id);
    *code=1;*error=CLI_ORIGINAL_notice_identity_unavailable_active_prote_dd04557c;
    if(add){
        if(row)goto done;
    }else{
        if(!identity_kind(row)||json_object_get_boolean(field(row,"selected"))||
           json_object_get_boolean(field(row,"hidden"))!=(restore||purge)||
           (!purge&&json_object_get_boolean(field(row,"deletionPending")))||
           (!change&&!strcmp(id,"local")))goto done;
        if(restore){
            Json *members=field(row,"members");
            if(!json_object_is_type(members,json_type_array))goto done;
            for(size_t i=0;i<(size_t)json_object_array_length(members);i++){
                const char *key=json_object_get_string(json_object_array_get_idx(members,i));
                Json *member=key?row_by_id(rows,key):NULL;
                if(!text_is(field(member,"kind"),"person")||json_object_get_boolean(field(member,"hidden")))goto done;
            }
        }
    }
    query=json_object_new_object();
    const char *op=add?"create":change?"select":purge?"purge":restore?"restore":"remove";
    if(!add_text(query,"op",op)||!add_text(query,"id",id))goto done;
    if(add&&!identity_add_fields(query,count,args)){
        *code=64;*error=CLI_ORIGINAL_notice_expected_identity_add_shared_c5af88ec;goto done;
    }
    if(change&&!copy_field(query,"epoch",identity))goto done;
    if(purge&&!add_text(query,"confirmName",json_object_get_string(field(row,"name"))))goto done;
    if((purge||change)&&!identity_review(identity,row,purge)){*error=CLI_ORIGINAL_notice_identity_change_declined_8b0ffd56;goto done;}
    /* 终端输入期间不持有写租约，拿锁后重新核对整份选择与目标快照。 */
    catalog=dc_identity_open(target->root);
    latest=catalog?identity_rows(target):NULL;
    if(!latest||!json_object_equal(rows,latest)){
        *code=69;*error=CLI_ORIGINAL_notice_desktop_identity_busy_changed_b71f5967;goto done;
    }
    if(change){
        destination=identity_open_profile(row);
        if(!destination){
            *code=69;*error=CLI_ORIGINAL_notice_destination_busy_not_bound_c6be9de5;goto done;
        }
    }
    const char *wire=json_object_to_json_string_ext(query,JSON_C_TO_STRING_PLAIN);
    *error=CLI_ORIGINAL_notice_identity_change_unconfirmed_inspe_1d7a53de;
    updated=wire?reply(dc_identity_request(catalog,wire)):NULL;
    if(!updated||!selected(updated))goto done;
    Json *after=row_by_id(updated,id);
    if(purge?after!=NULL:!after)goto done;
    if(change){
        if(!text_is(field(selected(updated),"id"),id)||json_object_get_int64(field(selected(updated),"epoch"))<=revision)goto done;
    }else if(!json_object_equal(identity,selected(updated))||(after&&json_object_get_boolean(field(after,"hidden"))!=remove))goto done;
    out=identity_result(updated,0,0,id);
    if(out)*code=0;
done:
    dc_close(destination);dc_identity_close(catalog);
    json_object_put(rows);json_object_put(identity);json_object_put(query);json_object_put(updated);json_object_put(latest);
    return out;
}
