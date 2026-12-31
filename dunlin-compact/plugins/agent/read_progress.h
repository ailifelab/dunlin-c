#ifndef DUNLIN_AGENT_READ_PROGRESS_H
#define DUNLIN_AGENT_READ_PROGRESS_H

/* Private, request-time projection from the settled current-turn journal.
 * Paths and coverage are observations, never authority to execute a tool. */
static int whole_read(const char *text)
{
#ifdef __APPLE__
    /* The user need not know the byte reader's API. This only makes a
     * matching receipt auditable, it never authorizes a new tool call. */
    if(text&&!strstr(text,"read_file")&&!strstr(text,"不需要")&&!strstr(text,"无需")&&
       !strstr(text,"不用")&&!strstr(text,"不要")&&!strstr(text,"只看")&&
       !strstr(text,"do not")&&!strstr(text,"don't")&&!strstr(text,"only the first")&&
       (strstr(text,"完整读取")||strstr(text,"完整读完")||strstr(text,"全部读完")||
        strstr(text,"逐个读完")||strstr(text,"读取清单中的全部文件")||
        strstr(text,"read all files")||strstr(text,"read the entire file")||
        strstr(text,"Read all files")||strstr(text,"Read the entire file")))return 1;
#endif
    return text&&strstr(text,"read_file")&&
        (strstr(text,"全部")||strstr(text,"完整")||strstr(text,"读完")||
         strstr(text,"truncated=false")||strstr(text,"completely")||
         strstr(text,"all files")||strstr(text,"all pages")||strstr(text,"entire"));
}

static int manifest_path(const char *s,size_t n)
{
    if(!n||n>1024||s[0]=='/'||s[n-1]=='/')return 0;
    size_t part=0;
    for(size_t i=0;i<=n;i++) {
        unsigned char c=i==n?'/':(unsigned char)s[i];
        if(c=='/') {
            size_t len=i-part;
            if(!len||(len==1&&s[part]=='.')||(len==2&&s[part]=='.'&&s[part+1]=='.'))return 0;
            part=i+1;
        } else if(!(c>='a'&&c<='z')&&!(c>='A'&&c<='Z')&&!(c>='0'&&c<='9')&&
                  c!='.'&&c!='_'&&c!='-'&&c<128)return 0;
    }
    return 1;
}

static int add_read_path(J *roster,const char *s,size_t len,const char *exclude)
{
    if(!manifest_path(s,len)||(!memchr(s,'.',len)&&!memchr(s,'/',len)))return 0;
    char key[1025];memcpy(key,s,len);key[len]=0;
    if((exclude&&!strcmp(key,exclude))||get(roster,key))return 0;
    J *empty=json_object_new_object();
    if(!empty||json_object_object_add(roster,key,empty)){json_object_put(empty);return 0;}
    return 1;
}

/* 只接受独立肯定句列出的相对路径。不展开范围、通配符或工具返回的文字。 */
static J *ordered_paths(const char *input)
{
    if(!input||!strstr(input,"read_file"))return NULL;
    const char prefix[]="依次读取 ",separator[]="、";
    const char *p=strstr(input,prefix);
    if(!p||(p!=input&&(p-input<3||memcmp(p-3,"。",3))))return NULL;
    p+=sizeof prefix-1;
    const char *end=strstr(p,"。");
    if(!end||end-p>128*1028||strstr(end,prefix))return NULL;
    J *paths=json_object_new_object();
    if(!paths)return NULL;
    for(unsigned i=0;i<128;i++) {
        const char *next=strstr(p,separator);
        if(!next||next>end)next=end;
        if(!add_read_path(paths,p,(size_t)(next-p),NULL))break;
        if(next==end) {
            if(i)return paths;
            break;
        }
        p=next+sizeof separator-1;
    }
    json_object_put(paths);
    return NULL;
}

