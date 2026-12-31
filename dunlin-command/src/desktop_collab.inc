/* 只接受下表的语义命令。读操作使用 GUI 同一只读快照，独占写入和在线信箱分流，
 * 无论哪个通道返回未知结果，都不得换通道重试已提交的动作。 */
#include "dunlin/agent_progress.h"
#include "dunlin/knowledge.h"
#include <signal.h>
#include <termios.h>

/* 持有对应写租约，配置对象由调用方释放。 */
Json *cli_collab_owner_settings(dc_store *,const char *,int64_t CLI_OWNER_DIRECTORY(const char *));

static const char *cli_collab_help(void){
    return
        CLI_ORIGINAL_help_collaboration_requires_identity_r_10d670be
        CLI_ORIGINAL_help_agent_list_agent_show_871520bb
        CLI_ORIGINAL_help_agent_tree_agent_pending_588f18a0
        CLI_ORIGINAL_help_agent_native_agent_history_d3f83482
        CLI_ORIGINAL_help_team_members_team_progress_9bbf6db2
        CLI_ORIGINAL_help_team_messages_team_message_ab8c9ce2
        CLI_ORIGINAL_help_use_for_all_projects_8c332bfd
        CLI_ORIGINAL_help_queue_tasks_with_revision_a977f217
        CLI_ORIGINAL_help_agent_create_team_assign_a7b0b5d6
        CLI_ORIGINAL_help_agent_fork_agent_fork_7143c5ea
        CLI_ORIGINAL_help_agent_continue_queue_new_765569af
        CLI_ORIGINAL_help_use_new_job_letters_1e7aa82f
        CLI_ORIGINAL_help_with_other_writers_closed_b09cc767
        CLI_ORIGINAL_help_revision_agent_run_revision_3f1ac481
#ifdef __APPLE__
        CLI_ORIGINAL_help_add_compat_assets_agent_dd5d77a5
        CLI_ORIGINAL_help_agent_tasks_include_task_08649a36
        CLI_ORIGINAL_help_agent_limits_agent_set_52d316da
        CLI_ORIGINAL_help_independent_agents_can_work_1e03af37
#endif
        CLI_ORIGINAL_help_ctrl_stops_execution_each_9d512eed
        CLI_ORIGINAL_help_agent_run_and_team_fb4815d9
        CLI_ORIGINAL_help_agent_cancel_queued_family_035f46b5
        CLI_ORIGINAL_help_online_only_confirm_one_e872e334
        CLI_ORIGINAL_help_agent_interrupt_omit_for_a7a49672
        CLI_ORIGINAL_help_project_mail_uses_the_d2903f9b
        CLI_ORIGINAL_help_stdin_team_send_next_feadc429
        CLI_ORIGINAL_help_stdin_team_edit_replace_db7704fd
        CLI_ORIGINAL_help_team_withdraw_confirm_terminal_83b53de4;
}

typedef enum {
    CLI_COLLAB_LIST,CLI_COLLAB_SHOW,CLI_COLLAB_TREE,CLI_COLLAB_PENDING,CLI_COLLAB_NEXT,
    CLI_COLLAB_NATIVE,CLI_COLLAB_HISTORY,CLI_COLLAB_MEMBERS,CLI_COLLAB_PROGRESS,CLI_COLLAB_MESSAGES,
    #ifdef __APPLE__
    CLI_COLLAB_LIMITS,
#endif
    CLI_COLLAB_MESSAGE,CLI_COLLAB_CREATE,CLI_COLLAB_ASSIGN,CLI_COLLAB_FORK,CLI_COLLAB_LIVE,
    CLI_COLLAB_CONTINUE,CLI_COLLAB_RUN,CLI_COLLAB_QUEUE,CLI_COLLAB_CANCEL,CLI_COLLAB_JOIN,
    CLI_COLLAB_FLUSH,CLI_COLLAB_INTERRUPT,CLI_COLLAB_SEND,CLI_COLLAB_EDIT,CLI_COLLAB_WITHDRAW
#ifdef __APPLE__
    ,CLI_COLLAB_SET_LIMITS
#endif
} cli_collab_action;

typedef struct {
    cli_collab_action action;
    const char *op,*job,*project,*chat,*model,*parent,*source,*sender,*receiver,*digest,*target;
    int64_t revision,sequence,before,snapshot;
    size_t limit;
    int confirm;
#ifdef __APPLE__
    int include_tasks;
    int64_t concurrency,children,seconds;
#endif
} cli_collab_args;

