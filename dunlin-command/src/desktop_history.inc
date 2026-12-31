/* 只公开明确的历史投影。已登记的行为和诊断都不能转成新的工具授权。 */
#include "../../desktop/attachments.h"
#include "../../desktop/trajectory.h"
#include "../../desktop/index_control.h"
#include "../../desktop/chat_workspace.h"
#include <signal.h>
#ifdef __APPLE__
#include <strings.h>
#endif

static const char *cli_history_help(void){
    return
        CLI_ORIGINAL_help_history_requires_identity_and_93a7de82
        CLI_ORIGINAL_help_stdin_history_tools_stage_80f066e6
        CLI_ORIGINAL_help_history_tool_history_locate_d7d5b2f7
#ifdef __APPLE__
        CLI_ORIGINAL_help_trace_events_review_inspect_72619745
        CLI_ORIGINAL_help_history_tool_review_confirm_cb36325e
#endif
        CLI_ORIGINAL_help_history_progress_before_text_80fb8017
        CLI_ORIGINAL_help_history_context_history_summary_ce08b4ff
        CLI_ORIGINAL_help_stdin_revision_history_budget_99eeb9e5
        CLI_ORIGINAL_help_stdin_history_retrieve_project_0c1ebe09
        CLI_ORIGINAL_help_history_source_text_read_b8e7de28
        CLI_ORIGINAL_help_history_index_status_pause_bc250a40
        CLI_ORIGINAL_help_receipt_list_before_receipt_4c294b40
        CLI_ORIGINAL_help_receipt_preview_acknowledge_unkno_c7e46781
        CLI_ORIGINAL_help_receipt_restore_acknowledge_unkno_c74a045c
        CLI_ORIGINAL_help_trace_status_trace_segments_af6b6b97
        CLI_ORIGINAL_help_stdin_trace_events_kind_eb6a460c
        CLI_ORIGINAL_help_trace_export_observed_events_43a8b420
        CLI_ORIGINAL_help_trace_config_enabled_capture_f2db42d6
        CLI_ORIGINAL_help_recovery_inspect_recovery_abandon_0374c6fa
#ifdef __APPLE__
        CLI_ORIGINAL_help_recovery_prepare_check_stopped_316ace60
#endif
        CLI_ORIGINAL_help_revision_chat_permissions_termina_4cdd1a73
        CLI_ORIGINAL_help_default_and_chat_permissions_0d89ce9d
        CLI_ORIGINAL_help_terminal_approval_requires_indivi_4b5f8e98
        CLI_ORIGINAL_help_confirm_changes_and_continuation_568468e3
        CLI_ORIGINAL_help_for_each_new_request_75f75b1b
#ifdef __APPLE__
        CLI_ORIGINAL_help_budget_previews_read_idle_7769fbf7
        CLI_ORIGINAL_help_use_copilot_for_owner_f9a7c717
#else
        CLI_ORIGINAL_help_changes_index_batches_and_5f78df6d
#endif
        CLI_ORIGINAL_help_byte_limits_are_for_30aeed35;
}

typedef enum {
    CLI_HISTORY_TOOLS, CLI_HISTORY_TOOL, CLI_HISTORY_LOCATE, CLI_HISTORY_PROGRESS, CLI_HISTORY_OUTCOMES,
    CLI_HISTORY_CONTEXT, CLI_HISTORY_SUMMARY, CLI_HISTORY_SOURCES, CLI_HISTORY_BUDGET,
    CLI_HISTORY_RETRIEVE, CLI_HISTORY_SOURCE, CLI_HISTORY_INDEX,
    CLI_HISTORY_RECEIPTS, CLI_HISTORY_DETAIL, CLI_HISTORY_STATUS, CLI_HISTORY_PENDING,
    CLI_HISTORY_PREVIEW, CLI_HISTORY_RESTORE, CLI_HISTORY_CLEANUP,
    CLI_HISTORY_TRACE, CLI_HISTORY_SEGMENTS, CLI_HISTORY_EVENTS, CLI_HISTORY_FOLLOW,
    CLI_HISTORY_EXPORT, CLI_HISTORY_CONFIG, CLI_HISTORY_CLEAR,
    CLI_HISTORY_INSPECT, CLI_HISTORY_ABANDON, CLI_HISTORY_RESUME, CLI_HISTORY_RETRY
#ifdef __APPLE__
    ,CLI_HISTORY_PREPARE
#endif
} cli_history_action;

typedef struct {
    cli_history_action action;
    const char *chat,*id,*digest,*setting,*value,*filter,*run,*project;
    int64_t revision,number,before,since;
    int text,ack,terminal;
    size_t input_limit;
} cli_history_args;

typedef struct {
    const cli_desktop_target *target;
    Json *identity,*out;
    dc_identity_catalog *catalog;
    dc_store *store;
    char *input;
    int code;
    const char *error;
} cli_history_host;

static int cli_history_fail(cli_history_host *h,int code,const char *error){
    h->code=code;h->error=error;
    return 0;
}
static int cli_history_stale(cli_history_host *h){
    return cli_history_fail(h,69,CLI_ORIGINAL_notice_selected_identity_reviewed_state_bda19b02);
}
static int cli_history_hex(const char *s,size_t length){
    return s&&strlen(s)==length&&strspn(s,"0123456789abcdef")==length;
}
static const char *cli_history_string(Json *v){
    const char *s=json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;
    return s&&text_is(v,s)&&ah_utf8_text(s,strlen(s))?s:NULL;
}
static const char *cli_history_str(Json *o,const char *key){
    return cli_history_string(field(o,key));
}
static int cli_history_number(Json *v,int64_t minimum){
    return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>=minimum&&json_object_get_uint64(v)<=INT64_MAX;
}
static int cli_history_is(Json *v,int64_t n){
    return cli_history_number(v,n)&&json_object_get_int64(v)==n;
}
static int cli_history_flag(Json *v,int expected){
    return json_object_is_type(v,json_type_boolean)&&json_object_get_boolean(v)==expected;
}
static int cli_history_int(Json *o,const char *key,int64_t n){
    return add_value(o,key,json_object_new_int64(n));
}
static int cli_history_bool(Json *o,const char *key,int value){
    return add_value(o,key,json_object_new_boolean(value));
}
static int cli_history_choice(const char *s,const char *const *set){
    for(size_t i=0;s&&set[i];i++)if(!strcmp(s,set[i]))return 1;
    return 0;
}
static const char *const cli_history_stages[]={"proposed","validating","awaiting","running","returned",
    "committed","denied","interrupted","unknown","not_executed","recorded",NULL};

static int cli_history_parse(cli_history_args *a,const char *cmd,int n,char **v,int64_t revision,int from_stdin){
    static const struct {const char *name;cli_history_action action;int chat;} names[]={
        {"history-tools",CLI_HISTORY_TOOLS,1},{"history-tool",CLI_HISTORY_TOOL,1},{"history-locate",CLI_HISTORY_LOCATE,1},
        {"history-progress",CLI_HISTORY_PROGRESS,1},{"history-outcomes",CLI_HISTORY_OUTCOMES,1},
        {"history-context",CLI_HISTORY_CONTEXT,1},{"history-summary",CLI_HISTORY_SUMMARY,1},
        {"history-sources",CLI_HISTORY_SOURCES,1},{"history-budget",CLI_HISTORY_BUDGET,1},
        {"history-retrieve",CLI_HISTORY_RETRIEVE,0},{"history-source",CLI_HISTORY_SOURCE,1},
        {"history-index",CLI_HISTORY_INDEX,0},{"receipt-list",CLI_HISTORY_RECEIPTS,1},
        {"receipt-detail",CLI_HISTORY_DETAIL,1},{"receipt-status",CLI_HISTORY_STATUS,0},
        {"receipt-pending",CLI_HISTORY_PENDING,0},{"receipt-preview",CLI_HISTORY_PREVIEW,1},
        {"receipt-restore",CLI_HISTORY_RESTORE,1},{"receipt-cleanup",CLI_HISTORY_CLEANUP,0},
        {"trace-status",CLI_HISTORY_TRACE,0},{"trace-segments",CLI_HISTORY_SEGMENTS,1},
        {"trace-events",CLI_HISTORY_EVENTS,1},{"trace-follow",CLI_HISTORY_FOLLOW,1},
        {"trace-export",CLI_HISTORY_EXPORT,1},{"trace-config",CLI_HISTORY_CONFIG,0},
        {"trace-clear",CLI_HISTORY_CLEAR,1},{"recovery-inspect",CLI_HISTORY_INSPECT,1},
#ifdef __APPLE__
        {"recovery-prepare",CLI_HISTORY_PREPARE,1},
#endif
        {"recovery-abandon",CLI_HISTORY_ABANDON,1},{"recovery-resume",CLI_HISTORY_RESUME,1},
        {"recovery-retry",CLI_HISTORY_RETRY,1}
    };
    size_t i=0;
    while(i<sizeof names/sizeof *names&&strcmp(cmd,names[i].name))i++;
    if(i==sizeof names/sizeof *names)return 0;
    cli_history_action k=a->action=names[i].action;
    if(names[i].chat){
        if(n<1||!cli_desktop_id(v[0]))return 0;
        a->chat=*v++;n--;
    }
    if((k==CLI_HISTORY_BUDGET||k==CLI_HISTORY_RESUME||k==CLI_HISTORY_RETRY)?revision<0:revision!=-1)return 0;
    a->revision=revision;
    if(k==CLI_HISTORY_BUDGET||k==CLI_HISTORY_RETRIEVE){
        if(!from_stdin)return 0;
        a->input_limit=k==CLI_HISTORY_BUDGET?65536:512;
    }else if(from_stdin){
        if(k!=CLI_HISTORY_TOOLS&&k!=CLI_HISTORY_EVENTS)return 0;
        a->input_limit=256;
    }
    a->terminal=k==CLI_HISTORY_CLEAR||k==CLI_HISTORY_CONFIG||k==CLI_HISTORY_CLEANUP||k==CLI_HISTORY_RESTORE||
        k==CLI_HISTORY_ABANDON||k==CLI_HISTORY_RETRY||k==CLI_HISTORY_RESUME;
#ifdef __APPLE__
    if(k==CLI_HISTORY_PREPARE){
        a->terminal=1;
        return n==1&&cli_history_hex(a->id=v[0],64);
    }
    if(k==CLI_HISTORY_TOOL&&n==2&&!strcmp(v[1],"review")){
        a->terminal=a->text=1;
        n--;
    }
#endif
    if((k==CLI_HISTORY_PROGRESS||k==CLI_HISTORY_DETAIL||k==CLI_HISTORY_SUMMARY||k==CLI_HISTORY_SOURCES||
        k==CLI_HISTORY_SOURCE)&&n&&!strcmp(v[n-1],"text")){a->text=1;n--;}
    if((k==CLI_HISTORY_SUMMARY||k==CLI_HISTORY_SOURCE)&&!a->text)return 0;
    if((k==CLI_HISTORY_PREVIEW||k==CLI_HISTORY_RESTORE||k==CLI_HISTORY_ABANDON)&&
       n&&!strcmp(v[n-1],"acknowledge-unknown")){a->ack=1;n--;}
    if(k==CLI_HISTORY_TOOL||k==CLI_HISTORY_LOCATE||k==CLI_HISTORY_SUMMARY||k==CLI_HISTORY_SOURCES||k==CLI_HISTORY_SOURCE){
        int sequence=k==CLI_HISTORY_LOCATE||k==CLI_HISTORY_SOURCE;
        if(!n||(a->number=cli_desktop_number(*v++,sequence?INT32_MAX:INT64_MAX))<(sequence?0:1))return 0;
        n--;
        if(k==CLI_HISTORY_SOURCE)return n==1&&cli_history_hex(a->digest=v[0],64);
    }
    if(k==CLI_HISTORY_DETAIL||k==CLI_HISTORY_PREVIEW||k==CLI_HISTORY_RESTORE||k==CLI_HISTORY_ABANDON||
       k==CLI_HISTORY_RETRY||k==CLI_HISTORY_RESUME){
        if(n!=(k==CLI_HISTORY_RESTORE?2:1)||!cli_history_hex(a->id=v[0],64))return 0;
        return k!=CLI_HISTORY_RESTORE||cli_history_hex(a->digest=v[1],64);
    }
    if(k==CLI_HISTORY_BUDGET)return n==1&&cli_desktop_id(a->id=v[0]);
    if(k==CLI_HISTORY_EVENTS||k==CLI_HISTORY_FOLLOW||k==CLI_HISTORY_EXPORT){
        if(!n||!cli_history_hex(a->id=*v++,32))return 0;
        n--;
#ifdef __APPLE__
        if(k==CLI_HISTORY_EVENTS&&n==2&&!strcmp(v[0],"review")){
            if(from_stdin||(a->number=cli_desktop_number(v[1],INT64_MAX-1))<=0)return 0;
            a->terminal=a->text=1;
            /* 非跟随页按事件号倒序，首条仍须精确匹配，不能回落到相邻事件。 */
            a->before=a->number+1;
            return 1;
        }
#endif
        if(k==CLI_HISTORY_FOLLOW)return !n||(n==1&&(a->number=cli_desktop_number(v[0],INT64_MAX))>=0);
    }
    if(k==CLI_HISTORY_INDEX||k==CLI_HISTORY_CONFIG){
        if(n<1||n>2)return 0;
        a->setting=v[0];
        if(n==2)a->value=v[1];
        if(!strcmp(v[0],"quota")){
            if(n!=2)return 0;
            a->terminal=1;
            a->number=cli_desktop_number(v[1],4294967296LL);
            return (a->number==0&&k==CLI_HISTORY_INDEX)||a->number>=1048576;
        }
        if(k==CLI_HISTORY_CONFIG)return n==2&&(!strcmp(v[0],"enabled")||!strcmp(v[0],"capture"))&&
            (!strcmp(v[1],"on")||!strcmp(v[1],"off"));
        if(!strcmp(v[0],"batch"))return n==2&&(a->number=cli_desktop_number(v[1],100))>0;
        if(n!=1)return 0;
        if(!strcmp(v[0],"status"))return 1;
        a->terminal=1;
        return !strcmp(v[0],"pause")||!strcmp(v[0],"resume")||!strcmp(v[0],"clear")||!strcmp(v[0],"rebuild");
    }
    if(n%2)return 0;
    for(int j=0;j<n;j+=2){
        const char *key=v[j],*value=v[j+1];
        if(!strcmp(key,"before")&&!a->before&&(k==CLI_HISTORY_TOOLS||k==CLI_HISTORY_LOCATE||k==CLI_HISTORY_PROGRESS||
            k==CLI_HISTORY_RECEIPTS||k==CLI_HISTORY_EVENTS||k==CLI_HISTORY_SEGMENTS)){
            if((a->before=cli_desktop_number(value,INT64_MAX))<=0)return 0;
        }else if(!strcmp(key,"run")&&!a->run&&(k==CLI_HISTORY_TOOLS||k==CLI_HISTORY_SEGMENTS)){
            if(!cli_desktop_id(a->run=value))return 0;
        }else if(!strcmp(key,"stage")&&k==CLI_HISTORY_TOOLS&&!a->filter){
            if(!cli_history_choice(a->filter=value,cli_history_stages))return 0;
        }else if(!strcmp(key,"kind")&&k==CLI_HISTORY_EVENTS&&!a->filter){
            if(!*value||strlen(value)>80||value[strspn(value,"abcdefghijklmnopqrstuvwxyz0123456789._-")])return 0;
            a->filter=value;
        }else if(!strcmp(key,"project")&&k==CLI_HISTORY_RETRIEVE&&!a->project){
            if(!cli_desktop_id(a->project=value))return 0;
        }else if(!strcmp(key,"since")&&k==CLI_HISTORY_RETRIEVE&&!a->since){
            if((a->since=cli_desktop_number(value,INT64_MAX))<=0)return 0;
        }else if(!strcmp(key,"through")&&k==CLI_HISTORY_OUTCOMES&&n==2){
            if((a->number=cli_desktop_number(value,INT64_MAX))<0)return 0;
            a->setting=key;
        }else return 0;
    }
    return 1;
}