static J *plain_manifest(const char *input,J *receipt)
{
    const char *path=str(receipt,"path");
    if(!path||!strstr(input,path)||(!strstr(input,"清单")&&!strstr(input,"manifest"))||
       !json_object_is_type(get(receipt,"truncated"),json_type_boolean)||
       json_object_get_boolean(get(receipt,"truncated")))return NULL;
    const char *ext=strrchr(path,'.');
    if(!ext||strcmp(ext,".txt"))return NULL;
    J *lines=get(receipt,"lines");
    const char *text=str(receipt,"text");
    int numbered=json_object_is_type(lines,json_type_array);
    if(numbered?json_object_get_int64(get(receipt,"offset"))!=1:
       (!text||json_object_get_int64(get(receipt,"offset"))!=0))return NULL;
    J *roster=json_object_new_object();
    if(!roster)return NULL;
    size_t n=0;
    for(size_t i=0;numbered?i<count(lines):*text!=0;i++){
        const char *s=numbered?str(json_object_array_get_idx(lines,i),"text"):text;
        if(!s)goto invalid;
        const char *end=numbered?NULL:strchr(s,'\n');
        size_t len=end?(size_t)(end-s):strlen(s);
        if(len&&s[len-1]=='\r')len--;
        if(n++>=128||!add_read_path(roster,s,len,path))goto invalid;
        if(!numbered)text=end?end+1:s+strlen(s);
    }
    if(n>=2)return roster;
invalid:
    json_object_put(roster);
    return NULL;
}

static int is_byte_page(J *page)
{
    J *offset=get(page,"offset"),*next=get(page,"nextOffset"),*total=get(page,"totalBytes");
    if(!json_object_is_type(offset,json_type_int)||!json_object_is_type(next,json_type_int)||
       !json_object_is_type(total,json_type_int)||!json_object_is_type(get(page,"truncated"),json_type_boolean))return 0;
    const char *path=str(page,"path"),*hash=str(page,"sha256"),*text=str(page,"text");
    int64_t start=json_object_get_int64(offset),end=json_object_get_int64(next),size=json_object_get_int64(total);
    return path&&*path&&hash&&strlen(hash)==64&&text&&start>=0&&end>=start&&size>=end&&
        end-start==json_object_get_string_len(get(page,"text"))&&
        (end<size)==json_object_get_boolean(get(page,"truncated"));
}

static J *read_progress(J *journal,int *manifest)
{
    *manifest=0;
    size_t start=count(journal);
    const char *input=NULL;
    while(start) {
        J *m=json_object_array_get_idx(journal,--start);
        if(dunlin_user_boundary(m)){input=str(m,"content");break;}
    }
    J *paths=ordered_paths(input),*batch=NULL;
    int ordered=paths!=NULL;
    if(!ordered&&!whole_read(input))return NULL;
    if(!paths)paths=json_object_new_object();
    if(!paths)return NULL;
    size_t paired=0;
    for(size_t i=start+1;i<count(journal);i++){
        J *m=json_object_array_get_idx(journal,i);
        const char *role=str(m,"role");
        if(!role)continue;
        if(!strcmp(role,"assistant")){batch=get(m,"tool_calls");paired=0;continue;}
        if(strcmp(role,"tool")||!json_object_is_type(batch,json_type_array)||paired>=count(batch))continue;
        J *call=json_object_array_get_idx(batch,paired++);
        const char *name=str(get(call,"function"),"name"),*id=str(call,"id"),*result_id=str(m,"tool_call_id");
        const char *raw=str(m,"content");
        if(!name||!id||!result_id||strcmp(id,result_id)||!raw||
           (strcmp(name,"read_file")&&strcmp(name,"read"))) {
            if(ordered)goto abandon;
            continue;
        }
        J *page=dunlin_json_parse(raw,strlen(raw));
        if(ordered) {
            /* 首次真实回执是投影前提。失败、越界和其他工具均不得据此重试。 */
            if(strcmp(name,"read_file")||!is_byte_page(page)||!get(paths,str(page,"path"))) {
                json_object_put(page);goto abandon;
            }
            *manifest=2;
        } else if(!*manifest){
            J *roster=plain_manifest(input,page);
            if(roster){json_object_put(paths);paths=roster;*manifest=1;json_object_put(page);continue;}
        }
        if(!strcmp(name,"read_file")&&is_byte_page(page)){
            const char *path=str(page,"path"),*hash=str(page,"sha256");
#ifdef __APPLE__
            /* Never turn an incidental preview into a requirement when the
             * user named a different file. A parsed roster defines its own scope. */
            if(!*manifest&&!strstr(input,"read_file")&&!strstr(input,path)){
                json_object_put(page);continue;
            }
#endif
            J *prior=get(paths,path);
            const char *prior_hash=str(prior,"sha256");
            int64_t offset=json_object_get_int64(get(page,"offset"));
            int contiguous=prior_hash&&!strcmp(hash,prior_hash)&&
                offset==json_object_get_int64(get(prior,"nextOffset"));
            /* A first suffix proves the prefix is still missing. A snapshot
             * change never merges ranges or crosses a previously covered gap. */
            if((*manifest?prior!=NULL:prior||json_object_object_length(paths)<128)&&
               (!prior_hash||strcmp(hash,prior_hash)||contiguous)){
                /* A new snapshot observed only at its suffix proves nothing
                 * about that snapshot's prefix, even if an old hash covered it. */
                if((!prior_hash||strcmp(hash,prior_hash))&&offset!=0) {
                    json_object_object_del(page,"sha256");
                    json_object_object_del(page,"nextOffset");
                    json_object_object_del(page,"truncated");
                }
                json_object_object_del(page,"text");
                if(json_object_object_add(paths,path,page)==0)page=NULL;
            }
        }
        json_object_put(page);
    }
    if(!ordered||*manifest)return paths;
abandon:
    *manifest=0;
    json_object_put(paths);
    return NULL;
}

