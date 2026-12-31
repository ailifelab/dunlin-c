/* 由桌面版命令引入。只管理原聊天的提醒，准入、回执和工具审批仍由宿主负责。 */
#include "dunlin/schedule_calendar.h"
#include "dunlin/schedule_zone_name.h"

static const char *cli_schedules_help(void){
    return
        CLI_ORIGINAL_help_reminders_require_identity_close_e7671571
        CLI_ORIGINAL_help_schedule_detail_read_title_e16a772d
        CLI_ORIGINAL_help_schedule_paused_schedule_due_7456fcdb
        CLI_ORIGINAL_help_schedule_history_read_delivery_b7fc65fb
        CLI_ORIGINAL_help_stdin_schedule_create_4327125d
        CLI_ORIGINAL_help_revision_stdin_schedule_edit_5245d455
        CLI_ORIGINAL_help_revision_schedule_pause_60be5c76
        CLI_ORIGINAL_help_revision_schedule_enable_schedule_800dc89c
        CLI_ORIGINAL_help_after_every_daily_7c5adb73
        CLI_ORIGINAL_help_weekly_mon_sun_cron_6e4eab4e
        CLI_ORIGINAL_help_use_sss_area_location_704c4188
        CLI_ORIGINAL_help_enabling_keeps_the_original_848837d8
        CLI_ORIGINAL_help_cancel_and_delete_both_1b305cf4;
}

typedef enum {
    CLI_SCHEDULES_DETAIL, CLI_SCHEDULES_PAUSED, CLI_SCHEDULES_DUE, CLI_SCHEDULES_HISTORY,
    CLI_SCHEDULES_CREATE, CLI_SCHEDULES_EDIT, CLI_SCHEDULES_PAUSE, CLI_SCHEDULES_ENABLE,
    CLI_SCHEDULES_CANCEL
} cli_schedules_action;

static int cli_schedules_integer(Json *v,int64_t min,int64_t max){
    return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>=min&&
        json_object_get_uint64(v)<=(uint64_t)max;
}
static const char *cli_schedules_string(Json *v,size_t limit){
    if(!json_object_is_type(v,json_type_string))return NULL;
    const char *text=json_object_get_string(v);
    size_t size=(size_t)json_object_get_string_len(v);
    return size&&size<=limit&&ah_utf8_text(text,size)?text:NULL;
}
static int cli_schedules_number(Json *row,const char *key,const char *arg,int64_t max){
    int64_t value=cli_desktop_number(arg,max);
    return value>=1&&add_value(row,key,json_object_new_int64(value));
}

/* 输入和详情共用同一字段白名单，禁止将持久化规则中的任意对象带入回显。 */
static int cli_schedules_timing(Json *out,Json *rule){
    Json *kind=field(rule,"kind");
    if(!cli_schedules_string(kind,8)||!copy_field(out,"kind",rule))return 0;
    int fields=json_object_object_length(rule);
    if(text_is(kind,"after")||text_is(kind,"every"))
        return fields==2&&cli_schedules_integer(field(rule,"seconds"),
            text_is(kind,"every")?DL_SCHEDULE_MIN_RATE_SECONDS:1,DL_SCHEDULE_MAX_MS/1000)&&
            copy_field(out,"seconds",rule);
    int at=text_is(kind,"at"),weekly=text_is(kind,"weekly");
    if(at&&fields==2)return cli_schedules_integer(field(rule,"utcMs"),1,DL_SCHEDULE_MAX_MS)&&
        copy_field(out,"utcMs",rule);
    const char *zone=cli_schedules_string(field(rule,"timeZone"),255);
    if(!dl_schedule_zone_canonical(zone)||!copy_field(out,"timeZone",rule))return 0;
    dl_schedule_calendar calendar;
    if(text_is(kind,"cron")){
        const char *expr=cli_schedules_string(field(rule,"expression"),32768);
        return fields==3&&dl_schedule_calendar_cron(expr,&calendar)==DL_SCHEDULE_OK&&
            copy_field(out,"expression",rule);
    }
    if(at){
        const char *date=cli_schedules_string(field(rule,"date"),10);
        if(fields!=4||!date||strlen(date)!=10||date[4]!='-'||date[7]!='-'||
           strspn(date,"0123456789-")!=10||!copy_field(out,"date",rule))return 0;
    }else if(weekly){
        if(fields!=4||!cli_schedules_integer(field(rule,"weekdayMask"),1,127)||
           !copy_field(out,"weekdayMask",rule))return 0;
    }else if(fields!=3||!text_is(kind,"daily"))return 0;
    const char *clock=cli_schedules_string(field(rule,"time"),12);
    return dl_schedule_calendar_clock(DL_SCHEDULE_DAILY,clock,0,&calendar)==DL_SCHEDULE_OK&&
        copy_field(out,"time",rule);
}

