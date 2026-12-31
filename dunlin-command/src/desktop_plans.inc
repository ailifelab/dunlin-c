/* 计划、目标和工具授权是三个独立的状态机。只经桌面读视图和持有租约的
 * 宿主访问同一聊天，禁止从历史审阅或目标进度推断工具授权。 */
#include <signal.h>
#include <termios.h>

static const char *cli_plans_help(void){
    return
        CLI_ORIGINAL_help_plans_and_goals_require_839a1f5c
        CLI_ORIGINAL_help_plan_status_plan_history_40c4c35e
        CLI_ORIGINAL_help_plan_draft_plan_review_b81d69f3
        CLI_ORIGINAL_help_revision_plan_mode_off_f0250653
        CLI_ORIGINAL_help_from_queue_live_selects_403e65da
        CLI_ORIGINAL_help_revision_stdin_plan_save_bf07ff92
        CLI_ORIGINAL_help_revision_plan_clear_plan_d7164a02
        CLI_ORIGINAL_help_revision_plan_approve_plan_b826e097
        CLI_ORIGINAL_help_revision_stdin_plan_return_d740ff70
        CLI_ORIGINAL_help_restore_copies_review_into_89c4ba91
        CLI_ORIGINAL_help_revision_stdin_goal_block_d43ba4ac
        CLI_ORIGINAL_help_revision_goal_clear_goal_ed2c1695
        CLI_ORIGINAL_help_use_terminal_confirm_disable_188a05d5
        CLI_ORIGINAL_help_goal_run_resumes_the_78f98a48
        CLI_ORIGINAL_help_without_goal_tools_the_20b3703c
        CLI_ORIGINAL_help_goal_run_reviews_tools_279a7d3d
        CLI_ORIGINAL_help_inspect_goal_detail_and_32ecbd5e;
}

typedef enum {
    CLI_PLANS_STATUS,CLI_PLANS_HISTORY,CLI_PLANS_DRAFT,CLI_PLANS_REVIEW,CLI_PLANS_ROUNDS,
    CLI_PLANS_MODE,CLI_PLANS_SAVE,CLI_PLANS_CLEAR,CLI_PLANS_SUBMIT,CLI_PLANS_RESTORE,
    CLI_PLANS_APPROVE,CLI_PLANS_RETURN,CLI_PLANS_DISMISS,
    CLI_PLANS_GOAL_CLEAR,CLI_PLANS_GOAL_COMPLETE,CLI_PLANS_GOAL_BLOCK,CLI_PLANS_RUN
} cli_plans_action;

typedef struct {
    cli_plans_action action;
    const char *chat,*goal,*digest,*run;
    int64_t revision,review;
    int enabled;
} cli_plans_args;

static int cli_plans_hash(const char *s){
    return s&&strlen(s)==64&&strspn(s,"0123456789abcdef")==64;
}
static int cli_plans_goal_id(const char *id){
    return id&&strlen(id)==37&&!strncmp(id,"goal-",5)&&strspn(id+5,"0123456789abcdef")==32;
}
static int cli_plans_parse(cli_plans_args *p,const char *cmd,int count,char **args,int64_t revision,int input){
    static const struct {const char *name;cli_plans_action action;} commands[]={
        {"plan-status",CLI_PLANS_STATUS},{"plan-history",CLI_PLANS_HISTORY},{"plan-draft",CLI_PLANS_DRAFT},
        {"plan-review",CLI_PLANS_REVIEW},{"goal-history",CLI_PLANS_ROUNDS},{"plan-mode",CLI_PLANS_MODE},
        {"plan-save",CLI_PLANS_SAVE},{"plan-clear",CLI_PLANS_CLEAR},{"plan-submit",CLI_PLANS_SUBMIT},
        {"plan-restore",CLI_PLANS_RESTORE},{"plan-approve",CLI_PLANS_APPROVE},{"plan-return",CLI_PLANS_RETURN},
        {"plan-dismiss",CLI_PLANS_DISMISS},{"goal-clear",CLI_PLANS_GOAL_CLEAR},
        {"goal-complete",CLI_PLANS_GOAL_COMPLETE},{"goal-block",CLI_PLANS_GOAL_BLOCK},{"goal-run",CLI_PLANS_RUN}
    };
    size_t i=0;
    while(i<sizeof commands/sizeof *commands&&strcmp(cmd,commands[i].name))i++;
    if(i==sizeof commands/sizeof *commands||count<1||!cli_desktop_id(args[0]))return 0;
    cli_plans_action a=commands[i].action;
    *p=(cli_plans_args){.action=a,.chat=args[0],.revision=revision};
    if(a!=CLI_PLANS_RETURN&&input!=(a==CLI_PLANS_SAVE||a==CLI_PLANS_GOAL_BLOCK))return 0;
    if(a<=CLI_PLANS_ROUNDS){
        if(revision!=-1)return 0;
        if(a==CLI_PLANS_REVIEW||(a==CLI_PLANS_HISTORY&&count==2))
            return count==2&&(p->review=cli_desktop_number(args[1],INT64_MAX))>0;
        return count==1;
    }
    if(a>=CLI_PLANS_GOAL_CLEAR){
        if(count!=2||revision<1||revision>=DL_GOAL_MAX_COUNT||!cli_plans_goal_id(args[1]))return 0;
        /* 恢复会增加一次版本，必须为后续暂停、完成或预算停止留出一次转换。 */
        if(a==CLI_PLANS_RUN&&revision==DL_GOAL_MAX_COUNT-1)return 0;
        p->goal=args[1];
        return 1;
    }
    if(revision<0||revision==INT64_MAX)return 0;
    if(a==CLI_PLANS_MODE){
        if((count!=2&&count!=3)||(strcmp(args[1],"on")&&strcmp(args[1],"off")))return 0;
        if(count==3){
            if(!cli_plans_hash(args[2]))return 0;
            p->run=args[2];
        }
        p->enabled=!strcmp(args[1],"on");
        return 1;
    }
    if(!revision&&a!=CLI_PLANS_SAVE&&a!=CLI_PLANS_RESTORE)return 0;
    if(a<CLI_PLANS_RESTORE)return count==1;
    if(count!=3||!cli_plans_hash(args[2]))return 0;
    p->digest=args[2];
    return (p->review=cli_desktop_number(args[1],INT64_MAX))>0;
}

