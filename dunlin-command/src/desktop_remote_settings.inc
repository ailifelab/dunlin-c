/* 仅管理当前 macOS 身份的本地登记和查询当前宿主的执行环境。登记路径仅作
 * 字面字符串，不读取钥匙文件，不探测远端或进入工具授权和模型请求。 */
#ifdef __APPLE__
#include "../../desktop/remote_hosts.h"
#include "../../desktop/remote_ssh.h"
#include "../../desktop/workspace_commands.h"

static const char *cli_remote_settings_help(void){
    return
        CLI_ORIGINAL_help_mac_command_environment_for_b5c0c5a4
        CLI_ORIGINAL_help_command_environment_status_verify_0781abbf
        CLI_ORIGINAL_help_local_remote_host_registrations_05b33627
        CLI_ORIGINAL_help_remote_host_list_sorted_e67a1c66
        CLI_ORIGINAL_help_remote_host_show_paths_61f981dc
        CLI_ORIGINAL_help_revision_remote_host_save_5fa1fd20
        CLI_ORIGINAL_help_revision_remote_host_save_f6fd9115
        CLI_ORIGINAL_help_revision_remote_host_remove_a99f1980
        CLI_ORIGINAL_help_use_create_the_saved_a18139f6
        CLI_ORIGINAL_help_confirm_writes_terminal_with_35a25801;
}

/* 复用登记服务的纯参数校验。终端的路径显示和落库都不能接受非法 UTF-8。 */
static int cli_remote_settings_target(Json *row){
    const char *name=json_object_get_string(field(row,"name"));
    const char *key=json_object_get_string(field(row,"identity"));
    const char *known=json_object_get_string(field(row,"known_hosts"));
    return dc_remote_host_name(name)&&text_is(field(row,"name"),name)&&
        key&&known&&setting_label(key,PATH_MAX-1)&&setting_label(known,PATH_MAX-1)&&
        dc_remote_ssh_target_valid(row);
}

/* 服务生成快照时会把文本转成 C 字符串、数字转成整数。先排除会静默截断的
 * 存储值，确保用户核对的内容完整、版本确实来自登记序列。 */
static int cli_remote_settings_storage(sqlite3 *db){
    const char sql[]="SELECT h.name,h.host,h.user,h.identity,h.known_hosts,h.port,h.revision,v.id "
                     "FROM remote_hosts h LEFT JOIN remote_host_versions v ON v.id=h.revision LIMIT 129";
    const int maximum[]={64,1024,1024,PATH_MAX-1,PATH_MAX-1};
    sqlite3_stmt *q=NULL;
    if(sqlite3_prepare_v2(db,sql,-1,&q,NULL)!=SQLITE_OK)return 0;
    int rc,count=0;
    while((rc=sqlite3_step(q))==SQLITE_ROW){
        if(++count>128)break;
        for(int i=0;i<5;i++){
            if(sqlite3_column_type(q,i)!=SQLITE_TEXT)goto done;
            int n=sqlite3_column_bytes(q,i);
            const unsigned char *s=sqlite3_column_text(q,i);
            if(n<=0||n>maximum[i]||!s||memchr(s,0,(size_t)n))goto done;
        }
        for(int i=5;i<8;i++)if(sqlite3_column_type(q,i)!=SQLITE_INTEGER)goto done;
    }
done:
    sqlite3_finalize(q);
    return rc==SQLITE_DONE;
}

/* GUI 按需初始化登记表。只读查询不能为新身份建表，表已存在时也不能把读取
 * 失败当作清空。保留首条查询以便校验和服务快照处于同一 SQLite 读事务。 */
static Json *cli_remote_settings_rows(dc_store *store){
    sqlite3_stmt *q=NULL;
    if(sqlite3_prepare_v2(store->db,"SELECT type FROM sqlite_master WHERE name='remote_hosts' COLLATE NOCASE",
                          -1,&q,NULL)!=SQLITE_OK)return NULL;
    int rc=sqlite3_step(q);
    const unsigned char *type=rc==SQLITE_ROW?sqlite3_column_text(q,0):NULL;
    int table=type&&!strcmp((const char *)type,"table");
    Json *rows=NULL;
    if(rc==SQLITE_DONE)rows=json_object_new_array();
    else if(table&&cli_remote_settings_storage(store->db))rows=dc_remote_hosts_snapshot(store->db);
    sqlite3_finalize(q);
    if(!rows)return NULL;
    /* 服务按名称升序查询。若表约束损坏，同名多行不能共用一次移除确认。 */
    const char *previous=NULL;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i),*revision=field(row,"revision");
        const char *name=json_object_get_string(field(row,"name"));
        if(!cli_remote_settings_target(row)||!json_object_is_type(revision,json_type_int)||
           json_object_get_int64(revision)<=0||(previous&&strcmp(previous,name)>=0)){
            json_object_put(rows);return NULL;
        }
        previous=name;
    }
    return rows;
}

