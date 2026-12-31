/* 只解析明确定义的命令，桌面操作和 Compact 的配置、会话及授权互不混用。 */
static const cli_desktop_group *desktop_group(const char *cmd){
    for(const cli_desktop_group *g=cli_desktop_groups();g->update;g++){
        for(size_t i=0;i<sizeof g->prefix/sizeof g->prefix[0]&&g->prefix[i];i++){
            size_t n=strlen(g->prefix[i]);
            if(n&&g->prefix[i][n-1]=='-'){
                if(!strncmp(cmd,g->prefix[i],n)&&cmd[n])return g;
            }else if(!strcmp(cmd,g->prefix[i]))return g;
        }
    }
    return NULL;
}
static int desktop_manage(const cli_desktop_group *group,const cli_desktop_target *target,const char *cmd,
                          int count,char **args,int64_t revision,int from_stdin,int json){
    if(!target->expected&&strcmp(cmd,"identity-current")&&strcmp(cmd,"identity-list"))
        return issue(json,CLI_ORIGINAL_notice_supply_identity_for_the_0b169a0f,64);
    const char *error=NULL;
    int code=1;
    struct json_object *answer=group->update(target,cmd,count,args,revision,from_stdin,&code,&error);
    if(!answer||code){
        json_object_put(answer);
        return issue(json,error?error:CLI_ORIGINAL_notice_desktop_request_failed_f1c3a542,code?code:1);
    }
    print_json(answer);
    json_object_put(answer);
    return 0;
}

static int desktop_view(const cli_desktop_target *target,const char *cmd,int count,char **args,int json){
    const char *id=NULL,*selector=NULL;
    int64_t offset=0;
    int limit=25;
    if(!strcmp(cmd,"model")){
        if(count!=1&&count!=2)return usage();
        id=args[0];
        if(count==2)selector=args[1];
    }else if(!strcmp(cmd,"actions")||!strcmp(cmd,"receipts")||!strcmp(cmd,"grants")){
        if(count<1||count>2)return usage();
        id=args[0];
        if(count==2&&(offset=cli_desktop_number(args[1],INT64_MAX))<=0)return usage();
    }else if(!strcmp(cmd,"schedules")){
        if(count!=1&&count!=3)return usage();
        id=args[0];
        if(count==3){
            offset=cli_desktop_number(args[1],INT64_MAX);
            selector=args[2];
            if(offset<0||!cli_desktop_id(selector))return usage();
        }
    }else if(!strcmp(cmd,"permissions")||!strcmp(cmd,"progress")||!strcmp(cmd,"goal")||
             !strcmp(cmd,"session")||!strcmp(cmd,"project")){
        if(count!=1)return usage();
        id=args[0];
    }else{
        if(!strcmp(cmd,"messages")){
            if(!count)return usage();
            id=*args++;count--;
        }
        if(count>2)return usage();
        if(count)offset=cli_desktop_number(args[0],INT_MAX);
        if(count==2)limit=(int)cli_desktop_number(args[1],100);
        if(offset<0||limit<1)return usage();
        if(!count&&!strcmp(cmd,"providers"))limit=0;
    }
    if((!strcmp(cmd,"receipts")||!strcmp(cmd,"grants")||!strcmp(cmd,"goal")||!strcmp(cmd,"schedules"))&&
       !cli_desktop_id(id))return usage();
    int code=1;
    struct json_object *view=cli_desktop_view(target,cmd,id,selector,offset,limit,&code);
    if(!view)return issue(json,code==69?CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1:
        CLI_ORIGINAL_notice_desktop_view_unavailable_check_c6308c01,code);
    print_json(view);json_object_put(view);
    return 0;
}
/* 共享身份快照的 SQLite 忙等待可能长于用户给的总期限。只在一次性 wait
 * 进程里兜底。信号中仅写固定摘要并退出，不调用 JSON、数据库或任务服务。 */
