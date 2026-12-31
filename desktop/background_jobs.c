#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1
#endif
#define _POSIX_C_SOURCE 200809L
#include "background_jobs.h"
#include "agents.h"
#include "dunlin/compact/json.h"
#include "dunlin/content_hash.h"
#include "dunlin/process_jobs_workspace.h"
#ifdef __APPLE__
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct json_object J;
#ifdef __APPLE__
typedef dl_job_info_v2 background_job_info;
#define background_job_status dl_process_job_status_v2
#define background_job_cancel dl_process_job_cancel_v2
#define background_job_output dl_process_job_output_v2
#else
typedef dl_job_info background_job_info;
#define background_job_status dl_process_job_status
#define background_job_cancel dl_process_job_cancel
#define background_job_output dl_process_job_output
#endif
#ifdef __APPLE__
static const char workspace_backend_unavailable[]=
    "macOS background command execution is unavailable";
#endif
struct dc_background_jobs {
    sqlite3 *db;
    dl_process_jobs *jobs;
    atomic_uint refs;
};

#ifdef __APPLE__
/* Product directory selection belongs in the host, never the component. */
static int output_directory(const char *database_path)
{
    char *parent=strdup(database_path);
    if(!parent)return -1;
    char *slash=strrchr(parent,'/');
    if(slash){if(slash==parent)slash[1]=0;else *slash=0;}
    else {free(parent);parent=strdup(".");if(!parent)return -1;}
    int root=open(parent,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    free(parent);
    if(root<0)return -1;
    int dir=-1;
    if(!mkdirat(root,"Job Output",0700)||errno==EEXIST)
        dir=openat(root,"Job Output",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    close(root);
    return dir;
}

void dc_background_jobs_collect(struct dc_background_jobs *p)
{
    if(!p)return;
    unsigned removed=0;
    dl_job_status status=dl_process_jobs_collect(p->jobs,&removed);
    if(removed||status!=DL_JOB_OK)
        fprintf(stderr,"Dunlin job log cleanup: removed=%u status=%d\n",removed,status);
}
#endif

struct dc_background_jobs *dc_background_jobs_open(const char *path)
{
    struct dc_background_jobs *p=calloc(1,sizeof *p);
    if(!p)return NULL;
    atomic_init(&p->refs,1);
    if(sqlite3_open_v2(path,&p->db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_NOFOLLOW,NULL)!=SQLITE_OK)
        goto failure;
    sqlite3_busy_timeout(p->db,3000);
    if(sqlite3_exec(p->db,"PRAGMA synchronous=FULL",NULL,NULL,NULL)!=SQLITE_OK)
        goto failure;
#ifdef __APPLE__
    int directory=output_directory(path);
    unsigned removed=0;
    if(directory<0)goto failure;
    p->jobs=dl_process_jobs_open_spooled(p->db,8,512,directory,DL_JOB_SPOOL_LIMIT_BYTES,&removed);
    close(directory);
    if(removed)fprintf(stderr,"Dunlin job log startup cleanup: removed=%u\n",removed);
#else
    p->jobs=dl_process_jobs_open(p->db,8,512,65536);
#endif
    if(!p->jobs||dl_process_jobs_recover(p->jobs)!=DL_JOB_OK||
       sqlite3_exec(p->db,
           "CREATE TRIGGER IF NOT EXISTS process_jobs_chat_admission "
           "BEFORE INSERT ON process_jobs WHEN NOT EXISTS(SELECT 1 FROM chats WHERE id=NEW.scope) "
           "BEGIN SELECT RAISE(ABORT,'background job chat unavailable'); END",
           NULL,NULL,NULL)!=SQLITE_OK)
        goto failure;
    return p;
failure:
    dc_background_jobs_close(p);
    return NULL;
}

struct dc_background_jobs *dc_background_jobs_retain(struct dc_background_jobs *p)
{
    if(p)atomic_fetch_add(&p->refs,1);
    return p;
}

void dc_background_jobs_close(struct dc_background_jobs *p)
{
    if(!p||atomic_fetch_sub(&p->refs,1)!=1)return;
    if(p->jobs)dl_process_jobs_close(p->jobs);
    sqlite3_close(p->db);
    free(p);
}

static sqlite3_stmt *statement(sqlite3 *db,const char *sql)
{
    sqlite3_stmt *q=NULL;
    sqlite3_prepare_v2(db,sql,-1,&q,NULL);
    return q;
}

static void bind_text(sqlite3_stmt *q,int column,const char *value)
{
    sqlite3_bind_text(q,column,value,-1,SQLITE_TRANSIENT);
}

int dc_background_jobs_drop_chat(dc_store *s,const char *chat)
{
    sqlite3_stmt *q=statement(s->db,"SELECT 1 FROM process_jobs WHERE scope=? AND state=? LIMIT 1");
    if(!q)return 0;
    bind_text(q,1,chat);
    sqlite3_bind_int(q,2,DL_JOB_RUNNING);
    int idle=sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    if(!idle)return 0;
    q=statement(s->db,"DELETE FROM process_jobs WHERE scope=?");
    if(!q)return 0;
    bind_text(q,1,chat);
    int ok=sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    return ok;
}

enum { START, STATUS, OUTPUT, CANCEL, LIST, JOB_TOOL_COUNT };
static const char *const names[]={"job_start","job_status","job_output","job_cancel","job_list"};
static const char *const descriptions[]={
    "Start an approved one-shot command in the current workspace. Returns the job ID immediately unless foreground_wait_ms explicitly requests a wait. When that window expires, the same job continues in the background. timeout_ms caps process execution.",
    "Read a background job's state and byte offsets in this conversation.",
    "Read a bounded page of command output or a Workflow result using a byte cursor. Use next_cursor for the next page. The page indicates encoding and whether earlier bytes were overwritten.",
    "Request one-shot approval to cancel an active job. Check job_status for the terminal outcome.",
    "List background jobs in this conversation, including jobs recovered after an interrupted turn. Continue with next_after if present. A receipt_unavailable row identifies a job whose status could not be read."
};
static const char *const parameters[]={
    "{\"command\":{\"type\":\"string\"},\"executable\":{\"type\":\"string\"},\"argv\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}},\"timeout_ms\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":3600000},\"foreground_wait_ms\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":60000}}",
    "{\"job_id\":{\"type\":\"string\"}}",
    "{\"job_id\":{\"type\":\"string\"},\"cursor\":{\"type\":\"integer\",\"minimum\":0},\"max_bytes\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":4096}}",
    "{\"job_id\":{\"type\":\"string\"}}",
    "{\"after\":{\"type\":\"string\"},\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":16}}"
};