static int cli_collab_hash(const char *s){
    return s&&strlen(s)==64&&strspn(s,"0123456789abcdef")==64;
}
static int64_t cli_collab_positive(const char *s){
    return !s||*s=='0'?-1:cli_desktop_number(s,INT64_MAX);
}
static int cli_collab_parse(cli_collab_args *p,const char *cmd,int n,char **v,int64_t rev,int input){
    static const struct {
        const char *name,*op;
        cli_collab_action action;
        int min,max,revision,input,confirm;
    } specs[]={
        {"agent-list","agents.list",CLI_COLLAB_LIST,0,2,0,0,0},
#ifdef __APPLE__
        {"agent-tasks","agents.list",CLI_COLLAB_LIST,0,2,0,0,0},
        {"agent-limits","agents.limits",CLI_COLLAB_LIMITS,0,0,0,0,0},
        {"agent-set-limits","agents.setLimits",CLI_COLLAB_SET_LIMITS,3,3,0,0,1},
#endif
        {"agent-show","agents.list",CLI_COLLAB_SHOW,1,1,0,0,0},
        {"agent-tree","agents.tree",CLI_COLLAB_TREE,1,3,0,0,0},
        {"agent-pending","agents.pending",CLI_COLLAB_PENDING,0,1,0,0,0},
        {"agent-next","agents.next",CLI_COLLAB_NEXT,1,1,0,0,0},
        {"agent-native","agents.nativePending",CLI_COLLAB_NATIVE,0,1,0,0,0},
        {"agent-history","chat.progress.history",CLI_COLLAB_HISTORY,1,2,0,0,0},
        {"team-members","agents.members",CLI_COLLAB_MEMBERS,1,1,0,0,0},
        {"team-progress","agents.progress",CLI_COLLAB_PROGRESS,1,3,0,0,0},
        {"team-messages","agents.messages",CLI_COLLAB_MESSAGES,1,2,0,0,0},
        {"team-message","agents.messages",CLI_COLLAB_MESSAGE,2,2,0,0,0},
        {"agent-create","agents.create",CLI_COLLAB_CREATE,3,4,1,1,0},
        {"team-assign","agents.create",CLI_COLLAB_ASSIGN,4,5,1,1,0},
        {"agent-fork","agents.create",CLI_COLLAB_FORK,3,5,1,1,0},
        {"agent-fork-live","collab.fork",CLI_COLLAB_LIVE,3,3,1,1,0},
        {"agent-continue","agents.continue",CLI_COLLAB_CONTINUE,2,3,1,1,0},
        {"agent-run","agents.list",CLI_COLLAB_RUN,1,1,1,0,1},
        {"team-run","agents.pending",CLI_COLLAB_QUEUE,1,2,1,0,1},
        {"agent-cancel","agents.cancel",CLI_COLLAB_CANCEL,1,1,0,0,1},
        {"team-join","agents.join",CLI_COLLAB_JOIN,2,2,0,0,1},
        {"team-flush","agents.flushReports",CLI_COLLAB_FLUSH,0,0,0,0,1},
        {"agent-interrupt","collab.interrupt",CLI_COLLAB_INTERRUPT,2,3,0,0,1},
        {"team-send","agents.sendParticipant",CLI_COLLAB_SEND,5,5,0,1,0},
        {"team-edit","agents.editMessage",CLI_COLLAB_EDIT,5,5,0,1,0},
        {"team-withdraw","agents.cancelMessage",CLI_COLLAB_WITHDRAW,5,5,0,0,1}
    };
    size_t i=0;
    while(i<sizeof specs/sizeof *specs&&strcmp(cmd,specs[i].name))i++;
    if(i==sizeof specs/sizeof *specs||n<specs[i].min||n>specs[i].max||input!=specs[i].input||
       (specs[i].revision?rev<0:rev!=-1))return 0;
    cli_collab_action a=specs[i].action;
    *p=(cli_collab_args){.action=a,.op=specs[i].op,.revision=rev,.limit=100,.confirm=specs[i].confirm};
    for(int j=0;j<n;j++){
        if(((a==CLI_COLLAB_LIST&&j==0)||(a==CLI_COLLAB_TREE&&j==1))&&!strcmp(v[j],"."))continue;
        if(!cli_desktop_id(v[j]))return 0;
    }
    switch(a){
#ifdef __APPLE__
    case CLI_COLLAB_LIMITS:break;
    case CLI_COLLAB_SET_LIMITS:
        p->concurrency=cli_collab_positive(v[0]);
        p->children=cli_collab_positive(v[1]);
        p->seconds=cli_collab_positive(v[2]);
        return p->concurrency>0&&p->children>0&&p->seconds>0;
#endif
    case CLI_COLLAB_LIST:
#ifdef __APPLE__
        p->include_tasks=!strcmp(cmd,"agent-tasks");
#endif
        if(n&&strcmp(v[0],"."))p->project=v[0];
        if(n==2)p->before=cli_collab_positive(v[1]);
        break;
    case CLI_COLLAB_TREE:
        p->project=v[0];p->parent=n>1&&strcmp(v[1],".")?v[1]:"";
        if(n==3)p->before=cli_collab_positive(v[2]);
        break;
    case CLI_COLLAB_HISTORY:case CLI_COLLAB_MESSAGES:case CLI_COLLAB_PROGRESS:
        if(a==CLI_COLLAB_HISTORY)p->chat=v[0];else p->project=v[0];
        if(n>1)p->before=cli_collab_positive(v[1]);
        if(a==CLI_COLLAB_PROGRESS){
            if(n==2)return 0;
            if(n==3)p->snapshot=cli_collab_positive(v[2]);
        }
        break;
    case CLI_COLLAB_MESSAGE:
        p->project=v[0];p->sequence=cli_collab_positive(v[1]);break;
    case CLI_COLLAB_PENDING:case CLI_COLLAB_NATIVE:case CLI_COLLAB_NEXT:case CLI_COLLAB_MEMBERS:
        if(n)p->project=v[0];
        break;
    case CLI_COLLAB_SHOW:case CLI_COLLAB_RUN:case CLI_COLLAB_CANCEL:p->job=v[0];break;
    case CLI_COLLAB_QUEUE:
        p->project=v[0];
        if(n==2){
            int64_t count=cli_collab_positive(v[1]);
            if(count<1||count>100)return 0;
            p->limit=(size_t)count;
        }
        break;
    case CLI_COLLAB_CREATE:case CLI_COLLAB_ASSIGN:
        p->job=v[0];p->project=v[1];p->model=v[2];
        if(a==CLI_COLLAB_ASSIGN)p->chat=v[3];
        if(n>specs[i].min)p->parent=v[n-1];
        break;
    case CLI_COLLAB_FORK:case CLI_COLLAB_LIVE:
        p->job=v[0];p->source=v[1];p->model=v[2];
        if(n>=4)p->project=v[3];
        if(n==5)p->parent=v[4];
        break;
    case CLI_COLLAB_CONTINUE:case CLI_COLLAB_INTERRUPT:
        p->job=v[0];
        if(a==CLI_COLLAB_CONTINUE)p->source=v[1];else p->sequence=cli_collab_positive(v[1]);
        if(n==3)p->project=v[2];
        break;
    case CLI_COLLAB_JOIN:p->project=v[0];p->chat=v[1];break;
    case CLI_COLLAB_FLUSH:break;
    case CLI_COLLAB_SEND:case CLI_COLLAB_EDIT:case CLI_COLLAB_WITHDRAW:
        p->project=v[0];p->sender=v[1];p->receiver=v[2];
        if(!strcmp(p->sender,p->receiver))return 0;
        if(a==CLI_COLLAB_SEND){
            p->job=v[3];p->target=v[4];
            if(strcmp(p->target,"next-step")&&strcmp(p->target,"next-turn"))return 0;
        }else{
            p->sequence=cli_collab_positive(v[3]);p->digest=v[4];
            if(!cli_collab_hash(p->digest))return 0;
        }
        break;
    }
    if(a>=CLI_COLLAB_CREATE&&a<=CLI_COLLAB_CONTINUE&&
       (strlen(p->job)>48||!strncmp(p->job,"child-",6)||!strncmp(p->job,"workflow-",9)||
        !strncmp(p->job,"mail-wake-",10)))return 0;
    return p->sequence>=0&&p->before>=0&&p->snapshot>=0&&(!p->snapshot||p->before<=p->snapshot);
}