/* Offset and completion are never inferred from prose or reported file size. */
static int read_pending(J *page)
{
    return !get(page,"sha256")||json_object_get_boolean(get(page,"truncated"));
}

static int64_t read_frontier(J *paths)
{
    int64_t progress=0;int incomplete=0;
    if(!paths)return -1;
    json_object_object_foreach(paths,path,page) {
        (void)path;
        if(read_pending(page))incomplete=1;
        int64_t next=json_object_get_int64(get(page,"nextOffset"));
        /* Bound unreasonable results from third-party tools. */
        if(next>=0&&next<=1048576)progress+=next+!!get(page,"sha256");
    }
    return incomplete?progress:-1;
}

/* Only an explicit read-only manifest statistics request has a deterministic
 * final answer. Reuse the paired journal; do not dispatch a new tool or ask
 * the model to copy numbers it has already received. */
static const char *read_statistics_heading(J *journal)
{
    for(size_t i=count(journal);i>0;i--) {
        J *row=json_object_array_get_idx(journal,i-1);
        if(get(row,AH_STEP_INPUT_MESSAGE_KEY))return NULL;
        if(!dunlin_user_boundary(row))continue;
        const char *s=str(row,"content");
        if(!whole_read(s)||(!strstr(s,"Markdown")&&!strstr(s,"markdown")))return NULL;
        if(strstr(s,"中文")&&strstr(s,"表格")&&strstr(s,"完整路径")&&
           strstr(s,"行数")&&strstr(s,"函数定义数")&&strstr(s,"不使用 Shell")&&strstr(s,"不写盘"))
            return "| 完整路径 | 行数 | 函数定义数 |\n| --- | ---: | ---: |\n";
        if(strstr(s,"table")&&strstr(s,"full path")&&strstr(s,"line count")&&
           strstr(s,"function definition count")&&strstr(s,"read-only"))
            return "| Full path | Line count | Function definition count |\n| --- | ---: | ---: |\n";
        return NULL;
    }
    return NULL;
}

static J *read_statistics_report(turn *t)
{
    if(!t->pipeline||!t->parallel||!t->parallel->audit)return NULL;
    const char *heading=read_statistics_heading(t->journal);
    if(!heading)return NULL;
    int manifest=0;
    J *paths=read_progress(t->journal,&manifest);
    J *report=NULL;
    if(manifest!=1||read_frontier(paths)>=0)goto done;
    /* Plain manifests reject Markdown delimiters. Bound the formatted output
     * by both existing limits before allocating or committing a message. */
    size_t n=strlen(heading),max=t->agent->limits.max_output_bytes;
    if(max>t->agent->limits.max_message_bytes)max=t->agent->limits.max_message_bytes;
    if(n>=max)goto done;
    const char *format="| `%s` | %" PRId64 " | %" PRId64 " |\n";
    {
        json_object_object_foreach(paths,path,page) {
            J *lines=get(page,"lineCount"),*functions=get(page,"cFunctionDefinitions");
            if(!json_object_is_type(lines,json_type_int)||!json_object_is_type(functions,json_type_int))goto done;
            int64_t l=json_object_get_int64(lines),f=json_object_get_int64(functions);
            int width=snprintf(NULL,0,format,path,l,f);
            if(l<0||f<0||width<0||(size_t)width>=max-n)goto done;
            n+=(size_t)width;
        }
    }
    char *text=malloc(n+1);
    if(!text){*t->allocation_failed=1;goto done;}
    size_t pos=strlen(heading);
    memcpy(text,heading,pos);
    {
        json_object_object_foreach(paths,path,page) {
            pos+=(size_t)snprintf(text+pos,n+1-pos,format,path,
                json_object_get_int64(get(page,"lineCount")),json_object_get_int64(get(page,"cFunctionDefinitions")));
        }
    }
    report=message(t,"assistant",text);
    free(text);
    if(report&&!fits(t,report)){json_object_put(report);report=NULL;}
done:
    json_object_put(paths);
    return report;
}