static Json *cli_remote_settings_reader(dc_store *store,Json *request){
    if(json_object_object_length(request)!=1)return NULL;
    if(text_is(field(request,"op"),"command.environment.status"))
        return dc_workspace_command_environment_status(store);
    return text_is(field(request,"op"),"remote_hosts.list")?cli_remote_settings_rows(store):NULL;
}

/* 只报告当前进程实际能解析的签名助手。另一个正在运行的图形宿主可能不同，
 * 此处不按磁盘路径猜测，也不启动助手。执行时仍由宿主重新校验。 */
static int cli_remote_settings_environment(Json *out,Json *status){
    const char *const reasons[]={"unsupported_host","helper_unavailable","signature_invalid",NULL};
    Json *local=field(status,"local"),*available=field(local,"available"),*reason=field(local,"reason");
    if(!json_object_is_type(available,json_type_boolean))return 0;
    int ready=json_object_get_boolean(available);
    if(!text_is(field(status,"backend"),ready?"local":"unavailable")||
       (ready?reason!=NULL:!known_value(reason,reasons)))return 0;
    Json *detail=json_object_new_object();
    if(!copy_field(out,"backend",status)||!copy_field(detail,"available",local)||
       !(ready?json_object_object_add(detail,"reason",NULL)==0:copy_field(detail,"reason",local))){
        json_object_put(detail);return 0;
    }
    return add_value(out,"local",detail);
}

static Json *cli_remote_settings_find(Json *rows,const char *name){
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i);
        if(text_is(field(row,"name"),name))return row;
    }
    return NULL;
}

/* 与设置列表显示相同的登记信息。两个本机路径只供终端核对，不进入 JSON。 */
static const char *const cli_remote_settings_keys[]={"name","host","port","user","revision",NULL};

static int cli_remote_settings_terminal(void){
    struct stat in,out;
    return isatty(STDIN_FILENO)&&isatty(STDERR_FILENO)&&
           !fstat(STDIN_FILENO,&in)&&!fstat(STDERR_FILENO,&out)&&in.st_rdev==out.st_rdev;
}

static void cli_remote_settings_display(Json *row){
    fprintf(stderr,CLI_UI(label_port_identity_file_f7fd405a),json_object_get_string(field(row,"user")),
            json_object_get_string(field(row,"host")),json_object_get_int(field(row,"port")));
    print_review_arguments(json_object_get_string(field(row,"identity")));
    fputs(CLI_UI(label_known_hosts_file_81b0e0ee),stderr);
    print_review_arguments(json_object_get_string(field(row,"known_hosts")));
    fputc('\n',stderr);
}

static int cli_remote_settings_confirm(const char *identity,const char *name,int64_t revision,
                                       Json *current,Json *proposed){
    const char *word=proposed?"save":"remove";
    fprintf(stderr,CLI_UI(label_identity_registration_revision_ll_4aa162c9),identity,name,(long long)revision);
    if(current){fputs(CLI_UI(label_current_f1560699),stderr);cli_remote_settings_display(current);}
    if(proposed){fputs(CLI_UI(label_new_31812f2d),stderr);cli_remote_settings_display(proposed);}
    fputs(proposed?CLI_UI(label_save_this_target_for_ae35049b):
                   CLI_UI(label_remove_only_this_registration_8afdfb23),stderr);
    if(fflush(stderr)||ferror(stderr)||tcflush(STDIN_FILENO,TCIFLUSH))return 0;
    fprintf(stderr,CLI_UI(label_type_confirm_cancel_75586e6a),word);
    if(fflush(stderr)||ferror(stderr))return 0;
    char answer[32];
    ssize_t length=read(STDIN_FILENO,answer,sizeof answer);
    size_t n=strlen(word);
    return length==(ssize_t)(n+1)&&!memcmp(answer,word,n)&&answer[n]=='\n';
}

static Json *cli_remote_settings_entry(char **args,int64_t port,Json *retain){
    Json *entry=json_object_new_object();
    if(add_text(entry,"name",args[0])&&add_text(entry,"host",args[1])&&
       add_value(entry,"port",json_object_new_int64(port))&&add_text(entry,"user",args[3])&&
       (retain?copy_field(entry,"identity",retain):add_text(entry,"identity",args[4]))&&
       (retain?copy_field(entry,"known_hosts",retain):add_text(entry,"known_hosts",args[5]))&&
       cli_remote_settings_target(entry))return entry;
    json_object_put(entry);return NULL;
}