static const char *cli_collab_string(Json *row,const char *key,size_t limit){
    Json *value=field(row,key);
    if(!json_object_is_type(value,json_type_string))return NULL;
    const char *s=json_object_get_string(value);
    size_t n=(size_t)json_object_get_string_len(value);
    return s&&n<=limit&&n==strlen(s)&&ah_utf8_text(s,n)?s:NULL;
}
static int cli_collab_int(Json *row,const char *key,int64_t minimum){
    Json *v=field(row,key);
    return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>=minimum&&
        json_object_get_uint64(v)<=INT64_MAX;
}
static int cli_collab_add_int(Json *q,const char *key,int64_t n){
    return add_value(q,key,json_object_new_int64(n));
}
static int cli_collab_push(Json *items,Json *owned){
    if(items&&owned&&!json_object_array_add(items,owned))return 1;
    json_object_put(owned);return 0;
}
static Json *cli_collab_query(const char *op,const char *project,int64_t before){
    Json *q=json_object_new_object();
    if(add_text(q,"op",op)&&(!project||add_text(q,"project",project))&&
       (!before||cli_collab_add_int(q,"before",before)))return q;
    json_object_put(q);return NULL;
}
static Json *cli_collab_read(Json *identity,const char *op,const char *project,int64_t before){
    Json *q=cli_collab_query(op,project,before);
    Json *result=q?read_desktop_data(identity,q):NULL;
    json_object_put(q);return result;
}
static Json *cli_collab_lookup(Json *identity,const char *id){
    /* 旧版共享库的任务查询每页最多 100 行，不能将不在首页误报为不存在。 */
    int64_t before=0;
    for(;;){
        Json *page=cli_collab_read(identity,"agents.list",NULL,before);
        Json *found=json_object_get(row_by_id(page,id));
        size_t n=json_object_is_type(page,json_type_array)?json_object_array_length(page):0;
        Json *last=n==100?json_object_array_get_idx(page,n-1):NULL;
        int64_t next=json_object_get_int64(field(last,"sequence"));
        json_object_put(page);
        if(found||next<=0||(before&&next>=before))return found;
        before=next;
    }
}
static const char *const cli_collab_states[]={
    "queued","running","waiting","cancel_requested","succeeded","failed","cancelled","interrupted",NULL
};
static const char *const cli_collab_outcomes[]={
    "","completed","failed","cancelled","denied","budget","unknown","busy","timeout","invalid_arguments",
    "execution_failed","round_paused","concluded","concludes_batch","tool_unavailable","interrupted","running",NULL
};
static Json *cli_collab_job(Json *row,int body){
    static const char *const names[]={"id","project","chat","parent","model","state","generation","sequence","outcome",
        "native","ordinary","forkSource","forkThrough","interruptPending","reportPending","hasChildren","policy",NULL};
    static const char *const policies[]={"noTools","readOnly","ask",NULL};
    const char *ids[]={"id","chat","model","project","parent","forkSource"};
    const char *flags[]={"native","ordinary","interruptPending","reportPending","hasChildren"};
    for(size_t i=0;i<sizeof ids/sizeof *ids;i++){
        Json *v=field(row,ids[i]);
        if(!desktop_id_value(v)&&(i<3||!text_is(v,"")))return NULL;
    }
    for(size_t i=0;i<sizeof flags/sizeof *flags;i++){
        Json *v=field(row,flags[i]);
        if((v||i<4)&&!json_object_is_type(v,json_type_boolean))return NULL;
    }
    if(!known_value(field(row,"state"),cli_collab_states)||!known_value(field(row,"outcome"),cli_collab_outcomes)||
       !known_value(field(row,"policy"),policies)||!cli_collab_int(row,"generation",0)||
       !cli_collab_int(row,"sequence",1)||!cli_collab_int(row,"forkThrough",-1)||
       text_is(field(row,"project"),"")!=json_object_get_boolean(field(row,"ordinary")))return NULL;
    Json *item=public_row(row,names);
    if(item&&body&&!json_object_get_boolean(field(row,"native"))&&
       (!cli_collab_string(row,"task",65536)||!copy_field(item,"task",row))){
        json_object_put(item);return NULL;
    }
#ifdef __APPLE__
    if(item&&body&&field(row,"failureReason")&&(!cli_collab_string(row,"failureReason",32)||
       !copy_field(item,"failureReason",row))){json_object_put(item);return NULL;}
    static const char *const effects[]={"file_version_conflict","not_executed","execution_failed","effect_unknown",NULL};
    if(item&&field(row,"effectFailure")&&(!known_value(field(row,"effectFailure"),effects)||
       !copy_field(item,"effectFailure",row))){json_object_put(item);return NULL;}
#endif
    return item;
}
static Json *cli_collab_message(Json *row,int body){
    static const char *const names[]={"id","sender","receiver","delivered","state","target","payloadSha256",NULL};
    static const char *const states[]={"pending","claimed","consumed","discarded",NULL};
    static const char *const targets[]={"next-step","next-turn",NULL};
    const char *text=cli_collab_string(row,"text",16384);
    if(!text||!*text||!cli_collab_int(row,"id",1)||!desktop_id_value(field(row,"sender"))||
       !desktop_id_value(field(row,"receiver"))||!known_value(field(row,"state"),states)||
       !known_value(field(row,"target"),targets)||!json_object_is_type(field(row,"delivered"),json_type_boolean)||
       json_object_get_boolean(field(row,"delivered"))!=text_is(field(row,"state"),"consumed"))return NULL;
    char hash[65];
    dc_sha256(text,strlen(text),hash);
    if(!text_is(field(row,"payloadSha256"),hash))return NULL;
    Json *item=public_row(row,names);
    if(item&&body&&!copy_field(item,"text",row)){json_object_put(item);return NULL;}
    return item;
}
static Json *cli_collab_receipt(Json *identity,const char *project,int64_t seq,int body){
    Json *rows=cli_collab_read(identity,"agents.messages",project,seq==INT64_MAX?0:seq+1);
    Json *row=json_object_is_type(rows,json_type_array)&&json_object_array_length(rows)?
        json_object_array_get_idx(rows,0):NULL;
    Json *item=json_object_get_int64(field(row,"id"))==seq?cli_collab_message(row,body):NULL;
    json_object_put(rows);return item;
}

/* 历史只承认共享进度组件从已配对结果重建的快照。任务状态与聊天最近一轮
 * 的状态分开保留，不能由 todo 完成数推断任务或工具已成功。 */