static int cli_schedules_rule(Json *request,int n,char **a){
    if(n<2||n>4||!setting_label(a[0],8))return 0;
    Json *rule=json_object_new_object(),*timing=json_object_new_object();
    int ok=0;
    if(!add_text(rule,"kind",a[0]))goto done;
    if(n==2){
        if(!cli_schedules_number(rule,!strcmp(a[0],"at")?"utcMs":"seconds",a[1],DL_SCHEDULE_MAX_MS))goto done;
    }else{
        if(!setting_label(a[n-1],255)||!add_text(rule,"timeZone",a[n-1]))goto done;
        if(!strcmp(a[0],"cron")){
            if(n!=3||strlen(a[1])>32768||!add_text(rule,"expression",a[1]))goto done;
        }else{
            if(n==4){
                if(!strcmp(a[0],"at")){
                    if(strlen(a[1])!=10||!add_text(rule,"date",a[1]))goto done;
                }else if(!cli_schedules_number(rule,"weekdayMask",a[1],127))goto done;
            }
            const char *clock=a[n-2];
            char full[9];
            if(strlen(clock)==5){
                memcpy(full,clock,5);
                memcpy(full+5,":00",4);
                clock=full;
            }
            if(strlen(clock)>12||!add_text(rule,"time",clock))goto done;
        }
    }
    ok=cli_schedules_timing(timing,rule)&&add_value(request,"timing",json_object_get(timing));
done:
    json_object_put(rule);
    json_object_put(timing);
    return ok;
}