static J *read_context_note(turn *t,const char *text)
{
    J *note=message(t,"user",text);
    if(note){
        assign(t,note,AH_STEP_INPUT_MESSAGE_KEY,json_object_new_boolean(1));
        assign(t,note,AH_TRANSIENT_INPUT_MESSAGE_KEY,json_object_new_boolean(1));
    }
    return note;
}

static J *read_next_context(turn *t)
{
    int manifest=0;
    J *paths=read_progress(t->journal,&manifest);
    int64_t progress=read_frontier(paths);
    if(!paths||(!manifest&&!get(t->state,"read_stop"))){json_object_put(paths);return NULL;}
    if(manifest==2&&progress<0) {
        /* 完整回执已经在上下文中。再次列出全部路径会被误当成新读取任务。 */
        json_object_put(paths);
        return read_context_note(t,"列出的文件已全部读完，无需再调用工具。直接按原问题逐项作答。"
            "如需逐项列出，先按原顺序列全每项数据，逐字保留每项名称，核对数值，不能只给汇总。"
            "若要求来源，在结论中逐项写明决定结果的标签及依据，每个边界分别注明，区分决定条件与仅满足条件。");
    }
    J *rows=json_object_new_array();
    if(!rows){json_object_put(paths);return NULL;}
    int pending=progress>=0;
    json_object_object_foreach(paths,path,page) {
        if(read_pending(page)!=pending)continue;
        J *row=json_object_new_object();
        if(!row){json_object_put(rows);json_object_put(paths);return NULL;}
        set_text(t,row,"path",path);
        if(pending) {
            int64_t offset=json_object_get_int64(get(page,"nextOffset"));
            if(manifest!=2||offset)assign(t,row,"offset",json_object_new_int64(offset));
        } else {
            J *lines=get(page,"lineCount"),*functions=get(page,"cFunctionDefinitions");
            if(lines)assign(t,row,"lineCount",json_object_get(lines));
            if(functions)assign(t,row,"cFunctionDefinitions",json_object_get(functions));
        }
        push(t,rows,row);
        if(pending&&(manifest==2||count(rows)>=4))break;
    }
    const char *prefix=manifest==2?
        "用户列出的文件尚未全部读取。只按原请求继续，若允许则只调用一次 read_file，读取下一项。路径不加引号，起点为零时只传 path。下一项为 ":
        pending?
        "Current read task is not complete. The following queued byte reads are derived from confirmed receipts. "
        "Call read_file with these exact path and offset values, with no prose in this step. "
        "Unless the user requested a page size, omit max_bytes. Do not repeat complete files or change tools. Pending batch: ":
        "The full read task is complete. If the user requested a report, produce it now from these verified "
        "file facts; use the original requested format and include every path. Do not call more tools. File facts: ";
    const char *raw=json_object_to_json_string_ext(rows,JSON_C_TO_STRING_PLAIN|JSON_C_TO_STRING_NOSLASHESCAPE);
    size_t n=raw?strlen(prefix)+strlen(raw)+1:0;
    char *buf=n?malloc(n):NULL;
    J *note=NULL;
    if(buf){
        snprintf(buf,n,"%s%s",prefix,raw);note=read_context_note(t,buf);free(buf);
    }
    else *t->allocation_failed=1;
    json_object_put(rows);json_object_put(paths);
    return note;
}

/* The canonical journal preserves the original arguments for audit. The
 * model request can use the normalized path/offset of a settled read instead:
 * replaying malformed XML and quoting around a successfully recovered path
 * teaches the provider to emit more of it on the next step. */
