/* 通用偏好由原生界面持久化。白名单同时约束输入、展示和解释，绝不暴露任意
 * 字段路径。默认模型、模型参数和各类凭据仍归各自入口所有。 */
#include "../../desktop/permissions.h"

static const char *cli_prefs_help(void){
    return
#ifdef DUNLIN_CLI_LANGUAGES
        CLI_ORIGINAL_help_language_system_hans_hant_642ade04
#endif
        CLI_ORIGINAL_help_with_identity_use_settings_9c494160
        CLI_ORIGINAL_help_revision_settings_set_close_cc0625a8
        CLI_ORIGINAL_help_theme_system_light_dark_396b31ad
#ifdef __APPLE__
        CLI_ORIGINAL_help_command_return_8352ff1b
        CLI_ORIGINAL_help_turn_timeout_seconds_threshold_b538f9b6
        CLI_ORIGINAL_help_summary_output_shorten_tool_8731faf2
        CLI_ORIGINAL_help_completion_notice_false_enable_5863b9db
#else
        CLI_ORIGINAL_help_control_return_completion_notice_9babbde3
#endif
        CLI_ORIGINAL_help_use_true_false_for_619fc480
        CLI_ORIGINAL_help_project_inbox_auto_turn_fbbd0dcf
        CLI_ORIGINAL_help_set_default_permission_request_92dac41c
        CLI_ORIGINAL_help_use_permissions_override_one_65e1edf7
        CLI_ORIGINAL_help_see_profile_default_for_7c08ed84
        CLI_ORIGINAL_help_preferences_alias_for_settings_f654c046;
}

typedef struct {
    const char *name,*section,*key,*initial,*choices,*description;
    int confirm;
} cli_prefs_option;

static const cli_prefs_option cli_prefs_options[]={
#ifdef DUNLIN_CLI_LANGUAGES
    {"language","general","language","system","system|en|zh-Hans|zh-Hant|es",
     CLI_ORIGINAL_notice_interface_language_for_this_ce66d87b,0},
#endif
    {"theme",NULL,"theme","system","system|light|dark|THEME_ID",
     CLI_ORIGINAL_notice_desktop_appearance_choose_install_39917aca,0},
    {"text-size","general","textSize","standard","small|standard|large",
     CLI_ORIGINAL_notice_size_conversation_text_copilot_9c740bca,0},
#ifdef __APPLE__
    {"send-key","general","sendKey","return","return|command-return",
     CLI_ORIGINAL_notice_use_return_command_return_925eb668,0},
    {"turn-timeout","general","turnTimeout","0","0|300|600|1200",
     CLI_ORIGINAL_notice_seconds_for_new_manual_0538f675,1},
    {"completion-notice","general","notifyOnCompletion","false","false",
     CLI_ORIGINAL_notice_turn_off_background_completion_20777c03,0},
    {"default-permission","general","defaultPermissionMode","request","request|agent|full-access",
     CLI_ORIGINAL_notice_new_local_chats_and_977e3797,1},
    {"threshold-percent","context","threshold","80","25..95",
     CLI_ORIGINAL_notice_start_automatic_compaction_this_8f2579a5,1},
    {"retain-turns","context","retainTurns","2","1..8",
     CLI_ORIGINAL_notice_keep_recent_complete_turns_c671783d,1},
    {"summary-output","context","summaryOutput","1024","1..8192",
     CLI_ORIGINAL_notice_token_cap_for_summaries_3e1fa6b5,1},
    {"shorten-tool-output","context","shortenToolOutput","false","true|false",
     CLI_ORIGINAL_notice_shorten_long_tool_results_7656a703,1},
    {"omit-history-images","context","omitHistoryImages","false","true|false",
     CLI_ORIGINAL_notice_omit_older_images_from_9ec352d1,1},
#else
    {"send-key","general","sendKey","return","return|control-return",
     CLI_ORIGINAL_notice_use_return_ctrl_return_33806a1d,0},
    {"completion-notice","general","notifyOnCompletion","false","true|false",
     CLI_ORIGINAL_notice_request_desktop_notification_back_d3ae5e0e,0},
    {"default-permission",NULL,NULL,"request","request|agent|full-access",
     CLI_ORIGINAL_notice_only_new_local_chats_6393517e,1},
#endif
    {"show-reasoning",NULL,"showReasoning","false","true|false",
     CLI_ORIGINAL_notice_show_provider_supplied_public_250e98cb,0},
    {"suggest-skill-drafts","general","suggestSkillDrafts","false","true|false",
     CLI_ORIGINAL_notice_suggest_private_draft_after_3f38e56b,0},
    {"project-ptc-only","general","projectPTCOnly","false","true|false",
     CLI_ORIGINAL_notice_restrict_local_project_tools_9118c512,1},
    {"project-inbox-auto-turn","general","projectInboxAutoTurn","false","true|false",
     CLI_ORIGINAL_notice_process_queued_project_messages_f84ada6b,1},
    {"automatic-compression","context","automatic","true","true|false",
     CLI_ORIGINAL_notice_automatically_compact_long_conver_e06e88a9,1},
    {"compression","context","strategy","semantic","semantic|recent",
     CLI_ORIGINAL_notice_semantic_summaries_use_the_441c5821,1},
    {"memory","knowledge","memory","false","true|false",
     CLI_ORIGINAL_notice_allow_confirmed_personal_memories_be96d6bc,1},
    {"rag","knowledge","rag","false","true|false",
     CLI_ORIGINAL_notice_allow_relevant_knowledge_excerpts_6b73e9b9,1},
    {0}
};