static int tool_index(const char *name)
{
    for(int i=0;name&&i<JOB_TOOL_COUNT;i++)
        if(!strcmp(name,names[i]))return i;
    return -1;
}

int dc_background_tool_known(const char *name)
{
    return tool_index(name)>=0;
}

int dc_background_tool_effect(const char *name)
{
    int tool=tool_index(name);
    return tool==START||tool==CANCEL;
}

static J *get(J *obj,const char *key)
{
    J *value=NULL;
    json_object_object_get_ex(obj,key,&value);
    return value;
}

static int put(J *obj,const char *key,J *value)
{
    if(obj&&value&&!json_object_object_add(obj,key,value))return 1;
    json_object_put(value);
    return 0;
}

static int push(J *array,J *value)
{
    if(array&&value&&!json_object_array_add(array,value))return 1;
    json_object_put(value);
    return 0;
}

static J *definition(int tool)
{
    const char *required=tool==LIST?"[]":tool==START?"[]":"[\"job_id\"]";
    const char *choice=tool==START?
        ",\"oneOf\":[{\"required\":[\"command\"],\"not\":{\"anyOf\":[{\"required\":[\"executable\"]},{\"required\":[\"argv\"]}]}},{\"required\":[\"executable\",\"argv\"],\"not\":{\"required\":[\"command\"]}}]":"";
    char raw[1600];
    int length=snprintf(raw,sizeof raw,
        "{\"type\":\"function\",\"function\":{\"name\":\"%s\",\"description\":\"%s\",\"parameters\":{\"type\":\"object\",\"additionalProperties\":false,\"required\":%s,\"properties\":%s%s}}}",
        names[tool],descriptions[tool],required,parameters[tool],choice);
    return length>0&&(size_t)length<sizeof raw?dunlin_json_parse(raw,(size_t)length):NULL;
}