static int cli_plans_integer(Json *v,int64_t minimum){
    return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>=minimum&&
           json_object_get_uint64(v)<=INT64_MAX;
}
static int cli_plans_matches(Json *row,const char *key,int64_t number){
    Json *v=field(row,key);
    return cli_plans_integer(v,0)&&json_object_get_int64(v)==number;
}
static const char *cli_plans_text(Json *v,size_t maximum){
    if(!json_object_is_type(v,json_type_string))return NULL;
    const char *s=json_object_get_string(v);
    size_t n=(size_t)json_object_get_string_len(v);
    return s&&n<=maximum&&strlen(s)==n&&ah_utf8_text(s,n)?s:NULL;
}
static Json *cli_plans_request(const char *op,const char *chat){
    Json *q=json_object_new_object();
    if(add_text(q,"op",op)&&(!chat||add_text(q,"chat",chat)))return q;
    json_object_put(q);
    return NULL;
}
static Json *cli_plans_read(Json *identity,const char *op,const char *chat,int64_t before){
    Json *q=cli_plans_request(op,chat),*result=NULL;
    if(q&&(!before||add_value(q,"before",json_object_new_int64(before))))result=read_desktop_data(identity,q);
    json_object_put(q);
    return result;
}
static Json *cli_plans_write(dc_store *store,Json *request,const char **error){
    const char *wire=request?json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN):NULL;
    Json *response=wire?desktop_response(dc_workspace_request(store,wire)):NULL,*out=NULL;
    Json *ok=field(response,"ok"),*why=field(response,"error");
    if(json_object_is_type(ok,json_type_boolean)&&json_object_get_boolean(ok)&&
       json_object_is_type(field(response,"data"),json_type_object))out=json_object_get(field(response,"data"));
    else if(text_is(why,"invalid_plan_draft_heading"))*error=CLI_ORIGINAL_notice_start_the_submitted_plan_eb239cd5;
    else if(text_is(why,"plan_draft_review_unavailable"))*error=CLI_ORIGINAL_notice_turn_plan_mode_before_f45d7e13;
    else if(text_is(why,"plan_draft_already_reviewed"))*error=CLI_ORIGINAL_notice_save_new_revision_before_8d59a6f3;
    else if(text_is(why,"goal_round_budget"))*error=CLI_ORIGINAL_notice_goal_budget_exhausted_check_968eea8c;
    else if(text_is(why,"goal_invalid_transition"))*error=CLI_ORIGINAL_notice_invalid_change_for_current_88813b95;
    json_object_put(response);
    return out;
}

/* 正文只能按明确的草稿或单条审阅命令读取。摘要也必须校验真实内容的散列，
 * 防止把已损坏的审阅恢复为另一份可批准的草稿。 */
