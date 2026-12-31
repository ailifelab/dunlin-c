/* 只在独占写宿主内、用户确认具体任务后调用。复用前台模型映射和上下文预算，
 * 不接受命令行传入地址或凭据。返回的配置对象由调用线程释放。 */
J *cli_collab_owner_settings(dc_store *store,const char *model,int64_t revision
                            CLI_OWNER_DIRECTORY(const char *directory)){
    J *registry=data(request(store,operation("config.list")));
    J *profile=row(get(registry,"models"),model);
    J *settings=profile&&json_object_is_type(get(registry,"revision"),json_type_int)&&
        number(registry,"revision")==revision?model_settings_at(store,registry,profile CLI_OWNER_DIRECTORY(directory)):NULL;
    json_object_put(registry);
    if(!settings)return NULL;
    /* 交互执行与 owner 使用相同的非交互凭据提供者。密钥不写进配置或任务。 */
#if defined(__APPLE__)
    const dc_mcp_vault mcp={NULL,cli_desktop_owner_macos_mcp_load,NULL};
    const dc_web_search_vault search={NULL,cli_desktop_owner_macos_search_load,NULL};
#elif defined(DUNLIN_OWNER_SECRET_SERVICE)
    const dc_mcp_vault mcp={NULL,mcp_load,NULL};
    const dc_web_search_vault search={NULL,search_load,NULL};
#endif
#if defined(__APPLE__) || defined(DUNLIN_OWNER_SECRET_SERVICE)
    dc_mcp_set_vault(store,&mcp);
    dc_web_search_set_vault(store,&search);
#endif
    return settings;
}