static J *schema(void *opaque)
{
    dc_background_tool_run *run=opaque;
    J *array=run->base->schema(run->base->ctx);
    if(json_object_is_type(array,json_type_array)){
        for(int i=0;i<JOB_TOOL_COUNT;i++) {
            if(!run->effects&&dc_background_tool_effect(names[i]))continue;
#ifdef __APPLE__
            if(i==START)continue;
#endif
            if(!push(array,definition(i)))goto failure;
        }
        return array;
    }
failure:
    json_object_put(array);
    return NULL;
}

static int job_id(J *value)
{
    if(!json_object_is_type(value,json_type_string)||json_object_get_string_len(value)!=64)return 0;
    const char *id=json_object_get_string(value);
    return strspn(id,"0123456789abcdef")==64;
}

static int bounded(J *args,const char *key,int64_t minimum,int64_t maximum)
{
    J *value=NULL;
    if(!json_object_object_get_ex(args,key,&value))return 1;
    return json_object_is_type(value,json_type_int)&&json_object_get_int64(value)>=minimum&&
        json_object_get_uint64(value)<=(uint64_t)maximum;
}

static J *process_arguments(J *args)
{
    J *projected=json_object_new_object();
    if(!projected)return NULL;
    json_object_object_foreach(args,key,value) {
        if(strcmp(key,"timeout_ms")&&strcmp(key,"foreground_wait_ms")&&
           !put(projected,key,json_object_get(value))){
            json_object_put(projected);
            return NULL;
        }
    }
    return projected;
}

static ah_status check(void *opaque,const char *name,J *args,int *approval,int *effect,char *error,size_t cap)
{
    dc_background_tool_run *run=opaque;
    int tool=tool_index(name);
    if(tool<0)return run->base->check(run->base->ctx,name,args,approval,effect,error,cap);
    *approval=*effect=dc_background_tool_effect(name);
    if(*effect&&!run->effects){
        snprintf(error,cap,"Background job effects are disabled by this tool policy");
        return AH_DENIED;
    }
    if(!json_object_is_type(args,json_type_object))goto invalid;
    if(tool==START){
        J *command=NULL;
        int shell=json_object_object_get_ex(args,"command",&command);
        J *executable=NULL,*argv=NULL,*timeout=NULL,*wait=NULL;
        int has_exec=json_object_object_get_ex(args,"executable",&executable);
        int has_argv=json_object_object_get_ex(args,"argv",&argv);
        int has_timeout=json_object_object_get_ex(args,"timeout_ms",&timeout);
        int has_wait=json_object_object_get_ex(args,"foreground_wait_ms",&wait);
        if((shell?(has_exec||has_argv):(!has_exec||!has_argv))||
           json_object_object_length(args)!=(shell?1:2)+has_timeout+has_wait||
           !bounded(args,"timeout_ms",1,3600000)||!bounded(args,"foreground_wait_ms",1,60000))goto invalid;
        J *projected=process_arguments(args);
        if(!projected)goto invalid;
        int ignored_approval=0,ignored_effect=0;
        ah_status result=run->base->check(run->base->ctx,shell?"shell":"exec",projected,
            &ignored_approval,&ignored_effect,error,cap);
        json_object_put(projected);
#ifdef __APPLE__
        if(result==AH_DONE){
            snprintf(error,cap,"%s",workspace_backend_unavailable);
            return AH_DENIED;
        }
#endif
        return result;
    }
    if(tool==LIST){
        J *after=NULL;
        if(json_object_object_get_ex(args,"after",&after)&&!job_id(after))goto invalid;
        if(!bounded(args,"limit",1,16))goto invalid;
        json_object_object_foreach(args,key,value){(void)value;if(strcmp(key,"after")&&strcmp(key,"limit"))goto invalid;}
    }else{
        if(!job_id(get(args,"job_id")))goto invalid;
        if(tool==OUTPUT){
            if(!bounded(args,"cursor",0,INT64_MAX)||!bounded(args,"max_bytes",1,4096))goto invalid;
            json_object_object_foreach(args,key,value){
                (void)value;
                if(strcmp(key,"job_id")&&strcmp(key,"cursor")&&strcmp(key,"max_bytes"))goto invalid;
            }
        }else if(json_object_object_length(args)!=1)goto invalid;
    }
    return AH_DONE;
invalid:
    snprintf(error,cap,"Invalid background job arguments");
    return AH_INVALID_ARGUMENTS;
}

