/* 外部操作仍看到一个独占工作区租约。只有同一批已授权任务可以在租约内
 * 共享不同目标，最后一个离开时释放。等待期间不占有数据库事务。 */
#include <CoreFoundation/CoreFoundation.h>
typedef struct pair_access {
    struct pair_access *next;
    CFStringRef key;
    int writing;
} pair_access;
struct dc_project_pair {
    pthread_mutex_t mutex;
    workspace_operation lease;
    workspace_peers peers;
    dev_t device;
    ino_t inode;
    pair_access *queue;
    unsigned running,writers;
    int uncertain;
};

dc_project_pair *dc_project_pair_open(void){
    dc_project_pair *p=calloc(1,sizeof *p);
    if(p&&pthread_mutex_init(&p->mutex,NULL)){free(p);return NULL;}
    if(p)p->peers.gate=-1;
    return p;
}
void dc_project_pair_close(dc_project_pair *p){
    if(!p)return;
    workspace_peers_free(&p->peers);
    workspace_operation_end(&p->lease);
    pthread_mutex_destroy(&p->mutex);
    free(p);
}

static CFStringRef pair_key(files *s,const char *name,J *args,int writing){
    const char *path=NULL;
    if(writing)path=mutation_path(s,str(args,(!strcmp(name,"edit")||!strcmp(name,"write"))?"file_path":"path"));
    else if(!strcmp(name,"read_file"))path=named_read_path(s,str(args,"path"));
    else if(!strcmp(name,"read"))path=named_read_path(s,str(args,"file_path"));
    /* 搜索和目录可能匹配多个目标。读取时引号与参数尾部还可能被还原成另一个文件名。 */
    if(!path_ok(path,0)||(!writing&&(strchr(path,'"')||strstr(path,"&lt;/parameter&gt;"))))return NULL;
    return CFStringCreateWithCString(NULL,path,kCFStringEncodingUTF8);
}

static int pair_conflict(pair_access a,pair_access b){
    if(!a.writing&&!b.writing)return 0;
    if(!a.key||!b.key)return 1;
    /* 仅支持普通文件读写，不含目录创建、移动或删除。 */
    return CFStringCompare(a.key,b.key,kCFCompareCaseInsensitive|kCFCompareNonliteral)==kCFCompareEqualTo;
}

/* 队列中的节点由同步调用栈持有。目录级操作用无键写入占住队头，
 * 不预占工作区锁，避免与本机沙箱执行器内部的工作区快照锁自锁。 */
static ah_status pair_schedule(dc_project_pair *p,files *s,pair_access request,const ah_hooks *hooks,
        unsigned timeout,dc_pair_action action,void *ctx){
    if(!p||!action)return AH_FAILED;
    struct stat st;
    if(s&&(s->temporary||fstat(s->root,&st)))return AH_FAILED;
    uint64_t began=ah_os_now_ms(NULL);
    ah_status status=AH_BUDGET;
    pthread_mutex_lock(&p->mutex);
    pair_access **tail=&p->queue;
    while(*tail)tail=&(*tail)->next;
    *tail=&request;
    pthread_mutex_unlock(&p->mutex);
    for(;;){
        if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user)){status=AH_CANCELLED;break;}
        uint64_t elapsed=ah_os_now_ms(NULL)-began;
        if(timeout&&elapsed>=timeout){status=AH_BUDGET;break;}
        pthread_mutex_lock(&p->mutex);
        if(p->uncertain){
            pthread_mutex_unlock(&p->mutex);
            status=AH_CANCELLED;
            break;
        }
        int blocked=0;
        for(pair_access *a=p->queue;a!=&request;a=a->next){
            if(pair_conflict(request,*a)){blocked=1;break;}
        }
        if(blocked)status=AH_BUDGET;
        else if(!s)status=AH_DONE;
        else if(!p->running){
            status=workspace_operation_begin(s->root,NULL,0,&p->lease);
            if(status==AH_DONE){p->device=st.st_dev;p->inode=st.st_ino;}
        }else status=p->device==st.st_dev&&p->inode==st.st_ino?AH_DONE:AH_FAILED;
        /* 后来的共享注册表锁可能排在别的独占登记之后。共享同一根目录的只读快照，
         * 从首个写入到最后一个结算始终持有原门锁。每个目标仍逐项验证父目录与版本。 */
        if(status==AH_DONE&&s&&request.writing&&!p->writers&&workspace_peers_load(s->root,&p->peers)){
            if(!p->running)workspace_operation_end(&p->lease);
            status=AH_FAILED;
        }
        if(status==AH_DONE){
            if(s){
                p->running++;
                if(request.writing){p->writers++;s->paired_peers=&p->peers;}
            }
            pthread_mutex_unlock(&p->mutex);
            if(s)s->paired_lease=1;
            if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))status=AH_CANCELLED;
            else status=action(ctx,timeout?timeout-(unsigned)elapsed:0);
            if(s){
                s->paired_lease=0;
                pthread_mutex_lock(&p->mutex);
                s->paired_peers=NULL;
                if(request.writing&&!--p->writers)workspace_peers_free(&p->peers);
                if(!--p->running)workspace_operation_end(&p->lease);
                pthread_mutex_unlock(&p->mutex);
            }
            break;
        }
        pthread_mutex_unlock(&p->mutex);
        if(status!=AH_BUDGET||!timeout)break;
        nanosleep(&(struct timespec){.tv_nsec=2000000},NULL);
    }
    pthread_mutex_lock(&p->mutex);
    /* 无法判定命令或插件的实际影响时，与其冲突的等待者必须在撤下队头之前停止。
     * 失败但已经结算的动作仍释放队列，不连带取消其他分支。 */
    if(!s&&status==AH_UNKNOWN)p->uncertain=1;
    pair_access **at=&p->queue;
    while(*at!=&request)at=&(*at)->next;
    *at=request.next;
    pthread_mutex_unlock(&p->mutex);
    return status;
}