static int cli_schedules_parse(Json *request,const char *cmd,int n,char **a,int64_t revision,int input,
                               cli_schedules_action *action){
    static const struct {const char *name,*op;cli_schedules_action action;} commands[]={
        {"schedule-detail","schedule.get",CLI_SCHEDULES_DETAIL},
        {"schedule-paused","schedule.pausedPage",CLI_SCHEDULES_PAUSED},
        {"schedule-due","schedule.listPage",CLI_SCHEDULES_DUE},
        {"schedule-history","schedule.history",CLI_SCHEDULES_HISTORY},
        {"schedule-create","schedule.create",CLI_SCHEDULES_CREATE},
        {"schedule-edit","schedule.update",CLI_SCHEDULES_EDIT},
        {"schedule-pause","schedule.pause",CLI_SCHEDULES_PAUSE},
        {"schedule-enable","schedule.enable",CLI_SCHEDULES_ENABLE},
        {"schedule-cancel","schedule.delete",CLI_SCHEDULES_CANCEL},
        {"schedule-delete","schedule.delete",CLI_SCHEDULES_CANCEL}
    };
    size_t i=0;
    for(;i<sizeof commands/sizeof commands[0];i++)if(!strcmp(cmd,commands[i].name))break;
    if(i==sizeof commands/sizeof commands[0]||n<1||!cli_desktop_id(a[0])||
       !add_text(request,"chat",a[0])||!add_text(request,"op",commands[i].op))return 0;
    *action=commands[i].action;
    int create=*action==CLI_SCHEDULES_CREATE,edit=*action==CLI_SCHEDULES_EDIT;
    if((create&&!input)||(input&&!create&&!edit)||
       (*action<=CLI_SCHEDULES_CREATE?revision!=-1:revision<1||revision==INT64_MAX))return 0;
    if(*action==CLI_SCHEDULES_DETAIL)return n==2&&cli_desktop_id(a[1])&&add_text(request,"id",a[1]);
    if(*action==CLI_SCHEDULES_PAUSED||*action==CLI_SCHEDULES_DUE||*action==CLI_SCHEDULES_HISTORY){
        int history=*action==CLI_SCHEDULES_HISTORY;
        if(*action==CLI_SCHEDULES_DUE&&!add_value(request,"dueOnly",json_object_new_boolean(1)))return 0;
        if(n==1)return 1;
        if(n!=(history?4:3))return 0;
        Json *cursor=json_object_new_object();
        const char *id=history?a[1]:a[2];
        if(!add_value(request,history?"before":"after",cursor)||!cli_desktop_id(id)||
           !add_text(cursor,"id",id))return 0;
        if(history)return cli_schedules_number(cursor,"revision",a[2],INT64_MAX)&&
            cli_schedules_number(cursor,"occurrenceMs",a[3],DL_SCHEDULE_MAX_MS);
        return cli_schedules_number(cursor,"targetMs",a[1],DL_SCHEDULE_MAX_MS);
    }
    if(!create){
        if(n<3||!cli_desktop_id(a[1])||!add_text(request,"id",a[1])||
           !add_value(request,"revision",json_object_new_int64(revision))||
           !cli_schedules_number(request,"targetMs",a[2],DL_SCHEDULE_MAX_MS))return 0;
        if(!edit)return n==3;
    }
    int title=create?1:3;
    if(n<=title||!setting_label(a[title],480)||!add_text(request,"title",a[title]))return 0;
    if(n==title+1)return edit;
    return cli_schedules_rule(request,n-title-1,a+title+1);
}

static int cli_schedules_summary(Json *item,Json *row,const char *chat,int detail){
    static const char *const states[]={"active","paused","exhausted","cancelled",NULL};
    static const char *const kinds[]={"after","at","every","daily","weekly","cron",NULL};
    Json *rule=field(row,"timing");
    if(!text_is(field(row,"chat"),chat)||!desktop_id_value(field(row,"id"))||
       !known_value(field(row,"state"),states)||!known_value(field(rule,"kind"),kinds)||
       !cli_schedules_integer(field(row,"revision"),1,INT64_MAX)||
       !cli_schedules_integer(field(row,"targetMs"),1,DL_SCHEDULE_MAX_MS)||
       !copy_field(item,"id",row)||!copy_field(item,"state",row)||
       !copy_field(item,"revision",row)||!copy_field(item,"targetMs",row))return 0;
    if(!detail)return copy_field(item,"kind",rule);
    Json *timing=json_object_new_object();
    return add_value(item,"timing",timing)&&cli_schedules_timing(timing,rule)&&
        cli_schedules_string(field(row,"title"),480)&&cli_schedules_string(field(row,"prompt"),16384)&&
        copy_field(item,"title",row)&&copy_field(item,"prompt",row);
}

static int cli_schedules_receipt(Json *item,Json *row){
    static const char *const states[]={"running","completed","failed","stopped","interrupted","effect_unknown",NULL};
    static const char *const numbers[]={"revision","occurrenceMs","decisionMs","sourceSequence",NULL};
    return desktop_id_value(field(row,"id"))&&desktop_id_value(field(row,"run"))&&
        known_value(field(row,"state"),states)&&cli_schedules_integer(field(row,"revision"),1,INT64_MAX)&&
        cli_schedules_integer(field(row,"occurrenceMs"),1,DL_SCHEDULE_MAX_MS)&&
        cli_schedules_integer(field(row,"decisionMs"),json_object_get_int64(field(row,"occurrenceMs")),DL_SCHEDULE_MAX_MS)&&
        cli_schedules_integer(field(row,"sourceSequence"),0,INT64_MAX)&&copy_numbers(item,row,numbers)&&
        copy_field(item,"id",row)&&copy_field(item,"run",row)&&copy_field(item,"state",row);
}