static int cli_plans_review(Json *out,Json *row,int detail){
    static const char *const states[]={"submitted","reviewing","approved","returned","dismissed",
                                      "superseded","interrupted",NULL};
    const char *plan=cli_plans_text(field(row,"plan"),16384);
    Json *version=field(row,"draftRevision"),*feedback=field(row,"feedback");
    if(!plan||!*plan||!cli_plans_integer(field(row,"id"),1)||!cli_plans_integer(field(row,"revision"),1)||
       !known_value(field(row,"state"),states)||(version&&!cli_plans_integer(version,1))||
       (feedback&&!cli_plans_text(feedback,4096)))return 0;
    char sha[65];
    dc_sha256(plan,strlen(plan),sha);
    if(!text_is(field(row,"sha256"),sha))return 0;
    if(!out)return 1;
    return copy_field(out,"id",row)&&copy_field(out,"revision",row)&&copy_field(out,"state",row)&&
           copy_field(out,"sha256",row)&&(!version||copy_field(out,"draftRevision",row))&&
           (!detail||(copy_field(out,"plan",row)&&(!feedback||copy_field(out,"feedback",row))));
}
static Json *cli_plans_find(Json *identity,const char *chat,int64_t id){
    /* 历史按 ID 逆序，游标为严格小于。最大 ID 只能在首页查找。 */
    Json *page=cli_plans_read(identity,"plan.reviews",chat,id==INT64_MAX?0:id+1),*items=field(page,"items");
    Json *row=json_object_is_type(items,json_type_array)?json_object_array_get_idx(items,0):NULL;
    Json *result=cli_plans_matches(row,"id",id)&&cli_plans_review(NULL,row,0)?json_object_get(row):NULL;
    json_object_put(page);
    return result;
}
static int cli_plans_mode(Json *out,Json *data){
    return cli_plans_integer(field(data,"revision"),0)&&json_object_is_type(field(data,"active"),json_type_boolean)&&
        json_object_is_type(field(data,"wanted"),json_type_boolean)&&copy_field(out,"revision",data)&&
        copy_field(out,"active",data)&&copy_field(out,"wanted",data);
}
static int cli_plans_draft(Json *out,Json *data,int detail){
    Json *pending=field(data,"pendingReview");
    const char *text=cli_plans_text(field(data,"plan"),16384);
    if(!text||!cli_plans_integer(field(data,"draftRevision"),0)||!copy_field(out,"draftRevision",data)||
       !add_value(out,"bytes",json_object_new_int64((int64_t)strlen(text)))||
       (detail&&!copy_field(out,"plan",data)))return 0;
    if(!pending)return 1;
    Json *review=json_object_new_object();
    return add_value(out,"pendingReview",review)&&text_is(field(pending,"state"),"submitted")&&
        json_object_equal(field(pending,"draftRevision"),field(data,"draftRevision"))&&
        text_is(field(pending,"plan"),text)&&cli_plans_review(review,pending,0);
}
static int cli_plans_round(Json *out,Json *row){
    static const char *const statuses[]={"running","interrupted","completed","failed","cancelled","denied",
        "budget","unknown","busy","timeout","invalid_arguments","execution_failed","round_paused",
        "concluded","concludes_batch","tool_unavailable",NULL};
    static const char *const reasons[]={"goal_complete","goal_blocked","goal_changed","round_budget","continue",
#ifdef __APPLE__
        "context_boundary",
#endif
        NULL};
    Json *status=field(row,"status"),*reason=field(row,"reason");
    return cli_plans_goal_id(desktop_id_value(field(row,"goalId")))&&cli_plans_integer(field(row,"round"),1)&&
        cli_plans_integer(field(row,"revision"),1)&&known_value(status,statuses)&&
        (text_is(status,"running")?(text_is(reason,"")
#ifdef __APPLE__
          ||text_is(reason,"completion_pending")
#endif
        ):text_is(status,"completed")?known_value(reason,reasons):
         text_is(status,"interrupted")?text_is(reason,"owner_recovered"):json_object_equal(reason,status))&&
        copy_field(out,"goalId",row)&&copy_field(out,"round",row)&&copy_field(out,"revision",row)&&
        copy_field(out,"status",row)&&copy_field(out,"reason",row);
}
static int cli_plans_history(Json *out,Json *data,int rounds,int64_t before){
    Json *rows=rounds?data:field(data,"items");
    if(!json_object_is_type(rows,json_type_array)||json_object_array_length(rows)>20)return 0;
    Json *items=json_object_new_array();
    if(!add_value(out,rounds?"rounds":"items",items))return 0;
    for(size_t i=0;i<(size_t)json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i),*item=json_object_new_object();
        if(!item||json_object_array_add(items,item)){json_object_put(item);return 0;}
        if(rounds){if(!cli_plans_round(item,row))return 0;}
        else{
            if(!cli_plans_review(item,row,0))return 0;
            int64_t id=json_object_get_int64(field(row,"id"));
            if(before&&id>=before)return 0;
            before=id;
        }
    }
    return rounds||!field(data,"nextBefore")||(json_object_array_length(rows)==20&&
        cli_plans_matches(data,"nextBefore",before)&&copy_field(out,"nextBefore",data));
}
static int cli_plans_view(Json *out,Json *identity,const cli_plans_args *p){
    const char *chat=p->chat;
    Json *data=NULL;
    int ok=0;
    switch(p->action){
    case CLI_PLANS_STATUS:
        data=cli_plans_read(identity,"plan.status",chat,0);
        ok=cli_plans_mode(out,data);break;
    case CLI_PLANS_HISTORY:
        data=cli_plans_read(identity,"plan.reviews",chat,p->review);
        ok=cli_plans_history(out,data,0,p->review);break;
    case CLI_PLANS_DRAFT:
        data=cli_plans_read(identity,"plan.draft.get",chat,0);
        ok=cli_plans_draft(out,data,1);break;
    case CLI_PLANS_REVIEW:
        data=cli_plans_find(identity,chat,p->review);
        ok=data&&cli_plans_review(out,data,1);break;
    case CLI_PLANS_ROUNDS:{
        /* 读端不会抢写租约。两次查询之间若发生了换目标或新一轮入账，
         * 拒绝把两份不同进度的快照拼成一张回执。 */
        Json *snapshot=goal_snapshot(identity,chat);
        data=cli_plans_read(identity,"goal.rounds",chat,0);
        Json *latest=goal_snapshot(identity,chat);
        ok=latest&&json_object_equal(snapshot,latest)&&goal_summary(out,snapshot)&&cli_plans_history(out,data,1,0);
        Json *goal=field(snapshot,"data");
        if(ok&&goal)ok=cli_plans_goal_id(desktop_id_value(field(goal,"id")))&&copy_field(field(out,"goal"),"id",goal);
        json_object_put(latest);json_object_put(snapshot);break;
    }
    default:break;
    }
    json_object_put(data);
    return ok;
}

/* 一条授权只能回答已经显示的那一次提案。丢弃此前排队的按键，逐行读取，
 * 不让通用确认、管道、换行后的多余回答变成下一条工具的许可。 */