static const cli_prefs_option *cli_prefs_find(const char *name){
    for(const cli_prefs_option *p=cli_prefs_options;p->name;p++)
        if(!strcmp(p->name,name))return p;
    return NULL;
}
/* 模式的说明与终端确认使用同一份文字。两个平台的常规操作范围不同。 */
static const struct { const char *mode,*effect; } cli_prefs_modes[]={
    {"request",CLI_ORIGINAL_notice_request_approval_for_operations_e0802afb},
#ifdef __APPLE__
    {"agent",CLI_ORIGINAL_notice_agent_can_approve_ordinary_83dbd1f0},
#else
    {"agent",CLI_ORIGINAL_notice_agent_can_approve_ordinary_1e4fbf6f},
#endif
    {"full-access",CLI_ORIGINAL_notice_full_access_skips_ordinary_3ffb2dde},
    {NULL,NULL}
};
static int cli_prefs_hash(const char *s){
    return s&&strlen(s)==64&&strspn(s,"0123456789abcdef")==64;
}
static int cli_prefs_theme_id(const char *s){
    return strlen(s)==139&&!strncmp(s,"extension:",10)&&strspn(s+10,"0123456789abcdef")==64&&
        s[74]==':'&&cli_prefs_hash(s+75);
}
static int cli_prefs_one_of(const char *choices,const char *value){
    size_t n=strlen(value);
    while(*choices){
        size_t m=strcspn(choices,"|");
        if(m==n&&!memcmp(choices,value,n))return 1;
        choices+=m;
        if(*choices)choices++;
    }
    return 0;
}

/* 构造规范的布尔、整数或已知枚举。已保存的运行时插件选择只能投影为
 * 固定状态，禁止将插件名、地址或原始字符串当作可写的公开值。 */