static Json *cli_history_query(const char *op,const char *chat){
    Json *q=json_object_new_object();
    if(add_text(q,"op",op)&&(!chat||add_text(q,"chat",chat)))return q;
    json_object_put(q);
    return NULL;
}

static Json *cli_history_excerpt(dc_store *s,Json *query);
/* 只读连接由桌面服务检查目录、主体及数据库文件。只分派无副作用的索引操作，
 * 避免通过 dc_open 触发启动修复，或者与 GUI 争用写租约。 */
static Json *cli_history_domain(dc_store *s,Json *query){
    Json *op=field(query,"op");
    if(text_is(op,"index.source"))return cli_history_excerpt(s,query);
    if(text_is(op,"index.status")){
        /* 与只读检索采用相同的文件身份约束，不为状态查询创建、修复索引。 */
        char path[4096];struct stat st;
        int n=snprintf(path,sizeof path,"%s/history.sqlite",s->directory);
        if(n>0&&(size_t)n<sizeof path&&!lstat(path,&st)&&S_ISREG(st.st_mode)&&
           st.st_nlink==1&&st.st_uid==geteuid())s->index=dl_index_open_readonly(path);
        Json *result=dc_index_request(s,query);
        if(s->index){dl_index_close(s->index);s->index=NULL;}
        return result;
    }
    return NULL;
}
static int cli_history_lock(cli_history_host *h){
    h->store=cli_desktop_acquire(h->target,h->identity,&h->catalog);
    if(!h->store||dc_identity_access_error(h->store,h->target->expected)||!same_identity(h->target,h->identity))
        return cli_history_fail(h,69,CLI_ORIGINAL_notice_desktop_writer_busy_identity_ed7c6000);
    return 1;
}
/* 调用者保留请求。只返回有所有权的数据，成功但无内容的清空操作单独处理。 */
static Json *cli_history_call(cli_history_host *h,Json *q,int exclusive){
    static const char *const specialized[]={"index.status","index.source",NULL};
    const char *wire=q?json_object_to_json_string_ext(q,JSON_C_TO_STRING_PLAIN):NULL;
    const char *dir=cli_history_str(h->identity,"directory");
    if(!wire||!dir)return NULL;
    char *raw;
    if(exclusive){
        if(!h->store||!same_identity(h->target,h->identity)){cli_history_stale(h);return NULL;}
        raw=dc_workspace_request(h->store,wire);
    }else if(known_value(field(q,"op"),specialized)){
        if(strlen(wire)>65536){cli_history_fail(h,64,CLI_ORIGINAL_notice_request_exceeds_the_read_f4f3d828);return NULL;}
        raw=dc_read_identity_domain(dir,h->target->expected,wire,cli_history_domain);
    }else raw=dc_read_identity_view(dir,h->target->expected,wire);
    Json *response=desktop_response(raw),*result=NULL;
    Json *reason=field(response,"error");
    if(cli_history_flag(field(response,"ok"),1)){
        result=text_is(field(q,"op"),"trace.clear")?json_object_new_object():json_object_get(field(response,"data"));
    }else if(text_is(reason,"identity_access_denied")||text_is(reason,"identity_not_bound")||
             text_is(reason,"identity_storage_error")||text_is(reason,"recovery_state_changed")||
             text_is(reason,"file_restore_plan_stale"))cli_history_stale(h);
    else if(text_is(reason,"file_restore_outcome_unknown"))
        cli_history_fail(h,1,CLI_ORIGINAL_notice_file_effect_unknown_inspect_17f9666e);
    else if(text_is(reason,"file_restore_conflict_or_failed")||text_is(reason,"file_restore_conflict_or_active"))
        cli_history_fail(h,1,CLI_ORIGINAL_notice_file_restore_blocked_incomplete_7a8752c8);
    json_object_put(response);
    return result;
}
static Json *cli_history_get(cli_history_host *h,const char *op,const char *chat){
    Json *q=cli_history_query(op,chat),*data=cli_history_call(h,q,0);
    json_object_put(q);
    return data;
}
static Json *cli_history_session(cli_history_host *h,const char *chat){
    Json *q=cli_history_query("chats.summary",NULL),*result=NULL;
    if(add_text(q,"id",chat))result=cli_history_call(h,q,0);
    json_object_put(q);
    if(!text_is(field(result,"id"),chat)){json_object_put(result);return NULL;}
    return result;
}
static Json *cli_history_receipt(cli_history_host *h,const char *chat,const char *id,int ack){
    Json *q=cli_history_query("receipts.detail",chat),*data=NULL;
    if(add_text(q,"id",id)&&cli_history_bool(q,"acknowledgeUnknown",ack))data=cli_history_call(h,q,0);
    json_object_put(q);
    if(!text_is(field(data,"id"),id)){json_object_put(data);return NULL;}
    return data;
}
static Json *cli_history_push(Json *items){
    Json *item=json_object_new_object();
    if(items&&item&&!json_object_array_add(items,item))return item;
    json_object_put(item);return NULL;
}
static int cli_history_optional(Json *out,Json *row,const char *const *keys,int boolean){
    for(size_t i=0;keys[i];i++){
        Json *v=field(row,keys[i]);
        if(v&&(!(boolean?json_object_is_type(v,json_type_boolean):cli_history_number(v,0))||
               !copy_field(out,keys[i],row)))return 0;
    }
    return 1;
}
static int cli_history_optional_enum(Json *out,Json *row,const char *key,const char *const *names){
    return !field(row,key)||(known_value(field(row,key),names)&&copy_field(out,key,row));
}
static int cli_history_copy_hash(Json *out,Json *row,const char *key){
    return cli_history_hex(cli_history_str(row,key),64)&&copy_field(out,key,row);
}
static int cli_history_bytes(Json *out,Json *row,const char *field_name,const char *label){
    Json *value=field(row,field_name);
    return !value||(cli_history_string(value)&&cli_history_int(out,label,json_object_get_string_len(value)));
}
static int cli_history_tool_name(const char *name){
    return name&&*name&&strlen(name)<=256&&!name[strspn(name,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:-")];
}
static int cli_history_tool_row(Json *out,Json *row,const cli_history_args *a){
    static const char *const required[]={"id","sourceSequence","created",NULL};
    static const char *const timing[]={"resultSequence","grantID","waitMs","started","executionMs","committedMs",NULL};
    static const char *const grant_states[]={"awaiting","issued_once","denied","expired","interrupted",NULL};
    static const char *const causes[]={"timeout","cancelled","disconnected","protocol","limit","result_limit","unavailable",NULL};
    static const char *const diag_fields[]={"budgetMs","waitMs",NULL};
    Json *diag=field(row,"diagnostic"),*facts=field(row,"execution"),*subcalls=field(row,"subcalls");
    const char *name=cli_history_str(row,"name");
    if(!out||!text_is(field(row,"chat"),a->chat)||!cli_history_number(field(row,"id"),1)||
       !cli_history_number(field(row,"sourceSequence"),0)||!copy_numbers(out,row,required)||
       !cli_history_optional(out,row,timing,0)||!desktop_id_value(field(row,"run"))||!copy_field(out,"run",row)||
       !cli_history_tool_name(name)||
       !copy_field(out,"name",row)||!known_value(field(row,"stage"),cli_history_stages)||!copy_field(out,"stage",row)||
       !cli_history_optional_enum(out,row,"outcome",dc_trajectory_states)||
       !json_object_is_type(field(row,"historical"),json_type_boolean)||!copy_field(out,"historical",row)||
       (a->run&&!text_is(field(row,"run"),a->run))||(a->filter&&!text_is(field(row,"stage"),a->filter)))return 0;
    if(a->action==CLI_HISTORY_LOCATE&&!cli_history_is(field(row,"sourceSequence"),a->number)&&
       !cli_history_is(field(row,"resultSequence"),a->number))return 0;
    if(diag){
        Json *d=json_object_new_object();
        if(!add_value(out,"diagnostic",d)||!known_value(field(diag,"cause"),causes)||
           !copy_field(d,"cause",diag)||!copy_numbers(d,diag,diag_fields))return 0;
    }
    if(a->action!=CLI_HISTORY_TOOL)return 1;
    /* 原始参数、回执、审批理由以及 schema 可能包含密钥。只展示类型明确的
     * 事实，区分「曾准许」「执行返回」「配对提交」以及「结果未知」。 */
    if(!cli_history_is(field(row,"id"),a->number)||
       !json_object_is_type(field(row,"unknownEffect"),json_type_boolean)||!copy_field(out,"unknownEffect",row)||
       !cli_history_bytes(out,row,"arguments","argumentBytes")||!cli_history_bytes(out,row,"result","resultBytes")||
       (field(row,"fileReceiptID")&&!cli_history_copy_hash(out,row,"fileReceiptID"))||
       !cli_history_optional_enum(out,row,"grantStatus",grant_states))return 0;
    if(field(row,"grantStatus")||field(row,"grantAllowed")){
        if(!field(row,"grantStatus")||!json_object_is_type(field(row,"grantAllowed"),json_type_boolean)||
           !copy_field(out,"grantAllowed",row))return 0;
    }
    if(facts){
        Json *e=json_object_new_object();
        if(!add_value(out,"execution",e)||!known_value(field(facts,"status"),dc_trajectory_states)||
           !known_value(field(facts,"postStatus"),dc_trajectory_states)||!copy_field(e,"status",facts)||
           !copy_field(e,"postStatus",facts)||!cli_history_number(field(facts,"outputBytes"),0)||
           !copy_field(e,"outputBytes",facts)||!cli_history_bool(e,"omitted",field(facts,"omitted")!=NULL))return 0;
    }
    if(subcalls){
        Json *items=json_object_new_array();
        if(!add_value(out,"subcalls",items)||!json_object_is_type(subcalls,json_type_array))return 0;
        for(size_t i=0;i<json_object_array_length(subcalls);i++){
            Json *sub=json_object_array_get_idx(subcalls,i),*p=cli_history_push(items);
            if(!p||!desktop_id_value(field(sub,"name"))||!copy_field(p,"name",sub)||
               !known_value(field(sub,"status"),dc_trajectory_states)||!copy_field(p,"status",sub)||
               (field(sub,"grantID")&&(!cli_history_number(field(sub,"grantID"),0)||!copy_field(p,"grantID",sub))))return 0;
        }
    }
    return 1;
}

static int cli_history_receipt_row(Json *out,Json *row,int detail,int text){
    static const char *const operations[]={"write_file","patch_file","edit","write","restore_file",NULL};
    static const char *const states[]={"matches_after","project_unavailable","unreadable","conflict",NULL};
    if(!out||!receipt_summary(out,row)||!cli_history_copy_hash(out,row,"id")||
       !known_value(field(row,"operation"),operations)||!copy_field(out,"operation",row)||
       !json_object_is_type(field(row,"existed"),json_type_boolean)||!copy_field(out,"existed",row)||
       !json_object_is_type(field(row,"afterExists"),json_type_boolean)||!copy_field(out,"afterExists",row)||
       !cli_history_number(field(row,"revision"),1)||!cli_history_number(field(row,"cursor"),1)||
       !cli_history_str(row,"parent")||(!text_is(field(row,"parent"),"")&&!cli_history_copy_hash(out,row,"parent")))return 0;
    if(!detail)return 1;
    if(!known_value(field(row,"currentState"),states)||!copy_field(out,"currentState",row)||
       !json_object_is_type(field(row,"canRestore"),json_type_boolean)||!copy_field(out,"canRestore",row)||
       !json_object_is_type(field(row,"unknownAcknowledgementRequired"),json_type_boolean)||
       !copy_field(out,"unknownAcknowledgementRequired",row)||!cli_history_str(row,"path")||
       !cli_history_str(row,"before")||!cli_history_str(row,"after")||
       !cli_history_bytes(out,row,"before","beforeBytes")||!cli_history_bytes(out,row,"after","afterBytes"))return 0;
    return !text||(copy_field(out,"path",row)&&copy_field(out,"before",row)&&copy_field(out,"after",row));
}

static int cli_history_page(Json *out,Json *data,const cli_history_args *a){
    cli_history_action k=a->action;
    if(k==CLI_HISTORY_EXPORT)return dc_trajectory_summary(out,data,a->chat,a->id);
    int forward=k==CLI_HISTORY_FOLLOW;
    int64_t cursor=forward?a->number:a->before;
    const char *key=k==CLI_HISTORY_SEGMENTS||k==CLI_HISTORY_RECEIPTS?"cursor":"id";
    Json *rows=field(data,"items"),*more=field(data,"more"),*items=json_object_new_array();
    size_t limit=50;
    if(!add_value(out,"items",items)||!json_object_is_type(rows,json_type_array)||
       !json_object_is_type(more,json_type_boolean)||json_object_array_length(rows)>limit||
       (json_object_get_boolean(more)&&json_object_array_length(rows)!=limit))return 0;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i),*entry=cli_history_push(items),*id=field(row,key);
        int64_t next=json_object_get_int64(id);
        if(!entry||!cli_history_number(id,1)||(forward?next<=cursor:cursor&&next>=cursor))return 0;
        cursor=next;
        if(k==CLI_HISTORY_TOOLS||k==CLI_HISTORY_LOCATE){
            if(!cli_history_tool_row(entry,row,a))return 0;
        }else if(k==CLI_HISTORY_RECEIPTS){
            if(!cli_history_receipt_row(entry,row,0,0))return 0;
        }else if(k==CLI_HISTORY_SEGMENTS){
            if(!dc_trajectory_segment(entry,row,0)||(a->run&&!text_is(field(row,"run"),a->run)))return 0;
        }else if(!dc_trajectory_event(entry,row))return 0;
    }
    if(!forward&&!json_object_array_length(rows))cursor=0;
    if(!cli_history_is(field(data,"nextCursor"),cursor)||!cli_history_int(out,forward?"next_after":"next_before",cursor)||
       !add_value(out,"has_more",json_object_get(more)))return 0;
    return (k!=CLI_HISTORY_EVENTS&&k!=CLI_HISTORY_FOLLOW)||add_text(out,"segment",a->id);
}

