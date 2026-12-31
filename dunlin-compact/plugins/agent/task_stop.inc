/* 桌面宿主链接进度插件。独立 SDK 不依赖此插件，也不把同名第三方工具当作授权。 */
#ifdef __APPLE__
/* Darwin 静态链接器也要求解析 weak_import。仅链接核心时用空入口；
 * 进度模块在同一映像内提供强实现，两个符号都不进入公开 SDK。 */
typedef J *task_projection(J *,int64_t);
__attribute__((weak,noinline,visibility("hidden")))
task_projection *dl_agent_progress_projector(void){return NULL;}
/* 与进度投影一样仅供同一映像内的宿主实现。返回值由调用方释放；
 * 独立 SDK 不依赖桌面语言模块，不从模型内容推断摘要边界。 */
__attribute__((weak,noinline,visibility("hidden")))
char *dl_agent_render_task_header(const ah_session_service *sessions,const char *header){
    (void)sessions;(void)header;
    return NULL;
}
/* 由持有本轮会话租约的宿主声明是否为自动目标。普通对话和独立宿主
 * 保留自己的部分完成反馈，不从提示词、工具名或模型声明推断目标身份。 */
__attribute__((weak,noinline,visibility("hidden")))
int dl_agent_goal_session(const ah_session_service *sessions){(void)sessions;return 0;}
static int task_enabled(turn *t){
    return !t->local&&dl_agent_progress_projector()&&json_object_is_type(t->schemas,json_type_array)&&
        tool_schema(t,"todo_write");
}

/* 计数、结果类别与回执序号一起提交。不从模型文字或任意插件输出猜测执行成功，
 * 也不把文件正文、参数或授权材料复制进状态。旧检查点没有这个索引时不补写历史。 */
static int task_state_valid(J *state){
    J *journal=get(state,"messages"),*receipts=get(state,"task_receipts");
    J *stop=get(state,"todo_stop"),*frontier=get(state,"todo_frontier");
    if(stop&&(!json_object_is_type(stop,json_type_int)||json_object_get_int64(stop)<0))return 0;
    J *retry=get(state,"task_retry_through");
    if(!receipts&&!frontier&&!retry)return 1;
    if(!json_object_is_type(journal,json_type_array))return 0;
    if(retry&&(!receipts||!json_object_is_type(retry,json_type_int)||json_object_get_int64(retry)<0||
              (uint64_t)json_object_get_int64(retry)>count(journal)))return 0;
    if(frontier&&(!stop||!json_object_is_type(frontier,json_type_int)||json_object_get_int64(frontier)<0||
                 (uint64_t)json_object_get_int64(frontier)>count(journal)))return 0;
    if(!receipts)return 1;
    if(!json_object_is_type(receipts,json_type_array))return 0;
    int64_t previous=-1;
    for(size_t i=0;i<count(receipts);i++){
        J *item=json_object_array_get_idx(receipts,i),*sequence=get(item,"sequence");
        int64_t index=json_object_get_int64(sequence);
        const char *status=str(item,"status");
        if(!status||(strcmp(status,"ok")&&strcmp(status,"effect")&&strcmp(status,"failed")&&
                    strcmp(status,"effect_failed")&&strcmp(status,"not_executed")&&
                    strcmp(status,"rejected")&&strcmp(status,"unavailable"))||
           !json_object_is_type(sequence,json_type_int)||
           index<=previous||(uint64_t)index>=count(journal))return 0;
        J *row=json_object_array_get_idx(journal,(size_t)index);
        const char *role=str(row,"role");
        if(!role||strcmp(role,"tool")||!str(row,"tool_call_id"))return 0;
        previous=index;
    }
    return 1;
}

static void task_record(turn *t,const char *name,const char *status){
    if(!task_enabled(t)||!strcmp(name,"todo_write"))return;
    if(!get(t->state,"task_receipts"))assign(t,t->state,"task_receipts",json_object_new_array());
    J *item=json_object_new_object();
    assign(t,item,"sequence",json_object_new_int64((int64_t)count(t->journal)-1));
    set_text(t,item,"status",status);
    push(t,get(t->state,"task_receipts"),item);
}

