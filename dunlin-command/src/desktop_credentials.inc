/* 独占修改注册表前先核对用户看见的路由。口令、账户令牌和实际钥匙串
 * 引用不进入参数、公开回执、模型和普通配置导出的字段。 */
#include "dunlin/our_free_model.h"
#include "../../dunlin-compact/platform/random.h"
#include "desktop_private_input.inc"
#include "../../desktop/credential_route.h"

static const char *cli_credentials_help(void){
    return
    CLI_ORIGINAL_help_provider_credentials_use_identity_852f6e7f
    CLI_ORIGINAL_help_provider_connect_save_new_102e2de9
    CLI_ORIGINAL_help_provider_key_model_key_146e5202
    CLI_ORIGINAL_help_provider_key_delete_model_ca24ac8b
#ifdef __APPLE__
    CLI_ORIGINAL_help_provider_key_migrate_model_b584e2dc
#endif
    CLI_ORIGINAL_help_provider_import_ofm_import_18549203
    CLI_ORIGINAL_help_provider_check_check_the_93d21c25
    CLI_ORIGINAL_help_provider_test_run_minimal_c0ecc3a4
#ifdef __APPLE__
    CLI_ORIGINAL_help_provider_usage_model_query_0d3d35da
#endif
    CLI_ORIGINAL_help_provider_usage_query_supported_8c377529
    CLI_ORIGINAL_help_keys_require_terminal_with_a05f4059;
}
static const char *cli_key_text(Json *item,const char *name){
    Json *value=field(item,name);
    return json_object_is_type(value,json_type_string)?json_object_get_string(value):"";
}
static int cli_key_reference(char reference[35]){
    unsigned char random[16];
    if(!ah_os_random(random,sizeof random))return 0;
    memcpy(reference,"ck",2);
    for(unsigned i=0;i<16;i++)snprintf(reference+2+2*i,3,"%02x",random[i]);
    return 1;
}
static int cli_key_used(Json *registry,const char *reference){
    return !dc_credential_route_separate(registry,NULL,NULL,reference);
}
static int cli_key_change(Json *item,const char *auth,const char *reference,int64_t next){
    json_object_object_del(item,"keyEnvironment");
    return add_text(item,"authentication",auth)&&add_text(item,"credentialID",reference)&&
           add_value(item,"credentialRevision",json_object_new_int64(next));
}
static int cli_key_current(Json *registry,int64_t revision){
    return json_object_is_type(field(registry,"revision"),json_type_int)&&
           json_object_get_int64(field(registry,"revision"))==revision&&
           json_object_is_type(field(registry,"providers"),json_type_array)&&
           json_object_is_type(field(registry,"models"),json_type_array);
}
static Json *cli_key_registry(Json *identity){
    return reply(dc_read_identity_view(cli_key_text(identity,"directory"),cli_key_text(identity,"id"),
                                       "{\"op\":\"config.list\"}"));
}
static int cli_key_unchanged(Json *before,Json *current){
    return cli_key_current(current,json_object_get_int64(field(before,"revision")))&&
           json_object_equal(field(before,"providers"),field(current,"providers"))&&
           json_object_equal(field(before,"models"),field(current,"models"));
}
/* 删除回执不足以证明已清理，读回失败时必须保守地告知调用者。 */
static int cli_key_remove_slot(const char *directory,const char *reference){
    char *remaining=NULL;
    int removed=cli_model_vault_save(directory,reference,NULL)&&
                cli_model_vault_load(directory,reference,&remaining)&&!remaining;
    cli_free_private(remaining);
    return removed;
}
static int cli_key_unpinned(dc_store *store,Json *identity,const char *reference){
    Json *request=json_object_new_object(),*value=NULL;
    if(add_text(request,"op","config.credentialRetained")&&add_text(request,"principal",cli_key_text(identity,"id"))&&
       add_text(request,"reference",reference)){
        const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
        if(wire)value=reply(dc_workspace_request(store,wire));
    }
    int unused=json_object_is_type(value,json_type_boolean)&&!json_object_get_boolean(value);
    json_object_put(request);json_object_put(value);
    return unused;
}
/* 只回收本命令生成的旧槽位。旧版隐式引用、账户代次、其他路由的引用和
 * 可能恢复的回合由其原宿主管理。未能核实时保留，不影响新配置提交。 */