static int cli_history_progress(Json *out,Json *data,const cli_history_args *a){
    static const char *const counts[]={"pending","inProgress","completed",NULL};
    static const char *const states[]={"pending","in_progress","completed",NULL};
    Json *rows=field(data,"items"),*next=field(data,"nextBefore"),*items=json_object_new_array();
    if(!add_value(out,"items",items)||!text_is(field(data,"chat"),a->chat)||
       !json_object_is_type(rows,json_type_array)||json_object_array_length(rows)>10)return 0;
    int64_t before=a->before?a->before:INT64_MAX;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *r=json_object_array_get_idx(rows,i),*snap=field(r,"snapshot"),*p=cli_history_push(items);
        Json *totals=json_object_new_object(),*todos=field(snap,"todos"),*seq=field(r,"sourceSequence");
        int update=text_is(field(r,"kind"),"update");
        if(!add_value(p,"counts",totals)||!copy_numbers(totals,field(snap,"counts"),counts)||
           !cli_history_number(seq,0)||json_object_get_int64(seq)>=before||!copy_field(p,"sourceSequence",r)||
           !cli_history_number(field(r,"turnSequence"),0)||!copy_field(p,"turnSequence",r)||
           !json_object_is_type(field(r,"changed"),json_type_boolean)||!copy_field(p,"changed",r)||
           (!update&&!text_is(field(r,"kind"),"turnStart"))||!copy_field(p,"kind",r)||
           (update&&(!cli_history_number(field(r,"proposalSequence"),0)||!copy_field(p,"proposalSequence",r))))return 0;
        before=json_object_get_int64(seq);
        if(!a->text)continue;
        Json *list=json_object_new_array();
        if(!add_value(p,"todos",list)||!json_object_is_type(todos,json_type_array))return 0;
        for(size_t j=0;j<json_object_array_length(todos);j++){
            Json *todo=json_object_array_get_idx(todos,j),*item=cli_history_push(list);
            if(!item||!known_value(field(todo,"status"),states)||!copy_field(item,"status",todo)||
               !cli_history_str(todo,"content")||!copy_field(item,"content",todo))return 0;
        }
    }
    return (!next||(json_object_array_length(rows)==10&&before>0&&cli_history_is(next,before)&&
        cli_history_int(out,"next_before",before)))&&cli_history_bool(out,"has_more",next!=NULL);
}
static int cli_history_outcomes(Json *out,Json *rows){
    static const char *const flags[]={"requiresRecovery","canSkipBlockedCommand","hasToolResults","expandContext",
#ifdef __APPLE__
        "waitingReview",
#endif
        NULL};
    static const char *const reasons[]={"model_first_byte_timeout","model_idle_timeout","model_request_timeout",
        "turn_budget_reserved","turn_timeout","mcp_timeout","tool_timeout",NULL};
    static const struct {const char *key,*value;} labels[]={{"interruptionKind","tool_batch"},{"retryBlocked","tool_receipts"},
        {"continuationKind","file_version_conflict"},{"budgetKind","model_output"},{"commandIssue","permission"}};
    Json *items=json_object_new_array();
    if(!add_value(out,"items",items)||!json_object_is_type(rows,json_type_array))return 0;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i),*item=cli_history_push(items),*status=field(row,"status");
        if(!item||!cli_history_number(field(row,"message"),0)||!copy_field(item,"message",row)||
           !cli_history_number(field(row,"through"),json_object_get_int64(field(row,"message")))||!copy_field(item,"through",row)||
           !cli_history_number(status,0)||json_object_get_int64(status)>AH_TOOL_UNAVAILABLE||
           !copy_field(item,"status",row)||!add_text(item,"outcome",ah_status_name((ah_status)json_object_get_int(status)))||
           !json_object_is_type(field(row,"canContinue"),json_type_boolean)||!copy_field(item,"canContinue",row)||
           !cli_history_optional(item,row,flags,1)||!cli_history_optional_enum(item,row,"timeoutReason",reasons))return 0;
        for(size_t j=0;j<sizeof labels/sizeof *labels;j++){
            const char *key=labels[j].key;
            if(field(row,key)&&(!text_is(field(row,key),labels[j].value)||!copy_field(item,key,row)))return 0;
        }
        if(field(row,"retryRun")&&!cli_history_copy_hash(item,row,"retryRun"))return 0;
        if(field(row,"resumeRun")&&!cli_history_copy_hash(item,row,"resumeRun"))return 0;
        if(field(row,"originalProfileID")&&(!desktop_id_value(field(row,"originalProfileID"))||
           !copy_field(item,"originalProfileID",row)))return 0;
    }
    return 1;
}

static int cli_history_context(Json *out,Json *rows,const cli_history_args *a){
    static const char *const records[]={"id","sourceCount","beforeBytes","afterBytes","created",NULL};
    static const char *const strategies[]={"semantic","recent",NULL};
    static const char *const states[]={"committed","cancelled","failed",NULL};
    if(a->action==CLI_HISTORY_SUMMARY)return cli_history_string(rows)&&cli_history_int(out,"record",a->number)&&
        add_value(out,"summary",json_object_get(rows));
    int sources=a->action==CLI_HISTORY_SOURCES;
    Json *items=json_object_new_array();
    if(!add_value(out,"items",items)||!json_object_is_type(rows,json_type_array)||
       (sources?(!json_object_array_length(rows)||!cli_history_int(out,"record",a->number)):json_object_array_length(rows)>100))return 0;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *r=json_object_array_get_idx(rows,i),*p=cli_history_push(items);
        if(!p)return 0;
        if(sources){
            if(!cli_history_number(field(r,"seq"),0)||!copy_field(p,"seq",r)||
               !cli_history_copy_hash(p,r,"digest")||!cli_history_str(r,"text")||
               !cli_history_bytes(p,r,"text","bytes")||(a->text&&!copy_field(p,"text",r)))return 0;
        }else if(!copy_numbers(p,r,records)||!known_value(field(r,"strategy"),strategies)||!copy_field(p,"strategy",r)||
                 !known_value(field(r,"status"),states)||!copy_field(p,"status",r)||
                 !text_is(field(r,"measureKind"),"utf8-byte-estimate")||!copy_field(p,"measureKind",r))return 0;
    }
    return 1;
}
static int cli_history_budget(Json *out,Json *data,const cli_history_args *a){
    static const char *const sizes[]={"protectedInput","fullInput","minimumWindow","maximumWindow",
        "selectedWindow","outputReserve","protocolReserve","toolCount",NULL};
    if(!text_is(field(data,"measure"),"heuristic-token-estimate")||!copy_field(out,"measure",data)||
       !json_object_is_type(field(data,"available"),json_type_boolean)||!copy_field(out,"available",data)||
       !add_text(out,"model",a->id)||!cli_history_int(out,"revision",a->revision))return 0;
    if(cli_history_flag(field(data,"available"),0))return add_text(out,"reason","preview_unavailable");
    return copy_numbers(out,data,sizes)&&json_object_is_type(field(data,"canFit"),json_type_boolean)&&
        copy_field(out,"canFit",data)&&json_object_is_type(field(data,"requiresSummary"),json_type_boolean)&&
        copy_field(out,"requiresSummary",data)&&text_is(field(data,"scope"),"mandatory-current-draft-view")&&
        copy_field(out,"scope",data);
}

static int cli_history_trace_status(Json *out,Json *data){
    static const char *const counts[]={"quota","payloadBytes","segments",NULL};
    if(!json_object_is_type(field(data,"available"),json_type_boolean)||!copy_field(out,"available",data))return 0;
    return cli_history_flag(field(data,"available"),0)||(copy_numbers(out,data,counts)&&
        json_object_is_type(field(data,"enabled"),json_type_boolean)&&copy_field(out,"enabled",data)&&
        json_object_is_type(field(data,"capture"),json_type_boolean)&&copy_field(out,"capture",data));
}
static int cli_history_file_status(Json *out,Json *data){
    static const char *const counts[]={"operations","blobBytes","pendingStages",NULL};
    return copy_numbers(out,data,counts);
}
static int cli_history_pending(Json *out,Json *data){
    Json *items=json_object_new_array();
    if(!add_value(out,"items",items)||!json_object_is_type(data,json_type_array)||json_object_array_length(data)>100)return 0;
    for(size_t i=0;i<json_object_array_length(data);i++){
        Json *row=json_object_array_get_idx(data,i),*entry=cli_history_push(items);
        if(!entry||!cli_history_copy_hash(entry,row,"id")||!cli_history_number(field(row,"created"),0)||
           !copy_field(entry,"created",row))return 0;
    }
    return cli_history_bool(out,"atLimit",json_object_array_length(data)==100);
}
static int cli_history_inspect(Json *out,Json *data){
    Json *reads=field(data,"parallelReads");
    const char *pending=cli_history_str(data,"pending"),*run=cli_history_str(data,"run");
    return pending&&run&&(!*run||cli_desktop_id(run))&&copy_field(out,"run",data)&&
        cli_history_copy_hash(out,data,"stateHash")&&cli_history_number(field(data,"unknownCount"),0)&&
        copy_field(out,"unknownCount",data)&&json_object_is_type(field(data,"active"),json_type_boolean)&&
        copy_field(out,"active",data)&&cli_history_bool(out,"pending",*pending!=0)&&
        (!reads||json_object_is_type(reads,json_type_object))&&
        cli_history_int(out,"parallelReads",reads?json_object_object_length(reads):0);
}