static Json *cli_prefs_value(const cli_prefs_option *p,const char *s,int saved){
#ifdef DUNLIN_CLI_LANGUAGES
    if(!strcmp(p->name,"language") && strcmp(s,"system")){
        int index=dc_language_preference_index(s);
        return index<0?NULL:json_object_new_string(dc_language_code((size_t)index));
    }
#endif
    if(!strcmp(p->name,"theme")){
        if(cli_prefs_one_of("system|light|dark",s)||cli_prefs_theme_id(s))return json_object_new_string(s);
        return saved?json_object_new_string("custom"):NULL;
    }
    if(saved&&!strcmp(p->name,"compression")&&!strcmp(s,"external"))return json_object_new_string("external");
    if(!strcmp(p->initial,"false")||!strcmp(p->initial,"true")){
        if(!saved&&!cli_prefs_one_of(p->choices,s))return NULL;
        return cli_prefs_one_of("true|false",s)?json_object_new_boolean(!strcmp(s,"true")):NULL;
    }
#ifdef __APPLE__
    if(!strcmp(p->name,"turn-timeout")){
        if(!cli_prefs_one_of(p->choices,s))return NULL;
        return json_object_new_int((int)cli_desktop_number(s,1200));
    }
    if(!strcmp(p->name,"threshold-percent")||!strcmp(p->name,"retain-turns")||!strcmp(p->name,"summary-output")){
        int percent=!strcmp(p->name,"threshold-percent");
        int64_t n=cli_desktop_number(s,percent?95:!strcmp(p->name,"retain-turns")?8:8192);
        return n>=(percent?25:1)?json_object_new_int((int)n):NULL;
    }
#endif
    return cli_prefs_one_of(p->choices,s)?json_object_new_string(s):NULL;
}
static int cli_prefs_explain(Json *out,const char *only){
    Json *options=json_object_new_object();
    if(!add_value(out,"options",options))return 0;
    for(const cli_prefs_option *p=cli_prefs_options;p->name;p++){
        if(only&&strcmp(p->name,only))continue;
        Json *entry=json_object_new_object();
        if(!add_value(options,p->name,entry)||!add_text(entry,"values",p->choices)||
           !add_value(entry,"default",cli_prefs_value(p,p->initial,1))||
           !add_value(entry,"terminal",json_object_new_boolean(p->confirm))||
           !add_text(entry,"effect",p->description))return 0;
        if(!strcmp(p->name,"default-permission")){
            Json *modes=json_object_new_object();
            if(!add_value(entry,"modes",modes))return 0;
            for(size_t i=0;cli_prefs_modes[i].mode;i++)
                if(!add_text(modes,cli_prefs_modes[i].mode,cli_prefs_modes[i].effect))return 0;
        }
    }
    static const struct {const char *name,*detail;} related[]={
        {"default-model",CLI_ORIGINAL_notice_use_profile_default_profile_9bc44edd},
        {"usage",CLI_ORIGINAL_notice_provider_usage_requests_supported_0a3090fb},
        {"output",CLI_ORIGINAL_notice_use_profile_budget_and_942c21ba},
        {"network",CLI_ORIGINAL_notice_retries_are_per_provider_49aed57b},
        {"web-search",CLI_ORIGINAL_notice_settings_show_web_search_51f3680d},
        {NULL,NULL}
    };
    for(size_t i=0;related[i].name;i++){
        if(only&&strcmp(only,related[i].name))continue;
        Json *entry=json_object_new_object();
        if(!add_value(options,related[i].name,entry)||!add_text(entry,"effect",related[i].detail))return 0;
    }
    return json_object_object_length(options)>0;
}

/* 结果仅含已安装的原生主题标识和亮暗方案。独立只读清单不会启动插件。
 * 落盘前再通过原生主题接口核对版本、隔离状态和依赖。 */
static int cli_prefs_themes(Json *identity,Json *out){
    Json *list=reply(dc_read_view(cli_models_str(identity,"directory"),"{\"op\":\"extensions.list\"}"));
    Json *themes=json_object_new_array();
    int ok=add_value(out,"themes",themes)&&json_object_is_type(list,json_type_array);
    for(size_t i=0;ok&&i<(size_t)json_object_array_length(list);i++){
        Json *row=json_object_array_get_idx(list,i),*versions=field(row,"versions");
        const char *owner=cli_models_str(row,"runtimeID");
        if(!cli_prefs_hash(owner)||!json_object_is_type(versions,json_type_array)){ok=0;break;}
        for(size_t j=0;ok&&j<(size_t)json_object_array_length(versions);j++){
            Json *v=json_object_array_get_idx(versions,j),*m=field(v,"manifest"),*theme=field(m,"theme");
            const char *digest=cli_models_str(v,"digest"),*accent=cli_models_str(field(theme,"tokens"),"accent");
            if(!text_is(field(m,"kind"),"theme")||!text_is(field(field(m,"engines"),"host"),"native-theme")||
               !cli_prefs_hash(digest)||cli_models_flag(v,"quarantined")||!text_is(field(v,"reason"),"")||
               (!text_is(field(theme,"scheme"),"light")&&!text_is(field(theme,"scheme"),"dark"))||
               *accent!='#'||strlen(accent)!=7||strspn(accent+1,"abcdefABCDEF0123456789")!=6)continue;
            char id[140];
            snprintf(id,sizeof id,"extension:%s:%s",digest,owner);
            Json *entry=json_object_new_object();
            if(!add_text(entry,"id",id)||!copy_field(entry,"scheme",theme)||json_object_array_add(themes,entry)){
                json_object_put(entry);ok=0;
            }
        }
    }
    json_object_put(list);
    return ok;
}