static int cli_schedules_page(Json *out,Json *request,Json *data,cli_schedules_action action,const char *chat){
    int history=action==CLI_SCHEDULES_HISTORY,due=action==CLI_SCHEDULES_DUE;
    Json *rows=field(data,"items"),*next=field(data,"next"),*last=field(request,history?"before":"after");
    if(!json_object_is_type(rows,json_type_array)||json_object_array_length(rows)>64)return 0;
    Json *items=json_object_new_array();
    if(!add_value(out,history?"receipts":"schedules",items))return 0;
    if(due&&(!cli_schedules_integer(field(data,"asOfMs"),1,DL_SCHEDULE_MAX_MS)||
             !copy_field(out,"asOfMs",data)))return 0;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i);
        if(!history){
            const char *id=desktop_id_value(field(row,"id"));
            int64_t ms=json_object_get_int64(field(row,"targetMs")),previous=json_object_get_int64(field(last,"targetMs"));
            if(!id||!text_is(field(row,"state"),due?"active":"paused")||
               !cli_schedules_integer(field(row,"targetMs"),1,DL_SCHEDULE_MAX_MS)||
               (last&&(ms<previous||(ms==previous&&strcmp(id,desktop_id_value(field(last,"id")))<=0))))return 0;
            if(due&&ms>json_object_get_int64(field(data,"asOfMs")))return 0;
        }
        Json *item=json_object_new_object();
        if(!item||json_object_array_add(items,item)){json_object_put(item);return 0;}
        if(history?!cli_schedules_receipt(item,row):!cli_schedules_summary(item,row,chat,0))return 0;
        last=item;
    }
    if(next){
        static const char *const history_keys[]={"id","revision","occurrenceMs",NULL};
        static const char *const page_keys[]={"id","targetMs",NULL};
        const char *const *keys=history?history_keys:page_keys;
        Json *cursor=json_object_new_object();
        if(!add_value(out,"next",cursor)||json_object_array_length(items)!=64)return 0;
        for(size_t i=0;keys[i];++i)
            if(!json_object_equal(field(last,keys[i]),field(next,keys[i]))||!copy_field(cursor,keys[i],last))return 0;
    }
    return add_value(out,"has_more",json_object_new_boolean(next!=NULL));
}

static Json *cli_schedules_read(Json *identity,const char *chat,const char *id){
    Json *q=json_object_new_object(),*row=NULL;
    if(add_text(q,"op","schedule.get")&&add_text(q,"chat",chat)&&add_text(q,"id",id))
        row=read_desktop_data(identity,q);
    json_object_put(q);
    return row;
}

/* 显示经校验的定位信息，不将用户正文或终端控制字符混入确认提示。 */
static int cli_schedules_confirm(cli_schedules_action action,const char *identity,const char *chat,
                                 const char *id,int64_t revision,int64_t ms){
    return fprintf(stderr,CLI_UI(label_identity_chat_reminder_revision_9398ba46),
        identity,chat,id,(long long)revision,(long long)ms,
        action==CLI_SCHEDULES_ENABLE?
        CLI_UI(label_enable_this_reminder_overdue_5e7cf992):
        CLI_UI(label_cancel_all_future_deliveries_9ba7a860))>=0&&apply_confirmed();
}