#ifdef __APPLE__
static int cli_history_show_event(cli_history_host *,const cli_history_args *,Json *,Json *);
static int cli_history_show_tool(cli_history_host *,const cli_history_args *,Json *,Json *);
#endif
static int cli_history_view(cli_history_host *h,const cli_history_args *a){
    static const char *const operations[]={
        [CLI_HISTORY_TOOLS]="tools.list",[CLI_HISTORY_TOOL]="tools.detail",[CLI_HISTORY_LOCATE]="tools.locate",
        [CLI_HISTORY_PROGRESS]="chat.progress.history",[CLI_HISTORY_OUTCOMES]="chat.outcomes",
        [CLI_HISTORY_CONTEXT]="context.records",[CLI_HISTORY_SUMMARY]="context.record",[CLI_HISTORY_SOURCES]="context.sources",
        [CLI_HISTORY_BUDGET]="context.preview",[CLI_HISTORY_RECEIPTS]="receipts.list",[CLI_HISTORY_DETAIL]="receipts.detail",
        [CLI_HISTORY_STATUS]="receipts.status",[CLI_HISTORY_PENDING]="receipts.pending",[CLI_HISTORY_TRACE]="trace.status",
        [CLI_HISTORY_SEGMENTS]="trace.segments",[CLI_HISTORY_EVENTS]="trace.events",[CLI_HISTORY_FOLLOW]="trace.events",
        [CLI_HISTORY_EXPORT]="trace.export",[CLI_HISTORY_INSPECT]="recovery.inspect"
    };
    cli_history_action k=a->action;
    if((size_t)k>=sizeof operations/sizeof *operations||!operations[k])return 0;
    Json *q=cli_history_query(operations[k],a->chat),*data=NULL,*out=h->out;
    int ok=0;
    if(!q||(a->before&&!cli_history_int(q,"before",a->before))||(a->run&&!add_text(q,"run",a->run))||
       (a->filter&&!add_text(q,k==CLI_HISTORY_TOOLS?"stage":"kind",a->filter))||
       (h->input&&!add_text(q,k==CLI_HISTORY_BUDGET?"input":"query",h->input)))goto done;
    if((k==CLI_HISTORY_TOOL||k==CLI_HISTORY_SOURCES||k==CLI_HISTORY_SUMMARY)&&!cli_history_int(q,"id",a->number))goto done;
    if(k==CLI_HISTORY_LOCATE&&!cli_history_int(q,"sequence",a->number))goto done;
    if(k==CLI_HISTORY_OUTCOMES&&a->setting&&!cli_history_int(q,"through",a->number))goto done;
    if(k==CLI_HISTORY_BUDGET&&(!cli_history_int(q,"revision",a->revision)||!add_text(q,"model",a->id)))goto done;
    if(k==CLI_HISTORY_DETAIL&&!add_text(q,"id",a->id))goto done;
    if((k==CLI_HISTORY_EVENTS||k==CLI_HISTORY_FOLLOW||k==CLI_HISTORY_EXPORT)&&!add_text(q,"segment",a->id))goto done;
    if(k==CLI_HISTORY_FOLLOW&&!cli_history_int(q,"after",a->number))goto done;
    if(k==CLI_HISTORY_BUDGET){
#if defined(__APPLE__) || defined(__linux__)
        cli_budget_read read={.identity=h->identity,.request=q,.revision=a->revision};
        data=cli_budget_snapshot(&read,&h->code,&h->error);
#else
        /* 预览按完整宿主的工具集合计量。普通读视图缺少工具宿主，可能低估成本；
         * 服务自身以只读事务试算，既不发送请求也不落盘草稿。 */
        if(!cli_history_lock(h))goto done;
        Json *settings=cli_plans_model_settings(h->store,a->id,a->revision);
        int ready=json_object_is_type(field(settings,"desktop_context"),json_type_object)&&
            add_value(q,"context",json_object_get(field(settings,"desktop_context")));
        json_object_put(settings);
        if(!ready)goto done;
        data=cli_history_call(h,q,1);
#endif
    }else data=cli_history_call(h,q,0);
    if(!data)goto done;
    switch(k){
    case CLI_HISTORY_TOOL:
        ok=cli_history_tool_row(out,data,a);
#ifdef __APPLE__
        if(ok&&a->text)ok=cli_history_show_tool(h,a,q,data);
#endif
        break;
    case CLI_HISTORY_PROGRESS:ok=cli_history_progress(out,data,a);break;
    case CLI_HISTORY_OUTCOMES:ok=cli_history_outcomes(out,data);break;
    case CLI_HISTORY_CONTEXT:case CLI_HISTORY_SUMMARY:case CLI_HISTORY_SOURCES:ok=cli_history_context(out,data,a);break;
    case CLI_HISTORY_BUDGET:ok=cli_history_budget(out,data,a);break;
    case CLI_HISTORY_DETAIL:ok=text_is(field(data,"id"),a->id)&&cli_history_receipt_row(out,data,1,a->text);break;
    case CLI_HISTORY_PENDING:ok=cli_history_pending(out,data);break;
    case CLI_HISTORY_STATUS:ok=cli_history_file_status(out,data);break;
    case CLI_HISTORY_TRACE:ok=cli_history_trace_status(out,data);break;
    case CLI_HISTORY_INSPECT:ok=cli_history_inspect(out,data);break;
    default:
#ifdef __APPLE__
        if(k==CLI_HISTORY_EVENTS&&a->text){ok=cli_history_show_event(h,a,q,data);break;}
#endif
        ok=cli_history_page(out,data,a);break;
    }
done:
    json_object_put(q);json_object_put(data);
    return ok;
}

/* 检索库可随时重建。正文和角色再与同一序号的聊天显示记录核对，
 * 避免资料引用、工具帧或经过编辑的旧命中进入用户原文摘录。 */
static Json *cli_history_visible(Json *messages,int64_t sequence){
    if(!json_object_is_type(messages,json_type_array))return NULL;
    for(size_t i=0;i<json_object_array_length(messages);i++){
        Json *row=json_object_array_get_idx(messages,i);
        if(!cli_history_is(field(row,"sequence"),sequence))continue;
        return (text_is(field(row,"role"),"user")||text_is(field(row,"role"),"assistant"))&&
            cli_history_str(row,"content")?row:NULL;
    }
    return NULL;
}
static int cli_history_hit(Json *items,Json *row,Json *message,int text){
    Json *entry=cli_history_push(items);
    if(!entry||!copy_field(entry,"sequence",message)||!copy_field(entry,"role",message)||
       (field(row,"time")&&(!cli_history_number(field(row,"time"),1)||!copy_field(entry,"time",row))))return 0;
    if(text)return copy_field(entry,"text",row);
    return desktop_id_value(field(row,"chat"))&&copy_field(entry,"chat",row)&&
        cli_history_hex(cli_history_str(message,"sourceHash"),64)&&
        add_value(entry,"digest",json_object_get(field(message,"sourceHash")));
}
static int cli_history_retrieve(cli_history_host *h,const cli_history_args *a){
    Json *q=cli_history_query("chats.search",NULL),*rows=NULL;
    if(add_text(q,"query",h->input)&&(!a->project||add_text(q,"project",a->project))&&cli_history_int(q,"since",a->since))
        rows=cli_history_call(h,q,0);
    json_object_put(q);
    Json *items=json_object_new_array(),*messages=NULL;
    const char *last=NULL;
    int ok=add_value(h->out,"items",items)&&json_object_is_type(rows,json_type_array)&&json_object_array_length(rows)<=50;
    for(size_t i=0;ok&&i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i);
        const char *chat=desktop_id_value(field(row,"chat"));
        if(!chat||!cli_history_number(field(row,"sequence"),0)){ok=0;break;}
        if(!text_is(field(row,"role"),"user")&&!text_is(field(row,"role"),"assistant"))continue;
        if(!last||strcmp(last,chat)){
            json_object_put(messages);
            messages=cli_history_get(h,"chat.messages",chat);last=chat;
            if(!json_object_is_type(messages,json_type_array)){ok=0;break;}
        }
        Json *visible=cli_history_visible(messages,json_object_get_int64(field(row,"sequence")));
        if(visible&&json_object_equal(field(row,"role"),field(visible,"role"))&&
           json_object_equal(field(row,"text"),field(visible,"content")))ok=cli_history_hit(items,row,visible,0);
    }
    if(ok)ok=cli_history_bool(h->out,"atLimit",json_object_array_length(rows)==50);
    json_object_put(rows);json_object_put(messages);
    return ok;
}
/* 只把序号和摘要带入读连接。原文可能远大于查询帧，还必须核对用户可见投影，
 * 防止同一序号被编辑、资料引用或工具消息占用时回传其他内容。 */
static Json *cli_history_excerpt(dc_store *s,Json *query){
    const char *chat=desktop_id_value(field(query,"chat")),*digest=cli_history_str(query,"digest");
    if(!chat||!cli_history_hex(digest,64)||!cli_history_number(field(query,"sequence"),0)||
       !dc_attachments_initialize(s,0))return NULL;
    Json *messages=desktop_response(dc_messages(s,chat));
    Json *selected=cli_history_visible(messages,json_object_get_int64(field(query,"sequence")));
    Json *q=cli_history_query("index.source",chat),*response=NULL,*items=json_object_new_array();
    if(items&&text_is(field(selected,"sourceHash"),digest)&&copy_field(q,"sequence",selected)&&
       copy_field(q,"role",selected)&&add_value(q,"text",json_object_get(field(selected,"content"))))
        response=dc_index_request(s,q);
    Json *rows=field(response,"data");
    int ok=cli_history_flag(field(response,"ok"),1)&&json_object_is_type(rows,json_type_array)&&json_object_array_length(rows)<=4;
    int found=0;
    for(size_t i=0;ok&&i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i),*sequence=field(row,"sequence");
        if(!cli_history_number(sequence,0)){ok=0;break;}
        Json *visible=cli_history_visible(messages,json_object_get_int64(sequence));
        if(!visible)continue;
        if(visible==selected)found++;
        ok=json_object_equal(field(row,"role"),field(visible,"role"))&&
            json_object_equal(field(row,"text"),field(visible,"content"))&&cli_history_hit(items,row,visible,1);
    }
    if(!ok||found!=1||!add_value(response,"data",json_object_get(items))){
        json_object_put(response);response=NULL;
    }
    json_object_put(q);json_object_put(items);json_object_put(messages);
    return response;
}
static int cli_history_source(cli_history_host *h,const cli_history_args *a){
    Json *q=cli_history_query("index.source",a->chat),*items=NULL;
    if(cli_history_int(q,"sequence",a->number)&&add_text(q,"digest",a->digest))
        items=cli_history_call(h,q,0);
    json_object_put(q);
    return add_value(h->out,"items",items);
}

static int cli_history_terminal(void){
    struct stat in,out;
    return isatty(STDIN_FILENO)&&isatty(STDERR_FILENO)&&!fstat(STDIN_FILENO,&in)&&
        !fstat(STDERR_FILENO,&out)&&in.st_rdev==out.st_rdev;
}
#ifdef __APPLE__
/* 详情只能在自己的前台控制终端显示。stdout 始终保留普通脱敏投影。 */
static int cli_history_foreground(void){
    pid_t group=getpgrp();
    return group>0&&cli_history_terminal()&&tcgetpgrp(STDIN_FILENO)==group&&tcgetpgrp(STDERR_FILENO)==group;
}
#endif
static int cli_history_confirm(cli_history_host *h,const cli_history_args *a,const char *warning,
                               const char *detail,const char *word){
    if(!same_identity(h->target,h->identity))return cli_history_stale(h);
    fprintf(stderr,CLI_UI(label_identity_7d99a3c4),h->target->expected);
    if(a->chat)fprintf(stderr,CLI_UI(label_chat_7b49eb0e),a->chat);
    if(a->id)fprintf(stderr,CLI_UI(label_target_43c49dd3),a->id);
    if(a->setting)fprintf(stderr,", %s%s%s",a->setting,a->value?" ":"",a->value?a->value:"");
    if(a->ack)fputs(CLI_UI(label_unknown_effect_acknowledged_succe_49054966),stderr);
    fprintf(stderr,"\n%s",warning);
    if(detail){fputs("\n",stderr);print_review_arguments(detail);}
    if(!cli_history_terminal()||tcflush(STDIN_FILENO,TCIFLUSH))return 0;
    fprintf(stderr,CLI_UI(label_type_confirm_cancel_b4117294),word);
    if(fflush(stderr)||ferror(stderr))return 0;
    /* 不接受缩写、截断行、嵌入 NUL 或多余的确认内容。 */
    for(size_t i=0;;i++){
        unsigned char ch;
        if(read(STDIN_FILENO,&ch,1)!=1)return cli_history_fail(h,1,CLI_ORIGINAL_notice_operation_cancelled_bbea123b);
        if(!word[i]&&ch=='\n')break;
        if(!word[i]||ch!=(unsigned char)word[i]){
            tcflush(STDIN_FILENO,TCIFLUSH);
            return cli_history_fail(h,1,CLI_ORIGINAL_notice_operation_cancelled_bbea123b);
        }
    }
    return same_identity(h->target,h->identity)||cli_history_stale(h);
}