static Json *cli_collab_todos(Json *input){
    Json *args=json_object_new_object(),*result=NULL;
    if(copy_field(args,"todos",input))result=dl_agent_progress_normalize(args,1,SIZE_MAX,NULL,0);
    json_object_put(args);
    if(result&&(!json_object_equal(field(input,"counts"),field(result,"counts"))||
       !json_object_equal(field(input,"todos"),field(result,"todos")))){
        json_object_put(result);return NULL;
    }
    return result;
}
static Json *cli_collab_progress(Json *row,int history){
    static const char *const fields[]={"job","chat","jobState","jobSequence","runStatus","active",
                                       "sourceSequence","hasHistory","title",NULL};
    static const char *const events[]={"kind","changed","sourceSequence","turnSequence","proposalSequence",NULL};
    if(!cli_collab_int(row,"sourceSequence",history?0:-1))return NULL;
    if(history){
        int update=text_is(field(row,"kind"),"update");
        if((!update&&!text_is(field(row,"kind"),"turnStart"))||!cli_collab_int(row,"turnSequence",0)||
           !json_object_is_type(field(row,"changed"),json_type_boolean)||
           (update&&!cli_collab_int(row,"proposalSequence",0))||(!update&&field(row,"proposalSequence")))return NULL;
        Json *item=public_row(row,events);
        if(item&&add_value(item,"snapshot",cli_collab_todos(field(row,"snapshot"))))return item;
        json_object_put(item);return NULL;
    }
    if(!desktop_id_value(field(row,"job"))||!desktop_id_value(field(row,"chat"))||
       !known_value(field(row,"jobState"),cli_collab_states)||!known_value(field(row,"runStatus"),cli_collab_outcomes)||
       !cli_collab_int(row,"jobSequence",1)||!cli_collab_string(row,"title",65536)||
       !json_object_is_type(field(row,"active"),json_type_boolean)||
       !json_object_is_type(field(row,"hasHistory"),json_type_boolean))return NULL;
    Json *item=public_row(row,fields),*todos=cli_collab_todos(row);
    int ok=item&&todos&&copy_field(item,"counts",todos)&&copy_field(item,"todos",todos);
    json_object_put(todos);
    if(ok)return item;
    json_object_put(item);return NULL;
}
static int cli_collab_page(Json *out,Json *identity,const cli_collab_args *p){
    cli_collab_action a=p->action;
#ifdef __APPLE__
    if(a==CLI_COLLAB_LIMITS){
        Json *data=cli_collab_read(identity,p->op,NULL,0);
        int ok=cli_collab_int(data,"concurrency",1)&&cli_collab_int(data,"maxChildren",1)&&
            cli_collab_int(data,"timeoutSeconds",1)&&add_value(out,"limits",json_object_get(data));
        json_object_put(data);
        return ok;
    }
#endif
    if(a==CLI_COLLAB_SHOW){
        Json *row=cli_collab_lookup(identity,p->job);
        int ok=text_is(field(row,"id"),p->job)&&add_value(out,"job",cli_collab_job(row,1));
        json_object_put(row);return ok;
    }
    if(p->project&&!add_text(out,"project",p->project))return 0;
    if(a==CLI_COLLAB_MESSAGE)return add_value(out,"message",cli_collab_receipt(identity,p->project,p->sequence,1));
    int history=a==CLI_COLLAB_HISTORY,progress=a==CLI_COLLAB_PROGRESS,members=a==CLI_COLLAB_MEMBERS;
    int messages=a==CLI_COLLAB_MESSAGES,tree=a==CLI_COLLAB_TREE;
    int ascending=a==CLI_COLLAB_PENDING||a==CLI_COLLAB_NATIVE||a==CLI_COLLAB_NEXT;
    Json *q=cli_collab_query(p->op,p->project,p->before),*data=NULL;
    int ok=0;
    if(!q||(tree&&(!add_text(q,"parent",p->parent)||!add_text(out,"parent",p->parent)))||
       (history&&(!add_text(q,"chat",p->chat)||!add_text(out,"chat",p->chat)))||
       (p->snapshot&&!cli_collab_add_int(q,"snapshotThrough",p->snapshot)))goto done;
    data=read_desktop_data(identity,q);
    Json *rows=tree?field(data,"rows"):history||progress?field(data,"items"):data;
    if(!json_object_is_type(rows,json_type_array)||(history&&!text_is(field(data,"chat"),p->chat))||
       (progress&&(!text_is(field(data,"project"),p->project)||!cli_collab_int(data,"snapshotThrough",0)||
        (p->snapshot&&json_object_get_int64(field(data,"snapshotThrough"))!=p->snapshot)||
        !copy_field(out,"snapshotThrough",data))))goto done;
    size_t n=json_object_array_length(rows);
    if((!members&&n>100)||((history||progress)&&n>20)||(a==CLI_COLLAB_NEXT&&n>1))goto done;
    Json *items=json_object_new_array();
    if(!add_value(out,members?"members":messages?"messages":history||progress?"items":"jobs",items))goto done;
    int64_t last=p->before;
    for(size_t i=0;i<n;i++){
        Json *row=json_object_array_get_idx(rows,i),*item=NULL;
        if(members){
            static const char *const names[]={"id","title",NULL};
            if(!desktop_id_value(field(row,"id"))||!cli_collab_string(row,"title",65536))goto done;
            item=public_row(row,names);
        }else{
            int64_t seq=json_object_get_int64(field(row,messages?"id":history?"sourceSequence":progress?"jobSequence":"sequence"));
            if(seq<1||(last&&(ascending?seq<=last:seq>=last)))goto done;
            last=seq;
            if(history||progress)item=cli_collab_progress(row,history);
            else if(messages)item=cli_collab_message(row,0);
            else{
                if((p->project&&!text_is(field(row,"project"),p->project))||
                   (tree&&(!text_is(field(row,"parent"),p->parent)||!field(row,"hasChildren")))||
                   (ascending&&!text_is(field(row,"state"),"queued")))goto done;
#ifdef __APPLE__
                item=cli_collab_job(row,p->include_tasks);
#else
                item=cli_collab_job(row,0);
#endif
            }
        }
        if(!cli_collab_push(items,item))goto done;
    }
#ifdef __APPLE__
    if(p->include_tasks&&!cli_collab_add_int(out,"pageCount",(int64_t)n))goto done;
#endif
    Json *next=field(data,tree?"next":"nextBefore");
    if(next&&(!n||!json_object_is_type(next,json_type_int)||json_object_get_int64(next)!=last))goto done;
    /* 列表和消息接口只给一页。满页时给出继续查询的游标，不宣称一定有下一项。 */
    if((next||((a==CLI_COLLAB_LIST||messages)&&n==100))&&!cli_collab_add_int(out,"nextBefore",last))goto done;
    ok=1;
done:
    json_object_put(data);json_object_put(q);return ok;
}