int dc_exact_tool_approval(const dc_file_history_run *turn,const char *tool,J *args)
{
    if(turn->grant<=0||turn->proposal<0||!*turn->run||!*turn->call||!turn->authorized_arguments)
        return 0;
    const char *raw=turn->authorized_arguments;
    J *approved=dunlin_json_parse(raw,strlen(raw));
    int equal=approved&&json_object_equal(approved,args);
    json_object_put(approved);
    if(!equal)return 0;
    char hash[65];
    dc_sha256(raw,strlen(raw),hash);
    sqlite3_stmt *q=statement(turn->store->db,
        "SELECT 1 FROM grant_records WHERE id=? AND chat=? AND tool=? AND args_hash=? "
        "AND allowed=1 AND status='issued_once'");
    if(!q)return 0;
    sqlite3_bind_int64(q,1,turn->grant);
    bind_text(q,2,turn->chat);
    bind_text(q,3,tool);
    bind_text(q,4,hash);
    int ok=sqlite3_step(q)==SQLITE_ROW;
    sqlite3_finalize(q);
    return ok;
}

static J *receipt(const char *id,background_job_info details)
{
#ifdef __APPLE__
    dl_job_info info=details.base;
#else
    dl_job_info info=details;
#endif
    static const char *const states[]={"running","cancelling","completed","failed","cancelled","unknown"};
    J *value=json_object_new_object();
    if(put(value,"job_id",json_object_new_string(id))&&
       put(value,"state",json_object_new_string(states[info.state]))&&
       put(value,"first_offset",json_object_new_uint64(info.first_offset))&&
       put(value,"next_offset",json_object_new_uint64(info.next_offset))&&
#ifdef __APPLE__
       (details.dropped_end==details.dropped_start||
        (put(value,"dropped_start",json_object_new_uint64(details.dropped_start))&&
         put(value,"dropped_end",json_object_new_uint64(details.dropped_end))))&&
#endif
       (info.state!=DL_JOB_COMPLETED||put(value,"exit_code",json_object_new_int(info.exit_code))))
        return value;
    json_object_put(value);
    return NULL;
}