#ifdef __APPLE__
/* 审批记录不等于批准。核对唯一关联的聊天、工具、记录号和参数摘要，
 * 防止错误的 grant_id 把另一项操作的参数带入本次查看。 */
static int cli_history_tool_grant(cli_history_host *h,const cli_history_args *a,Json *detail){
    Json *id=field(detail,"grantID");
    const char *args=cli_history_str(detail,"approvedArguments");
    if(!id)return !field(detail,"approvedArguments")&&!field(detail,"grantAllowed")&&!field(detail,"grantStatus");
    if(!cli_history_number(id,1)||!args||strlen(args)>1048576)return 0;
    Json *query=cli_history_query("grants.list",a->chat),*rows=NULL;
    if(cli_history_int(query,"recordID",json_object_get_int64(id)))rows=cli_history_call(h,query,0);
    Json *grant=json_object_is_type(rows,json_type_array)&&json_object_array_length(rows)==1?
        json_object_array_get_idx(rows,0):NULL;
    char digest[65];dc_sha256(args,strlen(args),digest);
    int allowed=cli_history_flag(field(detail,"grantAllowed"),1);
    static const char *const issued[]={"issued_once","expired","interrupted",NULL};
    static const char *const unissued[]={"awaiting","denied","interrupted",NULL};
    int ok=grant&&text_is(field(grant,"chat"),a->chat)&&json_object_equal(field(grant,"id"),id)&&
        cli_history_is(field(field(grant,"execution"),"recordID"),a->number)&&
        json_object_equal(field(grant,"tool"),field(detail,"name"))&&
        json_object_equal(field(grant,"status"),field(detail,"grantStatus"))&&
        known_value(field(grant,"status"),allowed?issued:unissued)&&
        cli_history_flag(field(grant,"allowed"),allowed)&&(!allowed||cli_history_number(field(grant,"decided"),1))&&
        text_is(field(grant,"argsHash"),digest)&&text_is(field(grant,"arguments"),args);
    json_object_put(query);json_object_put(rows);
    return ok;
}

/* 只展开已知诊断字段。键名本身也可能是私有内容，不打印陌生键名。
 * 自由文本若包含常见凭据标记、连接信息或不透明长串，整段遮蔽。 */
static int cli_history_displayable(const char *s){
    static const char *const hidden[]={"authorization","bearer","basic ","cookie","credential","secret","token",
        "password","passwd","passphrase","private key","private_key","private-key","api-key","api_key","apikey",
        "access_key","accesskey","auth=","--auth","--key","-u ","key=","key:","key\"","sk-","sk_","ghp_",
        "github_pat_","xox","akia","eyj","-----begin","密钥","密码","口令","令牌","://",
        "\xe2\x80\xa8","\xe2\x80\xa9",NULL};
    if(!s||strlen(s)>16384)return 0;
    size_t opaque=0;
    for(const char *p=s;*p;p++){
        for(size_t i=0;hidden[i];i++)if(!strncasecmp(p,hidden[i],strlen(hidden[i])))return 0;
        unsigned char c=(unsigned char)*p;
        if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'||c=='+'||c=='/'){
            if(++opaque>=32)return 0;
        }else opaque=0;
    }
    return 1;
}
/* 参数里指向凭据文件时，结果可能只有一行无标签的值。此时三个部分均不可展开。 */
static int cli_history_sensitive_source(const char *raw){
    static const char *const private_files[]={".env",".ssh/","id_rsa","id_ed25519",".aws/",".kube/",".netrc",
        ".npmrc",".p12",".pem",".key","keychain","keyring","credential","password","secret","token",NULL};
    if(!raw||strlen(raw)>65536)return 1;
    Json *args=dunlin_json_parse(raw,strlen(raw));
    int hidden=!json_object_is_type(args,json_type_object);
    const char *const files[]={"path","file","directory","root",NULL};
    for(size_t i=0;!hidden&&files[i];i++){
        if(!field(args,files[i]))continue;
        const char *path=cli_history_str(args,files[i]);
        if(!path){hidden=1;break;}
        for(const char *p=path;!hidden&&*p;p++)
            for(size_t j=0;private_files[j];j++)
                if(!strncasecmp(p,private_files[j],strlen(private_files[j]))){hidden=1;break;}
    }
    json_object_put(args);
    return hidden;
}
static void cli_history_display_value(Json *value,unsigned depth,size_t *left,int trace){
    static const char *const keys[]={"path","paths","file","directory","root","text","content","message","result",
        "output","status","error","kind","operation","expected_sha256","sha256","before_sha256","after_sha256",
        "old_string","new_string","old_text","new_text","patch","diff","offset","limit","length","count","lines",
        "bytes","truncated","ok","exit_code","stdout","stderr","command","program","programs","query",
        "pattern","matches","items","name","summary","reason","effectApplied",NULL};
    if(!*left||depth>8){fputs(CLI_UI(history_omitted),stderr);return;}
    (*left)--;
    if(json_object_is_type(value,json_type_object)){
        struct json_object_iter entry;
        int index=0;
        fputc('{',stderr);
        json_object_object_foreachC(value,entry){
            if(index++)fputs(", ",stderr);
            if(!*left){fputs(CLI_UI(history_omitted),stderr);break;}
            /* 仅轨迹复核展开模型消息容器，工具回执继续使用原字段范围。 */
            int messages=trace&&(!strcmp(entry.key,"messages")||!strcmp(entry.key,"choices"));
            if(!messages&&!cli_history_choice(entry.key,keys)){(*left)--;fputs(CLI_UI(history_redacted),stderr);continue;}
            fprintf(stderr,"%s = ",entry.key);
            if(!messages&&json_object_is_type(entry.val,json_type_array)&&
               strcmp(entry.key,"items")&&strcmp(entry.key,"matches")&&strcmp(entry.key,"paths")&&
               strcmp(entry.key,"programs")&&strcmp(entry.key,"lines")){
                (*left)--;fputs(CLI_UI(history_redacted),stderr);continue;
            }
            if((!strcmp(entry.key,"sha256")||!strcmp(entry.key,"expected_sha256")||
                !strcmp(entry.key,"before_sha256")||!strcmp(entry.key,"after_sha256"))&&
                cli_history_hex(cli_history_string(entry.val),64)){
                (*left)--;print_review_arguments(cli_history_string(entry.val));
            }else cli_history_display_value(entry.val,depth+1,left,trace);
        }
        fputc('}',stderr);
    }else if(json_object_is_type(value,json_type_array)){
        /* 凭据名称和值可能分散在相邻元素中，不能逐项放行同组的其余内容。 */
        for(size_t i=0;i<json_object_array_length(value);i++){
            Json *v=json_object_array_get_idx(value,i);
            if(json_object_is_type(v,json_type_string)&&!cli_history_displayable(cli_history_string(v))){
                fputs(CLI_UI(history_redacted),stderr);return;
            }
        }
        fputc('[',stderr);
        for(size_t i=0;i<json_object_array_length(value);i++){
            if(i)fputs(", ",stderr);
            if(!*left){fputs(CLI_UI(history_omitted),stderr);break;}
            cli_history_display_value(json_object_array_get_idx(value,i),depth+1,left,trace);
        }
        fputc(']',stderr);
    }else if(json_object_is_type(value,json_type_string)&&!cli_history_displayable(cli_history_string(value))){
        fputs(CLI_UI(history_redacted),stderr);
    }else{
        const char *text=json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN);
        if(text)print_review_arguments(text);
    }
}
static void cli_history_display_section(const char *label,const char *raw,int arguments){
    fprintf(stderr,"\n%s  ",label);
    if(!raw||strlen(raw)>65536){fputs(CLI_UI(history_omitted),stderr);return;}
    Json *value=dunlin_json_parse(raw,strlen(raw));
    if(value&&(!arguments||json_object_is_type(value,json_type_object))){
        size_t left=256;
        cli_history_display_value(value,0,&left,0);
    }else if(!arguments&&raw[strspn(raw," \t\r\n")]!='{'&&raw[strspn(raw," \t\r\n")]!='['&&
             cli_history_displayable(raw))print_review_arguments(raw);
    else fputs(CLI_UI(history_redacted),stderr);
    json_object_put(value);
}
/* 正文只写控制终端；即使仅重定向普通回执也不进入复核。 */
static int cli_history_event_terminal(void){
    struct stat in,out;
    return cli_history_foreground()&&isatty(STDOUT_FILENO)&&tcgetpgrp(STDOUT_FILENO)==getpgrp()&&
        !fstat(STDIN_FILENO,&in)&&!fstat(STDOUT_FILENO,&out)&&in.st_rdev==out.st_rdev;
}
static Json *cli_history_selected_event(Json *data,int64_t id){
    Json *rows=field(data,"items");
    if(!json_object_is_type(rows,json_type_array)||!json_object_array_length(rows))return NULL;
    Json *row=json_object_array_get_idx(rows,0);
    return cli_history_is(field(row,"id"),id)?row:NULL;
}
static int cli_history_show_event(cli_history_host *h,const cli_history_args *a,Json *query,Json *page){
    Json *row=cli_history_selected_event(page,a->number);
    if(!row||!dc_trajectory_event(h->out,row)||!add_text(h->out,"segment",a->id)||
       !same_identity(h->target,h->identity)||!cli_history_event_terminal())return 0;
    fprintf(stderr,CLI_UI(label_event_lld_9053399d),(long long)a->number,cli_history_str(h->out,"kind"),
            cli_history_flag(field(row,"partial"),1)?" [partial]":"");
    if(!cli_history_confirm(h,a,CLI_UI(label_show_retained_private_event_d9edbf41),
                            NULL,"show"))return 0;
    Json *now=cli_history_call(h,query,0),*current=cli_history_selected_event(now,a->number);
    if(!current||!json_object_equal(row,current)||!same_identity(h->target,h->identity)||!cli_history_event_terminal()){
        json_object_put(now);return cli_history_stale(h);
    }
    Json *body=field(current,"body");
    if(!body||cli_history_flag(field(body,"omitted"),1)||json_object_is_type(field(body,"omitted"),json_type_string))fputs(CLI_UI(label_event_body_unavailable_omitted_03c27ea9),stderr);
    else{
        size_t left=256;
        fputs(CLI_UI(label_retained_event_body_154efbc7),stderr);
        cli_history_display_value(body,0,&left,1);
    }
    fputc('\n',stderr);
    json_object_put(now);
    return !fflush(stderr)&&!ferror(stderr);
}
static int cli_history_show_tool(cli_history_host *h,const cli_history_args *a,Json *query,Json *before){
    if(!cli_history_tool_grant(h,a,before)||!same_identity(h->target,h->identity)||!cli_history_foreground())return 0;
    fprintf(stderr,CLI_UI(label_tool_lld_stage_1899f877),(long long)a->number,cli_history_str(before,"name"),
            cli_history_str(before,"stage"));
    if(cli_history_flag(field(before,"unknownEffect"),1)||text_is(field(before,"outcome"),"unknown")||
       text_is(field(before,"outcome"),"abandoned_unknown")||text_is(field(before,"stage"),"interrupted"))
        fputs(CLI_UI(label_unknown_effect_not_replay_3eb27a9f),stderr);
    if(!cli_history_confirm(h,a,CLI_UI(label_show_private_arguments_and_44e9b595),
                            NULL,"show"))return 0;
    Json *now=cli_history_call(h,query,0);
    if(!now||!json_object_equal(before,now)||!cli_history_tool_grant(h,a,now)||
       !same_identity(h->target,h->identity)||!cli_history_foreground()){
        json_object_put(now);return cli_history_stale(h);
    }
    const char *original=cli_history_str(now,"arguments"),*approved=cli_history_str(now,"approvedArguments");
    if(cli_history_sensitive_source(original)||(approved&&cli_history_sensitive_source(approved))){
        fputs(CLI_UI(history_sensitive),stderr);
    }else{
        cli_history_display_section(CLI_UI(label_original_arguments_01a7a993),original,1);
        if(approved)cli_history_display_section(cli_history_flag(field(now,"grantAllowed"),1)?
            CLI_UI(label_approved_arguments_d1989fb8):CLI_UI(label_submitted_arguments_not_approved_599a749b),approved,1);
        if(field(now,"result"))cli_history_display_section(CLI_UI(label_recorded_result_66a0dfe6),cli_history_str(now,"result"),0);
        else fputs(CLI_UI(label_committed_result_5cfbd1c8),stderr);
    }
    fputc('\n',stderr);
    json_object_put(now);
    return !fflush(stderr)&&!ferror(stderr);
}
#endif