/* 网页搜索单独使用保险库。这里只接受固定的状态查询，不加载或删除凭据。 */
static Json *cli_prefs_domain(dc_store *store,Json *request){
    dc_web_search_settings status;
    if(!text_is(field(request,"op"),"web-search.status")||!dc_web_search_get_settings(store,&status)||
       status.revision<0||(status.enabled&&!status.revision))return NULL;
    Json *out=json_object_new_object(),*data=json_object_new_object();
    if(add_value(out,"data",data)&&add_value(out,"ok",json_object_new_boolean(1))&&
       add_value(data,"revision",json_object_new_int64(status.revision))&&
       add_value(data,"enabled",json_object_new_boolean(status.enabled))&&
       add_value(data,"pendingCleanup",json_object_new_boolean(status.pending_cleanup)))return out;
    json_object_put(out);
    return NULL;
}
#ifdef __APPLE__
/* 与 DesktopSettings 的必填字段及 GeneralPreferences 的默认值一致。
 * 不为一次局部改动生成其它可选分组，以免改变业务设置的缺省语义。 */
static Json *cli_prefs_mac_read(const cli_prefs_option *p,Json *root){
    Json *group=p->section?field(root,p->section):root;
    Json *v=field(group,p->key);
#ifdef DUNLIN_CLI_LANGUAGES
    /* 与 GeneralPreferences 的解码一致。损坏或曾经支持的语言不能阻止用户修复偏好。 */
    if(!strcmp(p->key,"language")){
        const char *tag=json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;
        if(!tag || strlen(tag)!=(size_t)json_object_get_string_len(v) ||
           dc_language_preference_index(tag)<0)return cli_prefs_value(p,p->initial,1);
    }
#endif
    if(!v){
        if(group&&p->section&&(!strcmp(p->section,"knowledge")||
           (!strcmp(p->section,"context")&&strcmp(p->key,"shortenToolOutput")&&strcmp(p->key,"omitHistoryImages"))))
            return NULL;
        return cli_prefs_value(p,p->initial,1);
    }
    if(!strcmp(p->key,"turnTimeout")){
        if(!json_object_is_type(v,json_type_int))return NULL;
        /* GUI 的 120 是“不限制整轮时长”的兼容存储值，不是两分钟时限。 */
        if(json_object_get_int64(v)==120)return json_object_new_int(0);
        if(!json_object_get_int64(v))return NULL;
    }else if(!strcmp(p->key,"threshold")){
        if(!json_object_is_type(v,json_type_double)&&!json_object_is_type(v,json_type_int))return NULL;
        double n=json_object_get_double(v);
        if(n<0.25||n>0.95)return NULL;
        return json_object_new_int((int)(n*100+0.5));
    }else if(!strcmp(p->key,"retainTurns")||!strcmp(p->key,"summaryOutput")){
        if(!json_object_is_type(v,json_type_int))return NULL;
    }else if(!strcmp(p->initial,"true")||!strcmp(p->initial,"false")){
        return json_object_is_type(v,json_type_boolean)?json_object_get(v):NULL;
    }else if(!json_object_is_type(v,json_type_string))return NULL;
    const char *s=json_object_get_string(v);
    if(!s)return NULL;
    if(!strcmp(p->key,"sendKey")){
        if(!strcmp(s,"commandReturn"))s="command-return";
        else if(strcmp(s,"return"))return NULL;
    }
    return cli_prefs_value(p,s,1);
}
static int cli_prefs_mac_apply(Json *root,Json *patch){
    for(const cli_prefs_option *p=cli_prefs_options;p->name;p++){
        Json *item=field(patch,p->name);
        if(!item)continue;
        Json *group=p->section?field(root,p->section):root;
        if(!group){
            /* ContextPreferences 与 KnowledgePreferences 使用 Swift 合成解码器，
             * 首次建立分组时必须同时写齐全部必填字段。 */
            const char *defaults=!strcmp(p->section,"knowledge")?"{\"memory\":false,\"rag\":false}":
                !strcmp(p->section,"context")?
                "{\"strategy\":\"semantic\",\"automatic\":true,\"threshold\":0.8,\"retainTurns\":2,\"summaryOutput\":1024}":"{}";
            group=dunlin_json_parse(defaults,strlen(defaults));
            if(!add_value(root,p->section,group))return 0;
        }
        Json *value;
        if(!strcmp(p->key,"sendKey")&&text_is(item,"command-return"))value=json_object_new_string("commandReturn");
        else if(!strcmp(p->key,"turnTimeout")&&!json_object_get_int(item))value=json_object_new_int(120);
        else if(!strcmp(p->key,"threshold"))value=json_object_new_double(json_object_get_int(item)/100.0);
        else value=json_object_get(item);
        if(!add_value(group,p->key,value))return 0;
        /* 只有明确设置过轮次才写标记，避免窗口把命令保存的选择当成旧文件的默认值。 */
        if(!strcmp(p->key,"retainTurns")){
            if(!add_value(group,"retainCompleteTurns",json_object_new_boolean(1)))return 0;
            json_object_object_del(group,"retainRatio");
            json_object_object_del(group,"headroomTokens");
        }
    }
    Json *context=field(root,"context"),*ratio=field(context,"retainRatio");
    if(field(patch,"threshold-percent")&&ratio&&
       json_object_get_double(ratio)>=json_object_get_double(field(context,"threshold")))return 0;
    return 1;
}
static int cli_prefs_file(const char *raw,Json *values,Json *patch,char **updated){
    /* 更大的文件会被 dc_permissions_default 视为 request。不能在格式化时越过
     * 此界限，也不能因缩短文件而意外激活原本未生效的高权限值。 */
    if(strlen(raw)>65536)return 0;
    if(!*raw)raw="{\"profileID\":\"\",\"theme\":\"system\",\"showReasoning\":false}";
    Json *root=dunlin_json_parse(raw,strlen(raw));
    int ok=dc_macos_complete_preferences(root);
    for(const cli_prefs_option *p=cli_prefs_options;ok&&p->name;p++){
        Json *group=p->section?field(root,p->section):NULL;
        ok=(!group||json_object_is_type(group,json_type_object))&&
           add_value(values,p->name,cli_prefs_mac_read(p,root));
    }
    if(ok&&patch){
        ok=cli_prefs_mac_apply(root,patch);
        const char *wire=ok?json_object_to_json_string_ext(root,JSON_C_TO_STRING_PLAIN):NULL;
        ok=wire&&strlen(wire)<=65536&&(*updated=strdup(wire))!=NULL;
    }
    json_object_put(root);
    return ok;
}
#else
/* 保留 GKeyFile 注释、其它节、缩进、换行及未知字段的原字节。只识别
 * [interface] 中 GUI 写出的明文枚举，重复节、重复已知键或非法行拒绝覆盖。 */