/* 调用 ID 可在后续批次中复用，只向前查找与本条回执相邻的提案。 */
static J *task_function(turn *t,size_t sequence){
    const char *id=str(json_object_array_get_idx(t->journal,sequence),"tool_call_id");
    if(!id)return NULL;
    for(size_t i=sequence;i>0;i--){
        J *msg=json_object_array_get_idx(t->journal,i-1),*calls=get(msg,"tool_calls");
        if(str(msg,"tool_call_id"))continue;
        if(!json_object_is_type(calls,json_type_array))return NULL;
        for(size_t j=0;j<count(calls);j++){
            J *call=json_object_array_get_idx(calls,j);
            const char *candidate=str(call,"id");
            if(candidate&&!strcmp(id,candidate))return get(call,"function");
        }
        break;
    }
    return NULL;
}
static size_t task_sequence(J *entry){
    return (size_t)json_object_get_int64(get(entry,"sequence"));
}
static int task_success(J *entry){
    const char *status=str(entry,"status");
    return !strcmp(status,"ok")||!strcmp(status,"effect");
}
static int task_same_call(J *first,J *second){
    const char *a=str(first,"name"),*b=str(second,"name");
    return a&&b&&!strcmp(a,b)&&same_arguments(str(first,"arguments"),str(second,"arguments"),0)==1;
}

/* 自动续跑没有产生新授权。只阻止当前用户目标下已成功提交的相同效果，
 * 不限制同一文件携带新版本的写入，不阻止失败修复，也不替代下游版本校验。 */
static int task_repeated_effect(turn *t,J *fn){
    J *frontier=get(t->state,"todo_frontier"),*receipts=get(t->state,"task_receipts");
    size_t boundary=(size_t)json_object_get_int64(frontier);
    size_t retry=(size_t)json_object_get_int64(get(t->state,"task_retry_through"));
    if(retry>boundary)boundary=retry;
    if(!boundary||!receipts||!task_enabled(t))return 0;
    size_t start=boundary;
    while(start>0){
        const char *role=str(json_object_array_get_idx(t->journal,start-1),"role");
        if(role&&!strcmp(role,"user"))break;
        start--;
    }
    for(size_t i=count(receipts);i>0;i--){
        J *entry=json_object_array_get_idx(receipts,i-1);
        size_t sequence=task_sequence(entry);
        if(sequence<start)break;
        if(sequence>=boundary||strcmp(str(entry,"status"),"effect"))continue;
        if(task_same_call(task_function(t,sequence),fn))return 1;
    }
    return 0;
}

/* 同一完成数下，真实的新操作也能推进任务。复读相同输入且结果不变不续期。 */
static int task_new_result(turn *t){
    J *frontier=get(t->state,"todo_frontier"),*receipts=get(t->state,"task_receipts");
    if(!frontier||!receipts)return 0;
    size_t boundary=(size_t)json_object_get_int64(frontier);
    for(size_t i=count(receipts);i>0;i--){
        J *entry=json_object_array_get_idx(receipts,i-1);
        size_t sequence=task_sequence(entry);
        if(sequence<boundary)break;
        if(!task_success(entry))continue;
        J *fn=task_function(t,sequence);
        if(!fn)continue;
        const char *result=str(json_object_array_get_idx(t->journal,sequence),"content");
        int seen=0;
        for(size_t j=0;j<i-1;j++){
            J *prior=json_object_array_get_idx(receipts,j);
            size_t index=task_sequence(prior);
            if(index>=boundary)break;
            if(!task_success(prior)||!task_same_call(fn,task_function(t,index)))continue;
            const char *before=str(json_object_array_get_idx(t->journal,index),"content");
            if(result&&before&&!strcmp(result,before)){seen=1;break;}
        }
        if(!seen)return 1;
    }
    return 0;
}

/* 纯清单循环不会产生提前收尾事件。连续八次提交完全相同的快照才停止，
 * 中途真实工具调用、用户补充或清单更新都会打断这条重复序列。 */
static int task_repeating_plan(turn *t){
    if(!task_enabled(t))return 0;
    const char *latest=NULL;
    size_t repeated=0;
    for(size_t i=count(t->journal);i>0;i--){
        J *message=json_object_array_get_idx(t->journal,i-1);
        if(get(message,"tool_calls"))continue;
        const char *name=str(task_function(t,i-1),"name"),*content=str(message,"content");
        if(!name||strcmp(name,"todo_write")||!content||(latest&&strcmp(content,latest)))break;
        latest=content;
        if(++repeated==8)return 1;
    }
    return 0;
}