static Json *cli_collab_request(const cli_collab_args *p,const char *body,int online){
    cli_collab_action a=p->action;
    const char *op=p->op;
    if(online&&p->sender)op=a==CLI_COLLAB_SEND?"collab.send":a==CLI_COLLAB_EDIT?"collab.edit":"collab.withdraw";
    const char *project=p->project;
    if(!project&&(a==CLI_COLLAB_FORK||a==CLI_COLLAB_INTERRUPT))project="";
    Json *q=cli_collab_query(op,project,0);
    if(!q||
#ifdef __APPLE__
       (a==CLI_COLLAB_SET_LIMITS&&(!cli_collab_add_int(q,"concurrency",p->concurrency)||
            !cli_collab_add_int(q,"maxChildren",p->children)||!cli_collab_add_int(q,"timeoutSeconds",p->seconds)))||
       (a==CLI_COLLAB_FLUSH&&!add_value(q,"includeOpening",json_object_new_boolean(1)))||
#endif
       (p->job&&!add_text(q,"id",p->job))||(p->model&&!add_text(q,"model",p->model))||
       (p->source&&!add_text(q,a==CLI_COLLAB_CONTINUE?"sourceJob":"forkChat",p->source))||
       (p->parent&&!add_text(q,"parent",p->parent))||(p->chat&&!add_text(q,"chat",p->chat))||
       (p->sender&&(!add_text(q,"sender",p->sender)||!add_text(q,"receiver",p->receiver)))||
       (p->target&&!add_text(q,"target",p->target))||(p->digest&&!add_text(q,"payloadSha256",p->digest))||
       (p->revision>=0&&!cli_collab_add_int(q,"revision",p->revision))||
       (p->sequence&&!cli_collab_add_int(q,a==CLI_COLLAB_INTERRUPT?"generation":"id",p->sequence))||
       (body&&!add_text(q,p->sender?"text":"task",body))){
        json_object_put(q);return NULL;
    }
    return q;
}
static int cli_collab_mail_result(Json *out,Json *identity,const cli_collab_args *p,Json *data,const char *body){
    int withdraw=p->action==CLI_COLLAB_WITHDRAW;
    int64_t seq=json_object_get_int64(field(data,"sequence"));
    if(!cli_collab_int(data,"sequence",1)||(p->sequence&&seq!=p->sequence)||
       !text_is(field(data,"state"),withdraw?"discarded":"pending")||
       (p->target&&!text_is(field(data,"target"),p->target)))return 0;
    /* 老信箱对完全相同的请求号会返回原序号。必须核对生效正文，读取真正的
     * 消费状态，禁止把已编辑、已撤回或已接收的旧消息再报成新消息。 */
    Json *item=cli_collab_receipt(identity,p->project,seq,0);
    char hash[65];
    if(body)dc_sha256(body,strlen(body),hash);
    int ok=text_is(field(item,"sender"),p->sender)&&text_is(field(item,"receiver"),p->receiver)&&
        text_is(field(item,"payloadSha256"),body?hash:p->digest)&&
        (withdraw?text_is(field(item,"state"),"discarded"):!text_is(field(item,"state"),"discarded"))&&
        (!p->target||text_is(field(item,"target"),p->target))&&add_text(out,"project",p->project);
    if(ok)return add_value(out,"message",item);
    json_object_put(item);return 0;
}
static int cli_collab_job_result(Json *out,Json *identity,const cli_collab_args *p,Json *data,const char *body){
    Json *saved=cli_collab_lookup(identity,p->job);
    int ok=text_is(field(saved,"id"),p->job);
    if(p->action==CLI_COLLAB_CANCEL){
        ok=ok&&json_object_is_type(data,json_type_array)&&text_is(field(saved,"state"),"cancelled");
    }else{
        int live=p->action==CLI_COLLAB_LIVE,continuing=p->action==CLI_COLLAB_CONTINUE;
        Json *offered=live?data:row_by_id(data,p->job);
        ok=ok&&text_is(field(offered,"id"),p->job)&&json_object_equal(field(offered,"sequence"),field(saved,"sequence"))&&
            json_object_equal(field(offered,"chat"),field(saved,"chat"))&&text_is(field(saved,"task"),body)&&
            text_is(field(saved,"project"),p->project?p->project:"")&&text_is(field(saved,"state"),"queued")&&
            (!p->model||text_is(field(saved,"model"),p->model))&&(!p->chat||text_is(field(saved,"chat"),p->chat))&&
            (continuing||text_is(field(saved,"parent"),p->parent?p->parent:""))&&
            (continuing||!p->source||text_is(field(saved,"forkSource"),p->source));
        if(continuing&&ok){
            Json *prior=cli_collab_lookup(identity,p->source);
            ok=text_is(field(prior,"state"),"succeeded")&&json_object_equal(field(prior,"model"),field(saved,"model"))&&
                json_object_equal(field(prior,"chat"),field(saved,"chat"))&&add_text(out,"sourceJob",p->source);
            json_object_put(prior);
        }
    }
    if(ok)ok=add_value(out,"job",cli_collab_job(saved,0));
    json_object_put(saved);return ok;
}
static int cli_collab_submit(Json *out,Json *identity,const cli_desktop_target *target,dc_store *store,
                             const cli_collab_args *p,const char *body,int *code,const char **error){
    Json *q=cli_collab_request(p,body,!store),*response=NULL;
    int ok=0;
    *code=1;*error=CLI_ORIGINAL_notice_collaboration_request_unavailable_a96232f5;
    if(!q)return 0;
    if(store){
        const char *wire=json_object_to_json_string_ext(q,JSON_C_TO_STRING_PLAIN);
        if(wire)response=desktop_response(p->sender?dc_agent_mail_request(store,wire):dc_workspace_request(store,wire));
    }else{
        response=cli_desktop_command(target,"inbox",q);
        if(!response){
            *code=69;*error=CLI_ORIGINAL_notice_writer_busy_owner_unavailable_b1ec3ae6;
            goto done;
        }
    }
    *error=CLI_ORIGINAL_notice_collaboration_change_unconfirmed_a165b947;
    if(!json_object_is_type(field(response,"ok"),json_type_boolean)||!json_object_get_boolean(field(response,"ok"))){
        Json *reason=field(response,"error");
        if(text_is(reason,"agent_model_configuration_changed")||text_is(reason,"agent_message_changed")||
           text_is(reason,"agent_interrupt_stale")||text_is(reason,"agent_mailbox_busy")||
           text_is(reason,"agent_task_exists")||text_is(reason,"collaboration_unconfirmed")){
            *code=69;*error=CLI_ORIGINAL_notice_collaboration_conflict_refresh_th_0c3017a5;
        }else if(!store){
            *code=69;*error=CLI_ORIGINAL_notice_online_collaboration_unavailable_ccc13492;
        }
        goto done;
    }
    Json *data=field(response,"data");
    if(p->sender)ok=cli_collab_mail_result(out,identity,p,data,body);
    else if(p->action==CLI_COLLAB_JOIN){
        Json *members=cli_collab_read(identity,"agents.members",p->project,0);
        ok=json_object_is_type(data,json_type_object)&&text_is(field(row_by_id(members,p->chat),"id"),p->chat)&&
            add_text(out,"project",p->project)&&add_text(out,"chat",p->chat)&&add_value(out,"joined",json_object_new_boolean(1));
        json_object_put(members);
#ifdef __APPLE__
    }else if(p->action==CLI_COLLAB_SET_LIMITS){
        ok=json_object_equal(field(data,"concurrency"),field(q,"concurrency"))&&
           json_object_equal(field(data,"maxChildren"),field(q,"maxChildren"))&&
           json_object_equal(field(data,"timeoutSeconds"),field(q,"timeoutSeconds"))&&
           add_value(out,"limits",json_object_get(data));
#endif
    }else if(p->action==CLI_COLLAB_FLUSH){
        ok=cli_collab_int(data,"delivered",0)&&copy_field(out,"delivered",data);
    }else if(p->action==CLI_COLLAB_INTERRUPT){
        ok=text_is(field(data,"id"),p->job)&&json_object_is_type(field(data,"accepted"),json_type_boolean)&&
            json_object_get_boolean(field(data,"accepted"))&&json_object_equal(field(data,"generation"),field(q,"generation"))&&
            copy_field(out,"id",data)&&copy_field(out,"generation",data)&&copy_field(out,"accepted",data);
    }else ok=cli_collab_job_result(out,identity,p,data,body);
done:
    json_object_put(q);json_object_put(response);return ok;
}

/* 终端选择逐条读取。每次提示前丢弃提前输入的行，启动确认和模型动作的
 * 应答使用不同的单词，不能让一条命令的剩余输入批准下一次调用。 */