/* 只提交保存或移除，保留 C 服务的预期版本检查及非复用版本序列。提交回执
 * 与同一写租约下的读回必须一致，不因回执缺失或读回失败自动重试。 */
static int cli_remote_settings_write(dc_store *store,const char *name,int64_t revision,
                                     Json *entry,Json *out,int *code,const char **error){
    Json *q=json_object_new_object(),*response=NULL,*rows=NULL;
    int ok=0;
    if(!add_text(q,"op",entry?"remote_hosts.save":"remote_hosts.remove")||
       !add_value(q,"expectedRevision",json_object_new_int64(revision))||
       !(entry?add_value(q,"host",json_object_get(entry)):add_text(q,"name",name)))goto done;
    response=dc_remote_hosts_request(store,q);
    Json *reason=field(response,"error"),*data=field(response,"data");
    if(!entry&&text_is(reason,CLI_ORIGINAL_notice_remote_host_use_15011c1d)){
        *code=69;*error=CLI_ORIGINAL_notice_local_job_still_uses_b8aaa2f0;goto done;
    }
    if(!entry&&text_is(reason,CLI_ORIGINAL_notice_remote_host_usage_unavailable_93520338)){
        *code=1;*error=CLI_ORIGINAL_notice_cannot_verify_local_job_1cfa1d15;goto done;
    }
    if(text_is(reason,CLI_ORIGINAL_notice_remote_host_changed_reload_94f036ba)||text_is(reason,CLI_ORIGINAL_notice_remote_host_settings_busy_5fc29a6b)){
        *code=69;*error=CLI_ORIGINAL_notice_remote_host_registration_busy_2eca3684;goto done;
    }
    if(!json_object_is_type(field(response,"ok"),json_type_boolean)||
       !json_object_get_boolean(field(response,"ok")))goto done;
    *error=CLI_ORIGINAL_notice_cannot_verify_the_registration_3a7d44b5;
    rows=cli_remote_settings_rows(store);
    if(!rows)goto done;
    Json *saved=cli_remote_settings_find(rows,name);
    if(!entry)ok=!saved&&!data&&add_text(out,"removed",name)&&
        add_value(out,"revision",json_object_new_int64(revision));
    else ok=saved&&json_object_get_int64(field(saved,"revision"))>revision&&
        json_object_equal(data,saved)&&copy_field(entry,"revision",saved)&&json_object_equal(entry,saved)&&
        add_value(out,"registration",public_row(saved,cli_remote_settings_keys));
done:
    json_object_put(rows);json_object_put(response);json_object_put(q);
    return ok;
}

