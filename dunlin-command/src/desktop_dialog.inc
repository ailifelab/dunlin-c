#ifdef __APPLE__
#include "view.h"
#endif
/* 前台对话与脚本共用本机协议。任何回包丢失都只允许按原请求号查询。 */
typedef struct {
    const cli_desktop_target *target;
    const char *chat;
    Json *identity;
    int force;
    int pending_input;
    int last_text_only;
    char last[65];
    char request[48];
} DesktopDialog;
static void dialog_signal(int sig){
    if(sig!=SIGINT)atomic_store(&dialog_exit,1);
    atomic_store(&dialog_interrupt,1);
}
static void dialog_print(Json *text){
    const char *s=json_object_is_type(text,json_type_string)?json_object_get_string(text):NULL;
    if(!s||strlen(s)!=(size_t)json_object_get_string_len(text)){fputs("–",stderr);return;}
    print_review_arguments(s);
}
/* 状态枚举只在终端显示处转换。聊天正文、标题、项目名、路径、ID 保留原文。 */
static void dialog_label(Json *value){
    const char *s=json_object_is_type(value,json_type_string)?json_object_get_string(value):NULL;
    if(s&&strlen(s)==(size_t)json_object_get_string_len(value))print_review_arguments(CLI_DIAGNOSTIC(s));
    else dialog_print(value);
}
static void dialog_message(Json *text){
#ifdef __APPLE__
    /* 仅回答和历史记录允许换行。缩进续行以区分宿主提示，所有行仍逐一转义。
     * 审批、角色、请求号和错误状态继续使用单行格式。 */
    if(json_object_is_type(text,json_type_string)){
        const char *raw=json_object_get_string(text);
        if(raw&&strlen(raw)==(size_t)json_object_get_string_len(text)&&strchr(raw,'\n')){
            char *copy=strdup(raw);
            if(copy){
                char *line=copy,*end;
                while((end=strchr(line,'\n'))!=NULL){
                    *end=0;
                    print_review_arguments(line);
                    fputs("\n    ",stderr);
                    line=end+1;
                }
                print_review_arguments(line);
                free(copy);
                return;
            }
        }
    }
#endif
    dialog_print(text);
}
static int dialog_matches(DesktopDialog *d){return same_identity(d->target,d->identity);}
static Json *dialog_exchange(DesktopDialog *d,const char *op,Json *query){
    Json *identity=NULL,*reply=NULL;
    int peer=command_connect(d->target,&identity);
    if(peer>=0){
        if(json_object_equal(identity,d->identity))reply=command_exchange(peer,op,query);
        close(peer);
    }
    json_object_put(identity);
    if(!dialog_matches(d)){json_object_put(reply);return NULL;}
    return reply;
}
static int dialog_status(DesktopDialog *d){
    int code;
    Json *view=cli_desktop_view(d->target,"session",d->chat,NULL,0,1,&code);
    Json *policy=cli_desktop_view(d->target,"permissions",d->chat,NULL,0,1,&code);
    Json *row=field(view,"session");
    int ok=row&&field(policy,"mode")&&dialog_matches(d);
    if(ok){
#ifdef __APPLE__
        cli_view_help(stderr,"\nDunlin Command\n");
        cli_view_field(CLI_UI(label_identity_999f23fc),d->target->expected);
        cli_view_field(CLI_UI(label_chat_460b3a7d),d->chat);
        cli_view_field(CLI_UI(label_title_7e8cd205),json_object_get_string(field(row,"title")));
        cli_view_field(CLI_UI(label_model_5e2c614c),json_object_get_string(field(row,"model")));
        cli_view_field(CLI_UI(label_project_98595978),json_object_get_string(field(row,"project")));
        const char *mode=json_object_get_string(field(policy,"mode"));
        char summary[192];
        snprintf(summary,sizeof summary,"%s (%s)",mode?CLI_DIAGNOSTIC(mode):"-",d->force?CLI_UI(label_review_each_call_2c033a59):CLI_UI(label_saved_policy_01fc1a1a));
        cli_view_field(CLI_UI(label_permissions_abccc78c),summary);
#else
        fprintf(stderr,"\n%s / %s   ",d->target->expected,d->chat);
        dialog_print(field(row,"title"));
        fputs("\nModel ",stderr);dialog_print(field(row,"model"));
        fputs("   Project ",stderr);dialog_print(field(row,"project"));
        fputs("   Permissions ",stderr);dialog_print(field(policy,"mode"));
        fputs(d->force?CLI_UI(label_review_each_call_99174d15):CLI_UI(label_saved_policy_fe691ec0),stderr);
#endif
    }else fputs(CLI_UI(label_desktop_session_saved_permissions_5ba72ba1),stderr);
    json_object_put(view);json_object_put(policy);return ok;
}
static void dialog_history(DesktopDialog *d,int offset){
    int code;
    Json *view=cli_desktop_view(d->target,"messages",d->chat,NULL,offset,10,&code);
    Json *rows=field(view,"messages");
    if(!json_object_is_type(rows,json_type_array)||!dialog_matches(d))fputs(CLI_UI(label_history_unavailable_f9a887db),stderr);
    else{
        size_t count=json_object_array_length(rows);
        if(!count)fputs(CLI_UI(label_messages_here_983038ec),stderr);
        for(size_t i=0;i<count;i++){
            Json *message=json_object_array_get_idx(rows,i);
            dialog_label(field(message,"role"));fputs("> ",stderr);
            dialog_message(field(message,"content"));fputc('\n',stderr);
        }
        if(json_object_get_boolean(field(view,"has_more")))
            fprintf(stderr,CLI_UI(label_next_page_history_997bc934),json_object_get_int(field(view,"next_offset")));
    }
    json_object_put(view);
}
static int dialog_request_id(char target[48]){
    unsigned char bytes[16];
    if(!ah_os_random(bytes,sizeof bytes))return 0;
    memcpy(target,"tty_",4);
    for(size_t i=0;i<sizeof bytes;i++)snprintf(target+4+i*2,3,"%02x",bytes[i]);
    return 1;
}
static void dialog_unknown(DesktopDialog *d){
    fprintf(stderr,CLI_UI(label_response_unavailable_use_request_ba0647dd),d->request);
}
static int dialog_result(DesktopDialog *d){
    int offset=0;
    if(!*d->last){fputs(CLI_UI(label_task_yet_e3fe202e),stderr);return 0;}
    for(;;){
        Json *query=json_object_new_object();
        int ok=add_text(query,"task_id",d->last)&&add_value(query,"offset",json_object_new_int(offset))&&
               add_value(query,"limit",json_object_new_int(16384));
        Json *reply=ok?dialog_exchange(d,"status",query):NULL,*job=field(reply,"data");
        json_object_put(query);
        if(!json_object_get_boolean(field(reply,"ok"))||!wait_job_valid(job,d->last)||
           (field(job,"chat_id")&&!text_is(field(job,"chat_id"),d->chat))){
            json_object_put(reply);dialog_unknown(d);return 0;
        }
        if(!offset){
            if(text_is(field(job,"state"),"waiting_budget"))
                fputs(CLI_UI(label_budget_paused_enter_continue_a02619ea),stderr);
            if(field(job,"diagnostic")){
                fputs(CLI_UI(label_task_diagnostic_26ffcd13),stderr);dialog_label(field(field(job,"diagnostic"),"status"));
                Json *http=field(field(job,"diagnostic"),"lastHttpStatus");
                if(http)fprintf(stderr,CLI_UI(label_a06759cb),json_object_get_int(http));
                fputc('\n',stderr);
            }
            if(json_object_get_boolean(field(job,"native_recovery_required")))
                fputs(CLI_UI(label_check_the_native_recovery_4564985b),stderr);
            if(field(job,"text"))fputs("Dunlin> ",stderr);
            else{fputs(CLI_UI(label_task_6b5b761f),stderr);dialog_label(field(job,"state"));}
        }
        int more=json_object_get_boolean(field(job,"has_more"));
        if(field(job,"text")){
            Json *body=field(job,"text");
#ifdef DUNLIN_CLI_LANGUAGES
            const char *raw=json_object_get_string(body);
            int complete=!offset&&!more&&!json_object_get_boolean(field(job,"result_truncated"))&&
                json_object_is_type(body,json_type_string)&&raw&&strlen(raw)==(size_t)json_object_get_string_len(body);
            const char *key=complete&&!text_is(field(job,"state"),"completed")?dc_language_source_key(raw):NULL;
            // 只有宿主失败时提供完整的本地报告。成功回答和历史消息一律使用原文。
            char *report=complete&&text_is(field(job,"state"),"failed")&&strchr(raw,'\n')
                ?dc_language_feedback_block((size_t)dc_language_preference_index(cli_language_code()),raw):NULL;
            if(report){
                Json *translated=json_object_new_string(report);
                dialog_message(translated?translated:body);
                json_object_put(translated);
                free(report);
            }
            else if(key&&(!strncmp(key,"command.notice_",15)||!strncmp(key,"feedback.",9)))dialog_label(body);
            else
#endif
                dialog_message(body);
        }
        int next=json_object_get_int(field(job,"next_offset"));
        if(!more&&json_object_get_boolean(field(job,"result_truncated")))
            fputs(CLI_UI(label_saved_preview_truncated_check_b589660f),stderr);
        json_object_put(reply);
        if(!more){fputc('\n',stderr);return 1;}
        if(next<=offset||next-offset>16384){fputs(CLI_UI(label_invalid_result_offset_fa67fc8b),stderr);return 0;}
        offset=next;
    }
}
#ifdef __APPLE__
/* 项目可在聊天打开期间切换策略，每次新消息都重新核对。这里仅收窄工具请求，
 * 实际派发仍由宿主校验绑定和策略。继续已有回合必须沿用原请求。 */