static volatile sig_atomic_t cli_collab_stopping;
static void cli_collab_stop(int signal_number){(void)signal_number;cli_collab_stopping=1;}
static int cli_collab_cancelled(void *user){(void)user;return cli_collab_stopping!=0;}
static int cli_collab_answer(const char *prompt,int tool){
    if(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO)||tcflush(STDIN_FILENO,TCIFLUSH)||
       fputs(prompt,stderr)<0||fflush(stderr))return 0;
    char line[16];
    size_t used=0;
    uint64_t start=ah_os_now_ms(NULL);
    while(!cli_collab_stopping&&used<sizeof line&&ah_os_now_ms(NULL)-start<120000){
        struct pollfd input={STDIN_FILENO,POLLIN,0};
        int rc=poll(&input,1,200);
        if(rc<0||(rc&&!(input.revents&POLLIN)))return 0;
        if(!rc)continue;
        char c;
        if(read(STDIN_FILENO,&c,1)!=1||!c)return 0;
        if(c=='\n'){
            line[used]=0;
            return !cli_collab_stopping&&(tool?!strcmp(line,"allow"):(!strcmp(line,"yes")||!strcmp(line,"y")));
        }
        line[used++]=c;
    }
    return 0;
}
/* 取消会级联到整个子树。按层读取所有后代，确认后持写租约重读同一组任务，
 * 不能让确认期间新加入的子任务继承之前的取消意图。 */
