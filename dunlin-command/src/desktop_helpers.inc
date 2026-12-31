/* 辅助任务属于活跃工作台。重新打开写库会触发崩溃恢复，绝不能在命令行抢占或重建任务。 */
#if defined(__APPLE__) || defined(__linux__)
#include "../../desktop/model_helpers.h"

static const char *cli_helpers_help(void){
    return CLI_ORIGINAL_notice_model_helpers_for_the_7d19f001
           CLI_ORIGINAL_help_helper_list_eligible_queued_24e84191
#ifdef __APPLE__
           CLI_ORIGINAL_help_helper_history_newest_receipts_f9260b04
#endif
           CLI_ORIGINAL_help_helper_show_check_request_fa57373a
           CLI_ORIGINAL_help_revision_helper_run_revision_4da2c3fc
           CLI_ORIGINAL_help_requires_live_copilot_owner_3d6eca74;
}

static int cli_helpers_id(const char *id){
    return id&&strlen(id)==32&&strspn(id,"0123456789abcdef")==32;
}

/* pending 只代表此刻可领取。取消和执行接口的布尔返回都不能证明最终状态。 */
static Json *cli_helpers_read(Json *identity,const char *id){
    const char *dir=json_object_get_string(field(identity,"directory")),*user=desktop_id_value(field(identity,"id"));
    if(id){
        char request[96];
        snprintf(request,sizeof request,"{\"op\":\"helpers.status\",\"id\":\"%s\"}",id);
        Json *row=reply(dc_read_identity_domain(dir,user,request,dc_helpers_status));
        if(text_is(field(row,"id"),id)&&desktop_id_value(field(row,"model"))&&
           json_object_is_type(field(row,"state"),json_type_string)&&
           json_object_get_int64(field(row,"revision"))>0)return row;
        json_object_put(row);
        return NULL;
    }
    Json *reply=desktop_response(dc_read_identity_view(dir,user,"{\"op\":\"helpers.pending\"}"));
    Json *rows=field(reply,"data"),*out=NULL;
    if(json_object_get_boolean(field(reply,"ok"))&&json_object_is_type(rows,json_type_array)&&
       json_object_array_length(rows)<=64){
        out=json_object_new_array();
        for(size_t i=0;i<json_object_array_length(rows);i++){
            Json *row=json_object_array_get_idx(rows,i),*revision=field(row,"revision");
            static const char *const keys[]={"id","model","revision",NULL};
            Json *item=NULL;
            if(!cli_helpers_id(desktop_id_value(field(row,"id")))||!desktop_id_value(field(row,"model"))||
               !json_object_is_type(revision,json_type_int)||json_object_get_int64(revision)<1||
               !(item=public_row(row,keys))||json_object_array_add(out,item)){
                json_object_put(item);
                json_object_put(out);out=NULL;break;
            }
        }
    }
    json_object_put(reply);
    return out;
}

static int cli_helpers_ready(Json *identity,Json *row,int run,int64_t revision){
    if(!row||json_object_get_int64(field(row,"revision"))!=revision)return 0;
    if(!text_is(field(row,"state"),"queued"))return !run&&text_is(field(row,"state"),"running");
    if(!run)return 1;
    Json *rows=cli_helpers_read(identity,NULL);
    int found=0;
    for(size_t i=0;rows&&i<json_object_array_length(rows);i++){
        Json *job=json_object_array_get_idx(rows,i);
        if(json_object_equal(field(job,"id"),field(row,"id"))&&json_object_equal(field(job,"model"),field(row,"model"))&&
           json_object_get_int64(field(job,"revision"))==revision)found=1;
    }
    json_object_put(rows);
    return found;
}

static Json *cli_helpers_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                                int64_t revision,int from_stdin,int *code,const char **error){
    int list=!strcmp(cmd,"helper-list"),show=!strcmp(cmd,"helper-show");
    int history=0;
#ifdef __APPLE__
    history=!strcmp(cmd,"helper-history");
#endif
    int run=!strcmp(cmd,"helper-run"),cancel=!strcmp(cmd,"helper-cancel");
    *code=64;*error=CLI_ORIGINAL_notice_expected_identity_helper_list_87eade4d;
    if(!cli_desktop_id(target->expected)||from_stdin||(!list&&!show&&!run&&!cancel&&!history)||
       (history?count>1:count!=(list?0:1))||(count&&!cli_helpers_id(args[0]))||
       ((run||cancel)?revision<1:revision!=-1))return NULL;
    if((run||cancel)&&(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO))){
        *error=CLI_ORIGINAL_notice_helper_run_and_helper_bceca6b8;
        return NULL;
    }
    *code=69;*error=CLI_ORIGINAL_notice_current_desktop_identity_unavaila_22b153f5;
    Json *identity=cli_desktop_identity(target);
    if(!identity)return NULL;
    const char *id=count?args[0]:NULL;