static int cli_schedules_saved(Json *request,Json *row,cli_schedules_action action,Json *before){
    Json *state=field(row,"state"),*timing=field(request,"timing");
    int64_t revision=json_object_get_int64(field(request,"revision"));
    int64_t saved=json_object_get_int64(field(row,"revision"));
    if(timing){
        Json *zone=field(timing,"timeZone");
        if(zone&&!json_object_equal(timing,field(row,"timing"))&&
           !add_text(timing,"timeZone",dl_schedule_zone_canonical(json_object_get_string(zone))))return 0;
        if(!json_object_equal(timing,field(row,"timing")))return 0;
    }else if(!json_object_equal(field(before,"timing"),field(row,"timing"))||
             !json_object_equal(field(before,"targetMs"),field(row,"targetMs")))return 0;
    const char *const labels[]={"title","prompt",NULL};
    for(int i=0;labels[i];i++){
        Json *expected=field(request,labels[i]);
        if(!json_object_equal(expected?expected:field(before,labels[i]),field(row,labels[i])))return 0;
    }
    if(action==CLI_SCHEDULES_CREATE)return saved==1&&text_is(state,"active");
    if(!json_object_equal(field(row,"id"),field(request,"id")))return 0;
    if(action==CLI_SCHEDULES_EDIT)
        return json_object_equal(state,field(before,"state"))&&
            (saved==revision+1||(saved==revision&&json_object_equal(row,before)));
    return saved==revision+1&&text_is(state,action==CLI_SCHEDULES_CANCEL?"cancelled":
        action==CLI_SCHEDULES_ENABLE?"active":"paused");
}