static Json *cli_remote_settings_update(const cli_desktop_target *target,const char *cmd,int count,
                                        char **args,int64_t revision,int from_stdin,int *code,const char **error){
    int list=!strcmp(cmd,"remote-host-list"),show=!strcmp(cmd,"remote-host-show");
    int save=!strcmp(cmd,"remote-host-save"),remove=!strcmp(cmd,"remote-host-remove");
    int environment=!strcmp(cmd,"command-environment-status");
    int paths=show&&count==2&&!strcmp(args[1],"paths");
    int keep=save&&revision>0&&count==5&&!strcmp(args[4],"keep-paths");
    int64_t offset=0,limit=8,port=0;
    *code=64;
    *error=environment?CLI_ORIGINAL_notice_command_environment_status_requir_509fb4c6:
                       CLI_ORIGINAL_notice_invalid_remote_host_command_dac97b6f;
    if(!cli_desktop_id(target->expected)||from_stdin||count<0)return NULL;
    if(environment){
        if(count||revision!=-1)return NULL;
    }else if(list){
        if(revision!=-1||count>2||(count&&(offset=cli_desktop_number(args[0],128))<0)||
           (count==2&&(limit=cli_desktop_number(args[1],128))<1))return NULL;
    }else{
        if(!count||!dc_remote_host_name(args[0]))return NULL;
        if(show){if(revision!=-1||(count!=1&&!paths))return NULL;}
        else if(save){
            if(revision<0||(!keep&&count!=6)||(port=cli_desktop_number(args[2],65535))<1)return NULL;
        }else if(!remove||revision<=0||count!=1)return NULL;
    }
    const char *name=list||environment?NULL:args[0];
    Json *identity=cli_desktop_identity(target),*rows=NULL,*entry=NULL,*current=NULL,*out=NULL;
    dc_identity_catalog *catalog=NULL;
    dc_store *store=NULL;
    int ok=0;
    *code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;
    if(!identity)goto done;
    const char *request=environment?"{\"op\":\"command.environment.status\"}":"{\"op\":\"remote_hosts.list\"}";
    rows=desktop_response(dc_read_identity_domain(json_object_get_string(field(identity,"directory")),
        target->expected,request,cli_remote_settings_reader));
    Json *reason=field(rows,"error");
    if(!rows||text_is(reason,"identity_not_bound")||text_is(reason,"identity_access_denied")||
       text_is(reason,"identity_storage_error")||!same_identity(target,identity))goto done;
    *code=1;*error=environment?CLI_ORIGINAL_notice_cannot_verify_command_environment_e10d2c1a:CLI_ORIGINAL_notice_remote_host_registrations_unavail_45ab2450;
    out=json_object_new_object();
    if(!add_text(out,"identity",target->expected))goto done;
    if(environment){ok=cli_remote_settings_environment(out,rows);goto done;}
    if(!json_object_is_type(rows,json_type_array))goto done;
    if(list){
        ok=add_page(out,"hosts",rows,cli_remote_settings_keys,(int)offset,(int)limit)&&
           add_value(out,"total",json_object_new_int64((int64_t)json_object_array_length(rows)));
        goto done;
    }
    Json *old=cli_remote_settings_find(rows,name);
    if(show&&!old){*error=CLI_ORIGINAL_notice_remote_host_registration_not_74557206;goto done;}
    if(!show){
        if((old?json_object_get_int64(field(old,"revision")):0)!=revision){
            *code=69;*error=CLI_ORIGINAL_notice_remote_host_registration_changed_25a8256d;goto done;
        }
        if(!old&&json_object_array_length(rows)>=128){*error=CLI_ORIGINAL_notice_remote_host_limit_reached_bb1cbe50;goto done;}
        if(save){
            entry=cli_remote_settings_entry(args,port,keep?old:NULL);
            if(!entry){*code=64;*error=CLI_ORIGINAL_notice_invalid_remote_host_user_9858531c;goto done;}
        }
    }
    if((!show||paths)&&!cli_remote_settings_terminal()){
        *code=64;*error=CLI_ORIGINAL_notice_viewing_paths_and_changing_3df64f95;goto done;
    }
    if(show){
        if(paths){
            fprintf(stderr,CLI_UI(label_identity_registration_revision_ll_4aa162c9),target->expected,name,
                (long long)json_object_get_int64(field(old,"revision")));
            cli_remote_settings_display(old);
            if(fflush(stderr)||ferror(stderr))goto done;
        }
        ok=add_value(out,"registration",public_row(old,cli_remote_settings_keys));
        goto done;
    }
    *error=CLI_ORIGINAL_notice_remote_host_change_cancelled_1ba99292;
    if(!cli_remote_settings_confirm(target->expected,name,revision,old,entry))goto done;

    /* 确认期间不持有写租约。锁内核对目录归属及完整旧值，包括不在回执中的路径。
     * 地址编辑不能沿用在确认期间被另一写者替换的路径或同名新登记。 */
    *code=69;*error=CLI_ORIGINAL_notice_desktop_writer_busy_selected_59bc54ef;
    if(!same_identity(target,identity))goto done;
    /* 登记主机时不启动任务宿主，避免将其他聊天的未决请求标为中断。 */
    if(!acquire_identity(target,identity,&catalog))goto done;
    store=dc_open_grant_writer(json_object_get_string(field(identity,"directory")),target->expected);
    if(!store||dc_identity_access_error(store,target->expected)||!same_identity(target,identity))goto done;
    current=cli_remote_settings_rows(store);
    if(!current){*code=1;*error=CLI_ORIGINAL_notice_remote_host_registrations_unavail_45ab2450;goto done;}
    Json *latest=cli_remote_settings_find(current,name);
    if(old?(!latest||!json_object_equal(old,latest)):latest!=NULL){
        *error=CLI_ORIGINAL_notice_remote_host_registration_changed_25a8256d;goto done;
    }
    *code=1;*error=CLI_ORIGINAL_notice_remote_host_registration_write_df586fcf;
    if(!old&&json_object_array_length(current)>=128){*error=CLI_ORIGINAL_notice_remote_host_limit_reached_bb1cbe50;goto done;}
    ok=cli_remote_settings_write(store,name,revision,entry,out,code,error);
done:
    dc_close(store);dc_identity_close(catalog);
    json_object_put(current);json_object_put(entry);json_object_put(rows);json_object_put(identity);
    if(!ok){json_object_put(out);return NULL;}
    *code=0;*error=NULL;
    return out;
}
#endif