#ifdef __APPLE__
    if(history){
        char request[112];
        if(id)snprintf(request,sizeof request,"{\"op\":\"helpers.history\",\"before\":\"%s\"}",id);
        else snprintf(request,sizeof request,"{\"op\":\"helpers.history\"}");
        const char *dir=json_object_get_string(field(identity,"directory"));
        Json *page=reply(dc_read_identity_domain(dir,target->expected,request,dc_helpers_history));
        int current=same_identity(target,identity);
        json_object_put(identity);
        if(!current){json_object_put(page);return NULL;}
        *code=1;*error=CLI_ORIGINAL_notice_helper_history_unavailable_cursor_e27ccbfe;
        Json *rows=field(page,"helpers");
        if(!json_object_is_type(rows,json_type_array)||json_object_array_length(rows)>64||
           !add_text(page,"identity",target->expected)){json_object_put(page);return NULL;}
        for(size_t i=0;i<json_object_array_length(rows);i++){
            if(!desktop_id_value(field(json_object_array_get_idx(rows,i),"model"))){
                json_object_put(page);return NULL;
            }
        }
        *code=0;*error=NULL;
        return page;
    }
#endif
    Json *row=cli_helpers_read(identity,id),*out=NULL,*q=NULL,*reply=NULL,*before=NULL;
    if(!same_identity(target,identity))goto done;
    *code=1;*error=CLI_ORIGINAL_notice_helper_unavailable_finished_busy_3e5c7efe;
    if(!row)goto done;
    if(run||cancel){
        if(!cli_helpers_ready(identity,row,run,revision))goto done;
        fprintf(stderr,CLI_UI(label_identity_helper_model_revision_035ea221),
                target->expected,id,desktop_id_value(field(row,"model")),(long long)revision,
                run?CLI_UI(label_request_title_from_the_11e308cc):
                    CLI_UI(label_request_cancellation_already_sent_591957ac));
        if(ferror(stderr)||!apply_confirmed()||ferror(stderr)){*error=CLI_ORIGINAL_notice_helper_action_declined_65323d04;goto done;}
        before=cli_helpers_read(identity,id);
        if(!cli_helpers_ready(identity,before,run,revision)||!json_object_equal(field(before,"model"),field(row,"model")))goto done;
        q=json_object_new_object();
        if(!add_text(q,"id",id)||!add_text(q,"action",run?"run":"cancel")||
           !add_text(q,"identity",target->expected)||!copy_field(q,"epoch",identity)||!copy_field(q,"revision",row))goto done;
        *code=69;*error=CLI_ORIGINAL_notice_live_copilot_unavailable_outcome_35fa9f71;
        if(!same_identity(target,identity))goto done;
        reply=cli_desktop_command(target,"helper",q);
        if(!json_object_get_boolean(field(reply,"ok"))||!json_object_is_type(field(reply,"data"),json_type_boolean)||
           !json_object_get_boolean(field(reply,"data")))goto done;
        /* 只轮询回执，不重送。运行中和请求取消都不等于终态。 */
        for(int i=0;i<24;i++){
            if(poll(NULL,0,100)<0||!same_identity(target,identity))goto done;
            json_object_put(row);row=cli_helpers_read(identity,id);
            if(!row||json_object_get_int64(field(row,"revision"))!=revision)goto done;
            Json *state=field(row,"state");
            if(!text_is(state,"queued")&&(run||!text_is(state,"running")))break;
        }
        if(text_is(field(row,"state"),"queued")||(cancel&&text_is(field(row,"state"),"running")))goto done;
    }
    if(!same_identity(target,identity))goto done;
    out=json_object_new_object();
    if(!add_text(out,"identity",target->expected)||!add_value(out,list?"helpers":"helper",json_object_get(row))){
        json_object_put(out);out=NULL;
    }
done:
    json_object_put(before);json_object_put(reply);json_object_put(q);json_object_put(row);json_object_put(identity);
    if(out){*code=0;*error=NULL;}
    return out;
}
#endif