ah_status dc_project_pair_exclusive(dc_project_pair *p,const ah_hooks *hooks,unsigned timeout,
        dc_pair_action action,void *ctx){
    return pair_schedule(p,NULL,(pair_access){.writing=1},hooks,timeout,action,ctx);
}

typedef struct {
    const ah_tool_service *base;
    const char *name;
    J *args;
    const ah_hooks *hooks;
    size_t cap;
    char **out;
} pair_file;
static ah_status pair_dispatch_file(void *raw,unsigned timeout){
    pair_file *f=raw;
    return f->base->call(f->base->ctx,f->name,f->args,f->hooks,f->cap,timeout,f->out);
}

ah_status dc_project_pair_call(dc_project_pair *p,const ah_tool_service *base,const char *name,
        J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
    if(!out)return AH_INVALID_ARGUMENTS;
    *out=NULL;
    if(!p||!base||!base->ctx||!base->call||!name||!args)return AH_FAILED;
    files *s=base->ctx;
    int writing=!strcmp(name,"write_file")||!strcmp(name,"patch_file")||
                !strcmp(name,"write")||!strcmp(name,"edit");
    if(!writing&&strcmp(name,"read")&&strcmp(name,"read_file")&&strcmp(name,"list_files")&&
       strcmp(name,"glob")&&strcmp(name,"grep"))return AH_DENIED;
    pair_access request={.key=pair_key(s,name,args,writing),.writing=writing};
    pair_file file={base,name,args,hooks,cap,out};
    ah_status status=pair_schedule(p,s,request,hooks,timeout,pair_dispatch_file,&file);
    if(request.key)CFRelease(request.key);
    return status;
}

/* 只从平台已经验证并规范化的参数表中取单个文件。命令文本本身不作为
 * 授权或调度依据。复合命令、目录及项目外观察需与所有写入互斥。 */
static CFStringRef pair_observation_key(files *s,J *plan){
    if(!plan||json_object_array_length(plan)!=1||!s->bound_read_path)return NULL;
    J *words=json_object_array_get_idx(plan,0);
    size_t count=json_object_array_length(words);
    if((count!=2&&(count!=3||strcmp(probe_arg(words,1),"--")))||
        strcmp(probe_arg(words,0),"/bin/cat"))return NULL;
    const char *path=probe_arg(words,count-1);
    size_t root=strlen(s->bound_read_path);
    if(strncmp(path,s->bound_read_path,root)||path[root]!='/'||!path_ok(path+root+1,0))return NULL;
    return CFStringCreateWithCString(NULL,path+root+1,kCFStringEncodingUTF8);
}

ah_status dc_project_pair_shell(dc_project_pair *p,const ah_tool_service *base,J *args,
        const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
    if(!out)return AH_INVALID_ARGUMENTS;
    *out=NULL;
    if(!p||!base||!base->ctx||base->schema!=schema||!base->call||!args)return AH_FAILED;
    files *s=base->ctx;
    if(s->temporary||s->paired_lease||s->paired_plan||dc_remote_ssh_request("shell",args)!=0)return AH_DENIED;
    char err[PROJECT_TOOL_ERROR_BYTES];
    int approval=0,effect=0;
    ah_status checked=check_arguments(s,"shell",args,&approval,&effect,err,sizeof err);
    if(checked!=AH_DONE)return result(out,checked,err);
    /* 待审批动作仅能经已批准的效果路由。免审批的真实进程仍由签名执行器
     * 在 execute_shell 中独占调度，禁止此处降级到普通进程。 */
    if(approval)return AH_DENIED;
    if(effect){
        if(s->isolated_commands!=2||!s->command_runner)return AH_DENIED;
        return s->command_runner(s->command_context,"shell",args,hooks,cap,timeout,out);
    }
    J *plan=workspace_readonly_plan(s,"shell",args);
    pair_access request={.key=pair_observation_key(s,plan)};
    pair_file file={base,"shell",args,hooks,cap,out};
    s->paired_plan=plan;
    ah_status status=pair_schedule(p,s,request,hooks,timeout,pair_dispatch_file,&file);
    s->paired_plan=NULL;
    json_object_put(plan);
    if(request.key)CFRelease(request.key);
    return status;
}