static J *list(dc_background_tool_run *run,dl_process_jobs *jobs,J *args)
{
    const char *chat=run->turn->chat;
    const char *after=json_object_get_string(get(args,"after"));
    J *limit=get(args,"limit");
    int count=limit?json_object_get_int(limit):8;
    char ids[17][65];
    sqlite3_stmt *q=statement(run->turn->store->db,
        "SELECT id FROM process_jobs WHERE scope=?1 AND id>?2 UNION ALL "
        "SELECT id FROM agent_workflow_jobs WHERE chat=?1 AND id>?2 AND ready=1 ORDER BY id LIMIT ?3");
    if(!q)return NULL;
    bind_text(q,1,chat);
    bind_text(q,2,after?after:"");
    sqlite3_bind_int(q,3,count+1);
    int n=0,step;
    while((step=sqlite3_step(q))==SQLITE_ROW){
        if(n>count||sqlite3_column_bytes(q,0)!=64)break;
        memcpy(ids[n],sqlite3_column_text(q,0),64);
        ids[n++][64]=0;
    }
    sqlite3_finalize(q);
    if(step!=SQLITE_DONE)return NULL;
    J *rows=json_object_new_array(),*value=NULL;
    for(int i=0;rows&&i<n&&i<count;i++){
        J *workflow=NULL;
        int owned=dc_agents_workflow_job(run->turn->store,chat,ids[i],0,&workflow,NULL);
        if(owned>0){if(!push(rows,workflow))goto failure;continue;}
        background_job_info info;
        dl_job_status status=owned<0?DL_JOB_STORAGE:background_job_status(jobs,chat,ids[i],&info);
        J *row=NULL;
        if(status==DL_JOB_OK)row=receipt(ids[i],info);
        else if(status==DL_JOB_STORAGE){
            row=json_object_new_object();
            if(!put(row,"job_id",json_object_new_string(ids[i]))||
               !put(row,"error",json_object_new_string("receipt_unavailable"))){
                json_object_put(row);
                goto failure;
            }
        }
        if(!push(rows,row))goto failure;
    }
    value=json_object_new_object();
    int added=put(value,"jobs",rows);
    rows=NULL;
    if(added&&(n<=count||put(value,"next_after",json_object_new_string(ids[count-1]))))
        return value;
failure:
    json_object_put(rows);
    json_object_put(value);
    return NULL;
}

static dl_job_state job_state(background_job_info info)
{
#ifdef __APPLE__
    return info.base.state;
#else
    return info.state;
#endif
}

static int active(dl_job_state state)
{
    return state==DL_JOB_RUNNING||state==DL_JOB_CANCELLING;
}

static int append_page(J *value,const unsigned char *bytes,size_t length,uint64_t next,int lost)
{
    J *data;
    int utf8=ah_utf8_text((const char *)bytes,length);
    if(utf8)data=json_object_new_string_len((const char *)bytes,(int)length);
    else{
        static const char hex[]="0123456789abcdef";
        char encoded[8192];
        for(size_t i=0;i<length;i++){
            encoded[i*2]=hex[bytes[i]>>4];
            encoded[i*2+1]=hex[bytes[i]&15];
        }
        data=json_object_new_string_len(encoded,(int)(length*2));
    }
    return put(value,"output",data)&&put(value,"encoding",json_object_new_string(utf8?"utf8":"hex"))&&
        put(value,"next_cursor",json_object_new_uint64(next))&&put(value,"lossy",json_object_new_boolean(lost));
}

static J *page(dl_process_jobs *jobs,const char *chat,const char *id,
    J *args,int waited,size_t cap,dl_job_status *status)
{
    unsigned char bytes[4096];
    uint64_t cursor=json_object_get_uint64(get(args,"cursor")),next=0;
    J *size=get(args,"max_bytes");
    size_t count=size?(size_t)json_object_get_int(size):sizeof bytes;
    if(cap<=512)return NULL;
    size_t bounded_bytes=(cap-512)/6;
    if(!bounded_bytes)return NULL;
    if(count>bounded_bytes)count=bounded_bytes;
    size_t length=0;
    int lost=0;
    background_job_info info;
    *status=background_job_output(jobs,chat,id,cursor,bytes,count,&length,&next,&lost,&info);
    if(*status!=DL_JOB_OK)return NULL;
    J *value=receipt(id,info);
    if(value&&append_page(value,bytes,length,next,lost)&&
       (!waited||put(value,"kind",json_object_new_string(active(job_state(info))?"promoted":"foreground"))))
        return value;
    json_object_put(value);
    return NULL;
}