/* 预览摘要固定被撤销的回执、实际工作区、文件版本及本次身份代次。
 * 计划只在确认后于同一写租约内取得并消耗，不允许以另一条回执的计划代换。 */
static Json *cli_history_review(cli_history_host *h,const cli_history_args *a,char digest[65]){
    Json *row=cli_history_receipt(h,a->chat,a->id,a->ack),*scope=json_object_new_object(),*last=NULL;
    Json *check=json_object_new_object();
    if(!cli_history_receipt_row(check,row,1,0)||!text_is(field(row,"currentState"),"matches_after")||
       !cli_history_flag(field(row,"unknownAcknowledgementRequired"),a->ack)||
       !text_is(field(row,"state"),a->ack?"unknown":"applied")||!cli_history_flag(field(row,"canRestore"),1))goto fail;
    last=cli_history_get(h,"receipts.list",a->chat);
    Json *items=field(last,"items");
    if(!json_object_is_type(items,json_type_array)||!json_object_array_length(items)||
       !copy_field(scope,"epoch",h->identity)||!copy_field(scope,"id",h->identity)||!copy_field(scope,"directory",h->identity)||
       !add_text(scope,"chat",a->chat)||!add_value(scope,"receipt",json_object_get(row))||
       !add_value(scope,"head",json_object_get(field(json_object_array_get_idx(items,0),"id")))||
       !cli_history_bool(scope,"ack",a->ack))goto fail;
    const char *wire=json_object_to_json_string_ext(scope,JSON_C_TO_STRING_PLAIN);
    if(!wire)goto fail;
    dc_sha256(wire,strlen(wire),digest);
    json_object_put(scope);json_object_put(check);json_object_put(last);
    return row;
fail:
    json_object_put(scope);json_object_put(check);json_object_put(last);json_object_put(row);
    return NULL;
}
static int cli_history_restore(cli_history_host *h,const cli_history_args *a){
    char digest[65];
    Json *original=cli_history_review(h,a,digest),*now=NULL,*plan=NULL,*request=NULL,*result=NULL,*saved=NULL;
    int ok=0;
    if(!original)goto done;
    int existed=cli_history_flag(field(original,"existed"),1);
    if(a->action==CLI_HISTORY_PREVIEW){
        ok=cli_history_receipt_row(h->out,original,1,0)&&add_text(h->out,"review",digest)&&
            add_text(h->out,"action",existed?"restore":"remove");
        goto done;
    }
    if(strcmp(a->digest,digest)){cli_history_stale(h);goto done;}
    const char *path=cli_history_str(original,"path"),*root=cli_history_str(original,"currentRoot");
    if(!path||!*path||!root||!*root||!same_identity(h->target,h->identity))goto done;
    fputs(CLI_UI(label_current_workspace_8ae10f31),stderr);print_review_arguments(root);
    fprintf(stderr,CLI_UI(label_reviewed_receipt_revision_lld_f3c11021),
        (long long)json_object_get_int64(field(original,"revision")),
        json_object_get_string_len(field(original,"before")),json_object_get_string_len(field(original,"after")));
    if(!cli_history_confirm(h,a,existed?CLI_UI(label_replace_this_file_with_40a88ed7):CLI_UI(label_remove_this_previously_created_c88e57e3),
                            path,"restore")||!cli_history_lock(h))goto done;
    now=cli_history_review(h,a,digest);
    if(!now||strcmp(a->digest,digest)||!json_object_equal(original,now)){cli_history_stale(h);goto done;}
    request=cli_history_query("receipts.preview",a->chat);
    if(!add_text(request,"id",a->id)||!cli_history_bool(request,"acknowledgeUnknown",a->ack))goto done;
    plan=cli_history_call(h,request,1);
    if(!cli_history_hex(cli_history_str(plan,"plan"),64)||!cli_history_flag(field(plan,"canRestore"),1))goto done;
    json_object_put(request);request=cli_history_query("receipts.restore",a->chat);
    if(!copy_field(request,"plan",plan)||!cli_history_bool(request,"confirmed",1))goto done;
    json_object_object_del(plan,"plan");json_object_object_del(plan,"planLifetimeSeconds");
    json_object_object_del(plan,"canRestore");json_object_object_del(now,"canRestore");
    if(!json_object_equal(plan,now)){cli_history_stale(h);goto done;}
    h->error=CLI_ORIGINAL_notice_file_restore_unconfirmed_inspect_22a9da71;
    result=cli_history_call(h,request,1);
    const char *id=cli_history_str(result,"operationId");
    if(!text_is(field(result,"status"),"completed")||!cli_history_hex(id,64)||!strcmp(id,a->id))goto done;
    saved=cli_history_receipt(h,a->chat,id,0);
    ok=text_is(field(saved,"parent"),a->id)&&text_is(field(saved,"state"),"applied")&&
        text_is(field(saved,"operation"),"restore_file")&&text_is(field(saved,"currentState"),"matches_after")&&
        text_is(field(saved,"path"),path)&&cli_history_flag(field(saved,"afterExists"),existed)&&
        json_object_equal(field(saved,"after"),field(original,"before"))&&cli_history_receipt_row(h->out,saved,1,0);
done:
    json_object_put(original);json_object_put(now);json_object_put(plan);json_object_put(request);
    json_object_put(result);json_object_put(saved);
    return ok;
}
static int cli_history_maintain(cli_history_host *h,const cli_history_args *a){
    int cleanup=a->action==CLI_HISTORY_CLEANUP,clear=a->action==CLI_HISTORY_CLEAR;
    const char *read=cleanup?"receipts.status":clear?"trace.segments":"trace.status";
    const char *change=cleanup?"receipts.cleanup":clear?"trace.clear":"trace.config";
    const char *warning=cleanup?CLI_UI(label_discard_verified_staging_files_811f95ab):
        clear?CLI_UI(label_permanently_clear_the_finished_3468bed9):
        CLI_UI(label_change_local_trace_settings_7052b6bf);
    Json *before=cli_history_get(h,read,a->chat),*now=NULL,*q=NULL,*result=NULL,*saved=NULL;
    int ok=0;
    if(!before||!cli_history_confirm(h,a,warning,NULL,cleanup?"cleanup":clear?"clear":"configure")||
       !cli_history_lock(h))goto done;
    now=cli_history_get(h,read,a->chat);
    /* 启动写宿主本身会先清理至多一小批暂存文件。不可据此伪造用户清理的计数。 */
    if(!now||(!cleanup&&!json_object_equal(now,before))){cli_history_stale(h);goto done;}
    q=cli_history_query(change,a->chat);
    if(!q)goto done;
    if(!cleanup&&!clear){
        if(!strcmp(a->setting,"quota")){
            if(!cli_history_int(q,"quota",a->number))goto done;
        }else if(!cli_history_bool(q,a->setting,!strcmp(a->value,"on")))goto done;
    }
    h->error=CLI_ORIGINAL_notice_history_change_unconfirmed_read_1ef2201f;
    result=cli_history_call(h,q,1);
    if(!result)goto done;
    saved=cli_history_get(h,read,a->chat);
    if(cleanup){
        ok=cli_history_file_status(h->out,saved)&&cli_history_number(field(result,"cleaned"),0)&&
            copy_field(h->out,"cleaned",result)&&json_object_equal(field(result,"pendingStages"),field(saved,"pendingStages"));
    }else if(clear){
        Json *rows=field(saved,"items");
        ok=json_object_is_type(rows,json_type_array)&&!json_object_array_length(rows)&&
            cli_history_flag(field(saved,"more"),0)&&cli_history_bool(h->out,"cleared",1);
    }else ok=cli_history_trace_status(h->out,saved)&&json_object_equal(field(q,a->setting),field(saved,a->setting))&&
        json_object_equal(result,saved);
done:
    json_object_put(before);json_object_put(now);json_object_put(q);json_object_put(result);json_object_put(saved);
    return ok;
}

static int cli_history_index(cli_history_host *h,const cli_history_args *a){
    static const char *const numbers[]={"bytes","quota","documents","pending","pendingDeletes","prepared","partial",NULL};
    const char *option=a->setting;
    int batch=!strcmp(option,"batch"),clear=!strcmp(option,"clear"),rebuild=!strcmp(option,"rebuild");
    int quota=!strcmp(option,"quota"),pause=!strcmp(option,"pause");
    Json *q=NULL,*result=NULL,*read=NULL,*status=NULL;
    int ok=0;
    const char *warning=clear?CLI_UI(label_clear_the_derived_index_af29daf6):
        rebuild?CLI_UI(label_replace_the_derived_index_a600595d):
        quota?CLI_UI(label_change_the_local_search_754ef259):
        pause?CLI_UI(label_pause_indexing_message_history_4494bf5a):CLI_UI(label_resume_local_indexing_saved_eedc746b);
    if(a->terminal&&!cli_history_confirm(h,a,warning,NULL,option))return 0;
    int writer=batch||a->terminal;
    if(writer&&!cli_history_lock(h))return 0;
    if(batch){
        int more=dc_index_pending(h->store,(unsigned)a->number);
        if(more<0||!cli_history_bool(h->out,"moreWork",more>0))goto done;
    }else if(a->terminal){
        q=cli_history_query(clear?"index.clear":rebuild?"index.rebuild":quota?"index.quota":"index.pause",NULL);
        if(!q||(quota&&!cli_history_int(q,"bytes",a->number))||
           (!quota&&!clear&&!rebuild&&!cli_history_bool(q,"value",pause)))goto done;
        result=cli_history_call(h,q,1);
        if(!result)goto done;
    }
    read=cli_history_query("index.status",NULL);
    status=cli_history_call(h,read,writer);
    if(!status||(result&&!json_object_equal(result,status))||!copy_numbers(h->out,status,numbers))goto done;
    /* fault 是写宿主的进程内状态，读连接的初始值不能代表正在运行的宿主。 */
    if(writer&&(!cli_history_number(field(status,"fault"),0)||!copy_field(h->out,"fault",status)))goto done;
    const char *flags[]={"automaticQuota","available","paused"};
    for(size_t i=0;i<3;i++)if(!json_object_is_type(field(status,flags[i]),json_type_boolean)||
        !copy_field(h->out,flags[i],status))goto done;
    if(quota&&(!cli_history_flag(field(status,"automaticQuota"),!a->number)||
       (a->number&&!cli_history_is(field(status,"quota"),a->number))))goto done;
    if(a->terminal&&!quota&&!cli_history_flag(field(status,"paused"),pause||clear))goto done;
    if(clear&&(!cli_history_is(field(status,"prepared"),0)||!cli_history_is(field(status,"pendingDeletes"),0)||
       !cli_history_is(field(status,"pending"),0)||!cli_history_is(field(status,"documents"),0)))goto done;
    ok=1;
done:
    json_object_put(q);json_object_put(result);json_object_put(read);json_object_put(status);
    return ok;
}

static int cli_history_abandon(cli_history_host *h,const cli_history_args *a){
    Json *before=cli_history_get(h,"recovery.inspect",a->chat),*now=NULL,*q=NULL,*result=NULL,*saved=NULL;
    int ok=0;
    if(!before)goto done;
    if(!text_is(field(before,"stateHash"),a->id)){cli_history_stale(h);goto done;}
    const char *pending=cli_history_str(before,"pending");
    int64_t unknown=json_object_get_int64(field(before,"unknownCount"));
    if(!cli_history_flag(field(before,"active"),1)||!pending||!cli_history_number(field(before,"unknownCount"),0)||
       unknown==INT64_MAX)goto done;
    if((*pending!=0)!=a->ack){
        cli_history_fail(h,1,CLI_ORIGINAL_notice_use_acknowledge_unknown_only_72f6067e);goto done;
    }
    if(!cli_history_confirm(h,a,CLI_UI(label_end_this_turn_and_6ce8289e),NULL,"abandon")||
       !cli_history_lock(h))goto done;
    now=cli_history_get(h,"recovery.inspect",a->chat);
    if(!now||!json_object_equal(now,before)){cli_history_stale(h);goto done;}
    q=cli_history_query("recovery.abandon",a->chat);
    if(!add_text(q,"stateHash",a->id)||!cli_history_bool(q,"acknowledgeUnknown",a->ack))goto done;
    h->error=CLI_ORIGINAL_notice_end_turn_unconfirmed_inspect_d8795fbf;
    result=cli_history_call(h,q,1);
    if(!result)goto done;
    saved=cli_history_get(h,"recovery.inspect",a->chat);
    ok=saved&&json_object_equal(saved,result)&&cli_history_flag(field(saved,"active"),0)&&
        text_is(field(saved,"pending"),"")&&!field(saved,"parallelReads")&&
        !text_is(field(saved,"stateHash"),a->id)&&cli_history_is(field(saved,"unknownCount"),unknown+a->ack)&&
        cli_history_inspect(h->out,saved);
done:
    json_object_put(before);json_object_put(now);json_object_put(q);json_object_put(result);json_object_put(saved);
    return ok;
}