static volatile sig_atomic_t cli_plans_stopped;
static void cli_plans_interrupt(int sig){(void)sig;cli_plans_stopped=1;}
static int cli_plans_cancelled(void *unused){(void)unused;return cli_plans_stopped!=0;}
static int cli_plans_answer(const char *prompt,char *line,size_t size){
    if(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO)||tcflush(STDIN_FILENO,TCIFLUSH)||
       fputs(prompt,stderr)<0||fflush(stderr)||ferror(stderr))return 0;
    size_t n=0;
    while(!cli_plans_stopped&&n<size){
        struct pollfd input={STDIN_FILENO,POLLIN,0};
        int ready=poll(&input,1,200);
        if(ready<0||(ready&&!(input.revents&POLLIN)))return 0;
        if(!ready)continue;
        char ch;
        if(read(STDIN_FILENO,&ch,1)!=1||!ch)return 0;
        if(ch=='\n'){line[n]=0;return ah_utf8_text(line,n)&&!cli_plans_stopped;}
        line[n++]=ch;
    }
    return 0;
}
static int cli_plans_needs_confirmation(const cli_plans_args *p){
    cli_plans_action a=p->action;
    return (a==CLI_PLANS_MODE&&(p->run||!p->enabled))||a==CLI_PLANS_CLEAR||a==CLI_PLANS_RESTORE||
        a==CLI_PLANS_APPROVE||a==CLI_PLANS_DISMISS||a==CLI_PLANS_GOAL_CLEAR||
        a==CLI_PLANS_GOAL_COMPLETE||a==CLI_PLANS_RUN;
}
static int cli_plans_confirm(const cli_plans_args *p,const char *identity,Json *preview){
    fprintf(stderr,CLI_UI(label_identity_chat_revision_lld_a295f6c7),identity,p->chat,(long long)p->revision);
    if(p->goal)fprintf(stderr,CLI_UI(label_goal_4f6ca574),p->goal);
    if(p->digest)fprintf(stderr,CLI_UI(label_review_lld_02397858),(long long)p->review,p->digest);
    switch(p->action){
    case CLI_PLANS_MODE:
        if(p->run)fprintf(stderr,CLI_UI(label_run_request_plan_mode_5022821b),p->run,p->enabled?"on":"off");
        else fputs(CLI_UI(label_leave_plan_mode_and_ab2808b5),stderr);
        break;
    case CLI_PLANS_CLEAR:fputs(CLI_UI(label_empty_the_current_plan_a1f183e2),stderr);break;
    case CLI_PLANS_RESTORE:fputs(CLI_UI(label_replace_the_draft_with_3cdecba8),stderr);break;
    case CLI_PLANS_APPROVE:
        fputs(CLI_UI(label_review_the_exact_draft_d0209049),stderr);
        print_review_arguments(json_object_get_string(field(field(preview,"draft"),"plan")));
        fputs(CLI_UI(label_approve_this_draft_and_d5d759cd),stderr);break;
    case CLI_PLANS_DISMISS:fputs(CLI_UI(label_dismiss_this_draft_review_42b62361),stderr);break;
    case CLI_PLANS_GOAL_CLEAR:fputs(CLI_UI(label_clear_the_current_goal_a097f714),stderr);break;
    case CLI_PLANS_GOAL_COMPLETE:fputs(CLI_UI(label_mark_this_goal_complete_95983607),stderr);break;
    case CLI_PLANS_RUN:{
        Json *goal=field(preview,"goal");
        int64_t left=json_object_get_int64(field(goal,"maxGoalRounds"))-json_object_get_int64(field(goal,"roundsStarted"));
        fprintf(stderr,CLI_UI(label_resume_and_send_the_6939e132),
            json_object_get_string(field(field(preview,"binding"),"model")),(long long)left);
        break;
    }
    default:return 0;
    }
    char line[16];
    return cli_plans_answer(" [y/N] ",line,sizeof line)&&(!strcmp(line,"y")||!strcmp(line,"yes"));
}

/* 若有用户输入或待审阅的手工计划，优先交还控制权。真正派发还要由桌面内核
 * 在占用轮数的同一事务里检查目标、运行权和效果检查点。 */
