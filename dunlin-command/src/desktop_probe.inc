/* 仅从当前身份已提交的服务商路由取密钥。只读检查禁止刷新账号，
 * 联网测试与用量查询分别由用户显式选择，原始响应不交给终端。 */
static int cli_probe_load(void *directory,const char *reference,char **value){
    return cli_model_vault_load(directory,reference,value);
}
/* 目录的当前选择不能代替数据根绑定，免鉴权的连接也要检查。探测不负责创建绑定。 */
static int cli_probe_access(dc_store *store,J *identity){
    return store&&!dc_identity_access_error(store,str(identity,"id"));
}
static char *cli_probe_credential(J *identity,J *provider,int offline,const char **error){
    const char *auth=str(provider,"authentication"),*ref=str(provider,"credentialID");
    const char *directory=str(identity,"directory");
    int64_t generation=number(provider,"credentialRevision");
    if(!*auth)auth="auto";
    if(!strcmp(auth,"none")||(!strcmp(auth,"auto")&&!generation&&!*ref))return strdup("");
    /* 与模型配置探测一致，显式引用不能自动补成第一代，也不能静默降级为免密。 */
    *error=CLI_ORIGINAL_notice_saved_credential_version_missing_9323d750;
    if(generation<1)return NULL;
    if(!*ref)ref=str(provider,"id");
    *error=CLI_ORIGINAL_notice_credential_check_unavailable_for_1f1e2c39;
    if(!cli_owner_reference(directory,ref))return NULL;
    int reason=DC_CREDENTIAL_OK;
    char *secret=NULL;
    if(offline){
        dc_model_vault vault={(void *)directory,cli_probe_load,NULL};
        secret=dc_account_model_credential_current(directory,auth,ref,&vault,&reason);
    }else{
#ifdef __APPLE__
        secret=cli_desktop_owner_macos_credential(directory,auth,ref,&reason);
#else
        secret=load_credential(directory,auth,ref,generation);
#endif
    }
    if(secret&&*secret)return secret;
    if(secret)reason=DC_CREDENTIAL_MISSING;
    wipe(secret);
    switch(reason){
    case DC_CREDENTIAL_MISSING:*error=CLI_ORIGINAL_notice_saved_key_missing_check_875cd8fa;break;
    case DC_CREDENTIAL_INVALID:*error=CLI_ORIGINAL_notice_saved_credential_invalid_review_3d8c13b7;break;
    case DC_CREDENTIAL_SIGN_IN:
#ifdef __APPLE__
        if(offline&&dc_plan_account_mode(auth)){
            *error=CLI_ORIGINAL_notice_account_session_not_current_605372b6;
            break;
        }
#endif
        *error=CLI_ORIGINAL_notice_account_session_not_current_a81d5da8;break;
    default:*error=CLI_ORIGINAL_notice_system_key_store_unavailable_3d5da447;
    }
    return NULL;
}
/* config.list 已校验模型结构。独立路由不能继承服务商、共享槽位或把残缺引用当成匿名。 */
static J *cli_inventory_route(J *config,const char *selector){
    if(!cli_inventory_model(selector))return row(get(config,"providers"),selector);
    const char *id=selector+6;
    J *model=row(get(config,"models"),id);
    if(!model||*str(model,"providerID"))return NULL;
    const char *ref=str(model,"credentialID"),*auth=str(model,"authentication");
    int64_t generation=number(model,"credentialRevision");
    if(!generation){
        if(*ref||(*auth&&strcmp(auth,"auto")&&strcmp(auth,"none")))return NULL;
        if(strcmp(auth,"none")&&*str(model,"keyEnvironment"))return NULL;
    }else if(!strcmp(auth,"none")||!cli_key_separate(config,"models",id,*ref?ref:id))return NULL;
    return model;
}
static const char *cli_probe_failure(J *info,int anonymous){
    int64_t status=number(info,"httpStatus");
    switch(status){
    case 401:return anonymous?CLI_ORIGINAL_notice_provider_requires_authentication_329e6c98:
        CLI_ORIGINAL_notice_provider_rejected_the_saved_270e3f11;
    case 403:return CLI_ORIGINAL_notice_provider_denied_access_check_1bf1ae87;
    case 402:return CLI_ORIGINAL_notice_provider_requires_payment_check_652e64e6;
    case 408:return CLI_ORIGINAL_notice_provider_request_timed_out_794000a3;
    case 429:return CLI_ORIGINAL_notice_provider_rate_quota_limit_7fabeeb9;
    }
    if(status>=500&&status<600)return CLI_ORIGINAL_notice_provider_service_error_retry_e7955b10;
    if(!strcmp(str(info,"error"),"test_timeout")||!strcmp(str(info,"error"),"test_transport_error"))
        return CLI_ORIGINAL_notice_connection_unavailable_check_the_9cda939e;
    return CLI_ORIGINAL_notice_connection_test_failed_check_c680f14d;
}
static const char *cli_probe_usage_error(J *response){
    const char *reason=str(response,"error");
    if(!strcmp(reason,"provider_usage_unauthorized"))
        return CLI_ORIGINAL_notice_usage_access_denied_check_37437a21;
    if(!strcmp(reason,"provider_usage_limited"))
        return CLI_ORIGINAL_notice_usage_rate_limit_retry_a99dcd40;
    if(!strcmp(reason,"provider_usage_transport"))
        return CLI_ORIGINAL_notice_usage_response_check_the_97bc49d4;
    if(!strcmp(reason,"provider_usage_no_windows"))
        return CLI_ORIGINAL_notice_quota_windows_returned_the_a3ca3d6d;
    if(!strcmp(reason,"provider_usage_credential_unavailable"))
        return CLI_ORIGINAL_notice_credential_invalid_for_usage_8c07162d;
    return CLI_ORIGINAL_notice_usage_query_unavailable_retry_f913750a;
}
J *cli_desktop_probe(const cli_desktop_target *target,const char *command,const char *id,
                     const char *model,int64_t revision,int *code,const char **error){
    int offline=!strcmp(command,"provider-check"),usage=!strcmp(command,"provider-usage");
    int standalone=usage&&cli_inventory_model(id);
    *code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;
    J *identity=cli_desktop_identity(target),*config=NULL,*info=NULL,*out=NULL;
    if(!identity)return NULL;
    dc_identity_catalog *catalog=NULL;
    dc_store *store=NULL;
    char *secret=NULL;
    J *provider=NULL;
    /* 只有明确免鉴权的离线检查可直接使用已绑定身份的只读快照。
     * 凭据检查仍须取得写租约，重新从已提交配置核对版本和路由。 */
    for(int readonly=offline;;readonly=0){
        *code=69;
        if(readonly){
            config=data(owned_json(dc_read_identity_view(str(identity,"directory"),str(identity,"id"),
                                                         "{\"op\":\"config.list\"}")));
            J *current=cli_desktop_identity(target);
            int same=current&&json_object_equal(current,identity);
            json_object_put(current);
            if(!same||!config)goto done;
        }else{
            *error=CLI_ORIGINAL_notice_desktop_data_busy_unavailable_d82ca73b;
            store=cli_desktop_acquire(target,identity,&catalog);
            if(!cli_probe_access(store,identity))goto done;
            config=data(request(store,operation("config.list")));
        }
        *error=CLI_ORIGINAL_notice_configuration_changed_unavailable_0697a183;
        if(!json_object_is_type(get(config,"revision"),json_type_int)||number(config,"revision")!=revision)goto done;
        provider=standalone?cli_inventory_route(config,id):row(get(config,"providers"),id);
        *code=1;*error=CLI_ORIGINAL_notice_provider_unavailable_invalid_f21a96db;
        if(standalone)*error=CLI_ORIGINAL_notice_standalone_model_unavailable_cred_f7f5c820;
        if(!provider||(!standalone&&!dc_config_provider_valid(provider)))goto done;
        if(!readonly||!strcmp(str(provider,"authentication"),"none"))break;
        json_object_put(config);config=NULL;
    }
    const char *auth=str(provider,"authentication"),*endpoint=str(provider,"endpoint");
    if(!*auth)auth="auto";
    if(usage&&!dc_provider_usage_supported(auth,endpoint)){
        *error=CLI_ORIGINAL_notice_usage_query_for_this_e12e42a7;goto done;
    }
    if(standalone&&number(provider,"credentialRevision")<1){
        *error=CLI_ORIGINAL_notice_usage_requires_saved_credential_0ccef30f;goto done;
    }
    if(!usage&&!offline){
        *code=64;*error=CLI_ORIGINAL_notice_supply_test_model_save_d13ea7dc;
        if(model){
            J *name=json_object_new_string(model);
            if(!name||json_object_object_add(provider,"testModel",name)){
                json_object_put(name);goto done;
            }
        }
        if(!*str(provider,"testModel")||!dc_config_provider_valid(provider))goto done;
    }
    *code=1;*error=CLI_ORIGINAL_notice_credential_check_unavailable_for_1f1e2c39;
    secret=cli_probe_credential(identity,provider,offline,error);
    if(!secret)goto done;
    if(usage){
        J *response=owned_json(dc_provider_usage_query(auth,endpoint,secret));
        *error=cli_probe_usage_error(response);
        info=data(response);
        if(!info)goto done;
    }else if(!offline){
        *error=CLI_ORIGINAL_notice_connection_test_unavailable_20f9fe7e;
        const char *wire=json_object_to_json_string_ext(provider,JSON_C_TO_STRING_PLAIN);
        if(!wire)goto done;
        info=data(owned_json(dc_test_connection(store,wire,secret,NULL)));
        if(!info)goto done;
        if(strcmp(str(info,"status"),"passed")){
            *error=cli_probe_failure(info,!*secret);
            goto done;
        }
    }
    *error=CLI_ORIGINAL_notice_could_not_prepare_provider_c470606a;
    out=json_object_new_object();
    if(!out)goto done;
    put(out,"identity",str(identity,"id"));put(out,"id",id);integer(out,"revision",revision);
    if(standalone)put(out,"modelID",id+6);
    if(offline)put(out,"credential",*secret?"available":"not_required");
    else if(usage)json_object_object_add(out,"usage",json_object_get(info));
    else{
        put(out,"status","passed");
        if(get(info,"httpStatus"))integer(out,"httpStatus",number(info,"httpStatus"));
        if(get(info,"durationMs"))integer(out,"durationMs",number(info,"durationMs"));
    }
    *code=0;
done:
    wipe(secret);json_object_put(info);json_object_put(config);json_object_put(identity);
    dc_close(store);dc_identity_close(catalog);return out;
}