static int cli_prefs_ini(const char *raw,Json *values,Json *patch,char **updated){
    size_t length=strlen(raw);
    char *out=patch?malloc(length+2048):NULL;
    if(patch&&!out)return 0;
    int inside=0,found=0,section=0;
    size_t used=0;
    const char *at=raw,*insert=NULL,*newline=strstr(raw,"\r\n")?"\r\n":"\n";
    for(const char *line=raw;*line;){
        const char *end=line+strcspn(line,"\n"),*next=end+(*end=='\n');
        if(end>line&&end[-1]=='\r')end--;
        const char *s=line+strspn(line," \t");
        if(memchr(line,'\r',(size_t)(end-line)))goto fail;
        if(s<end&&*s!='#'){
            if(*s=='['){
                while(end>s&&(end[-1]==' '||end[-1]=='\t'))end--;
                if(end<=s+2||end[-1]!=']'||memchr(s+1,']',(size_t)(end-s-2))||
                   memchr(s+1,'[',(size_t)(end-s-2)))goto fail;
                section=1;
                inside=end-s==11&&!memcmp(s,"[interface]",11);
                if(inside&&found)goto fail;
                if(inside)found=1;
            }else{
                const char *eq=memchr(s,'=',(size_t)(end-s)),*k=eq;
                if(!eq)goto fail;
                while(k>s&&(k[-1]==' '||k[-1]=='\t'))k--;
                if(k==s||!section)goto fail;
                for(const cli_prefs_option *p=cli_prefs_options;inside&&p->name;p++){
                    if(!p->key||strlen(p->name)!=(size_t)(k-s)||memcmp(s,p->name,(size_t)(k-s)))continue;
                    if(field(values,p->name))goto fail;
                    const char *start=eq+1+strspn(eq+1," \t");
                    if(start>end)goto fail;
                    char *text=strndup(start,(size_t)(end-start));
                    Json *current=text?cli_prefs_value(p,text,1):NULL;
                    free(text);
                    if(!add_value(values,p->name,current))goto fail;
                    Json *value=field(patch,p->name);
                    if(value){
                        const char *v=json_object_get_string(value);
                        if(!v||used+(size_t)(start-at)+strlen(v)>length+2047)goto fail;
                        memcpy(out+used,at,(size_t)(start-at));used+=(size_t)(start-at);
                        memcpy(out+used,v,strlen(v));used+=strlen(v);
                        at=end;
                    }
                    break;
                }
            }
        }
        if(inside)insert=next;
        line=next;
    }
    if(!insert)insert=raw+length;
    if(out){
        if(used+(size_t)(insert-at)>length+2047)goto fail;
        memcpy(out+used,at,(size_t)(insert-at));used+=(size_t)(insert-at);
    }
    for(const cli_prefs_option *p=cli_prefs_options;p->name;p++){
        if(!p->key||field(values,p->name))continue;
        if(!add_value(values,p->name,cli_prefs_value(p,p->initial,1)))goto fail;
        Json *value=field(patch,p->name);
        if(!value)continue;
        const char *v=json_object_get_string(value);
        if(!v)goto fail;
        size_t space=length+2048-used;
        int n=snprintf(out+used,space,"%s%s%s%s=%s%s",used&&out[used-1]!='\n'?newline:"",
                       found?"":"[interface]",found?"":newline,p->name,v,newline);
        if(n<0||(size_t)n>=space)goto fail;
        used+=(size_t)n;
        found=1;
    }
    if(out){
        size_t tail=strlen(insert);
        if(used+tail>1048576||used+tail>=length+2048)goto fail;
        memcpy(out+used,insert,tail+1);
        *updated=out;
    }
    return 1;
fail:
    free(out);
    return 0;
}
static int cli_prefs_default(Json *identity,dc_store *store,Json *values){
    const char *wire="{\"op\":\"permissions.default.get\"}";
    Json *data;
    if(store)data=reply(dc_workspace_request(store,wire));
    else{
        /* 只有尚未绑定知识库的离线身份可走原有只读视图。 */
        const char *dir=cli_models_str(identity,"directory");
        Json *result=desktop_response(dc_read_identity_view(dir,cli_models_str(identity,"id"),wire));
        data=text_is(field(result,"error"),"identity_not_bound")?reply(dc_read_view(dir,wire)):
             cli_models_flag(result,"ok")?json_object_get(field(result,"data")):NULL;
        json_object_put(result);
    }
    int ok=add_value(values,"default-permission",
        cli_prefs_value(cli_prefs_find("default-permission"),cli_models_str(data,"mode"),1));
    json_object_put(data);
    return ok;
}
static int cli_prefs_save_default(dc_store *store,Json *mode){
    /* 只提交已确认的默认值，不借用会同时改写当前聊天的 GTK 菜单操作。 */
    Json *query=json_object_new_object(),*data=NULL;
    if(add_text(query,"op","permissions.default.set")&&add_value(query,"mode",json_object_get(mode)))
        data=cli_models_workspace(store,query);
    int ok=data&&json_object_equal(field(data,"mode"),mode);
    json_object_put(query);json_object_put(data);
    return ok;
}
#endif