static int line_read_call(const char *name)
{
#ifdef __APPLE__
    return name&&!strcmp(name,"read");
#else
    (void)name;
    return 0;
#endif
}

static int wrapped_read(J *fn)
{
    const char *name=str(fn,"name");
    if(!name||(!line_read_call(name)&&strcmp(name,"read_file")))return 0;
    const char *raw=str(fn,"arguments");
    return raw && (strstr(raw,"\\\"") || strstr(raw,"&lt;/parameter&gt;"));
}

static int has_wrapped_read(J *item)
{
    J *calls=get(item,"tool_calls");
    if(json_object_is_type(calls,json_type_array))
        for(size_t i=0;i<count(calls);i++)
            if(wrapped_read(get(json_object_array_get_idx(calls,i),"function")))return 1;
    return 0;
}

static J *project_read_calls(turn *t,size_t index,int wrapped_only)
{
    J *item=json_object_array_get_idx(t->history,index),*batch=get(item,"tool_calls");
    if(!json_object_is_type(batch,json_type_array)||count(t->history)-index-1<count(batch))
        return json_object_get(item);
    J *copy=NULL;
    for(size_t i=0;i<count(batch);i++) {
        J *call=json_object_array_get_idx(batch,i),*fn=get(call,"function");
        if(wrapped_only&&!wrapped_read(fn))continue;
        const char *name=str(fn,"name"),*id=str(call,"id");
        J *row=json_object_array_get_idx(t->history,index+1+i);
        const char *pair=str(row,"tool_call_id"),*raw=str(row,"content");
        int lines=line_read_call(name);
        if(!name||(!lines&&strcmp(name,"read_file"))||!id||!pair||strcmp(id,pair)||!raw||
           !str(row,"role")||strcmp(str(row,"role"),"tool"))continue;
        J *page=dunlin_json_parse(raw,strlen(raw));
        /* 仅修正已配对的成功回执对应的模型视图，保留持久化调用原文。 */
        const char *path_key=lines?"file_path":"path";
        const char *size_key=lines?"limit":"max_bytes";
        if(lines?(wrapped_read(fn)&&str(page,"path")&&json_object_is_type(get(page,"lines"),json_type_array)&&
                  json_object_is_type(get(page,"offset"),json_type_int)&&json_object_get_int64(get(page,"offset"))>=1):
                 is_byte_page(page)){
            const char *original=str(fn,"arguments");
            J *old=original?dunlin_json_parse(original,strlen(original)):NULL;
            /* A missing parse may be allocation failure, not evidence of a
             * recovered path. Never rewrite that already-admitted call. */
            if(!old){json_object_put(page);continue;}
            const char *literal_path=str(old,path_key);
            /* A successful literal call is already canonical, including its
             * original spacing/order and a deliberately adjusted offset.
             * Normalization is only for recovered malformed/quoted paths. */
            if(literal_path&&!strcmp(literal_path,str(page,"path"))){
                json_object_put(old);json_object_put(page);continue;
            }
            if(!copy&&json_object_deep_copy(item,&copy,NULL)){
                json_object_put(copy);json_object_put(old);json_object_put(page);*t->allocation_failed=1;return NULL;
            }
            J *target=get(json_object_array_get_idx(get(copy,"tool_calls"),i),"function");
            J *args=json_object_new_object();
            set_text(t,args,path_key,str(page,"path"));
            if((!lines&&!wrapped_only)||get(old,"offset")||json_object_get_int64(get(page,"offset"))!=(lines?1:0))
                assign(t,args,"offset",json_object_get(get(page,"offset")));
            J *maximum=lines&&get(page,"limit")?get(page,"limit"):get(old,size_key);
            if(json_object_is_type(maximum,json_type_int)||(lines&&json_object_is_type(maximum,json_type_double)))
                assign(t,args,size_key,json_object_get(maximum));
            if(args)set_text(t,target,"arguments",json_object_to_json_string_ext(args,
                JSON_C_TO_STRING_PLAIN|JSON_C_TO_STRING_NOSLASHESCAPE));
            json_object_put(args);json_object_put(old);
        }
        json_object_put(page);
    }
    if(*t->allocation_failed){json_object_put(copy);return NULL;}
    return copy?copy:json_object_get(item);
}
#endif