static dl_job_status workflow_output(J *value,J *args,const char *output,size_t cap)
{
    uint64_t cursor=json_object_get_uint64(get(args,"cursor"));
    size_t length=strlen(output);
    if(cursor>length)return DL_JOB_CURSOR;
    if(cap<=512)return DL_JOB_STORAGE;
    J *size=get(args,"max_bytes");
    size_t bytes=size?(size_t)json_object_get_int(size):4096;
    if(bytes>(cap-512)/6)bytes=(cap-512)/6;
    if(bytes>length-(size_t)cursor)bytes=length-(size_t)cursor;
    return append_page(value,(const unsigned char *)output+cursor,bytes,cursor+bytes,0)?DL_JOB_OK:DL_JOB_STORAGE;
}

static int monotonic_ms(uint64_t *out)
{
    struct timespec now;
    if(clock_gettime(CLOCK_MONOTONIC,&now))return 0;
    *out=(uint64_t)now.tv_sec*1000+(uint64_t)now.tv_nsec/1000000;
    return 1;
}

/* Stop belongs to the admitting turn until the receipt is handed off.
 * A cancellation request is recorded before returning an unknown outcome. */
static ah_status wait_for_job(dl_process_jobs *jobs,const char *chat,const char *id,
    const ah_hooks *hooks,uint64_t deadline,size_t cap,J **result)
{
    for(;;){
        background_job_info info;
        if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user)){
            dl_job_status stopped=background_job_cancel(jobs,chat,id,&info);
            return stopped==DL_JOB_OK&&!active(job_state(info))&&job_state(info)!=DL_JOB_UNKNOWN?
                AH_CANCELLED:AH_UNKNOWN;
        }
        uint64_t now=0;
        if(!monotonic_ms(&now)||background_job_status(jobs,chat,id,&info)!=DL_JOB_OK){
            background_job_cancel(jobs,chat,id,&info);
            return AH_UNKNOWN;
        }
        if(!active(job_state(info))||now>=deadline){
            dl_job_status status=DL_JOB_OK;
            *result=page(jobs,chat,id,NULL,1,cap,&status);
            if(!*result)return AH_UNKNOWN;
            if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user)){
                json_object_put(*result);
                *result=NULL;
                continue;
            }
            return AH_DONE;
        }
        uint64_t delay=deadline-now;
        if(delay>10)delay=10;
        struct timespec pause={0,(long)delay*1000000};
        nanosleep(&pause,NULL);
    }
}

#ifdef __APPLE__
ah_status dc_background_wait_page(struct dc_background_jobs *service,const char *chat,const char *id,
    const ah_hooks *hooks,unsigned wait,size_t cap,J **result)
{
    uint64_t start=0;
    *result=NULL;
    if(!service||!service->jobs||!monotonic_ms(&start))return AH_UNKNOWN;
    return wait_for_job(service->jobs,chat,id,hooks,start+wait,cap,result);
}
#endif