typedef struct {
    cli_models_preference model;
    Json *values;
    char etag[65];
} cli_prefs_state;

static void cli_prefs_clear(cli_prefs_state *s){
    free(s->model.raw);
    json_object_put(s->values);
}
static int cli_prefs_snapshot(cli_prefs_state *s,Json *identity,dc_store *store,Json *patch,char **updated){
    s->values=json_object_new_object();
    if(!s->values||!cli_models_default_read(identity,&s->model))return 0;
#ifdef __APPLE__
    (void)store;
    if(!cli_prefs_file(s->model.raw,s->values,patch,updated)||
       !text_is(field(s->values,"default-permission"),dc_permissions_default(cli_models_str(identity,"directory"))))
        return 0;
#else
    if(!cli_prefs_ini(s->model.raw,s->values,field(patch,"default-permission")?NULL:patch,updated)||
       !cli_prefs_default(identity,store,s->values))return 0;
#endif
    /* 模型 etag 已绑定目录、主体、代次和首选模型。再覆盖完整文件和独立的
     * Linux 权限值，使未公开的配置变化同样使旧编辑失效。注册表版本另核对。 */
    char hash[65],scope[180];
    dc_sha256(s->model.raw,strlen(s->model.raw),hash);
    int n=snprintf(scope,sizeof scope,"prefs-v1:%s:%s:%s",s->model.etag,hash,
                   cli_models_str(s->values,"default-permission"));
    if(n<0||(size_t)n>=sizeof scope)return 0;
    dc_sha256(scope,(size_t)n,s->etag);
    return 1;
}
static int cli_prefs_view(Json *out,Json *registry,const cli_prefs_state *s,const char *only){
    Json *settings=json_object_new_object();
    if(!add_value(out,"settings",settings)||!add_text(out,"etag",s->etag))return 0;
    if(!only||!strcmp(only,"default-model")){
        Json *model=json_object_new_object();
        if(!add_value(out,"defaultModel",model))return 0;
        if(*s->model.id&&!row_by_id(field(registry,"models"),s->model.id)){
            /* 孤立值可能是私有文本。只返回可用性和供重选使用的摘要。 */
            if(!add_value(model,"available",json_object_new_boolean(0))||
               !add_text(model,"etag",s->model.etag))return 0;
        }else if(!cli_models_default_view(model,registry,&s->model))return 0;
    }
    for(const cli_prefs_option *p=cli_prefs_options;p->name;p++)
        if((!only||!strcmp(p->name,only))&&!copy_field(settings,p->name,s->values))return 0;
    return 1;
}
static int cli_prefs_parse(Json *patch,int count,char **args,int *confirm){
    if(count<3||!(count%2)||!cli_prefs_hash(args[0]))return 0;
    for(int i=1;i<count;i+=2){
        const cli_prefs_option *p=cli_prefs_find(args[i]);
        if(!p||field(patch,p->name)||(!strcmp(p->name,"default-permission")&&count!=3)||
           !add_value(patch,p->name,cli_prefs_value(p,args[i+1],0)))return 0;
        if(p->confirm||(!strcmp(p->name,"theme")&&cli_prefs_theme_id(args[i+1])))*confirm=1;
    }
    return 1;
}
static int cli_prefs_review(const char *cmd,const char *id,int64_t revision,Json *values,Json *patch){
    /* 终端仅展示白名单内容。确认属于此身份这批偏好，绝不提交工具决定。 */
    if(fprintf(stderr,CLI_UI(label_identity_revision_lld_5092a442),id,(long long)revision,cmd)<0)return 0;
    for(const cli_prefs_option *p=cli_prefs_options;p->name;p++){
        Json *v=field(patch,p->name);
        if(!v)continue;
        const char *from=json_object_get_string(field(values,p->name)),*to=json_object_get_string(v);
        if(!from||!to||fprintf(stderr,"%s: %s -> %s. %s\n",p->name,from,to,CLI_DIAGNOSTIC(p->description))<0)return 0;
    }
    Json *mode=field(patch,"default-permission");
    for(size_t i=0;mode&&cli_prefs_modes[i].mode;i++)
        if(text_is(mode,cli_prefs_modes[i].mode)&&fprintf(stderr,"%s\n",cli_prefs_modes[i].effect)<0)return 0;
    return fputs(CLI_UI(label_pending_action_approved_this_39f36836),stderr)>=0&&
           !fflush(stderr)&&!ferror(stderr)&&apply_confirmed()&&!ferror(stderr);
}
static int cli_prefs_apply(Json *identity,dc_store *store,Json *patch,const char *before,const char *updated,int changed){
    /* 即使偏好本身未变，先前安装的主题也可能已经移除或隔离。 */
    const char *theme=cli_models_str(patch,"theme");
    if(cli_prefs_theme_id(theme)){
        Json *list=reply(dc_extensions_call(store,"{\"op\":\"extensions.themes\"}",NULL));
        int found=row_by_id(list,theme)!=NULL;
        json_object_put(list);
        if(!found)return 0;
    }
    if(!changed)return 1;
#ifdef __linux__
    Json *mode=field(patch,"default-permission");
    if(mode)return cli_prefs_save_default(store,mode);
#endif
    int dir=cli_models_dir(identity);
    if(dir<0)return 0;
    int ok=cli_models_replace_file(dir,cli_models_file,before,updated);
    close(dir);
    return ok;
}
static int cli_prefs_matches(Json *values,Json *original,Json *patch){
    for(const cli_prefs_option *p=cli_prefs_options;p->name;p++){
        Json *expected=field(patch,p->name);
        if(!expected)expected=field(original,p->name);
        if(!json_object_equal(expected,field(values,p->name)))return 0;
    }
    return 1;
}