static int cli_collab_family(Json *identity,Json *jobs){
    Json *root=json_object_array_get_idx(jobs,0);
    if(json_object_get_boolean(field(root,"ordinary")))return 1;
    const char *project=desktop_id_value(field(root,"project"));
    if(!project)return 0;
    for(size_t i=0;i<json_object_array_length(jobs);i++){
        Json *parent=json_object_array_get_idx(jobs,i);
        if(i&&!json_object_get_boolean(field(parent,"hasChildren")))continue;
        cli_collab_args page={.op="agents.tree",.action=CLI_COLLAB_TREE,.project=project,
                              .parent=desktop_id_value(field(parent,"id"))};
        int64_t start=json_object_get_int64(field(parent,"sequence"));
        do{
            Json *data=json_object_new_object();
            int ok=data&&page.parent&&cli_collab_page(data,identity,&page);
            Json *rows=field(data,"jobs");
            for(size_t n=0;ok&&n<json_object_array_length(rows);n++){
                Json *job=json_object_array_get_idx(rows,n);
                ok=json_object_get_int64(field(job,"sequence"))>start&&cli_collab_push(jobs,json_object_get(job));
            }
            page.before=json_object_get_int64(field(data,"nextBefore"));
            json_object_put(data);
            if(!ok)return 0;
        }while(page.before);
    }
    return 1;
}
static Json *cli_collab_preview(Json *identity,const cli_collab_args *p){
    Json *jobs;
    if(p->action==CLI_COLLAB_QUEUE){
        jobs=cli_collab_read(identity,"agents.pending",p->project,0);
        if(!json_object_is_type(jobs,json_type_array))goto fail;
        size_t count=json_object_array_length(jobs);
        if(!count||count>100||(count>p->limit&&json_object_array_del_idx(jobs,p->limit,count-p->limit)))goto fail;
    }else{
        jobs=json_object_new_array();
        if(!cli_collab_push(jobs,cli_collab_lookup(identity,p->job)))goto fail;
    }
    for(size_t i=0;i<json_object_array_length(jobs);i++){
        Json *row=json_object_array_get_idx(jobs,i),*check=cli_collab_job(row,0);
        if(!check)goto fail;
        json_object_put(check);
        if(!text_is(field(row,"state"),"queued")||!cli_collab_string(row,"task",65536)||
           (p->project&&!text_is(field(row,"project"),p->project))||
           (p->job&&!text_is(field(row,"id"),p->job)))goto fail;
    }
    if(p->action==CLI_COLLAB_CANCEL&&!cli_collab_family(identity,jobs))goto fail;
    return jobs;
fail:
    json_object_put(jobs);return NULL;
}
static int cli_collab_confirm(const char *identity,const cli_collab_args *p,Json *preview){
    fprintf(stderr,CLI_UI(label_identity_ebada003),identity);
    if(p->project)fprintf(stderr,CLI_UI(label_project_fec7a5b6),p->project);
    switch(p->action){
#ifdef __APPLE__
    case CLI_COLLAB_SET_LIMITS:
        fprintf(stderr,CLI_UI(label_set_lld_concurrent_workers_46686f13),
                (long long)p->concurrency,(long long)p->children,(long long)p->seconds);break;
#endif
    case CLI_COLLAB_CANCEL:
        fprintf(stderr,CLI_UI(label_cancel_queued_job_d6cfa4b4),p->job);
        for(size_t i=1;i<json_object_array_length(preview);i++){
            Json *job=json_object_array_get_idx(preview,i),*state=field(job,"state");
            if(text_is(state,"queued")||text_is(state,"waiting")||text_is(state,"running"))
                fprintf(stderr,CLI_UI(label_and_descendant_ebdc49bf),desktop_id_value(field(job,"id")),
                        json_object_get_string(state));
        }
        fputc('?',stderr);break;
    case CLI_COLLAB_INTERRUPT:
        fprintf(stderr,CLI_UI(label_interrupt_only_job_generation_5827c35f),p->job,(long long)p->sequence);break;
    case CLI_COLLAB_JOIN:
        fprintf(stderr,CLI_UI(label_add_chat_project_collaboration_ec54890c),p->chat);break;
    case CLI_COLLAB_WITHDRAW:
        fprintf(stderr,CLI_UI(label_withdraw_message_lld_from_8b04b6f8),
                (long long)p->sequence,p->sender,p->receiver,p->digest);break;
    case CLI_COLLAB_FLUSH:
        fputs(CLI_UI(label_deliver_outstanding_settlement_re_923dd492),stderr);break;
    case CLI_COLLAB_RUN:case CLI_COLLAB_QUEUE:
        fprintf(stderr,CLI_UI(label_model_revision_lld_35d088dd),(long long)p->revision);
        for(size_t i=0;i<json_object_array_length(preview);i++){
            Json *job=json_object_array_get_idx(preview,i);
            fprintf(stderr,CLI_UI(label_job_chat_model_policy_4b83bf7a),
                desktop_id_value(field(job,"id")),desktop_id_value(field(job,"chat")),
                desktop_id_value(field(job,"model")),json_object_get_string(field(job,"policy")));
            if(json_object_get_boolean(field(job,"native")))fputs(CLI_UI(label_native_follow_7ff1ac32),stderr);
            else print_review_arguments(json_object_get_string(field(job,"task")));
            fputc('\n',stderr);
        }
        fputs(CLI_UI(label_send_the_listed_tasks_375d031f),stderr);
        break;
    default:return 0;
    }
    return cli_collab_answer(" [y/N] ",0);
}
typedef struct {
    const cli_desktop_target *target;
    Json *identity,*origin;
    const char *secret;
} cli_collab_run;
#ifdef __APPLE__
#include "desktop_child_events.inc"
#endif
static void cli_collab_event(void *user,const char *name,const char *data){
#ifdef __APPLE__
    cli_child_event(user,name,data);
    if(name&&!strcmp(name,"agent.children")&&data&&strlen(data)<=512){
        Json *summary=dunlin_json_parse(data,strlen(data));
        const char *keys[]={"running","queued","waiting","succeeded","failed","cancelled","interrupted","unknown"};
        int counts[8],total=0;
        for(int i=0;i<8;i++){
            Json *value=field(summary,keys[i]);
            if(!json_object_is_type(value,json_type_int)||json_object_get_int64(value)<0||json_object_get_int64(value)>8){
                json_object_put(summary);return;
            }
            total+=counts[i]=json_object_get_int(value);
        }
        json_object_put(summary);
        if(total>0&&total<=8)fprintf(stderr,CLI_UI(label_subagents_total_running_queued_0e848102),
            total,counts[0],counts[1],counts[2],counts[3],counts[4],counts[5],counts[6],counts[7]);
        return;
    }
#endif
    if(!name||strcmp(name,"agent.approval"))return;
    cli_collab_run *run=user;
    json_object_put(run->origin);
    run->origin=data&&strlen(data)<=131072?dunlin_json_parse(data,strlen(data)):NULL;
}
static int cli_collab_reviewable(Json *value,const char *secret,unsigned depth){
    if(depth>64)return 0;
    if(json_object_is_type(value,json_type_string)){
        const char *s=json_object_get_string(value);
        return s&&strlen(s)==(size_t)json_object_get_string_len(value)&&!strstr(s,secret);
    }
    if(json_object_is_type(value,json_type_array)){
        for(size_t i=0;i<json_object_array_length(value);i++)
            if(!cli_collab_reviewable(json_object_array_get_idx(value,i),secret,depth+1))return 0;
    }else if(json_object_is_type(value,json_type_object)){
        struct json_object_iter entry;
        json_object_object_foreachC(value,entry){
            if(strstr(entry.key,secret)||!cli_collab_reviewable(entry.val,secret,depth+1))return 0;
        }
    }
    return 1;
}
static int cli_collab_approve(void *user,const char *name,const char *args){
    cli_collab_run *run=user;
    Json *origin=run->origin,*proposal=NULL;
    run->origin=NULL;
    const char *job=desktop_id_value(field(origin,"job")),*chat=desktop_id_value(field(origin,"chat"));
    int allowed=0;
    if(!job||!chat||!cli_collab_int(origin,"generation",1)||cli_collab_stopping||!name||!args||
       !strcmp(name,"exit_plan_mode")||strlen(args)>131072||!ah_utf8_text(name,strlen(name))||
       !isatty(STDIN_FILENO)||!isatty(STDERR_FILENO)||!same_identity(run->target,run->identity)||
       (*run->secret&&(strstr(name,run->secret)||strstr(args,run->secret))))goto done;
    proposal=dunlin_json_parse(args,strlen(args));
    /* 同时检查解码后的文本，拒绝以 JSON 转义方式回显凭据的提议。 */
    if(!json_object_is_type(proposal,json_type_object)||(*run->secret&&!cli_collab_reviewable(proposal,run->secret,0)))goto done;
    /* 只在本次同步回调显示完整参数。来源绑定本次执行代次，不能沿用上一个子任务。 */
    fprintf(stderr,CLI_UI(label_job_generation_lld_chat_bed0bfb2),job,
            (long long)json_object_get_int64(field(origin,"generation")),chat);
    print_review_arguments(name);fputc('\n',stderr);print_review_arguments(args);
    if(!strcmp(name,"temporary_path_access"))
        fputs(CLI_UI(label_matching_path_access_may_c849353b),stderr);
    allowed=cli_collab_answer(CLI_UI(label_type_allow_for_this_2db0537d),1)&&same_identity(run->target,run->identity);
done:
    json_object_put(origin);json_object_put(proposal);return allowed&&!cli_collab_stopping;
}
static int cli_collab_load(void *directory,const char *reference,char **secret){
    return cli_model_vault_load(directory,reference,secret);
}
static int cli_collab_save(void *directory,const char *reference,const char *secret){
    return cli_model_vault_save(directory,reference,secret);
}
static int cli_collab_execute_one(Json *results,Json *identity,const cli_desktop_target *target,dc_store *store,
                                  Json *job,const cli_collab_args *p,int *code,const char **error){
    const char *id=desktop_id_value(field(job,"id")),*model=desktop_id_value(field(job,"model"));
    const char *directory=json_object_get_string(field(identity,"directory"));
    Json *now=cli_collab_lookup(identity,id),*settings=NULL,*result=NULL,*saved=NULL;
    int ok=0;
    char *secret=NULL;
    *code=69;*error=CLI_ORIGINAL_notice_job_changed_inspect_agent_b80c5f4e;
    if(!now||!json_object_equal(now,job)||!same_identity(target,identity))goto done;
    settings=cli_collab_owner_settings(store,model,p->revision CLI_OWNER_DIRECTORY(directory));
    const char *auth=cli_collab_string(settings,"desktop_auth",64);
    const char *reference=cli_collab_string(settings,"desktop_credential_id",256);
    *code=1;*error=CLI_ORIGINAL_notice_saved_agent_model_configuration_55daed54;
    if(!auth||!*auth||!text_is(field(settings,"desktop_profile_id"),model)||
       (field(settings,"desktop_credential_id")&&(!reference||!*reference))||
       !cli_collab_int(settings,"desktop_credential_revision",0)||
       !add_value(settings,"desktop_terminal_review",json_object_new_boolean(target->review_policy!=CLI_REVIEW_CHAT))||
       !add_text(settings,"desktop_tools",json_object_get_string(field(job,"policy"))))goto done;
    int64_t version=json_object_get_int64(field(settings,"desktop_credential_revision"));
    secret=cli_desktop_load_credential(directory,auth,reference?reference:model,version);
    const char *wire=json_object_to_json_string_ext(settings,JSON_C_TO_STRING_PLAIN);
    if(!secret||!wire||strlen(wire)>262144)goto done;
    *error=CLI_ORIGINAL_notice_agent_execution_stopped_inspect_ec5d1765;
    if(cli_collab_stopping||!same_identity(target,identity))goto done;
    cli_collab_run run={target,identity,NULL,secret};
    dc_hooks hooks={&run,cli_collab_event,cli_collab_approve,cli_collab_cancelled};
    dc_model_vault vault={(void *)directory,cli_collab_load,cli_collab_save};
    dc_store *worker=dc_open_agent_worker(store);
    if(!worker)goto done;
#ifdef __APPLE__
    /* 手动执行项目任务时使用与桌面端一致的领取事务，精确绑定预览的序号和代次。
     * 只在本次同步执行内借用权限控制器。队列、原生工作流和普通分支不启用它。 */
    if(p->action==CLI_COLLAB_RUN&&!json_object_get_boolean(field(job,"ordinary"))&&
       !json_object_get_boolean(field(job,"native"))){
        dc_live_permissions *control=dc_live_permissions_open();
        if(control)result=desktop_response(dc_agent_execute_manual_with_live_permissions(worker,id,
            desktop_id_value(field(job,"chat")),desktop_id_value(field(job,"project")),
            json_object_get_int64(field(job,"sequence")),json_object_get_int64(field(job,"generation")),
            wire,secret,&hooks,&vault,NULL,control));
        dc_live_permissions_close(control);
    }else
#endif
        result=desktop_response(dc_agent_execute_with_vault(worker,id,wire,secret,&hooks,&vault));
    dc_close(worker);
    json_object_put(run.origin);
    Json *status=field(result,"status");
    if(text_is(status,"denied"))*error=CLI_ORIGINAL_notice_agent_action_denied_inspect_35818982;
    else if(text_is(status,"busy")){*code=69;*error=CLI_ORIGINAL_notice_agent_job_workspace_changed_f3daa2e1;}
    else if(text_is(status,"unknown"))*error=CLI_ORIGINAL_notice_agent_effect_unknown_check_ca142f15;
    else if(text_is(status,"cancelled"))*error=CLI_ORIGINAL_notice_agent_cancelled_inspect_the_d3a3e049;
    else if(!text_is(status,"completed"))*error=CLI_ORIGINAL_notice_agent_execution_failed_inspect_3916faf5;
    if(!text_is(status,"completed"))goto done;
    saved=cli_collab_lookup(identity,id);
    *error=CLI_ORIGINAL_notice_agent_settlement_unconfirmed_insp_35080e02;
    ok=text_is(field(saved,"id"),id)&&json_object_equal(field(saved,"sequence"),field(job,"sequence"))&&
       json_object_equal(field(saved,"chat"),field(job,"chat"))&&cli_collab_int(saved,"generation",1)&&
       text_is(field(saved,"state"),"succeeded")&&text_is(field(saved,"outcome"),"completed")&&
       cli_collab_push(results,cli_collab_job(saved,0));
done:
    if(secret){
        volatile char *bytes=secret;
        for(size_t n=strlen(secret);n;n--)*bytes++=0;
        dc_free(secret);
    }
    json_object_put(now);json_object_put(settings);json_object_put(result);json_object_put(saved);
    return ok;
}