static size_t task_counts(turn *t,size_t *done,char *labels,size_t capacity){
    *done=0;
    if(!task_enabled(t))return 0;
    J *view=dl_agent_progress_projector()(t->journal,INT64_MAX);
    if(!view){*t->allocation_failed=1;return 0;}
    size_t total=count(get(view,"todos"));
    *done=(size_t)json_object_get_int64(get(get(view,"counts"),"completed"));
    if(labels){
        size_t used=0;
        labels[0]=0;
        for(size_t i=0;i<total;i++){
            J *item=json_object_array_get_idx(get(view,"todos"),i);
            const char *name=str(item,"content"),*status=str(item,"status");
            if(!name||!status)continue;
            const char *prefix=!strcmp(status,"completed")?"标记完成":"未完成";
            size_t need=strlen(name)+strlen(prefix)+7;
            if(need+64>capacity-used){
                snprintf(labels+used,capacity-used,"另有 %zu 项，详见任务清单。\n",total-i);
                break;
            }
            int length=snprintf(labels+used,capacity-used,"%s · %s\n",prefix,name);
            if(length<=0||(size_t)length>=capacity-used)break;
            for(int j=0;j<length-1;j++)if((unsigned char)labels[used+j]<32)labels[used+j]=' ';
            used+=(size_t)length;
        }
    }
    json_object_put(view);
    return total;
}

typedef struct {
    size_t success,errors,unrun,writes,effects;
    size_t children,returned,denied,cancelled;
    size_t child_conflicts,child_unrun,child_errors;
    size_t dropped;
    int check_only,answer_only;
    char unread[192],missing[144];
    int unresolved,effect_failed,version_conflict,rejected,unavailable;
    char paths[384];
} task_evidence;

static const char *task_write_path_key(const char *name){
    if(!name)return NULL;
    if(!strcmp(name,"write")||!strcmp(name,"edit"))return "file_path";
    if(!strcmp(name,"write_file")||!strcmp(name,"patch_file"))return "path";
    return NULL;
}

#include "task_plan.inc"

/* 无关操作成功不能证明失败的写入已补救。只接受同一操作的成功回执；
 * 文件冲突允许重新读取后提交新版本，仍须核对路径和要写入的内容。 */
static int task_repaired(turn *t,J *receipts,size_t failed){
    J *first=task_function(t,task_sequence(json_object_array_get_idx(receipts,failed)));
    const char *name=str(first,"name"),*args=str(first,"arguments");
    if(!name||!args)return 0;
    const char *key=task_write_path_key(name);
    for(size_t i=failed+1;i<count(receipts);i++){
        J *entry=json_object_array_get_idx(receipts,i);
        if(strcmp(str(entry,"status"),"effect"))continue;
        J *fn=task_function(t,task_sequence(entry));
        if(task_same_call(first,fn))return 1;
        const char *other=str(fn,"arguments");
        if(!key||!other||!str(fn,"name")||strcmp(name,str(fn,"name")))continue;
        J *a=dunlin_json_parse(args,strlen(args)),*b=dunlin_json_parse(other,strlen(other));
        int same=0;
        if(str(a,key)&&str(b,key)){
            json_object_object_del(a,"expected_sha256");
            json_object_object_del(b,"expected_sha256");
            same=json_object_equal(a,b);
        }
        json_object_put(a);json_object_put(b);
        if(same)return 1;
    }
    return 0;
}

/* 宿主只在最外层声明子任务身份和状态。脚本 value、模型 text 以及
 * 任意插件正文均不提供成功凭据。一个子任务最多占一个失败名额。 */
static void task_child(task_evidence *report,J *child){
    const char *status=str(child,"status"),*effect=str(child,"effectFailure");
    report->children++;
    if(status&&!strcmp(status,"completed")){
        if(!get(child,"effectFailure"))report->returned++;
        else if(effect&&!strcmp(effect,"file_version_conflict"))report->child_conflicts++;
        else if(effect&&!strcmp(effect,"not_executed"))report->child_unrun++;
        else report->child_errors++;
    }else if(status&&!strcmp(status,"denied"))report->denied++;
    else if(status&&!strcmp(status,"cancelled"))report->cancelled++;
}

static void task_delegates(task_evidence *report,const char *name,J *result){
    if(!strcmp(name,"delegate_agent")){task_child(report,result);return;}
    int workflow=!strcmp(name,"workflow");
    J *rows=workflow?get(result,"childFailures"):result;
    size_t failures=json_object_is_type(rows,json_type_array)?count(rows):0;
    if(workflow){
        /* 原生 Workflow 只列异常项，正常项按宿主实际接纳的 children 计数。 */
        J *children=get(result,"children");
        size_t total=json_object_is_type(children,json_type_array)?count(children):0;
        if(total>failures){
            report->children+=total-failures;
            report->returned+=total-failures;
        }
    }
    for(size_t i=0;i<failures;i++)task_child(report,json_object_array_get_idx(rows,i));
}