static int cli_plans_ready(Json *identity,const char *chat){
    Json *draft=draft_snapshot(identity,chat,1);
    int ok=text_is(field(draft,"draft"),"");
    json_object_put(draft);
    const char *ops[]={"chat.followups.list","attachments.pendingList"};
    for(size_t i=0;ok&&i<sizeof ops/sizeof *ops;i++){
        Json *page=cli_plans_read(identity,ops[i],chat,0),*items=field(page,"items");
        ok=json_object_is_type(items,json_type_array)&&!json_object_array_length(items);
        json_object_put(page);
    }
    Json *plan=ok?cli_plans_read(identity,"plan.draft.get",chat,0):NULL;
    ok=plan&&!field(plan,"pendingReview");
    json_object_put(plan);
    return ok;
}
static Json *cli_plans_preview(Json *identity,const cli_plans_args *p,int *code,const char **error){
    Json *view=json_object_new_object(),*snapshot=NULL,*config=NULL;
    cli_plans_action a=p->action;
    *code=1;*error=CLI_ORIGINAL_notice_chat_plan_goal_unavailable_b5f4f37a;
    if(!view)goto fail;
    if(p->goal){
        snapshot=goal_snapshot(identity,p->chat);
        Json *goal=field(snapshot,"data");
        if(!goal||!add_value(view,"goal",json_object_get(goal)))goto fail;
        if(!text_is(field(goal,"id"),p->goal)||!cli_plans_matches(goal,"revision",p->revision)){
            *code=69;*error=CLI_ORIGINAL_notice_goal_changed_check_goal_859ef883;goto fail;
        }
        if(a==CLI_PLANS_RUN){
            *error=CLI_ORIGINAL_notice_goal_unavailable_exhausted_check_631f5e5e;
            if(text_is(field(goal,"phase"),"complete")||!cli_plans_integer(field(goal,"maxGoalRounds"),1)||
               !cli_plans_integer(field(goal,"roundsStarted"),0)||
               json_object_get_int64(field(goal,"roundsStarted"))>=json_object_get_int64(field(goal,"maxGoalRounds")))goto fail;
            *error=CLI_ORIGINAL_notice_goal_yields_pending_input_22a1ebb2;
            if(!cli_plans_ready(identity,p->chat))goto fail;
            *error=CLI_ORIGINAL_notice_chat_workspace_model_configuratio_129abb38;
            if(!add_value(view,"binding",cli_plans_read(identity,"native.followup.basis",p->chat,0)))goto fail;
            const char *model=desktop_id_value(field(field(view,"binding"),"model"));
            config=cli_plans_read(identity,"config.list",NULL,0);
            if(!model||!row_by_id(field(config,"models"),model)||!cli_plans_integer(field(config,"revision"),0)||
               !copy_field(view,"revision",config))goto fail;
        }
    }else{
        if(!add_value(view,"mode",cli_plans_read(identity,"plan.status",p->chat,0))||
           !add_value(view,"draft",cli_plans_read(identity,"plan.draft.get",p->chat,0)))goto fail;
        Json *mode=field(view,"mode"),*draft=field(view,"draft"),*pending=field(draft,"pendingReview");
        if(!cli_plans_text(field(draft,"plan"),16384)||!cli_plans_integer(field(mode,"revision"),0))goto fail;
        *code=69;*error=CLI_ORIGINAL_notice_plan_changed_check_plan_68990012;
        if(a==CLI_PLANS_MODE){
            if(!cli_plans_matches(mode,"revision",p->revision))goto fail;
        }else if(!cli_plans_matches(draft,"draftRevision",p->revision))goto fail;
        if(a>=CLI_PLANS_APPROVE){
            if(!cli_plans_review(NULL,pending,0)||!text_is(field(pending,"state"),"submitted")||
               !cli_plans_matches(pending,"id",p->review)||!text_is(field(pending,"sha256"),p->digest)||
               !cli_plans_matches(pending,"draftRevision",p->revision)||
               !json_object_equal(field(mode,"revision"),field(pending,"revision"))||
               !json_object_equal(field(draft,"plan"),field(pending,"plan")))goto fail;
        }else if(a!=CLI_PLANS_MODE&&pending){
            *error=CLI_ORIGINAL_notice_resolve_the_submitted_draft_aef5e621;goto fail;
        }
        if(a==CLI_PLANS_RESTORE){
            if(!add_value(view,"source",cli_plans_find(identity,p->chat,p->review)))goto fail;
            Json *source=field(view,"source");
            if(!text_is(field(source,"sha256"),p->digest)||text_is(field(source,"state"),"reviewing")||
               text_is(field(source,"state"),"submitted"))goto fail;
        }
    }
    json_object_put(snapshot);json_object_put(config);
    return view;
fail:
    json_object_put(snapshot);json_object_put(config);json_object_put(view);
    return NULL;
}
static int cli_plans_save(Json *out,dc_store *store,Json *identity,const cli_plans_args *p,Json *preview,
                          const char *input,const char **error){
    cli_plans_action a=p->action;
    int mode=a==CLI_PLANS_MODE,submit=a==CLI_PLANS_SUBMIT,decide=a>=CLI_PLANS_APPROVE;
    const char *op=mode?"plan.set":submit?"plan.draft.submit":decide?"plan.draft.decide":"plan.draft.save";
    const char *choice=a==CLI_PLANS_APPROVE?"approved":a==CLI_PLANS_DISMISS?"dismissed":"returned";
    const char *body=a==CLI_PLANS_RESTORE?json_object_get_string(field(field(preview,"source"),"plan")):
        a==CLI_PLANS_CLEAR?"":input;
    Json *q=cli_plans_request(op,p->chat),*saved=NULL,*after=NULL,*draft=NULL,*state=NULL;
    int ok=0;
    if(!add_value(q,mode?"revision":"draftRevision",json_object_new_int64(p->revision))||
       (mode&&!add_value(q,"enabled",json_object_new_boolean(p->enabled))))goto done;
    if(decide){
        if(!add_value(q,"review",json_object_new_int64(p->review))||!add_text(q,"sha256",p->digest)||
           !add_text(q,"decision",choice)||(input&&!add_text(q,"feedback",input)))goto done;
    }else if(!mode&&!submit&&!add_text(q,"plan",body))goto done;
    saved=cli_plans_write(store,q,error);
    if(!saved)goto done;
    if(mode){
        after=cli_plans_read(identity,"plan.status",p->chat,0);
        ok=after&&json_object_equal(saved,after)&&cli_plans_mode(out,after)&&
            json_object_get_boolean(field(after,"wanted"))==p->enabled&&
            json_object_get_boolean(field(after,"active"))==p->enabled;
    }else if(submit||decide){
        int64_t id=json_object_get_int64(field(saved,"id"));
        if(id<1||(decide&&id!=p->review))goto done;
        after=cli_plans_find(identity,p->chat,id);
        draft=cli_plans_read(identity,"plan.draft.get",p->chat,0);
        if(!after||!draft||!json_object_equal(saved,after)||!cli_plans_matches(after,"draftRevision",p->revision)||
           !json_object_equal(field(after,"plan"),field(field(preview,"draft"),"plan"))||
           !text_is(field(after,"state"),submit?"submitted":choice)||
           (submit?!json_object_equal(field(draft,"pendingReview"),after):field(draft,"pendingReview")!=NULL)||
           (input&&!text_is(field(after,"feedback"),input)))goto done;
        if(a==CLI_PLANS_APPROVE){
            state=cli_plans_read(identity,"plan.status",p->chat,0);
            Json *status=json_object_new_object();
            if(!add_value(out,"mode",status)||!cli_plans_mode(status,state)||json_object_get_boolean(field(state,"wanted"))||
               json_object_get_boolean(field(state,"active")))goto done;
        }
        ok=cli_plans_review(out,after,0);
    }else{
        after=cli_plans_read(identity,"plan.draft.get",p->chat,0);
        ok=after&&json_object_equal(saved,after)&&cli_plans_matches(after,"draftRevision",p->revision+1)&&
            text_is(field(after,"plan"),body)&&!field(after,"pendingReview")&&cli_plans_draft(out,after,0);
    }
done:
    json_object_put(q);json_object_put(saved);json_object_put(after);json_object_put(draft);json_object_put(state);
    return ok;
}

static Json *cli_plans_change_goal(dc_store *store,const cli_plans_args *p,const char *op,
                                   int64_t revision,const char *reason,const char **error){
    Json *q=cli_plans_request(op,p->chat),*saved=NULL;
    if(!add_text(q,"id",p->goal)||!add_value(q,"revision",json_object_new_int64(revision)))goto done;
    if(reason){
        Json *block=json_object_new_object();
        if(!add_value(q,"blockedReason",block)||!add_text(block,"code","user-reported")||
           !add_text(block,"message",reason))goto done;
    }
    saved=cli_plans_write(store,q,error);
    if(saved&&(!text_is(field(saved,"id"),p->goal)||!cli_plans_matches(saved,"revision",revision+1))){
        json_object_put(saved);saved=NULL;
    }
done:
    json_object_put(q);
    return saved;
}
static int cli_plans_goal_result(Json *out,Json *identity,const cli_plans_args *p,Json *saved){
    Json *snapshot=goal_snapshot(identity,p->chat),*goal=field(snapshot,"data");
    if(saved)json_object_object_del(saved,"activation");
    int cleared=p->action==CLI_PLANS_GOAL_CLEAR;
    int ok=saved&&goal_summary(out,snapshot)&&add_value(out,"scheduled",json_object_new_boolean(0))&&
        (cleared?(!goal&&copy_field(out,"id",saved)&&copy_field(out,"revision",saved)):
        (goal&&json_object_equal(goal,saved)&&text_is(field(goal,"id"),p->goal)&&
         copy_field(field(out,"goal"),"id",goal)));
    json_object_put(snapshot);
    return ok;
}