static ah_status call(void *opaque,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out)
{
    dc_background_tool_run *run=opaque;
    int tool=tool_index(name);
    if(tool<0)return run->base->call(run->base->ctx,name,args,hooks,cap,timeout,out);
    *out=NULL;
    if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))return AH_CANCELLED;
    int approval=0,effect=0;
    char error[160]={0};
    ah_status checked=check(run,name,args,&approval,&effect,error,sizeof error);
    if(checked!=AH_DONE){*out=strdup(error);return AH_DENIED;}
    dc_file_history_run *turn=run->turn;
    if(effect&&!dc_exact_tool_approval(turn,name,args)){
        *out=strdup("No matching durable one-shot approval for this background job effect");
        return AH_DENIED;
    }
    dl_process_jobs *jobs=turn->store->background_jobs->jobs;
    const char *id=json_object_get_string(get(args,"job_id"));
    dl_job_status status=DL_JOB_OK;
    background_job_info info={0};
    J *value=NULL;
    if(tool==START){
        unsigned wait=(unsigned)json_object_get_int(get(args,"foreground_wait_ms"));
        if(cap<512||(wait&&cap<518))return AH_BUDGET;
        if(wait>timeout){
            *out=strdup("Foreground wait exceeds the remaining tool budget");
            return AH_BUDGET;
        }
        uint64_t started=0;
        if(wait&&!monotonic_ms(&started))return AH_FAILED;
        char identity[384],generated[65];
        int length=snprintf(identity,sizeof identity,"%s:%lld:%s",turn->run,turn->proposal,turn->call);
        if(length<0||(size_t)length>=sizeof identity)return AH_FAILED;
        dc_sha256(identity,(size_t)length,generated);
        J *projected=process_arguments(args),*requested=get(args,"timeout_ms");
        if(!projected)return AH_FAILED;
        unsigned process_timeout=requested?(unsigned)json_object_get_int(requested):60000;
        const char *process_tool=get(projected,"command")?"shell":"exec";
#ifdef __APPLE__
        (void)process_timeout;
        (void)process_tool;
        json_object_put(projected);
        *out=strdup(workspace_backend_unavailable);
        return AH_DENIED;
#else
        status=dl_workspace_job_start(jobs,turn->chat,generated,run->root,run->device,run->inode,
            process_tool,projected,process_timeout);
#endif
        json_object_put(projected);
        if(status==DL_JOB_OK&&wait){
            ah_status outcome=wait_for_job(jobs,turn->chat,generated,hooks,started+wait,cap,&value);
            if(outcome!=AH_DONE){
                char message[192];
                snprintf(message,sizeof message,
                    "Foreground wait ended early; check job_list or job_status for job %s",generated);
                *out=strdup(message);
                return outcome;
            }
        }else if(status==DL_JOB_OK){
            value=json_object_new_object();
            if(!put(value,"job_id",json_object_new_string(generated))||
               !put(value,"state",json_object_new_string("submitted"))){
                json_object_put(value);
                value=NULL;
            }
        }
    }else if(tool==LIST)value=list(run,jobs,args);
    else{
        if(tool==CANCEL&&cap<512)return AH_BUDGET;
        char *output=NULL;
        int owned=dc_agents_workflow_job(turn->store,turn->chat,id,tool==CANCEL,&value,tool==OUTPUT?&output:NULL);
        if(owned<0)status=DL_JOB_STORAGE;
        else if(owned&&tool==OUTPUT)status=workflow_output(value,args,output,cap);
        else if(!owned){
            if(tool==OUTPUT)value=page(jobs,turn->chat,id,args,0,cap,&status);
            else{
                status=tool==CANCEL?background_job_cancel(jobs,turn->chat,id,&info):
                    background_job_status(jobs,turn->chat,id,&info);
                if(status==DL_JOB_OK)value=receipt(id,info);
            }
        }
        free(output);
    }
    if(status!=DL_JOB_OK){
        json_object_put(value);
        static const char *const errors[]={"","Invalid command or unavailable workspace",
            "Job unavailable in this conversation","This job ID was already submitted",
            "Background job capacity is exhausted","Background job storage failed",
            "Output cursor is beyond the observed bytes","Could not dispatch the background worker"};
        *out=strdup(errors[status]);
        return effect?AH_FAILED:AH_READ_FAILED;
    }
    const char *encoded=value?json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN):NULL;
    if(encoded&&strlen(encoded)<=cap)*out=strdup(encoded);
    json_object_put(value);
    return *out?AH_DONE:effect?AH_UNKNOWN:AH_READ_FAILED;
}

