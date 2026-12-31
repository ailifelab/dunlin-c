/* 在持有身份和写租约的线程上复用宿主的上下文预算及配置解析。
 * 预览后若目录版本改变，不得携带已有会话投递给替换后的模型。 */
J *cli_plans_model_settings(dc_store *store,const char *model,int64_t revision
                            CLI_OWNER_DIRECTORY(const char *directory)){
    if(!store||!cli_desktop_id(model)||revision<0)return NULL;
    J *registry=data(request(store,operation("config.list")));
    J *profile=row(get(registry,"models"),model);
    J *settings=profile&&number(registry,"revision")==revision?model_settings_at(store,registry,profile CLI_OWNER_DIRECTORY(directory)):NULL;
    json_object_put(registry);
    return settings;
}