#ifdef __APPLE__
/* 纯读命令不抢占写者。仅在用户点名原运行、明确确认后进入正常启动恢复，
 * 随后只检查服务提供的续接资格，不取得凭据、不发送也不批准任何请求。 */
static int cli_history_prepare(cli_history_host *h,const cli_history_args *a){
    Json *before=cli_history_get(h,"recovery.inspect",a->chat),*now=NULL,*rows=NULL;
    int ok=0;
    if(!text_is(field(before,"run"),a->id)||!cli_history_flag(field(before,"active"),1)||
       !text_is(field(before,"pending"),"")||field(before,"parallelReads")||
       !cli_history_hex(cli_history_str(before,"stateHash"),64))goto done;
    if(!cli_history_confirm(h,a,CLI_UI(label_check_interrupted_work_under_32f5cab8),
                            NULL,"prepare")||!cli_history_lock(h))goto done;
    now=cli_history_get(h,"recovery.inspect",a->chat);
    if(!now||!json_object_equal(before,now)){cli_history_stale(h);goto done;}
    rows=cli_history_get(h,"chat.outcomes",a->chat);
    if(!json_object_is_type(rows,json_type_array))goto done;
    h->error=CLI_ORIGINAL_notice_verified_continuation_inspect_rec_eb4762cc;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i);
        if(!text_is(field(row,"resumeRun"),a->id))continue;
        if(ok||field(row,"retryRun")||field(row,"retryBlocked")||field(row,"requiresRecovery")||
           (field(row,"interruptionKind")&&!text_is(field(row,"interruptionKind"),"tool_batch"))){
            ok=0;goto done;
        }
        ok=cli_history_inspect(h->out,now)&&copy_field(h->out,"resumeRun",row)&&
            cli_history_bool(h->out,"waitingReview",cli_history_flag(field(row,"waitingReview"),1))&&
            (!field(row,"interruptionKind")||copy_field(h->out,"interruptionKind",row));
        if(!ok)goto done;
    }
done:
    json_object_put(before);json_object_put(now);json_object_put(rows);
    return ok;
}
#endif

static int cli_history_check_tools(cli_history_host *h,const char *chat,const char *run,int64_t through,Json *offer);

/* 会话状态里有 active 并不意味着可以重发请求。仅接受同一前台回合的
 * 显式续接或重试令牌，排除未配对、未知效果和目录失效的检查点。 */
static Json *cli_history_offer(cli_history_host *h,const cli_history_args *a){
    int resume=a->action==CLI_HISTORY_RESUME;
    Json *session=cli_history_session(h,a->chat),*check=cli_history_get(h,"recovery.inspect",a->chat);
    Json *binding=cli_history_get(h,"chats.workspace.get",a->chat),*mode=cli_history_get(h,"permissions.get",a->chat);
    Json *outcomes=cli_history_get(h,"chat.outcomes",a->chat),*registry=cli_history_get(h,"config.list",NULL);
    Json *snapshot=json_object_new_object(),*offer=NULL;
    const char *model=desktop_id_value(field(session,"model"));
    dunlin_permission_mode permission;
    int ok=0;
    if(!snapshot||!model||!cli_history_flag(field(session,"archived"),0)||
       !text_is(field(check,"run"),a->id)||!cli_history_flag(field(check,"active"),resume)||
       !text_is(field(check,"pending"),"")||field(check,"parallelReads")||!cli_history_number(field(check,"unknownCount"),0)||
       !cli_history_hex(cli_history_str(check,"stateHash"),64)||!json_object_is_type(outcomes,json_type_array)||
       !dunlin_permission_mode_parse(cli_history_str(mode,"mode"),&permission)||
       !binding||(!cli_history_flag(field(binding,"available"),1)&&!dc_chat_workspace_unbound(binding)))goto done;
    if(!cli_history_is(field(registry,"revision"),a->revision)){cli_history_stale(h);goto done;}
    Json *profile=row_by_id(field(registry,"models"),model);
    if(!profile)goto done;
    for(size_t i=0;i<json_object_array_length(outcomes);i++){
        Json *item=json_object_array_get_idx(outcomes,i);
        if(!text_is(field(item,resume?"resumeRun":"retryRun"),a->id))continue;
        if(offer||field(item,"retryBlocked")||field(item,"requiresRecovery")||
           field(item,resume?"retryRun":"resumeRun")||
           (field(item,"originalProfileID")&&!text_is(field(item,"originalProfileID"),model))||
           (!resume&&!cli_history_flag(field(item,"canContinue"),1)))goto done;
        offer=item;
    }
#ifdef __APPLE__
    if(!offer&&resume){
        cli_history_fail(h,1,CLI_ORIGINAL_notice_verified_continuation_inspect_rec_eb4762cc);
        goto done;
    }
#endif
    if(!offer||!cli_history_number(field(offer,"message"),0)||
       !cli_history_number(field(offer,"through"),json_object_get_int64(field(offer,"message")))||
       !cli_history_number(field(offer,"status"),0)||json_object_get_int64(field(offer,"status"))>AH_TOOL_UNAVAILABLE||
       cli_history_is(field(offer,"status"),AH_UNKNOWN)||
       (field(offer,"interruptionKind")&&(!resume||!text_is(field(offer,"interruptionKind"),"tool_batch"))))goto done;
    int each=h->target->review_policy==CLI_REVIEW_EACH||field(offer,"interruptionKind")!=NULL;
    /* 旧服务会用冻结配置替换本次设置。不能只传一个可能失效的开关就宣称逐次审批，
     * 更不能靠改写聊天权限或检查点实现临时收紧。 */
    if(resume&&each&&permission!=DUNLIN_PERMISSION_REQUEST&&
       !cli_history_flag(field(check,"terminalReviewOverride"),1)){
        cli_history_fail(h,1,CLI_ORIGINAL_notice_frozen_turn_requires_terminal_e19ef34f);goto done;
    }
    if(!cli_history_check_tools(h,a->chat,a->id,json_object_get_int64(field(offer,"through")),offer))goto done;
    /* 过往已放弃的未知效果须保留，不能把计数非零解释成本轮可重放或须清空。 */
    ok=cli_history_bool(snapshot,"each",each)&&add_value(snapshot,"offer",json_object_get(offer))&&
        copy_field(snapshot,"stateHash",check)&&copy_field(snapshot,"unknownCount",check)&&
        add_value(snapshot,"binding",json_object_get(binding))&&add_value(snapshot,"mode",json_object_get(mode))&&
        add_value(snapshot,"profile",json_object_get(profile))&&add_text(snapshot,"model",model);
done:
    json_object_put(session);json_object_put(check);json_object_put(binding);json_object_put(mode);
    json_object_put(outcomes);json_object_put(registry);
    if(!ok){json_object_put(snapshot);snapshot=NULL;}
    return snapshot;
}
static volatile sig_atomic_t cli_history_stopped;
static void cli_history_stop(int sig){
    (void)sig;cli_history_stopped=1;
}
static int cli_history_cancelled(void *unused){
    (void)unused;return cli_history_stopped!=0;
}
typedef struct {
    cli_history_host *host;
    const cli_history_args *args;
    Json *binding;
    const char *secret;
    atomic_int reviewing,denied;
} cli_history_reviewer;

/* 只经独立读视图核对身份、目录设备和节点。同步审批期间不得重入写连接。 */
static int cli_history_current(cli_history_reviewer *r){
    cli_history_host *h=r->host;
    if(cli_history_stopped||!cli_history_terminal()||!same_identity(h->target,h->identity))return 0;
    Json *binding=cli_history_get(h,"chats.workspace.get",r->args->chat);
    int same=binding&&json_object_equal(binding,r->binding);
    json_object_put(binding);
    return same&&!cli_history_stopped;
}
/* 每一步都在显示本次提示前清除提前输入。逐字读取，避免标准输入缓冲区
 * 为下一步预取答案。超时、取消、空行、截断和额外字符均不能授权。 */
static int cli_history_answer(const char *prompt,const char *word){
    if(cli_history_stopped||!cli_history_terminal()||tcflush(STDIN_FILENO,TCIFLUSH)||
       fputs(prompt,stderr)<0||fflush(stderr)||ferror(stderr))return 0;
    uint64_t start=ah_os_now_ms(NULL);
    size_t used=0;
    while(!cli_history_stopped&&ah_os_now_ms(NULL)-start<120000){
        struct pollfd input={STDIN_FILENO,POLLIN,0};
        int rc=poll(&input,1,200);
        if(rc<0||(rc&&input.revents!=POLLIN))return 0;
        if(!rc)continue;
        char ch;
        if(read(STDIN_FILENO,&ch,1)!=1)return 0;
        if(ch=='\n')return !word[used]&&!cli_history_stopped;
        if(!word[used]||ch!=word[used]){tcflush(STDIN_FILENO,TCIFLUSH);return 0;}
        used++;
    }
    return 0;
}
static int cli_history_approve(void *context,const char *name,const char *args){
    cli_history_reviewer *r=context;
    cli_history_host *h=r->host;
    int plan=name&&!strcmp(name,"exit_plan_mode");
    int answer=plan?-1:0;
    /* 同一终端不能让两个回调竞争一行人工答复。 */
    if(atomic_exchange(&r->reviewing,1)){
        atomic_store(&r->denied,1);
        return answer;
    }
    const char *root=cli_history_str(r->binding,"path");
    Json *proposal=NULL;
    if(!cli_history_tool_name(name)||!args||strlen(args)>131072||!root||!cli_history_current(r))goto done;
    proposal=dunlin_json_parse(args,strlen(args));
    /* 检查原文和解码后的各层字符串，避免通过 JSON 转义回显宿主凭据。 */
    if(!json_object_is_type(proposal,json_type_object)||(*r->secret&&(strstr(name,r->secret)||
       strstr(args,r->secret)||strstr(root,r->secret)||!cli_collab_reviewable(proposal,r->secret,0))))goto done;
#ifdef __APPLE__
    dc_approval_waiting_for_user();
#endif
    fprintf(stderr,CLI_UI(label_identity_chat_requested_run_84ff82b7),h->target->expected,r->args->chat,r->args->id);
    print_review_arguments(name);
    if(!cli_history_answer(CLI_UI(label_type_review_inspect_this_774660e2),"review")||
       !cli_history_current(r))goto done;
    fputs(CLI_UI(label_workspace_3e60f80e),stderr);print_review_arguments(*root?root:"(unbound)");
    if(plan){
        /* 沿用现有方案的版本、摘要、反馈和撤回语义。方案许可不能替代工具许可。 */
        cli_plans_run live={h->store,h->target,h->identity,r->args->chat,r->secret};
        answer=cli_plans_live(&live,proposal);
    }else{
        fputs(CLI_UI(label_tool_fb9fd432),stderr);print_review_arguments(name);
        fputs(CLI_UI(label_arguments_9e98abe6),stderr);print_review_arguments(args);
        if(!strcmp(name,"temporary_path_access"))
            fputs(CLI_UI(label_matching_access_can_reused_910f68ad),stderr);
        answer=cli_history_answer(CLI_UI(label_type_allow_for_this_2db0537d),"allow");
    }
    if(!cli_history_current(r))answer=plan?-1:0;
done:
    json_object_put(proposal);
    /* 方案回调的 0 表示退回修改，普通工具的 0 表示拒绝。 */
    if(answer!=1&&!(plan&&answer==0))atomic_store(&r->denied,1);
    atomic_store(&r->reviewing,0);
    return cli_history_stopped?(plan?-1:0):answer;
}
/* 执行前只接收已配对的历史。唯一例外是服务核验过的中断批次中从未开始的提案，
 * 原批次不能继承普通新提案的审批捷径。执行后只判断本轮新增的结果。 */