static Json *cli_schedules_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                                  int64_t revision,int from_stdin,int *code,const char **error){
    cli_schedules_action action;
    Json *request=json_object_new_object(),*identity=NULL,*before=NULL,*reply_row=NULL,*row=NULL,*result=NULL,*out=NULL;
    dc_identity_catalog *catalog=NULL;
    dc_store *store=NULL;
    char *body=NULL;
    *code=64;*error=CLI_ORIGINAL_notice_invalid_reminder_arguments_check_bff5fd15;
    if(!cli_desktop_id(target->expected)||!cli_schedules_parse(request,cmd,count,args,revision,from_stdin,&action))goto done;
    int change=action>=CLI_SCHEDULES_CREATE,confirm=action==CLI_SCHEDULES_CANCEL||action==CLI_SCHEDULES_ENABLE;
    const char *chat=args[0],*id=desktop_id_value(field(request,"id"));
    if(confirm&&(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO))){
        *error=CLI_ORIGINAL_notice_enabling_cancelling_reminder_requ_123973c3;goto done;
    }
    identity=cli_desktop_identity(target);
    if(!identity){*code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;goto done;}
    if(from_stdin){
        body=desktop_input(16384);
        if(!body){*error=CLI_ORIGINAL_notice_expected_nonblank_prompt_bytes_92daf58d;goto done;}
        if(!same_identity(target,identity)){*code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_changed_f4a78bd1;goto done;}
        if(!add_text(request,"prompt",body)){*code=1;*error=CLI_ORIGINAL_notice_cannot_prepare_reminder_42f05254;goto done;}
    }
    *code=1;*error=CLI_ORIGINAL_notice_reminder_unavailable_check_the_edf675b3;
    if(!change){
        row=read_desktop_data(identity,request);
        if(!row)goto done;
    }else{
        /* 比较原始版本与已见的目标时间，重复投递并不增加版本。等待输入和确认时不持锁。 */
        if(id){
            before=cli_schedules_read(identity,chat,id);
            if(!before||!text_is(field(before,"id"),id)||!text_is(field(before,"chat"),chat))goto done;
            if(!json_object_equal(field(before,"revision"),field(request,"revision"))||
               !json_object_equal(field(before,"targetMs"),field(request,"targetMs"))){
                *code=69;*error=CLI_ORIGINAL_notice_reminder_changed_check_schedule_6db0dc8d;goto done;
            }
            int active=text_is(field(before,"state"),"active"),paused=text_is(field(before,"state"),"paused");
            if((!active&&!paused)||(action==CLI_SCHEDULES_PAUSE&&!active)||(action==CLI_SCHEDULES_ENABLE&&!paused)){
                *error=CLI_ORIGINAL_notice_invalid_change_for_this_ea93212d;goto done;
            }
            /* 不能让用户确认一条连详情都无法安全查看的旧规则。仍允许修订或取消。 */
            if(action==CLI_SCHEDULES_ENABLE){
                Json *preview=json_object_new_object();
                int valid=cli_schedules_summary(preview,before,chat,1);
                json_object_put(preview);
                if(!valid){*error=CLI_ORIGINAL_notice_invalid_reminder_edit_its_5be1c7fa;goto done;}
            }
            if(confirm&&!cli_schedules_confirm(action,target->expected,chat,id,revision,
                                              json_object_get_int64(field(request,"targetMs")))){
                *error=CLI_ORIGINAL_notice_reminder_change_declined_58d15830;goto done;
            }
        }
        *code=69;*error=CLI_ORIGINAL_notice_desktop_writer_busy_identity_ae55c440;
        if(!acquire_identity(target,identity,&catalog))goto done;
        /* 打开写宿主会恢复未结工作，先复用已有的会话空闲与授权预检。 */
        if(!goal_editable(identity,chat)){*code=1;*error=CLI_ORIGINAL_notice_chat_unavailable_not_idle_364d66c4;goto done;}
        store=acquire_store(identity);
        if(!store||!same_identity(target,identity))goto done;
        /* 一次性投递只把状态改为耗尽，版本和时间都可能与确认前相同。持锁后
         * 再核对完整记录，防止把已经交给宿主的输入误报为本次取消成功。 */
        if(before){
            Json *current=cli_schedules_read(identity,chat,id);
            int unchanged=current&&json_object_equal(before,current);
            json_object_put(current);
            if(!unchanged){*error=CLI_ORIGINAL_notice_reminder_changed_check_schedule_6db0dc8d;goto done;}
        }
        *code=1;*error=CLI_ORIGINAL_notice_chat_unavailable_not_idle_364d66c4;
        if(!goal_editable(identity,chat))goto done;
        *error=CLI_ORIGINAL_notice_reminder_change_unconfirmed_inspe_afba4a1d;
        const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
        if(!wire)goto done;
        reply_row=desktop_response(dc_workspace_request(store,wire));
        Json *saved=field(reply_row,"data"),*reason=field(reply_row,"error"),*ok=field(reply_row,"ok");
        if(!json_object_is_type(ok,json_type_boolean)||!json_object_get_boolean(ok)){
            if(text_is(reason,"schedule_stale")){*code=69;*error=CLI_ORIGINAL_notice_reminder_changed_check_schedule_6db0dc8d;}
            else if(text_is(reason,"schedule_invalid_timing")){*code=64;*error=CLI_ORIGINAL_notice_invalid_past_reminder_time_1035ad91;}
            else if(text_is(reason,"schedule_root_chat_required"))*error=CLI_ORIGINAL_notice_unarchived_root_chat_required_45cd18e0;
            goto done;
        }
        const char *saved_id=desktop_id_value(field(saved,"id"));
        if(!saved_id||!cli_schedules_saved(request,saved,action,before))goto done;
        row=cli_schedules_read(identity,chat,saved_id);
        if(!row||!json_object_equal(row,saved))goto done;
    }
    result=json_object_new_object();
    if(!add_text(result,"identity",target->expected)||!add_text(result,"chat",chat))goto done;
    if(change||action==CLI_SCHEDULES_DETAIL){
        Json *item=json_object_new_object();
        if(!add_value(result,"schedule",item)||(id&&!text_is(field(row,"id"),id))||
           !cli_schedules_summary(item,row,chat,!change))goto done;
    }else if(!cli_schedules_page(result,request,row,action,chat))goto done;
    out=result;
    result=NULL;
    *code=0;
done:
    if(identity&&!same_identity(target,identity)){
        json_object_put(out);out=NULL;
        *code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_changed_f4a78bd1;
    }
    dc_close(store);
    dc_identity_close(catalog);
    free(body);
    json_object_put(request);
    json_object_put(identity);
    json_object_put(before);
    json_object_put(reply_row);
    json_object_put(row);
    json_object_put(result);
    return out;
}