static task_evidence task_inspect(turn *t){
    task_evidence report={0};
    J *receipts=get(t->state,"task_receipts");
    if(!receipts){task_plan_check(t,&report);return report;}
    for(size_t i=0;i<count(receipts);i++){
        J *entry=json_object_array_get_idx(receipts,i);
        report.unresolved=!task_success(entry);
        if(report.unresolved){
            if(!strcmp(str(entry,"status"),"rejected")){report.unrun++;report.rejected=1;}
            else if(!strcmp(str(entry,"status"),"unavailable")){report.unrun++;report.unavailable=1;}
            else if(!strcmp(str(entry,"status"),"not_executed"))report.unrun++;
            else report.errors++;
            if(!strcmp(str(entry,"status"),"effect_failed")&&!task_repaired(t,receipts,i)){
                report.effect_failed=1;
                size_t index=task_sequence(entry);
                if(task_write_path_key(str(task_function(t,index),"name"))){
                    const char *value=str(json_object_array_get_idx(t->journal,index),"content");
                    J *result=value?dunlin_json_parse(value,strlen(value)):NULL;
                    const char *error=str(result,"error");
                    if(error&&!strcmp(error,"file_version_conflict"))report.version_conflict=1;
                    json_object_put(result);
                }
            }
            continue;
        }
        report.success++;
        if(strcmp(str(entry,"status"),"effect"))continue;
        report.effects++;
        size_t index=task_sequence(entry);
        const char *name=str(task_function(t,index),"name");
        int delegated=name&&(!strcmp(name,"delegate_parallel")||!strcmp(name,"delegate_agent")||
                              !strcmp(name,"workflow"));
        if(!delegated&&!task_write_path_key(name))continue;
        const char *value=str(json_object_array_get_idx(t->journal,index),"content");
        J *result=value?dunlin_json_parse(value,strlen(value)):NULL;
        if(delegated){
            task_delegates(&report,name,result);
            json_object_put(result);
            continue;
        }
        /* 四个写工具的参数键不同，但执行器成功回执统一使用 path。 */
        const char *path=str(result,"path");
        if(path&&*path&&!strpbrk(path,"\r\n\t")){
            size_t at=strlen(report.paths);
            if(strlen(path)+5<sizeof report.paths-at)
                snprintf(report.paths+at,sizeof report.paths-at,"%s%s",at?"、":" ",path);
        }
        report.writes++;
        json_object_put(result);
    }
    report.unresolved|=report.effect_failed;
    task_plan_check(t,&report);
    return report;
}
static int task_partial(const task_evidence *e){
    return e->children>e->returned||e->effect_failed||e->rejected||(e->unavailable&&e->unresolved);
}