static void desktop_wait_timeout(int signal_number){
    static const char message[]="{\"ok\":false,\"data\":{\"error\":\"wait_timeout\"}}\n";
    (void)signal_number;
    while(write(STDOUT_FILENO,message,sizeof message-1)<0&&errno==EINTR){}
    _exit(124);
}
static int desktop_wait(const cli_desktop_target *target,int count,char **args,int json){
    if(count<1||count>2||!*args[0]||strlen(args[0])>128||
       args[0][strspn(args[0],"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-")])return usage();
    int64_t seconds=count==2?cli_desktop_number(args[1],3600):30;
    if(seconds<1)return usage();
    struct sigaction deadline={0};
    deadline.sa_handler=desktop_wait_timeout;
    sigemptyset(&deadline.sa_mask);
    sigset_t alarm_signal;
    sigemptyset(&alarm_signal);
    sigaddset(&alarm_signal,SIGALRM);
    if(sigaction(SIGALRM,&deadline,NULL)||sigprocmask(SIG_UNBLOCK,&alarm_signal,NULL))
        return issue(json,CLI_ORIGINAL_notice_cannot_set_wait_deadline_3c978178,1);
    alarm((unsigned)seconds);
    int code=1;
    struct json_object *result=cli_desktop_wait(target,args[0],(unsigned)seconds,&code);
    alarm(0);
    if(!result)return issue(json,code==69?CLI_ORIGINAL_notice_desktop_owner_selected_identity_ee6a0788:
        CLI_ORIGINAL_notice_invalid_unavailable_task_status_5da56c4d,code);
    print_json(result);json_object_put(result);
    return code;
}
static int desktop_edit_fields(const char *cmd,int count){
    if(!strcmp(cmd,"goal-detail"))return 1;
    if(!strcmp(cmd,"goal-create"))return count==2?2:1;
    if(!strcmp(cmd,"goal-edit"))return count==3?3:2;
    if(!strcmp(cmd,"goal-limit"))return 3;
    if(!strcmp(cmd,"goal-pause")||!strcmp(cmd,"goal-resume"))return 2;
    if(!strcmp(cmd,"draft"))return 1;
    if(!strcmp(cmd,"draft-save")||!strcmp(cmd,"draft-clear"))return 2;
    if(!strcmp(cmd,"provider-add"))return 4;
    if(!strcmp(cmd,"model-add"))return 5;
    if(!strcmp(cmd,"model-add-batch"))return count?count:1;
    if(!strcmp(cmd,"model-edit")||!strcmp(cmd,"project-add"))return 3;
    if(!strcmp(cmd,"session-add"))return count==3?3:2;
    if(!strcmp(cmd,"provider-rename")||!strcmp(cmd,"switch-model")||!strcmp(cmd,"project-rename")||
       !strcmp(cmd,"session-rename")||(!strcmp(cmd,"permissions")&&count==2))return 2;
    if(!strcmp(cmd,"session-pin")||!strcmp(cmd,"session-unpin")||
       !strcmp(cmd,"session-archive")||!strcmp(cmd,"session-unarchive"))return 1;
    return 0;
}
static int task_field(struct json_object *params,const char *name,struct json_object *value){
    if(value&&!json_object_object_add(params,name,value))return 1;
    json_object_put(value);
    return 0;
}
static int desktop_task(const cli_desktop_target *target,const char *cmd,int count,char **args,int json,
                        int from_stdin,int terminal_approval,int ptc_only,int persistent_shell){
    struct json_object *params=json_object_new_object();
    if(!params)return issue(json,CLI_ORIGINAL_notice_cannot_allocate_task_request_0208b5a0,AH_FAILED);
    int ok=1;
    if(!strcmp(cmd,"catalog")){
        if(count){
            if((count!=3&&count!=4)||(strcmp(args[0],"providers")&&strcmp(args[0],"models")&&
               strcmp(args[0],"projects")))goto invalid;
            int64_t offset=cli_desktop_number(args[1],INT64_MAX);
            int limit=(int)cli_desktop_number(args[2],100);
            if(offset<0||limit<1||(count==4&&(!*args[3]||strlen(args[3])>128)))goto invalid;
            ok=task_field(params,"section",json_object_new_string(args[0]))&&
               task_field(params,"offset",json_object_new_int64(offset))&&
               task_field(params,"limit",json_object_new_int(limit));
            if(count==4)ok=ok&&task_field(params,"snapshot",json_object_new_string(args[3]));
        }
    }else if((!strcmp(cmd,"status")&&count>=1&&count<=3)||(!strcmp(cmd,"cancel")&&count==1)){
        ok=task_field(params,"task_id",json_object_new_string(args[0]));
        for(int n=1;ok&&n<count;n++){
            int value=(int)cli_desktop_number(args[n],INT_MAX);
            if(value<0)goto invalid;
            ok=task_field(params,n==1?"offset":"limit",json_object_new_int(value));
        }
    }else if(!strcmp(cmd,"request")&&count==1){
        if(!*args[0]||strlen(args[0])>128||args[0][strspn(args[0],"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")])goto invalid;
        ok=task_field(params,"request_id",json_object_new_string(args[0]));
    }else if(!strcmp(cmd,"continue")&&count==2){
        ok=task_field(params,"task_id",json_object_new_string(args[0]))&&
            task_field(params,"request_id",json_object_new_string(args[1]));
    }else if(!strcmp(cmd,"start")||!strcmp(cmd,"followup")){
        int start=!strcmp(cmd,"start");
        int prefix=start?3:2;
        int extra=count-prefix-(from_stdin?0:1);
        if(extra<0||extra>1)goto invalid;
        const char *option=extra?args[count-1]:NULL;
        const char *tools=start?(option?"ask":"none"):(option?option:terminal_approval==CLI_REVIEW_CHAT?"ask":"none");
        if(terminal_approval&&strcmp(tools,"ask"))goto invalid;
        char *body=from_stdin?read_prompt(65536):NULL;
        if(from_stdin&&!body){
            json_object_put(params);
            return issue(json,CLI_ORIGINAL_notice_stdin_requires_one_nonempty_ac52ec9a,64);
        }
        if(start){
            ok=task_field(params,"provider",json_object_new_string(args[0]))&&
               task_field(params,"model",json_object_new_string(args[1]))&&
               (!option||task_field(params,"project_id",json_object_new_string(option)));
        }else ok=task_field(params,"chat_id",json_object_new_string(args[0]));
        ok=ok&&task_field(params,"request_id",json_object_new_string(args[prefix-1]))&&
            task_field(params,"prompt",json_object_new_string(body?body:args[prefix]))&&
            task_field(params,"tools",json_object_new_string(tools));
        free(body);
        if(terminal_approval)ok=ok&&task_field(params,"approval",
            json_object_new_string(terminal_approval==CLI_REVIEW_CHAT?"saved":"terminal"));
        if(persistent_shell)ok=ok&&task_field(params,"persistent_shell",json_object_new_boolean(1));
        if(ptc_only)ok=ok&&task_field(params,"ptc_only",json_object_new_boolean(1));
    }else goto invalid;
    if(!ok){json_object_put(params);return issue(json,CLI_ORIGINAL_notice_cannot_allocate_task_parameters_1d047631,AH_FAILED);}
    struct json_object *result=cli_desktop_command(target,cmd,params);
    json_object_put(params);
    if(!result)return issue(json,CLI_ORIGINAL_notice_native_desktop_owner_identity_9bc74964,69);
    int code=json_object_get_boolean(json_object_object_get(result,"ok"))?0:1;
    print_json(result);json_object_put(result);
    return code;
invalid:
    json_object_put(params);
    return usage();
}