static Json *cli_prefs_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                              int64_t revision,int from_stdin,int *code,const char **error){
    const char *action=!strncmp(cmd,"settings-",9)?cmd+9:!strncmp(cmd,"preferences-",12)?cmd+12:"";
    int write=!strcmp(action,"set"),show=!strcmp(action,"show"),explain=!strcmp(action,"explain"),
        themes=!strcmp(action,"themes"),confirm=0,ok=0,denied=0;
    Json *identity=NULL,*registry=NULL,*out=NULL,*patch=NULL;
    cli_prefs_state before={0},check={0},after={0};
    dc_store *store=NULL;
    dc_identity_catalog *catalog=NULL;
    char *updated=NULL;
    const char *only=count==1?args[0]:NULL;
    *code=64;*error=CLI_ORIGINAL_notice_invalid_settings_command_key_99c394e5;
    if(!cli_desktop_id(target->expected)||from_stdin||count<0||revision< -1||
       (!write&&!show&&!explain&&!themes)||write!=(revision>=0)||
       (themes&&count)||(!write&&count>1))goto done;
    if(write){
        patch=json_object_new_object();
        if(!patch||!cli_prefs_parse(patch,count,args,&confirm))goto done;
    }else if(show&&only&&!cli_prefs_find(only)&&strcmp(only,"default-model")&&strcmp(only,"web-search"))goto done;
    *code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;
    identity=cli_desktop_identity(target);
    if(!identity)goto done;
    registry=cli_models_registry(identity,&denied);
    if(denied||!same_identity(target,identity))goto done;
    if(!registry){*code=1;*error=CLI_ORIGINAL_notice_desktop_registry_unavailable_7d35b2c8;goto done;}
    if(write&&json_object_get_int64(field(registry,"revision"))!=revision){
        *error=CLI_ORIGINAL_notice_configuration_changed_read_settin_3918f091;goto done;
    }
    *code=1;*error=CLI_ORIGINAL_notice_desktop_preferences_unavailable_9db00dbd;
    out=json_object_new_object();
    if(!add_text(out,"identity",target->expected)||!copy_field(out,"revision",registry))goto done;
    if(explain){
        ok=cli_prefs_explain(out,only);
        if(!ok){*code=64;*error=CLI_ORIGINAL_notice_unknown_settings_topic_f1ee24ba;}
        goto done;
    }
    if(themes){ok=cli_prefs_themes(identity,out);goto done;}
    if(show&&only&&!strcmp(only,"web-search")){
        *error=CLI_ORIGINAL_notice_web_search_status_unavailable_54b57b19;
        ok=add_value(out,"webSearch",reply(dc_read_identity_domain(cli_models_str(identity,"directory"),
            target->expected,"{\"op\":\"web-search.status\"}",cli_prefs_domain)));
        goto done;
    }
    *error=CLI_ORIGINAL_notice_cannot_read_safely_update_8ec4c24f;
    if(!cli_prefs_snapshot(&before,identity,NULL,patch,&updated))goto done;
    if(show){ok=cli_prefs_view(out,registry,&before,only);goto done;}
    *code=69;*error=CLI_ORIGINAL_notice_preferences_identity_changed_read_f556030d;
    if(strcmp(args[0],before.etag)||!same_identity(target,identity))goto done;
    if(confirm){
        if(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO)){
            *code=64;*error=CLI_ORIGINAL_notice_these_settings_require_interactiv_3759585a;goto done;
        }
        if(!cli_prefs_review(cmd,target->expected,revision,before.values,patch)){
            *code=1;*error=CLI_ORIGINAL_notice_preference_change_declined_9ab9845b;goto done;
        }
    }
    *error=CLI_ORIGINAL_notice_desktop_writer_busy_identity_417548bc;
    if(!cli_models_lock(target,identity,registry,&catalog,&store)||
       !cli_prefs_snapshot(&check,identity,store,NULL,NULL)||strcmp(check.etag,before.etag)||
       strcmp(check.model.raw,before.model.raw)||!same_identity(target,identity))goto done;
    *code=1;*error=CLI_ORIGINAL_notice_preference_change_unconfirmed_che_40178b1c;
    int changed=!cli_prefs_matches(before.values,before.values,patch);
    if(!cli_prefs_apply(identity,store,patch,before.model.raw,updated,changed))goto done;
    if(!cli_prefs_snapshot(&after,identity,store,NULL,NULL)||
       strcmp(after.model.raw,changed&&updated?updated:before.model.raw)||strcmp(after.model.id,before.model.id)||
       !cli_prefs_matches(after.values,before.values,patch))goto done;
    ok=cli_prefs_view(out,registry,&after,NULL);
done:
    if(ok&&!same_identity(target,identity)){
        ok=0;*code=69;*error=CLI_ORIGINAL_notice_desktop_identity_changed_check_2cdd1d69;
    }
    dc_close(store);dc_identity_close(catalog);
    cli_prefs_clear(&before);cli_prefs_clear(&check);cli_prefs_clear(&after);
    free(updated);json_object_put(identity);json_object_put(registry);json_object_put(patch);
    if(!ok){json_object_put(out);return NULL;}
    *code=0;
    return out;
}