static int dialog_tool_request(DesktopDialog *d,Json *query){
    int code=0,ok=0;
    Json *view=cli_desktop_view(d->target,"session",d->chat,NULL,0,1,&code);
    Json *binding=field(field(view,"session"),"project"),*snapshot=NULL;
    const char *id=json_object_is_type(binding,json_type_string)?json_object_get_string(binding):NULL;
    if(!id||strlen(id)!=(size_t)json_object_get_string_len(binding))goto done;
    if(*id){
        snapshot=cli_desktop_view(d->target,"project",id,NULL,0,1,&code);
        Json *project=field(snapshot,"project"),*policy=field(project,"policy");
        if(!text_is(field(project,"id"),id))goto done;
        if(text_is(policy,"noTools")){
            ok=add_text(query,"tools","none");
            goto done;
        }
        if(!text_is(policy,"ask")&&!text_is(policy,"readOnly"))goto done;
    }
    ok=add_text(query,"tools","ask")&&add_text(query,"approval",d->force?"terminal":"saved");
done:
    json_object_put(snapshot);
    json_object_put(view);
    return ok&&dialog_matches(d);
}
#endif
static void dialog_send(DesktopDialog *d,const char *text){
    int resume=text==NULL;
    if(resume&&!*d->last){fputs(CLI_UI(label_paused_task_this_session_51958027),stderr);return;}
    char request[48];
    if(!dialog_request_id(request)){fputs(CLI_UI(label_cannot_allocate_request_5bd7667b),stderr);return;}
    Json *query=json_object_new_object();
    int ok=add_text(query,"request_id",request);
    if(resume)ok=ok&&add_text(query,"task_id",d->last);
    else ok=ok&&add_text(query,"chat_id",d->chat)&&add_text(query,"prompt",text)&&
#ifdef __APPLE__
            dialog_tool_request(d,query);
#else
            add_text(query,"tools","ask")&&add_text(query,"approval",d->force?"terminal":"saved");
#endif
    /* 只在首条新消息上消费选择。即使回包丢失，也不能带入下一条消息。 */
    if(!resume&&d->pending_input){
        d->pending_input=0;
        ok=ok&&cli_attach_turn(d->target,"followup",query);
    }
    if(!ok){json_object_put(query);fputs(CLI_UI(label_could_not_prepare_the_b2ff62a8),stderr);return;}
    int text_only=resume?d->last_text_only:text_is(field(query,"tools"),"none");
    fprintf(stderr,CLI_UI(label_request_9f7f56cc),request);
    Json *reply=dialog_exchange(d,resume?"continue":"followup",query);
    json_object_put(query);
    if(!reply&&dialog_matches(d)){
        /* 第一次写入的响应丢失时不生成第二个请求号，不重复投递。 */
        query=json_object_new_object();
        if(add_text(query,"request_id",request))reply=dialog_exchange(d,"request",query);
        json_object_put(query);
    }
    Json *job=field(reply,"data");
    const char *id=desktop_id_value(field(job,"id"));
    if(!json_object_get_boolean(field(reply,"ok"))||!id||(resume&&strcmp(id,d->last))){
        if(field(job,"error")){
            fputs(CLI_UI(label_request_unavailable_e96027fa),stderr);dialog_print(field(job,"error"));fputc('\n',stderr);
        }else fprintf(stderr,CLI_UI(label_check_request_before_resubmitting_23fa50c7),request);
        json_object_put(reply);return;
    }
    snprintf(d->last,sizeof d->last,"%s",id);
    d->last_text_only=text_only;
    snprintf(d->request,sizeof d->request,"%s",request);
    fprintf(stderr,CLI_UI(label_task_ctrl_cancel_ef685b5b),id);
    json_object_put(reply);
    review_task(d->target,d->last,d->identity,d->last_text_only);
    if(dialog_matches(d))dialog_result(d);
}
static void dialog_help(void){
#ifdef __APPLE__
    cli_view_help(stderr,CLI_UI(label_chat_commands_796a766d));
    cli_view_option("/status",CLI_UI(label_show_chat_settings_bb1009c7));
    cli_view_option("/history [OFFSET]",CLI_UI(label_read_saved_messages_b882c474));
    cli_view_option("/clear-input",CLI_UI(label_discard_pending_inputs_b36cffce));
    cli_view_option("/last",CLI_UI(label_read_the_last_task_e578ef2d));
    cli_view_option("/continue",CLI_UI(label_resume_budget_pause_45a660db));
    cli_view_option("/quit",CLI_UI(label_leave_this_chat_ff7cfded));
    cli_view_help(stderr,CLI_UI(dialog_shortcuts));
#else
    fputs("/status   Show this chat, model and tool policy\n"
          "/history [OFFSET]   Read 10 committed messages\n"
          "/clear-input   Discard any pending turn inputs before sending\n"
          "/last   Read the last task without repeating it\n"
          "/continue   Resume a budget pause\n"
          "/quit   Leave this chat   //text sends a literal slash\n"
          "Ctrl-C cancels the current request. Ctrl-D exits at the prompt.\n",stderr);
#endif
}
static int dialog_loop(void *opaque){
    DesktopDialog *d=opaque;
    if(!dialog_status(d))return 69;
    dialog_help();
    d->pending_input=d->target->path_count||d->target->digest_count||d->target->inbox;
    if(d->pending_input)fputs(CLI_UI(label_selected_inputs_apply_the_5ae246b3),stderr);
    char *line=malloc(65538);
    if(!line)return 1;
    int code=0;
    while(!atomic_load(&dialog_exit)){
        if(!dialog_matches(d)){code=69;break;}
        fputs(CLI_UI(label_you_bdccc920),stderr);fflush(stderr);
        struct pollfd input={STDIN_FILENO,POLLIN,0};
        int ready;
        do{
            ready=poll(&input,1,150);
            if(ready<0&&errno==EINTR)ready=0;
        }while(!ready&&!atomic_load(&dialog_interrupt));
        if(atomic_exchange(&dialog_interrupt,0)){fputc('\n',stderr);continue;}
        if(ready<1||!(input.revents&POLLIN))break;
        /* 仅在规范行模式下读取，单行最多一个提示。避免把残余字节当成下一次决定。 */
        ssize_t n=read(STDIN_FILENO,line,65537);
        if(n<0&&errno==EINTR)continue;
        if(n<=0)break;
        if(line[n-1]!='\n'||!ah_utf8_text(line,(size_t)n)){
            tcflush(STDIN_FILENO,TCIFLUSH);
            fputs(CLI_UI(label_enter_one_complete_line_7bd6c4b4),stderr);continue;
        }
        line[n-1]=0;
        if(!line[strspn(line," \t\r")])continue;
        if(!dialog_matches(d)){code=69;break;}
        if(!strcmp(line,"/quit")||!strcmp(line,"/exit")||!strcmp(line,"/q"))break;
        if(!strcmp(line,"/help"))dialog_help();
        else if(!strcmp(line,"/status"))dialog_status(d);
        else if(!strcmp(line,"/clear-input")){
            d->pending_input=0;
            fputs(CLI_UI(label_pending_turn_inputs_444abfbe),stderr);
        }
        else if(!strcmp(line,"/last"))dialog_result(d);
        else if(!strcmp(line,"/continue"))dialog_send(d,NULL);
        else if(!strcmp(line,"/history")||!strncmp(line,"/history ",9)){
            int64_t offset=line[8]?cli_desktop_number(line+9,INT_MAX-10):0;
            if(offset<0)fputs(CLI_UI(label_use_history_4720f862),stderr);
            else dialog_history(d,(int)offset);
        }else if(*line=='/'&&line[1]!='/')dialog_help();
        else dialog_send(d,line+(*line=='/'));
    }
    if(code==69)fputs(CLI_UI(label_desktop_identity_changed_leaving_84014a5f),stderr);
    free(line);
    return code;
}
int cli_desktop_chat(const cli_desktop_target *target,const char *chat,int force_review){
    struct termios settings;
    if(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO)||tcgetattr(STDIN_FILENO,&settings)||
       !(settings.c_lflag&ICANON)){
        fputs(CLI_UI(label_desktop_chat_needs_interactive_42c5a0e8),stderr);return 64;
    }
    DesktopDialog d={.target=target,.chat=chat,.force=force_review,.identity=cli_desktop_identity(target)};
    if(!d.identity){fputs(CLI_UI(label_unable_verify_the_selected_5a3a15bf),stderr);return 69;}
    struct sigaction handler={.sa_handler=dialog_signal},old[3];
    int signals[]={SIGINT,SIGTERM,SIGHUP},count=0,rc=69;
    sigemptyset(&handler.sa_mask);
    atomic_store(&dialog_exit,0);atomic_store(&dialog_interrupt,0);
    setvbuf(stdin,NULL,_IONBF,0);
    for(;count<3;count++)if(sigaction(signals[count],&handler,&old[count]))goto finish;
    Json *active=NULL;
    int peer=command_connect(target,&active);
    if(peer>=0){
        close(peer);
        if(json_object_equal(d.identity,active))rc=dialog_loop(&d);
        json_object_put(active);
    }else if(dialog_matches(&d))rc=cli_desktop_foreground(target,dialog_loop,&d);
finish:
    while(count>0){count--;sigaction(signals[count],&old[count],NULL);}
    json_object_put(d.identity);
    return rc;
}
