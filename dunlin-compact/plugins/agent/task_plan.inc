/* 仅检查当前目标的已提交清单。名称按完整标签比对，新增条目可替代旧计划；
 * 移除已完成项不算遗失，重交删减后的快照不能自行消除遗失。 */
static size_t task_dropped(J *previous,J *next,task_evidence *report){
    report->missing[0]=0;
    if(!previous)return 0;
    json_object_object_foreach(next,label,value){
        (void)value;
        if(!get(previous,label))return 0;
    }
    size_t dropped=0;
    json_object_object_foreach(previous,prior,done){
        if(json_object_get_boolean(done)||get(next,prior))continue;
        if(!dropped&&strlen(prior)<sizeof report->missing&&!strpbrk(prior,"\r\n\t"))
            snprintf(report->missing,sizeof report->missing,"%s",prior);
        dropped++;
    }
    return dropped;
}

static J *task_plan_labels(turn *t,const char *result,int *pending){
    J *receipt=result?dunlin_json_parse(result,strlen(result)):NULL;
    J *rows=get(receipt,"todos"),*labels=NULL;
    if(json_object_is_type(rows,json_type_array)&&json_object_is_type(get(receipt,"counts"),json_type_object)){
        labels=json_object_new_object();
        if(!labels)*t->allocation_failed=1;
        for(size_t i=0;labels&&i<count(rows);i++){
            J *row=json_object_array_get_idx(rows,i);
            const char *label=str(row,"content"),*status=str(row,"status");
            if(!label||!status){json_object_put(labels);labels=NULL;break;}
            int done=!strcmp(status,"completed");
            if(!done)*pending=1;
            assign(t,labels,label,json_object_new_boolean(done));
        }
    }
    json_object_put(receipt);
    return labels;
}

/* 分隔符必须是完整字符。不能按单个 UTF-8 字节或任意汉字切分中文文件名。 */
static int task_literal_boundary(const char *text,const char *at,int left){
    const char *edges=" \t\n\r`'\"()[]{}<>,;:";
    if(left?at==text:!*at)return 1;
    if(strchr(edges,left?at[-1]:*at))return 1;
    static const char *const marks[]={"，","。","、","！","？","：","；","（","）","【","】",
                                      "《","》","“","”","‘","’","「","」","『","』","　"};
    for(size_t i=0;i<sizeof marks/sizeof *marks;i++){
        size_t width=strlen(marks[i]);
        if(left&&(size_t)(at-text)<width)continue;
        if(!strncmp(left?at-width:at,marks[i],width))return 1;
    }
    return 0;
}

/* 路径只能来自实际 read_file/read 的结构化参数。它必须在用户目标和清单中
 * 同时作为完整字面量出现，不能由文件扩展名、模型结论或命令正文猜测。 */
static int task_has_literal(const char *text,const char *path){
    if(!text||!path||!*path)return 0;
    size_t n=strlen(path);
    for(const char *p=text;(p=strstr(p,path));p+=n){
        if(task_literal_boundary(text,p,1)&&task_literal_boundary(text,p+n,0))return 1;
    }
    return 0;
}

/* path 借用返回对象，严格按调用的工具契约取值。 */
static J *task_read_args(turn *t,J *entry,const char **path){
    *path=NULL;
    J *fn=task_function(t,task_sequence(entry));
    const char *name=str(fn,"name"),*args=str(fn,"arguments");
    if(!name||!args||(strcmp(name,"read")&&strcmp(name,"read_file")))return NULL;
    J *parsed=dunlin_json_parse(args,strlen(args));
    *path=str(parsed,!strcmp(name,"read")?"file_path":"path");
    return parsed;
}
static void task_unread_goal(turn *t,task_evidence *report,const char *goal,J *labels){
    J *receipts=get(t->state,"task_receipts");
    if(!goal||!labels||!receipts||!report->errors)return;
    for(size_t i=0;i<count(receipts);i++){
        J *entry=json_object_array_get_idx(receipts,i);
        if(strcmp(str(entry,"status"),"failed"))continue;
        const char *path;
        J *args=task_read_args(t,entry,&path);
        int tracked=0;
        if(path&&strlen(path)<sizeof report->unread&&!strpbrk(path,"\r\n\t")&&task_has_literal(goal,path)){
            json_object_object_foreach(labels,label,value){
                (void)value;
                if(task_has_literal(label,path)){tracked=1;break;}
            }
        }
        for(size_t j=i+1;tracked&&j<count(receipts);j++){
            J *later=json_object_array_get_idx(receipts,j);
            if(!task_success(later))continue;
            const char *other;
            J *read=task_read_args(t,later,&other);
            if(other&&!strcmp(path,other))tracked=0;
            json_object_put(read);
        }
        if(tracked)snprintf(report->unread,sizeof report->unread,"%s",path);
        json_object_put(args);
        if(tracked)return;
    }
}

static void task_plan_check(turn *t,task_evidence *report){
    if(!task_enabled(t))return;
    size_t first=count(t->journal);
    const char *goal=NULL;
    while(first){
        J *m=json_object_array_get_idx(t->journal,first-1);
        if(str(m,"role")&&!strcmp(str(m,"role"),"user")&&!get(m,AH_TOOL_CONTEXT_MESSAGE_KEY)){
            goal=str(m,"content");
            break;
        }
        first--;
    }
    J *anchor=NULL;
    const char *before=NULL,*latest=NULL;
    size_t frontier=(size_t)json_object_get_int64(get(t->state,"todo_frontier"));
    int ever_pending=0,pending=0,after=0;
    for(size_t i=first;i<count(t->journal);i++){
        J *m=json_object_array_get_idx(t->journal,i);
        if(!str(m,"role")||strcmp(str(m,"role"),"tool"))continue;
        const char *name=str(task_function(t,i),"name");
        if(!name||strcmp(name,"todo_write"))continue;
        const char *result=str(m,"content");
        int open=0;
        J *labels=task_plan_labels(t,result,&open);
        if(!labels)continue;
        pending=open;
        ever_pending|=open;
        latest=result;
        if(i<frontier)before=result;
        else after=1;
        report->dropped=task_dropped(anchor,labels,report);
        if(report->dropped)json_object_put(labels);
        else{json_object_put(anchor);anchor=labels;}
    }
    task_unread_goal(t,report,goal,anchor);
    if(ever_pending&&!pending&&!report->dropped&&!report->success&&!report->errors&&!report->unrun){
        /* 复核后原样确认完整快照，只说明这是纯分析，不签发授权、不证明外部成功。 */
        report->answer_only=frontier&&after&&before&&latest&&!strcmp(before,latest);
        report->check_only=!report->answer_only;
    }
    json_object_put(anchor);
}