typedef struct {
    dc_store *store;
    const cli_desktop_target *target;
    Json *identity;
    const char *chat,*secret;
} cli_plans_run;

static int cli_plans_live(cli_plans_run *run,Json *proposal){
    const char *plan=cli_plans_text(field(proposal,"plan"),16384);
    if(!plan||!*plan||(*run->secret&&strstr(plan,run->secret))||!text_is(field(proposal,"chat"),run->chat)||
       !cli_plans_integer(field(proposal,"review"),1)||!cli_plans_integer(field(proposal,"revision"),1)||
       !cli_plans_integer(field(proposal,"feedbackLimit"),0))return -1;
    char sha[65],line[4104];
    dc_sha256(plan,strlen(plan),sha);
    if(!text_is(field(proposal,"sha256"),sha))return -1;
    Json *entry=cli_plans_find(run->identity,run->chat,json_object_get_int64(field(proposal,"review")));
    int live=text_is(field(entry,"state"),"reviewing")&&!field(entry,"draftRevision")&&
        text_is(field(entry,"sha256"),sha)&&json_object_equal(field(entry,"revision"),field(proposal,"revision"));
    json_object_put(entry);
    if(!live)return -1;
    fprintf(stderr,CLI_UI(label_live_plan_for_review_03318a75),run->chat,
            (long long)json_object_get_int64(field(proposal,"review")),sha);
    print_review_arguments(plan);
    if(!cli_plans_answer(CLI_UI(label_type_approve_leave_plan_b7730b77),line,sizeof line)||
       !same_identity(run->target,run->identity))return -1;
    if(!strcmp(line,"approve"))return 1;
    if(!strcmp(line,"return"))return 0;
    if(strncmp(line,"return ",7)||!line[7])return 2;
    if(strlen(line+7)>json_object_get_uint64(field(proposal,"feedbackLimit")))return -1;
    /* 只有实时审阅能暂存反馈，不能在回调中重入写连接或代答另一条请求。 */
    Json *q=cli_plans_request("plan.feedback",run->chat),*response=NULL;
    if(copy_field(q,"review",proposal)&&copy_field(q,"revision",proposal)&&add_text(q,"sha256",sha)&&
       add_text(q,"feedback",line+7)){
        const char *raw=json_object_to_json_string_ext(q,JSON_C_TO_STRING_PLAIN);
        if(raw)response=desktop_response(dc_plan_feedback_request(run->store,raw));
    }
    int ok=json_object_get_boolean(field(response,"ok"));
    json_object_put(q);json_object_put(response);
    return ok?0:-1;
}
static int cli_plans_approve(void *raw,const char *name,const char *args){
    cli_plans_run *run=raw;
    int plan=name&&!strcmp(name,"exit_plan_mode");
    int answer=plan?-1:0;
    if(cli_plans_stopped||!name||!args||!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO)||
       !same_identity(run->target,run->identity)||strlen(args)>131072||
       (*run->secret&&(strstr(args,run->secret)||strstr(name,run->secret))))return answer;
    Json *proposal=dunlin_json_parse(args,strlen(args));
    if(json_object_is_type(proposal,json_type_object)){
        if(plan)answer=cli_plans_live(run,proposal);
        else{
            /* 只在交互终端展示经过解析和控制字符转义的本次调用。没有持久允许选项。 */
            const char *value=json_object_to_json_string_ext(proposal,JSON_C_TO_STRING_PLAIN);
            if(value&&(!*run->secret||!strstr(value,run->secret))){
                fputs(CLI_UI(label_tool_fb9fd432),stderr);print_review_arguments(name);fputs("\n",stderr);print_review_arguments(value);
                if(!strcmp(name,"temporary_path_access"))
                    fputs(CLI_UI(label_matching_path_access_may_1c38817a),stderr);
                char line[16];
                answer=cli_plans_answer(CLI_UI(label_type_allow_for_this_2db0537d),line,sizeof line)&&
                    !strcmp(line,"allow")&&same_identity(run->target,run->identity);
            }
        }
    }
    json_object_put(proposal);
    return cli_plans_stopped?(plan?-1:0):answer;
}
static int cli_plans_execute(Json *out,dc_store *store,Json *identity,const cli_desktop_target *target,
                             const cli_plans_args *p,Json *preview,int *code,const char **error){
    const char *model=desktop_id_value(field(field(preview,"binding"),"model"));
    const char *directory=json_object_get_string(field(identity,"directory"));
    Json *settings=cli_plans_model_settings(store,model,json_object_get_int64(field(preview,"revision"))
                                              CLI_OWNER_DIRECTORY(directory));
    Json *current=NULL,*result=NULL,*history=NULL;
    char *secret=NULL;
    int ok=0,installed=0;
    const int signals[]={SIGINT,SIGTERM,SIGHUP};
    struct sigaction previous[3],handler={.sa_handler=cli_plans_interrupt};
    const char *auth=cli_plans_text(field(settings,"desktop_auth"),64);
    const char *ref=cli_plans_text(field(settings,"desktop_credential_id"),256);
    Json *generation=field(settings,"desktop_credential_revision");
    *error=CLI_ORIGINAL_notice_goal_model_configuration_credenti_b4728e57;
    if(!text_is(field(settings,"desktop_profile_id"),model)||!auth||!*auth||!cli_plans_integer(generation,0)||
       (field(settings,"desktop_credential_id")&&!ref)||!add_text(settings,"desktop_tools","ask")||
       !add_value(settings,"desktop_terminal_review",json_object_new_boolean(target->review_policy!=CLI_REVIEW_CHAT)))goto done;
    secret=cli_desktop_load_credential(directory,auth,ref&&*ref?ref:model,json_object_get_int64(generation));
    const char *wire=json_object_to_json_string_ext(settings,JSON_C_TO_STRING_PLAIN);
    if(!secret||!wire||strlen(wire)>262144)goto done;
    cli_plans_run run={store,target,identity,p->chat,secret};
    dc_hooks hooks={&run,NULL,cli_plans_approve,cli_plans_cancelled};
    sigemptyset(&handler.sa_mask);
    for(;installed<3;installed++)if(sigaction(signals[installed],&handler,&previous[installed]))goto done;
    *error=CLI_ORIGINAL_notice_goal_activation_failed_check_07a7e01b;
    if(cli_plans_stopped)goto done;
    if(!same_identity(target,identity)){*code=69;*error=CLI_ORIGINAL_notice_selected_identity_changed_39118d67;goto done;}
    current=cli_plans_change_goal(store,p,"goal.resume",p->revision,NULL,error);
    Json *prior=field(preview,"goal");
    if(!text_is(field(current,"activation"),"armed")||!text_is(field(current,"phase"),"active")||
       !json_object_equal(field(prior,"roundsStarted"),field(current,"roundsStarted"))||
       !json_object_equal(field(prior,"maxGoalRounds"),field(current,"maxGoalRounds"))||
       !json_object_equal(field(prior,"objective"),field(current,"objective")))goto done;
    int64_t revision=p->revision+1,started=json_object_get_int64(field(current,"roundsStarted"));
    int64_t maximum=json_object_get_int64(field(current,"maxGoalRounds")),initial=started;
    const char *stop=NULL;
    *error=CLI_ORIGINAL_notice_goal_execution_unconfirmed_inspec_b69a8bc1;
    while(!stop&&started<maximum){
        if(!same_identity(target,identity)){*code=69;*error=CLI_ORIGINAL_notice_selected_identity_changed_39118d67;goto done;}
        if(cli_plans_stopped){
            json_object_put(current);
            current=cli_plans_change_goal(store,p,"goal.pause",revision,NULL,error);
            if(!text_is(field(current,"phase"),"paused"))goto done;
            stop="paused";break;
        }
        int64_t next_revision=0;
        char *next=dc_goal_next(store,p->chat,&next_revision);
        int allowed=next&&!strcmp(next,p->goal)&&next_revision==revision;
        dc_free(next);
        if(!allowed||!cli_plans_ready(identity,p->chat)){
            *error=CLI_ORIGINAL_notice_goal_yielded_outstanding_work_f5b40543;goto done;
        }
        /* 只提交新的目标轮次。失败、未知效果及崩溃后的活动检查点绝不转为重试。 */
        result=desktop_response(dc_goal_continue_with_secret(store,p->chat,wire,p->goal,revision,&hooks,secret));
        Json *status=field(result,"status");
        if(text_is(status,"denied"))*error=CLI_ORIGINAL_notice_goal_action_denied_inspect_2776d509;
        else if(text_is(status,"failed"))*error=CLI_ORIGINAL_notice_goal_round_failed_inspect_248d5d0c;
        else if(text_is(status,"unknown"))*error=CLI_ORIGINAL_notice_goal_effect_unknown_inspect_ae172be7;
        else if(text_is(status,"budget"))*error=CLI_ORIGINAL_notice_goal_turn_resource_budget_35771c17;
        else if(text_is(status,"timeout"))*error=CLI_ORIGINAL_notice_goal_turn_timed_out_1a04fc2b;
        if(!text_is(status,"completed")&&!text_is(status,"cancelled"))goto done;
        Json *query=cli_plans_request("goal.get",p->chat);
        json_object_put(current);
        current=cli_plans_write(store,query,error);
        json_object_put(query);
        if(!text_is(field(current,"id"),p->goal)||!cli_plans_matches(current,"maxGoalRounds",maximum))goto done;
        if(text_is(status,"cancelled")&&cli_plans_stopped&&cli_plans_matches(current,"roundsStarted",started)&&
           cli_plans_matches(current,"revision",revision)){
            json_object_put(result);result=NULL;
            continue;
        }
        history=cli_plans_read(identity,"goal.rounds",p->chat,0);
        Json *last=json_object_is_type(history,json_type_array)?json_object_array_get_idx(history,0):NULL;
        Json *reason=field(last,"reason"),*phase=field(current,"phase");
        started++;
        if(!cli_plans_matches(current,"roundsStarted",started)||!text_is(field(last,"goalId"),p->goal)||
           !cli_plans_matches(last,"revision",revision)||!cli_plans_matches(last,"round",started)||
           !json_object_equal(field(last,"status"),status))goto done;
        if(text_is(phase,"paused")&&text_is(reason,"cancelled")&&cli_plans_stopped)stop="paused";
        else if(!text_is(status,"completed"))goto done;
        else if(text_is(phase,"complete")&&text_is(reason,"goal_complete"))stop="goal_complete";
        else if(text_is(phase,"blocked")&&text_is(reason,"goal_blocked"))stop="goal_blocked";
        else if(started==maximum&&text_is(phase,"blocked")&&text_is(reason,"round_budget")&&
                text_is(field(field(current,"blockedReason"),"code"),"round-limit"))stop="round_budget";
#ifdef __APPLE__
        else if(!text_is(phase,"active")||started>=maximum||
                !json_object_is_type(field(last,"continueAutomatically"),json_type_boolean)||
                !json_object_get_boolean(field(last,"continueAutomatically")))goto done;
#else
        else if(!text_is(phase,"active")||!text_is(reason,"continue")||started>=maximum)goto done;
#endif
        if(!cli_plans_matches(current,"revision",revision+(stop!=NULL))||
           !text_is(field(current,"activation"),stop?"disarmed":"armed"))goto done;
        json_object_put(history);history=NULL;json_object_put(result);result=NULL;
    }
    ok=stop&&cli_plans_goal_result(out,identity,p,current)&&add_text(out,"stop",stop)&&
        add_value(out,"roundsRun",json_object_new_int64(started-initial));
done:
    while(installed){installed--;sigaction(signals[installed],&previous[installed],NULL);}
    if(secret){
        volatile char *bytes=secret;
        for(size_t i=0,n=strlen(secret);i<n;i++)bytes[i]=0;
        dc_free(secret);
    }
    json_object_put(settings);json_object_put(current);json_object_put(result);json_object_put(history);
    return ok;
}