static void task_report(char *text,size_t capacity,const char *labels,size_t done,size_t total,
                        const task_evidence *evidence,const char *blocker){
    int partial=evidence->children>evidence->returned;
    char verification[384];
    if(evidence->dropped){
        snprintf(verification,sizeof verification,"原清单有 %zu 项待办被移除，尚无替代或完成记录。%s%s",
                 evidence->dropped,*evidence->missing?"首项为 ":"",evidence->missing);
        blocker=verification;
    }else if(*evidence->unread){
        snprintf(verification,sizeof verification,"读取 %s 失败，尚无该文件的成功读取回执。",evidence->unread);
        blocker=verification;
    }else if(evidence->check_only)blocker="清单虽已勾选，但缺少操作回执或纯分析确认。";
    // 已经换用其他工具的历史缺失不能掩盖未解决的写入失败，也不能覆盖清单证据。
    if(evidence->unavailable&&evidence->unresolved&&!evidence->effect_failed&&
       !evidence->dropped&&!*evidence->unread&&!evidence->check_only)
        blocker="所需工具不可用，对应操作未执行。";
    if(evidence->rejected)blocker="安全策略已拒绝操作，对应操作未执行。";
    const char *overall=blocker||partial?"任务未完成":evidence->errors||evidence->unrun?
        "清单已收尾，有失败或未执行记录，结果需核对":
        evidence->success?"清单已收尾，已取得工具回执":
        evidence->answer_only?"仅提供分析，未执行外部操作":"清单已收尾，没有工具回执可供核验";
    char plan[160]={0},children[256]={0},effects[320]={0};
    if(total&&(evidence->dropped||*evidence->unread||evidence->check_only))
        snprintf(plan,sizeof plan,"清单标记完成 %zu/%zu，尚未通过核验。",done,total);
    else if(total)snprintf(plan,sizeof plan,"清单标记完成 %zu/%zu，未完成 %zu 项。",done,total,total-done);
    if(evidence->children)snprintf(children,sizeof children,
        "子任务　正常返回 %zu/%zu，拒绝 %zu，取消 %zu，失败或结果未知 %zu。详情见子任务记录。\n",
        evidence->returned,evidence->children,evidence->denied,evidence->cancelled,
        evidence->children-evidence->returned-evidence->denied-evidence->cancelled);
    if(evidence->child_conflicts||evidence->child_unrun||evidence->child_errors)
        snprintf(effects,sizeof effects,
            "子任务已答复但操作未完成　文件版本冲突未写入 %zu 项，未执行 %zu 项，执行失败 %zu 项。\n",
            evidence->child_conflicts,evidence->child_unrun,evidence->child_errors);
    if(evidence->version_conflict)blocker="文件版本冲突，缺少针对该写入的成功回执。";
    /* 先给结论、动作回执和处理方式留足空间。旧的失败记录最多保存 2048 字节，
     * 只在完整条目之间截短清单，不截断多字节字符和用户需要处理的原因。 */
    char tail[2049];
    int used=snprintf(tail,sizeof tail,
        "%s%s"
        "修改记录　直接文件写入 %zu 次%s，其他已返回的变更操作 %zu 次。\n"
        "验证回执　本轮直接调用成功 %zu 次，失败 %zu 次，未执行 %zu 次。%s\n"
        "用户处理　%s\n",
        children,effects,evidence->writes,evidence->paths,
        evidence->effects-evidence->writes,evidence->success,evidence->errors,evidence->unrun,
        blocker?blocker:"",partial?"请核对未完成的子任务，已拒绝的动作不会自动重试。":
        blocker?"请核对阻塞项和已发生的变更，保留已执行结果。":
        evidence->unrun||evidence->errors?"请核对失败及未执行项。":"当前无待决审批。");
    int head=snprintf(text,capacity,"整体状态　%s。%s\n",overall,plan);
    if(head<0||used<0||(size_t)used>=sizeof tail||(size_t)head+(size_t)used>=capacity){
        snprintf(text,capacity,"任务未完成。报告过长，请核对任务清单和工具回执，勿重复执行。");
        return;
    }
    size_t room=capacity-1-(size_t)head-(size_t)used,keep=strlen(labels);
    const char *note="";
    if(keep>room){
        static const char more[]="其余事项详见任务清单。\n";
        keep=room>=sizeof more-1?room-(sizeof more-1):0;
        while(keep&&labels[keep-1]!='\n')keep--;
        if(room>=sizeof more-1)note=more;
    }
    snprintf(text+head,capacity-(size_t)head,"%.*s%s%s",(int)keep,labels,note,tail);
}

static J *task_note(turn *t){
    if(!get(t->state,"todo_stop"))return NULL;
    size_t done,total=task_counts(t,&done,NULL,0);
    task_evidence evidence=task_inspect(t);
    if(evidence.dropped)return read_context_note(t,
        "A pending item disappeared from todo_write without a replacement. Restore it and continue safe work, "
        "or provide an updated plan covering the remaining goal. Do not replay effects or override denials.");
    if(*evidence.unread)return read_context_note(t,
        "A file explicitly requested by the user and tracked in todo_write still has a failed read. "
        "Verify the original file if safe. Another path does not establish success. Respect all denials.");
    if(evidence.check_only)return read_context_note(t,
        "The todo_write checklist changed from pending to completed without any other tool receipts. "
        "If an action was requested, do the safe remaining work now or report the blocker. Never replay effects. "
        "Only if the whole task requires an answer from the conversation alone and no external action, "
        "confirm that by resubmitting the identical completed todo_write checklist once, then give the answer.");
    if(!total)return NULL;
    return read_context_note(t,done<total||evidence.unresolved?
        "The last response stopped with unfinished todo_write items. Continue the next safe step now. "
        "Use committed receipts, never replay effects, respect user changes and all denials. Update todo_write only after verification. "
        "If blocked, state the blocker and remaining work. Do not clear the list to finish.":
        "Summarize completed work, changes, observed verification, unresolved items with reasons, "
        "and any required user decision in the user's language. A checklist alone is not proof.");
}
#endif