static int cli_history_check_tools(cli_history_host *h,const char *chat,const char *run,int64_t through,Json *offer){
    cli_history_args page={.action=CLI_HISTORY_TOOLS,.chat=chat,.run=run};
    int batch=text_is(field(offer,"interruptionKind"),"tool_batch"),pending=0;
#ifdef __APPLE__
    int waiting=cli_history_flag(field(offer,"waitingReview"),1),reviewed=0;
    if(waiting&&!batch)return 0;
#endif
    if(!offer)h->error=CLI_ORIGINAL_notice_turn_ended_check_the_67622974;
    for(;;){
        Json *query=cli_history_query("tools.list",chat),*data=NULL,*out=json_object_new_object();
        if(add_text(query,"run",run)&&(!page.before||cli_history_int(query,"before",page.before)))
            data=cli_history_call(h,query,0);
        int ok=data&&cli_history_page(out,data,&page);
        Json *rows=field(out,"items");
        for(size_t i=0;ok&&i<json_object_array_length(rows);i++){
            Json *row=json_object_array_get_idx(rows,i),*result=field(row,"resultSequence");
            Json *stage=field(row,"stage"),*outcome=field(row,"outcome");
            if(offer){
                int64_t source=json_object_get_int64(field(row,"sourceSequence"));
#ifdef __APPLE__
                if(waiting&&!reviewed&&text_is(stage,"interrupted")){
                    /* 服务已核对原提案和未派发证据。再将失效的授权及记录号
                     * 绑定到终端确认，防止相同检查点下替换审批对象。 */
                    pending=reviewed=1;
                    ok=source<=through&&!result&&!outcome&&cli_history_number(field(row,"grantID"),1)&&
                        !field(row,"waitMs")&&!field(row,"started")&&!field(row,"executionMs")&&!field(row,"committedMs")&&
                        cli_history_flag(field(row,"historical"),0)&&
                        cli_history_int(offer,"reviewRecord",json_object_get_int64(field(row,"id")))&&
                        cli_history_int(offer,"reviewGrant",json_object_get_int64(field(row,"grantID")));
                }else
#endif
                if(batch&&text_is(stage,"proposed")){
                    pending=1;
#ifdef __APPLE__
                    ok=(source<through||(waiting&&source==through))&&!result&&!outcome&&!field(row,"grantID")&&!field(row,"waitMs")&&
#else
                    ok=source<through&&!result&&!outcome&&!field(row,"grantID")&&!field(row,"waitMs")&&
#endif
                        !field(row,"started")&&!field(row,"executionMs")&&!field(row,"committedMs")&&
                        cli_history_flag(field(row,"historical"),0);
                }else{
                    ok=result&&json_object_get_int64(result)>source&&json_object_get_int64(result)<=through&&
                        !text_is(outcome,"unknown")&&!text_is(outcome,"abandoned_unknown")&&
                        ((text_is(stage,"committed")&&outcome)||text_is(stage,"denied")||text_is(stage,"not_executed"));
                }
                continue;
            }
            /* 参数校验或策略拒绝发生后模型仍可能给出结束文本，必须查真实回执。 */
            if(result&&json_object_get_int64(result)<=through)continue;
            if(text_is(stage,"denied")||text_is(outcome,"denied"))
                ok=cli_history_fail(h,1,CLI_ORIGINAL_notice_action_denied_inspect_the_a05a361f);
            else if(text_is(stage,"not_executed"))
                ok=cli_history_fail(h,1,CLI_ORIGINAL_notice_action_not_executed_inspect_98a509bc);
            else if(!result||!text_is(stage,"committed")||
                    (!text_is(outcome,"completed")&&!text_is(outcome,"concluded")))
                ok=cli_history_fail(h,1,CLI_ORIGINAL_notice_action_incomplete_inspect_the_d96d81f4);
        }
        int more=cli_history_flag(field(out,"has_more"),1);
        page.before=json_object_get_int64(field(out,"next_before"));
        json_object_put(query);json_object_put(data);json_object_put(out);
        if(!ok&&h->code==69)return 0;
#ifdef __APPLE__
        if(offer&&!more&&waiting!=reviewed)ok=0;
#endif
        if(offer&&(!ok||(!more&&batch!=pending)))
            return cli_history_fail(h,1,CLI_ORIGINAL_notice_unsettled_action_inspect_recovery_024a924b);
        if(!ok||!more)return ok;
    }
}
static int cli_history_continue(cli_history_host *h,const cli_history_args *a){
    int resume=a->action==CLI_HISTORY_RESUME,installed=0,ok=0;
    const int signals[]={SIGINT,SIGHUP,SIGTERM};
    struct sigaction prior[3],handler={.sa_handler=cli_history_stop};
    Json *before=cli_history_offer(h,a),*now=NULL,*settings=NULL,*result=NULL,*saved=NULL;
    const char *model=desktop_id_value(field(before,"model"));
    char *secret=NULL;
    Json *through=field(field(before,"offer"),"through");
    if(!before||!model||!cli_history_number(through,0))goto done;
    int each=cli_history_flag(field(before,"each"),1);
    fprintf(stderr,CLI_UI(label_model_profile_configuration_revis_52d85eb1),
            model,(long long)a->revision,cli_history_str(field(before,"mode"),"mode"));
    if(!cli_history_confirm(h,a,each?
                            CLI_UI(label_send_the_saved_conversation_36098673):
                            CLI_UI(label_send_the_saved_conversation_e20031c2),
                            NULL,resume?"resume":"retry")||!cli_history_lock(h))goto done;
    now=cli_history_offer(h,a);
    if(!now||!json_object_equal(before,now)){cli_history_stale(h);goto done;}
    settings=cli_plans_model_settings(h->store,model,a->revision
                                      CLI_OWNER_DIRECTORY(cli_history_str(h->identity,"directory")));
    const char *auth=cli_history_str(settings,"desktop_auth"),*ref=cli_history_str(settings,"desktop_credential_id");
    Json *generation=field(settings,"desktop_credential_revision");
    h->error=CLI_ORIGINAL_notice_saved_model_credential_unavailabl_29d18bcc;
    if(!text_is(field(settings,"desktop_profile_id"),model)||!auth||!*auth||!cli_history_number(generation,0)||
       (field(settings,"desktop_credential_id")&&!ref)||!add_text(settings,"desktop_tools","ask")||
       (each&&!cli_history_bool(settings,"desktop_terminal_review",1)))goto done;
    const char *wire=json_object_to_json_string_ext(settings,JSON_C_TO_STRING_PLAIN);
    if(!wire||strlen(wire)>262144)goto done;
    secret=cli_desktop_load_credential(cli_history_str(h->identity,"directory"),auth,ref&&*ref?ref:model,
                                       json_object_get_int64(generation));
    if(!secret)goto done;
    cli_history_stopped=0;
    sigemptyset(&handler.sa_mask);
    for(;installed<3;installed++)if(sigaction(signals[installed],&handler,&prior[installed]))goto done;
    cli_history_reviewer reviewer={.host=h,.args=a,.binding=field(now,"binding"),.secret=secret};
    dc_hooks hooks={&reviewer,NULL,cli_history_approve,cli_history_cancelled};
    if(!same_identity(h->target,h->identity)){cli_history_stale(h);goto done;}
    /* 读取凭据可能等待宿主交互，身份默认权限也可能来自独立设置文件。 */
    Json *mode=cli_history_get(h,"permissions.get",a->chat);
    int unchanged=mode&&json_object_equal(mode,field(now,"mode"));
    json_object_put(mode);
    if(!unchanged){cli_history_stale(h);goto done;}
    h->error=CLI_ORIGINAL_notice_turn_incomplete_inspect_history_3aa2755b;
    if(cli_history_stopped)goto done;
    /* 不追加用户消息，不重建工具批次，不消费草稿或附件。此处仅执行一次服务调用。 */
    result=desktop_response(resume?
        dc_run_message_with_secret(h->store,a->chat,wire,NULL,&hooks,secret,NULL,NULL):
        dc_retry_chat_turn(h->store,a->chat,wire,a->id,&hooks,secret));
    /* 拒绝之后模型仍可能用一段普通文本结束。回合完成不能覆盖实际拒绝。 */
    if(atomic_load(&reviewer.denied)&&text_is(field(result,"status"),"completed")){
        h->error=CLI_ORIGINAL_notice_action_denied_despite_final_44e40c4a;
        goto done;
    }
    if(!text_is(field(result,"status"),"completed")){
        if(text_is(field(result,"status"),"denied"))h->error=CLI_ORIGINAL_notice_action_denied_inspect_the_a05a361f;
        if(text_is(field(result,"status"),"unknown"))h->error=CLI_ORIGINAL_notice_unknown_effect_retained_inspect_80a8423c;
        if(text_is(field(result,"status"),"cancelled"))h->error=CLI_ORIGINAL_notice_turn_cancelled_inspect_history_2549b755;
        goto done;
    }
    saved=cli_history_get(h,"recovery.inspect",a->chat);
    ok=cli_history_flag(field(saved,"active"),0)&&text_is(field(saved,"pending"),"")&&!field(saved,"parallelReads")&&
        json_object_equal(field(saved,"unknownCount"),field(before,"unknownCount"))&&
        cli_history_hex(cli_history_str(saved,"stateHash"),64)&&!json_object_equal(field(saved,"stateHash"),field(before,"stateHash"))&&
        cli_history_hex(cli_history_str(saved,"run"),64)&&text_is(field(saved,"run"),a->id)==resume&&
        cli_history_check_tools(h,a->chat,cli_history_str(saved,"run"),resume?json_object_get_int64(through):-1,NULL)&&
        copy_field(h->out,"status",result)&&copy_field(h->out,"run",saved)&&add_text(h->out,"requestedRun",a->id);
done:
    if(secret){
        volatile char *p=secret;
        for(size_t i=0,n=strlen(secret);i<n;i++)p[i]=0;
        dc_free(secret);
    }
    while(installed>0){installed--;sigaction(signals[installed],&prior[installed],NULL);}
    json_object_put(before);json_object_put(now);json_object_put(settings);json_object_put(result);json_object_put(saved);
    return ok;
}

static Json *cli_history_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                                int64_t revision,int from_stdin,int *code,const char **error){
    cli_history_args a={0};
    cli_history_host h={.target=target,.code=1,.error=CLI_ORIGINAL_notice_history_request_unavailable_check_3f2975ec};
    *code=64;*error=CLI_ORIGINAL_notice_invalid_history_arguments_check_5cd9272e;
    if(!target||!cli_desktop_id(target->expected)||!cli_history_parse(&a,cmd,count,args,revision,from_stdin))return NULL;
    if(target->review_policy!=CLI_REVIEW_HOST&&
       ((target->review_policy!=CLI_REVIEW_EACH&&target->review_policy!=CLI_REVIEW_CHAT)||
        (a.action!=CLI_HISTORY_RESUME&&a.action!=CLI_HISTORY_RETRY)))return NULL;
    if(a.terminal&&!cli_history_terminal()){
        *error=CLI_ORIGINAL_notice_history_changes_and_recovery_e31bcf24;return NULL;
    }
#ifdef __APPLE__
    if(a.action==CLI_HISTORY_EVENTS&&a.text&&!cli_history_event_terminal()){
        *error=CLI_ORIGINAL_notice_event_review_requires_one_db77c15f;return NULL;
    }
    if(a.action==CLI_HISTORY_TOOL&&a.text&&!cli_history_foreground()){
        *error=CLI_ORIGINAL_notice_private_tool_review_requires_628b059f;return NULL;
    }
#endif
    h.identity=cli_desktop_identity(target);
    if(!h.identity){*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;*code=69;return NULL;}
    Json *verified=a.chat?cli_history_session(&h,a.chat):cli_history_get(&h,"receipts.status",NULL);
    int ok=0;
    if(!verified)goto done;
    if(a.input_limit){
        h.input=desktop_input(a.input_limit);
        if(!h.input||!h.input[strspn(h.input," \t\n\r")]){
            cli_history_fail(&h,64,CLI_ORIGINAL_notice_expected_bounded_nonblank_non_920ea423);goto done;
        }
        if(!same_identity(target,h.identity)){cli_history_stale(&h);goto done;}
    }
    h.out=json_object_new_object();
    if(!add_text(h.out,"identity",target->expected)||(a.chat&&!add_text(h.out,"chat",a.chat)))goto done;
    switch(a.action){
    case CLI_HISTORY_RETRIEVE:ok=cli_history_retrieve(&h,&a);break;
    case CLI_HISTORY_SOURCE:ok=cli_history_source(&h,&a);break;
    case CLI_HISTORY_INDEX:ok=cli_history_index(&h,&a);break;
    case CLI_HISTORY_PREVIEW:case CLI_HISTORY_RESTORE:ok=cli_history_restore(&h,&a);break;
    case CLI_HISTORY_CONFIG:case CLI_HISTORY_CLEAR:case CLI_HISTORY_CLEANUP:ok=cli_history_maintain(&h,&a);break;
    case CLI_HISTORY_ABANDON:ok=cli_history_abandon(&h,&a);break;
#ifdef __APPLE__
    case CLI_HISTORY_PREPARE:ok=cli_history_prepare(&h,&a);break;
#endif
    case CLI_HISTORY_RESUME:case CLI_HISTORY_RETRY:ok=cli_history_continue(&h,&a);break;
    default:ok=cli_history_view(&h,&a);break;
    }
done:
    if(!same_identity(target,h.identity))ok=cli_history_stale(&h);
    dc_close(h.store);dc_identity_close(h.catalog);
    json_object_put(h.identity);json_object_put(verified);free(h.input);
    if(!ok){*code=h.code;*error=h.error;json_object_put(h.out);return NULL;}
    *code=0;*error=NULL;
    return h.out;
}