/* 在途切换只发送一次；丢失回执时不能回落到离线写入或重复提交。 */
static Json *cli_plans_online_mode(const cli_desktop_target *target,Json *identity,const cli_plans_args *p,
                            int *code,const char **error){
    *code=1;*error=CLI_ORIGINAL_notice_live_plan_change_declined_d8352d88;
    if(!cli_plans_confirm(p,target->expected,NULL))return NULL;
    Json *q=cli_plans_request("plan.setActive",p->chat),*response=NULL,*out=NULL;
    *code=69;*error=CLI_ORIGINAL_notice_online_owner_identity_unavailable_308f9e7e;
    if(!q||!add_text(q,"run",p->run)||!add_value(q,"revision",json_object_new_int64(p->revision))||
       !add_value(q,"enabled",json_object_new_boolean(p->enabled))||!same_identity(target,identity))goto done;
    response=cli_desktop_command(target,"inbox",q);
    if(!response)goto done;
    *code=1;*error=CLI_ORIGINAL_notice_live_plan_change_unconfirmed_019501c4;
    Json *data=field(response,"data"),*wanted=field(data,"wanted");
    if(!json_object_is_type(field(response,"ok"),json_type_boolean)||!json_object_get_boolean(field(response,"ok"))||
       !json_object_is_type(wanted,json_type_boolean)||json_object_get_boolean(wanted)!=p->enabled||
       !json_object_is_type(field(data,"active"),json_type_boolean)||
       (!cli_plans_matches(data,"revision",p->revision)&&!cli_plans_matches(data,"revision",p->revision+1)))goto done;
    out=json_object_new_object();
    if(!out||!add_text(out,"identity",target->expected)||!add_text(out,"chat",p->chat)||
       !add_text(out,"run",p->run)||!cli_plans_mode(out,data)){
        json_object_put(out);out=NULL;goto done;
    }
    *code=0;
done:
    json_object_put(q);json_object_put(response);return out;
}