static void cli_key_retire(dc_store *store,Json *identity,Json *before,Json *saved,
                           const char *section,const char *id,Json *out){
    const char *replacement=cli_key_text(row_by_id(field(saved,section),id),"credentialID");
    const char *ref=dc_credential_rotation_source(before,saved,section,id,replacement);
    if(!ref)return;
    if(!cli_key_unpinned(store,identity,ref)||
       !cli_key_remove_slot(cli_key_text(identity,"directory"),ref))
        add_value(out,"previousKeyRetained",json_object_new_boolean(1));
}
int cli_inventory_model(const char *selector){
#ifdef __APPLE__
    return selector&&!strncmp(selector,"model:",6)&&cli_desktop_id(selector+6);
#else
    (void)selector;
    return 0;
#endif
}
int cli_key_separate(Json *registry,const char *section,const char *id,const char *ref){
    return dc_credential_route_separate(registry,section,id,ref);
}
#ifdef __APPLE__
/* 旧凭据读取和账号迁移共用前台终端检查，不能复用上一条命令的确认输入。 */
static int cli_accounts_prompt(const char *action,int local);
#endif
static Json *cli_key_maintenance(const cli_desktop_target *target,Json *identity,Json *before,
                                 const char *section,const char *id,int migrate,int *code,const char **error){
    Json *item=row_by_id(field(before,section),id);
    const char *directory=cli_key_text(identity,"directory"),*ref=cli_key_text(item,"credentialID");
    if(!*ref)ref=id;
    *code=1;*error=CLI_ORIGINAL_notice_requires_saved_key_used_4d50399b;
    if(!dc_credential_route_managed(before,section,id,ref))return NULL;
#ifndef __APPLE__
    if(migrate){*code=64;*error=CLI_ORIGINAL_notice_legacy_keychain_migration_availab_fe6f2c13;return NULL;}
#endif
    fprintf(stderr,CLI_UI(label_43ecef85),
        !strcmp(section,"models")?CLI_UI(label_model_5e2c614c):CLI_UI(label_provider_472590ae),id);
    print_review_arguments(cli_key_text(item,"endpoint"));
    fputs(migrate?CLI_UI(label_import_this_legacy_key_83f64ff9):
        CLI_UI(label_delete_the_saved_key_edfff508),stderr);
    *error=CLI_ORIGINAL_notice_cancelled_key_unchanged_caa0a5c0;
#ifdef __APPLE__
    if(migrate){
        fputs(CLI_UI(label_the_original_entry_stays_986a58be),stderr);
        if(!cli_accounts_prompt("migrate",0))return NULL;
    }else
#endif
    if(!cli_sensitive_confirmed())return NULL;
    dc_identity_catalog *catalog=NULL;
    dc_store *store=cli_desktop_acquire(target,identity,&catalog);
    Json *current=NULL,*check=NULL,*out=NULL;
    *code=69;*error=CLI_ORIGINAL_notice_settings_identity_changed_the_57650458;
    if(!store||dc_identity_access_error(store,cli_key_text(identity,"id")))goto done;
    current=reply(dc_workspace_request(store,"{\"op\":\"config.list\"}"));
    if(!cli_key_unchanged(before,current))goto done;
    *code=1;*error=CLI_ORIGINAL_notice_credential_required_pending_turn_c01db34a;
    check=desktop_response(dc_identity_credential_check(directory,ref));
    if(!json_object_get_boolean(field(check,"ok"))||!cli_key_unpinned(store,identity,ref))goto done;
    *error=CLI_ORIGINAL_notice_could_not_confirm_key_5eca210a;
#ifdef __APPLE__
    int ok=migrate?cli_macos_model_migrate(ref):cli_macos_model_delete(ref);
#else
    char *existing=NULL;
    int ok=cli_model_vault_load(directory,ref,&existing)&&(!existing||cli_model_vault_save(directory,ref,NULL));
    cli_free_private(existing);
#endif
    if(!ok)goto done;
    char *value=NULL;
    ok=cli_model_vault_load(directory,ref,&value)&&(migrate?(value&&*value):!value);
    cli_free_private(value);
    if(!ok)goto done;
    out=json_object_new_object();
    if(!add_text(out,"identity",cli_key_text(identity,"id"))||!copy_field(out,"revision",current)||
       !add_text(out,"id",id)||!add_value(out,migrate?"migrated":"deleted",json_object_new_boolean(1))){
        json_object_put(out);out=NULL;goto done;
    }
    *code=0;
done:
    dc_close(store);dc_identity_close(catalog);
    json_object_put(check);json_object_put(current);
    return out;
}
static Json *cli_key_commit(const cli_desktop_target *target,Json *identity,Json *before,Json *staged,
                            const char *section,const char *id,const char *reference,const char *key,
                            int *code,const char **error){
    const char *directory=cli_key_text(identity,"directory");
    int64_t rev=json_object_get_int64(field(before,"revision"));
    dc_identity_catalog *catalog=NULL;
    dc_store *store=cli_desktop_acquire(target,identity,&catalog);
    char *found=NULL,*verify=NULL;
    Json *locked=NULL,*receipt=NULL,*saved=NULL,*out=NULL;
    int written=0;
    *code=69;*error=CLI_ORIGINAL_notice_desktop_writer_busy_identity_2f82ef5a;
    if(!store||dc_identity_access_error(store,cli_key_text(identity,"id")))goto done;
    locked=reply(dc_workspace_request(store,"{\"op\":\"config.list\"}"));
    *error=CLI_ORIGINAL_notice_settings_changed_during_input_03bb9a29;
    if(!cli_key_unchanged(before,locked)||cli_key_used(locked,reference))goto done;
    const char *wire=json_object_to_json_string_ext(staged,JSON_C_TO_STRING_PLAIN);
    *code=1;*error=CLI_ORIGINAL_notice_could_not_prepare_configuration_8096e9f4;
    if(!wire)goto done;
    *error=CLI_ORIGINAL_notice_shared_system_key_store_6b76b5d0;
    if(!cli_model_vault_load(directory,reference,&found)||found)goto done;
    if(!cli_model_vault_save(directory,reference,key)){
        /* 写入回执可能丢失。只清理本次新建且内容吻合的槽位，不能删除未知内容。 */
        if(!cli_model_vault_load(directory,reference,&verify)||(verify&&strcmp(verify,key)))
            *error=CLI_ORIGINAL_notice_settings_unchanged_could_not_22642022;
        else written=verify!=NULL;
        goto done;
    }
    written=1;
    *error=CLI_ORIGINAL_notice_new_key_could_not_9bc2243e;
    if(!cli_model_vault_load(directory,reference,&verify)||!verify)goto done;
    if(strcmp(verify,key)){written=0;goto done;}
    /* 发送后只以写者自己的已提交配置为准。丢失回执或读回失败时，
     * 不得把可能已经发布的凭据当成孤立项清理。 */
    receipt=reply(dc_workspace_request(store,wire));
    saved=reply(dc_workspace_request(store,"{\"op\":\"config.list\"}"));
    written=0;
    *error=CLI_ORIGINAL_notice_save_outcome_unknown_check_11f08194;
    if(!cli_key_current(saved,rev+1)){
        if(!receipt&&cli_key_unchanged(before,saved)){
            /* 旧快照可能与实际提交冲突。独立读取已绑定的数据根，确认未发布才回收。 */
            Json *confirmed=cli_key_registry(identity);
            if(cli_key_unchanged(before,confirmed)&&!cli_key_used(confirmed,reference)&&
               cli_key_unpinned(store,identity,reference)){
                written=1;
                *error=CLI_ORIGINAL_notice_configuration_rejected_check_acti_406c1a96;
            }
            json_object_put(confirmed);
        }
        goto done;
    }
    Json *item=row_by_id(field(saved,section),id);
    if(!text_is(field(item,"credentialID"),reference))goto done;
    out=json_object_new_object();
    if(!add_text(out,"identity",cli_key_text(identity,"id"))||!add_text(out,"id",id)||!copy_field(out,"revision",saved)||
       !add_value(out,"stored",json_object_new_boolean(1))){
        json_object_put(out);out=NULL;goto done;
    }
    cli_key_retire(store,identity,before,saved,section,id,out);
    *code=0;
done:
    if(written&&!cli_key_remove_slot(directory,reference))
        *error=CLI_ORIGINAL_notice_settings_unchanged_could_not_68dca5f6;
    cli_free_private(found);cli_free_private(verify);
    json_object_put(locked);json_object_put(saved);json_object_put(receipt);
    dc_close(store);dc_identity_close(catalog);
    return out;
}
static Json *cli_credentials_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                                    int64_t revision,int from_stdin,int *code,const char **error){
    int create=!strcmp(cmd,"provider-connect"),ofm=!strcmp(cmd,"provider-import-ofm"),
        model=!strncmp(cmd,"model-key",9),test=!strcmp(cmd,"provider-test");
    int remove=!strcmp(cmd,"model-key-delete")||!strcmp(cmd,"provider-key-delete");
    int migrate=!strcmp(cmd,"model-key-migrate")||!strcmp(cmd,"provider-key-migrate");
    int probe=test||!strcmp(cmd,"provider-check")||!strcmp(cmd,"provider-usage");
    *code=64;*error=CLI_ORIGINAL_notice_expected_current_revision_and_51181473;
    if(from_stdin||revision<0||revision==INT64_MAX||
       !(create?count==4:ofm?(count==2||count==3):test?(count==1||count==2):count==1)||
       (!cli_desktop_id(args[0])&&(strcmp(cmd,"provider-usage")||!cli_inventory_model(args[0]))))return NULL;
    if(probe)return cli_desktop_probe(target,cmd,args[0],count==2?args[1]:NULL,revision,code,error);
    *error=CLI_ORIGINAL_notice_credential_changes_require_termin_67664ac5;
    if(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO))return NULL;
    *code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;
    Json *identity=cli_desktop_identity(target);
    if(!identity)return NULL;
    Json *query=json_object_new_object(),*before=NULL,*staged=NULL,*out=NULL;
    const char *section=model?"models":"providers",*id=args[0];
    char reference[35],*endpoint=NULL,*imported=NULL,*typed=NULL;
    *error=CLI_ORIGINAL_notice_configuration_changed_unavailable_a1dfed22;
    before=cli_key_registry(identity);
    if(!cli_key_current(before,revision))goto done;
    if(remove||migrate){
        out=cli_key_maintenance(target,identity,before,section,id,migrate,code,error);
        goto done;
    }
    *code=1;*error=CLI_ORIGINAL_notice_cannot_prepare_new_credential_f9ab447a;
    if(!cli_key_reference(reference)||json_object_deep_copy(before,&staged,NULL))goto done;
    if(ofm){
        *error=CLI_ORIGINAL_notice_private_signed_user_forwarding_351e1b2a;
        if(args[1][0]!='/'||dc_ofm_read_settings(args[1],count==3?args[2]:NULL,&endpoint,&imported)!=DC_OFM_OK)goto done;
    }
    char *forward[]={args[0],"Our Free Model","chat",endpoint};
    *error=CLI_ORIGINAL_notice_invalid_missing_duplicate_provide_dfdfd127;
    if((create||ofm)&&!stage_setting(staged,"provider-add",ofm?forward:args))goto done;
    Json *item=row_by_id(field(staged,section),id);
    if(!item||*cli_key_text(item,"providerID"))goto done;
    const char *auth=cli_key_text(item,"authentication"),*url=cli_key_text(item,"endpoint");
    *error=CLI_ORIGINAL_notice_use_the_provider_account_46cd0d70;
    if(*auth&&strcmp(auth,"auto")&&strcmp(auth,"none")&&strcmp(auth,"bearer"))goto done;
    int64_t version=json_object_get_int64(field(item,"credentialRevision"));
    *error=CLI_ORIGINAL_notice_invalid_service_address_protocol_fe3e4408;
    if(version<0||version==INT64_MAX||!cli_key_change(item,"bearer",reference,version+1)||
       (ofm&&!add_text(item,"retryPolicy","normal"))||(!model&&!dc_config_provider_valid(item)))goto done;
    Json *models=field(staged,"models");
    for(size_t i=0;!model&&i<json_object_array_length(models);i++){
        Json *linked=json_object_array_get_idx(models,i);
        if(text_is(field(linked,"providerID"),id)&&!cli_key_change(linked,"bearer",reference,version+1))goto done;
    }
    if(!add_text(query,"op","config.save")||!copy_field(query,"revision",before)||
       !copy_field(query,"providers",staged)||!copy_field(query,"models",staged))goto done;
    fprintf(stderr,"%s %s (%s) -> ",model?CLI_UI(label_model_5e2c614c):CLI_UI(label_provider_472590ae),
        id,cli_key_text(item,"protocolName"));
    print_review_arguments(url);fputc('\n',stderr);
    *error=CLI_ORIGINAL_notice_credential_entry_cancelled_invali_ec49d5df;
    if(ofm){
        fputs(CLI_UI(label_store_the_local_forwarding_50d9f201),stderr);
        if(!cli_sensitive_confirmed())goto done;
    }else{
        typed=cli_secret_input(CLI_UI(label_key_hidden_enter_save_ab837576));
        if(!typed)goto done;
    }
    const char *key=ofm?imported:typed;
    *error=CLI_ORIGINAL_notice_forwarding_credentials_require_th_7fde9b99;
    if(dc_ofm_is_forward_key(key)&&!dc_ofm_is_loopback_url(url))goto done;
    out=cli_key_commit(target,identity,before,query,section,id,reference,key,code,error);
done:
    cli_free_private(typed);dc_ofm_free_key(imported);free(endpoint);
    json_object_put(identity);json_object_put(before);json_object_put(staged);json_object_put(query);
    return out;
}