static int cli_collab_revision(Json *identity,int64_t revision){
    Json *config=cli_collab_read(identity,"config.list",NULL,0);
    int ok=cli_collab_int(config,"revision",0)&&json_object_get_int64(field(config,"revision"))==revision;
    json_object_put(config);return ok;
}
static Json *cli_collab_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                               int64_t revision,int from_stdin,int *code,const char **error){
    cli_collab_args p;
    *code=64;*error=CLI_ORIGINAL_notice_invalid_collaboration_command_che_d87d0ed0;
    if(!target->expected||!cli_collab_parse(&p,cmd,count,args,revision,from_stdin)||
       (p.confirm&&(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO))))return NULL;
    *code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;
    Json *identity=cli_desktop_identity(target);
    if(!identity)return NULL;
    Json *out=json_object_new_object(),*preview=NULL,*check=NULL;
    dc_identity_catalog *catalog=NULL;
    dc_store *store=NULL;
    char *body=NULL;
    int ok=0;
    int run=p.action==CLI_COLLAB_RUN||p.action==CLI_COLLAB_QUEUE;
    const int signals[]={SIGINT,SIGTERM,SIGHUP};
    struct sigaction old[3],handler={.sa_handler=cli_collab_stop};
    size_t installed=0;
    cli_collab_stopping=0;
    *code=1;*error=CLI_ORIGINAL_notice_collaboration_view_unavailable_ch_db221746;
    if(!add_text(out,"identity",target->expected))goto done;
    if(p.project){
        Json *projects=cli_collab_read(identity,"projects.list",NULL,0);
        int valid=text_is(field(row_by_id(projects,p.project),"id"),p.project);
        json_object_put(projects);
        if(!valid)goto done;
    }
    if(p.action<=CLI_COLLAB_MESSAGE){
        ok=cli_collab_page(out,identity,&p);
        goto done;
    }
    if(revision>=0&&!cli_collab_revision(identity,revision)){
        *code=69;*error=CLI_ORIGINAL_notice_model_configuration_changed_refre_4ea22d04;goto done;
    }
    if(from_stdin){
        body=desktop_input(16384);
        if(!body||!*body){*code=64;*error=CLI_ORIGINAL_notice_expected_bytes_stdin_1fbc71ff;goto done;}
    }
    if(p.confirm){
        if(run||p.action==CLI_COLLAB_CANCEL){
            preview=cli_collab_preview(identity,&p);
            if(!preview){*error=CLI_ORIGINAL_notice_eligible_queued_job_inspect_7e05754f;goto done;}
        }
        if(run){
            sigemptyset(&handler.sa_mask);
            for(;installed<sizeof signals/sizeof *signals;installed++)
                if(sigaction(signals[installed],&handler,&old[installed]))goto done;
        }
        *error=CLI_ORIGINAL_notice_collaboration_change_declined_9433dc01;
        if(!cli_collab_confirm(target->expected,&p,preview))goto done;
    }
    *code=69;*error=CLI_ORIGINAL_notice_desktop_writer_busy_identity_07759788;
    if(!same_identity(target,identity))goto done;
    if(p.action!=CLI_COLLAB_LIVE&&p.action!=CLI_COLLAB_INTERRUPT){
        store=cli_desktop_acquire(target,identity,&catalog);
        if(!store){
            if(!p.sender)goto done;
            if(catalog){dc_identity_close(catalog);catalog=NULL;}
            if(!same_identity(target,identity))goto done;
        }
    }
    if(preview){
        check=cli_collab_preview(identity,&p);
        *error=CLI_ORIGINAL_notice_queued_jobs_changed_inspect_0fb9f513;
        if(!check||!json_object_equal(check,preview))goto done;
    }
    if(run){
        *error=CLI_ORIGINAL_notice_model_configuration_desktop_ident_9e09fd86;
        if(!cli_collab_revision(identity,revision)||!dc_bind_identity(store,target->expected))goto done;
#ifdef __APPLE__
        /* 先核对任务、身份和版本。恢复失败时不领取任务，也不在缺少工具的情况下继续。 */
        if(target->compat_assets&&(cli_collab_stopping||
           !cli_desktop_restore_compatibility(store,target->compat_assets))){
            *error=CLI_ORIGINAL_notice_cannot_restore_the_enabled_5c92cd07;
            goto done;
        }
#endif
        *code=1;*error=CLI_ORIGINAL_notice_cannot_prepare_agent_run_0a2c315d;
        Json *rows=json_object_new_array();
        if(!add_value(out,"jobs",rows)||!cli_collab_add_int(out,"revision",revision))goto done;
        for(size_t i=0;i<json_object_array_length(preview);i++){
            if(cli_collab_stopping||!cli_collab_execute_one(rows,identity,target,store,
                json_object_array_get_idx(preview,i),&p,code,error))goto done;
        }
        ok=1;
    }else ok=cli_collab_submit(out,identity,target,store,&p,body,code,error);
done:
    if(!same_identity(target,identity)){ok=0;*code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_changed_f4a78bd1;}
    if(store)dc_close(store);
    if(catalog)dc_identity_close(catalog);
    while(installed){installed--;sigaction(signals[installed],&old[installed],NULL);}
    json_object_put(preview);json_object_put(check);json_object_put(identity);free(body);
    if(ok){*code=0;return out;}
    json_object_put(out);return NULL;
}