static int background_service(dc_background_tool_run *run,ah_tool_service *out)
{
    if(!run->base)return 0;
    int definitions_only=0;
#if defined(__APPLE__) || defined(__linux__)
    /* 只读预算快照不能打开作业写者，否则启动恢复会改动正在运行的作业。
     * 与正式回合共用定义和冲突检查，但不交付检查、派发或取消入口。 */
    dc_store *store=run->turn->store;
    definitions_only=!store->background_jobs&&run->turn->run&&!strcmp(run->turn->run,"preview")&&
        sqlite3_db_readonly(store->db,"main")==1&&!sqlite3_get_autocommit(store->db);
#endif
    if(!definitions_only&&!run->turn->store->background_jobs)return 0;
    J *existing=run->base->schema(run->base->ctx);
    if(!json_object_is_type(existing,json_type_array)){
        json_object_put(existing);
        return 0;
    }
    int collision=0;
    for(size_t i=0;i<json_object_array_length(existing);i++){
        J *function=get(json_object_array_get_idx(existing,i),"function");
        if(tool_index(json_object_get_string(get(function,"name")))>=0)collision=1;
    }
    json_object_put(existing);
    if(collision)return 0;
    *out=definitions_only?(ah_tool_service){.ctx=run,.schema=schema}:(ah_tool_service){run,schema,check,call};
    return 1;
}
int dc_background_tools(dc_background_tool_run *run,ah_tool_service *out)
{
    if(!run->root||!run->inode)return 0;
    return background_service(run,out);
}
#ifdef __linux__
int dc_background_query_tools(dc_background_tool_run *run,ah_tool_service *out)
{
    /* 查询只按当前聊天过滤作业表，不借用临时目录。目录缺失时绝不能启用启动或取消。 */
    if(run->effects||(run->root&&*run->root)||run->inode||run->device)return 0;
    return background_service(run,out);
}
#endif
#ifdef __APPLE__
dl_process_jobs *dc_background_job_registry(struct dc_background_jobs *p){
 if(!p||!p->jobs)return NULL;
 /* 宿主在取得注册表准备新提交前回收满额历史，避免 512 条已结算记录永久阻塞
  * host_exec/SSH/Docker broker；运行中与 unknown 记录保留，失败不改变提交结果。 */
 (void)dl_process_jobs_prune_terminal(p->jobs);
 return p->jobs;
}
#endif
#ifdef __APPLE__
/* SSH needs existing job inspection in a chat without a local workspace.
 * The injected directory is bookkeeping/cwd only; never expose job_start here. */
static J *inspection_schema(void *p){
 J *array=schema(p);if(!array)return NULL;
 for(size_t i=json_object_array_length(array);i>0;i--){
  J *entry=json_object_array_get_idx(array,i-1),*function=get(entry,"function");
  const char *name=json_object_get_string(get(function,"name"));
  if(name&&!strcmp(name,"job_start"))json_object_array_del_idx(array,i-1,1);
 }return array;
}
static ah_status inspection_check(void *p,const char *name,J *args,int *approval,int *effect,char *error,size_t cap){
 if(!strcmp(name,"job_start")){*approval=*effect=0;snprintf(error,cap,"Local job_start requires a bound workspace; this chat exposes only existing job inspection/cancellation");return AH_DENIED;}
 return check(p,name,args,approval,effect,error,cap);
}
static ah_status inspection_call(void *p,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 if(!strcmp(name,"job_start")){*out=strdup("Local job_start requires a bound workspace; no process dispatched");return *out?AH_DENIED:AH_FAILED;}
 return call(p,name,args,hooks,cap,timeout,out);
}
int dc_background_inspection_tools(dc_background_tool_run *run,ah_tool_service *out){
 if(!dc_background_tools(run,out))return 0;
 *out=(ah_tool_service){run,inspection_schema,inspection_check,inspection_call};return 1;
}
#endif