static Json *cli_plans_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                              int64_t revision,int from_stdin,int *code,const char **error){
    cli_plans_args p;
    *code=64;*error=CLI_ORIGINAL_notice_invalid_plan_goal_command_a927001c;
    if(!cli_desktop_id(target->expected)||!cli_plans_parse(&p,cmd,count,args,revision,from_stdin))return NULL;
    int confirm=cli_plans_needs_confirmation(&p);
    if(confirm&&(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO))){
        *error=CLI_ORIGINAL_notice_this_change_requires_confirmation_c1bca134;return NULL;
    }
    cli_plans_stopped=0;
    Json *identity=cli_desktop_identity(target),*out=NULL,*result=NULL,*preview=NULL,*current=NULL,*saved=NULL;
    dc_identity_catalog *catalog=NULL;
    dc_store *store=NULL;
    char *input=NULL;
    if(!identity){*code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;goto done;}
    if(p.run){
        out=cli_plans_online_mode(target,identity,&p,code,error);
        goto done;
    }
    if(from_stdin){
        input=desktop_input(p.action==CLI_PLANS_SAVE?16384:4096);
        if(!input){*error=CLI_ORIGINAL_notice_expected_bounded_nonblank_text_b0fd62f1;goto done;}
    }
    *code=1;*error=CLI_ORIGINAL_notice_plan_goal_unavailable_3acba4be;
    result=json_object_new_object();
    if(!add_text(result,"identity",target->expected)||!add_text(result,"chat",p.chat))goto done;
    if(p.action<=CLI_PLANS_ROUNDS){
        if(!cli_plans_view(result,identity,&p))goto done;
    }else{
        preview=cli_plans_preview(identity,&p,code,error);
        if(!preview)goto done;
        if(!same_identity(target,identity)){*code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_changed_f4a78bd1;goto done;}
        if(confirm&&!cli_plans_confirm(&p,target->expected,preview)){
            *code=1;*error=CLI_ORIGINAL_notice_plan_goal_change_declined_f366b1f2;goto done;
        }
        *code=69;*error=CLI_ORIGINAL_notice_desktop_writer_busy_selected_59bc54ef;
        if(!acquire_identity(target,identity,&catalog))goto done;
        if(!goal_editable(identity,p.chat)){*code=1;*error=CLI_ORIGINAL_notice_chat_unavailable_not_idle_364d66c4;goto done;}
        store=acquire_store(identity);
        if(!store||!same_identity(target,identity))goto done;
        if(!goal_editable(identity,p.chat)){*code=1;*error=CLI_ORIGINAL_notice_chat_unavailable_not_idle_364d66c4;goto done;}
        current=cli_plans_preview(identity,&p,code,error);
        if(!current||!json_object_equal(current,preview)){
            *code=69;*error=CLI_ORIGINAL_notice_chat_plan_model_goal_2f94dcef;goto done;
        }
        *code=1;*error=CLI_ORIGINAL_notice_change_unconfirmed_inspect_the_12fb331e;
        if(p.action==CLI_PLANS_RUN){
            if(!cli_plans_execute(result,store,identity,target,&p,current,code,error))goto done;
        }else if(p.goal){
            const char *op=p.action==CLI_PLANS_GOAL_CLEAR?"goal.clear":
                p.action==CLI_PLANS_GOAL_BLOCK?"goal.blocked":"goal.complete";
            saved=cli_plans_change_goal(store,&p,op,revision,input,error);
            if(!cli_plans_goal_result(result,identity,&p,saved))goto done;
        }else if(!cli_plans_save(result,store,identity,&p,current,input,error))goto done;
    }
    if(!same_identity(target,identity)){*code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_changed_f4a78bd1;goto done;}
    out=result;result=NULL;*code=0;
done:
    dc_close(store);dc_identity_close(catalog);free(input);
    json_object_put(identity);json_object_put(preview);json_object_put(current);
    json_object_put(saved);json_object_put(result);
    return out;
}
