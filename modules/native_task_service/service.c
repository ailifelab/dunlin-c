#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "dunlin/native_task_service.h"
#include "dunlin/mcp_server.h"
#include "../native_command/local.h"
#include "delivery.h"
#include "turn.h"
#if defined(__APPLE__) || defined(__linux__)
#include "owner.h"
#endif
#include "dunlin/provider_catalog.h"
#include "dunlin/local_transport.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <time.h>

typedef struct json_object J;
#define LOCAL_JOBS 128
#define JOURNAL_BYTES 2097152u
#define JOURNAL_BUCKETS 4096
#define LOCAL_FRAME DC_COMMAND_FRAME
#define CATALOG_BYTES (4u * 1024u * 1024u)
#define LOCAL_RESULT 262144
#define LOCAL_PEERS 4
typedef struct {
    J *job;
    char id[33],digest[65];
    char *tool,*arguments;
    uint64_t deadline,peer;
    int decision;
} Review;
struct dc_native_service {
    pthread_mutex_t mutex;
    pthread_t thread;
    atomic_int stopping;
    int thread_started,root,records,lease,listener,bound,published,ready,faulted,mcp_enabled,command_enabled,command_published,draining;
    char command_descriptor[PATH_MAX];dev_t command_dev;ino_t command_ino;
    char descriptor[PATH_MAX],socket_path[108],socket_name[80],instance[33];
    int runtime;
    dev_t descriptor_dev;ino_t descriptor_ino;
    J *catalog,*command_catalog,*jobs[LOCAL_JOBS];size_t count,mcp_count;
    int index_fd;
    uint64_t index_rows,heads[JOURNAL_BUCKETS];
    char catalog_token[33];
    J *selected_start; /* 借用 jobs 中当前快照下尚未绑定的 Command 请求。 */
    struct dc_store *inbox_owner;
    dc_native_inbox_fn inbox;
#if defined(__APPLE__) || defined(__linux__)
    /* 仅在线 GUI 轮询时接收一个短时请求。进程退出或租约过期后不补投。 */
    char helper_request[512];
    uint64_t helper_poll_until,helper_until;
#endif
#if defined(__APPLE__) || defined(__linux__)
    const dc_owner_adapter *adapter;
    dev_t owner_db_dev;
    ino_t owner_db_ino;
#endif
#ifdef __linux__
    char bound_chat[65];
    struct {
        uint64_t peer,deadline;
        int fd,expected,running,done,success;
        char chat[65];
        J *id;
    } shell;
#endif
    Review review;
    J *review_owner_job;
    uint64_t review_owner_peer;
};
static J *get(J *v,const char *key){J *x=NULL;if(json_object_is_type(v,json_type_object))json_object_object_get_ex(v,key,&x);return x;}
static const char *str(J *v,const char *key){J *x=get(v,key);return json_object_is_type(x,json_type_string)?json_object_get_string(x):NULL;}
static int equal(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
static void string(J *v,const char *key,const char *text){json_object_object_add(v,key,json_object_new_string(text?text:""));}
static void boolean(J *v,const char *key,int value){json_object_object_add(v,key,json_object_new_boolean(value));}
static int catalog_put(J *object,const char *key,J *owned){
    if(object&&owned&&!json_object_object_add(object,key,owned))return 1;
    json_object_put(owned);return 0;
}
static int flag(J *v,const char *key){return json_object_get_boolean(get(v,key));}
static char *copy_json(J *v){const char *raw=json_object_to_json_string_ext(v,JSON_C_TO_STRING_PLAIN);size_t n=strlen(raw);char *p=malloc(n+1);if(p)memcpy(p,raw,n+1);return p;}
static uint64_t clock_ms(void){struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return 0;return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;}
static int identifier(const char *s,size_t limit){return s&&*s&&strlen(s)<=limit&&strspn(s,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.:-")==strlen(s);}
static int request_id(const char *s){return s&&*s&&strlen(s)<=128&&strspn(s,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")==strlen(s);}
static int private_fd(int fd,int directory){struct stat st;return fd>=0&&!fstat(fd,&st)&&st.st_uid==geteuid()&&!(st.st_mode&077)&&(directory?S_ISDIR(st.st_mode):S_ISREG(st.st_mode)&&st.st_nlink==1);}
static int random_id(char out[33]){
    unsigned char bytes[16];int fd=open("/dev/urandom",O_RDONLY|O_CLOEXEC);if(fd<0)return 0;size_t used=0;
    while(used<sizeof bytes){ssize_t n=read(fd,bytes+used,sizeof bytes-used);if(n<0&&errno==EINTR)continue;if(n<=0){close(fd);return 0;}used+=(size_t)n;}close(fd);
    static const char hex[]="0123456789abcdef";for(size_t i=0;i<sizeof bytes;i++){out[2*i]=hex[bytes[i]>>4];out[2*i+1]=hex[bytes[i]&15];}out[32]=0;return 1;
}
static int write_all(int fd,const char *bytes,size_t size){while(size){ssize_t n=write(fd,bytes,size);if(n<0&&errno==EINTR)continue;if(n<=0)return 0;bytes+=n;size-=(size_t)n;}return 1;}
static int atomic_json(int directory,const char *name,J *value){
    char random[33],temporary[64];if(!random_id(random))return 0;snprintf(temporary,sizeof temporary,".mcp-write-%s",random);
    int fd=openat(directory,temporary,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);if(fd<0)return 0;
    const char *raw=json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN);size_t n=strlen(raw);
    int ok=n<=JOURNAL_BYTES&&write_all(fd,raw,n)&&!fsync(fd);if(close(fd))ok=0;
    if(ok&&renameat(directory,temporary,directory,name))ok=0;
    if(ok&&fsync(directory))ok=0;
    unlinkat(directory,temporary,0);return ok;
}
/* Only this module's reserved, private incomplete writes are disposable.
 * Durable task records and unrelated native files are never cache-cleaned. */
static int clean_partial_writes(int fd){
    int copy=openat(fd,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);if(copy<0)return 0;DIR *directory=fdopendir(copy);if(!directory){close(copy);return 0;}int ok=1;
    for(;;){errno=0;struct dirent *entry=readdir(directory);if(!entry){if(errno)ok=0;break;}
        const char *name=entry->d_name;if(strncmp(name,".mcp-write-",11)||strlen(name)!=43||strspn(name+11,"0123456789abcdef")!=32)continue;
        struct stat st;if(fstatat(fd,name,&st,AT_SYMLINK_NOFOLLOW)||!S_ISREG(st.st_mode)||st.st_uid!=geteuid()||(st.st_mode&077)||st.st_nlink!=1||unlinkat(fd,name,0)){ok=0;break;}
    }closedir(directory);return ok;
}
static J *read_job(int directory,const char *name,char digest[65]){
    int fd=openat(directory,name,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);struct stat st;char *bytes=NULL;J *result=NULL;
    if(!private_fd(fd,0)||fstat(fd,&st)||st.st_size<1||(uint64_t)st.st_size>JOURNAL_BYTES)goto done;
    size_t n=(size_t)st.st_size,used=0;bytes=malloc(n+1);if(!bytes)goto done;
    while(used<n){ssize_t got=read(fd,bytes+used,n-used);if(got<0&&errno==EINTR)continue;if(got<=0)goto done;used+=(size_t)got;}
    bytes[n]=0;result=dunlin_json_parse(bytes,n);
    if(result)dc_sha256(bytes,n,digest);
 done:free(bytes);if(fd>=0)close(fd);return result;
}
static J *job_by_id(dc_native_service *s,const char *id){for(size_t i=0;i<s->count;i++)if(equal(str(s->jobs[i],"id"),id))return s->jobs[i];return NULL;}
static int terminal(J *job){const char *v=str(job,"state");return equal(v,"completed")||equal(v,"failed")||equal(v,"cancelled")||equal(v,"unknown")||equal(v,"interrupted");}
static int valid_stored_job(J *job,const char *filename);
#include "journal.inc"
static int persist(dc_native_service *s,J *job){
    char name[96];snprintf(name,sizeof name,"%s.json",str(job,"id"));
    if(atomic_json(s->records,name,job)&&journal_commit(s,job))return 1;
    /* A rename/fsync failure has an ambiguous durability boundary. Refuse all
     * further dispatch; the already durable native chat/audit is authoritative. */
    s->faulted=1;string(job,"state","unknown");boolean(job,"native_recovery_required",1);return 0;
}
static J *public_job(J *job,size_t offset,size_t limit){
    J *out=json_object_new_object();const char *keys[]={"id","state","chat_id","bound_model_id","bound_project_id","origin"};
    for(size_t i=0;i<sizeof keys/sizeof keys[0];i++){const char *v=str(job,keys[i]);if(v)string(out,keys[i],v);}
    /* Old records and hosts without an execution phase stay conservative. */
    int effects=flag(job,"dispatched")&&(!get(job,"execution_started")||flag(job,"execution_started"));
    boolean(out,"cancel_requested",flag(job,"cancel_requested"));boolean(out,"effects_may_have_occurred",effects);
    boolean(out,"native_recovery_required",flag(job,"native_recovery_required"));boolean(out,"result_truncated",flag(job,"result_truncated"));boolean(out,"credential_redacted",flag(job,"credential_redacted"));
    J *text=get(job,"text");size_t size=text?(size_t)json_object_get_string_len(text):0;
    json_object_object_add(out,"result_bytes",json_object_new_int64((int64_t)size));
    if(terminal(job)&&offset<=size){
        const char *raw=text?json_object_get_string(text):"";
        /* UTF-8 byte offsets may only start/end at a codepoint boundary. */
        if(offset<size&&((unsigned char)raw[offset]&0xc0)==0x80){string(out,"result_error","invalid_utf8_offset");return out;}
        size_t end=size-offset>limit?offset+limit:size;while(end>offset&&end<size&&((unsigned char)raw[end]&0xc0)==0x80)end--;
        json_object_object_add(out,"text",json_object_new_string_len(raw+offset,(int)(end-offset)));
        json_object_object_add(out,"next_offset",json_object_new_int64((int64_t)end));boolean(out,"has_more",end<size);
    }
    return out;
}
static char *tool_result(J *value,int error){
    J *result=json_object_new_object(),*content=json_object_new_array(),*text=json_object_new_object();
    string(text,"type","text");string(text,"text",json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN));json_object_put(value);
    json_object_array_add(content,text);json_object_object_add(result,"content",content);boolean(result,"isError",error);char *raw=copy_json(result);json_object_put(result);return raw;
}
static char *tool_error(const char *code){J *value=json_object_new_object();string(value,"error",code);return tool_result(value,1);}

/* MCP 保留原有六工具。目录作为文本会二次转义，还要给最长 128 字节的
 * 请求 id、JSON-RPC 外层和换行留出空间。 */
static char *mcp_catalog_locked(dc_native_service *s){
    if(!s->catalog||s->faulted)return tool_error("native_owner_not_ready");
    const size_t budget=LOCAL_FRAME-(128u*6u+64u);
    const char *raw=json_object_to_json_string_ext(s->catalog,JSON_C_TO_STRING_PLAIN);
    if(!raw||strlen(raw)>budget)return tool_error("catalog_too_large");
    char *out=tool_result(json_object_get(s->catalog),0);
    if(out&&strlen(out)<=budget)return out;
    free(out);return tool_error("catalog_too_large");
}

typedef struct {const char *name,*type;int required;size_t minimum,maximum;const char *enumeration,*pattern;} Field;
typedef struct {const char *name,*description;const Field *fields;size_t count;int readonly;} Tool;
static const Field start_fields[]={
    {"request_id","string",1,1,128,NULL,"^[A-Za-z0-9_-]+$"},
    {"prompt","string",1,1,16384,NULL,NULL},
    {"model_id","string",0,1,128,NULL,"^[A-Za-z0-9_.:-]+$"},
    {"project_id","string",0,1,128,NULL,"^[A-Za-z0-9_.:-]+$"},
    {"tools","string",0,1,4,"ask|none",NULL},
    {"approval","string",0,8,8,"terminal",NULL},
    {"persistent_shell","boolean",0,0,0,NULL,NULL},
    {"ptc_only","boolean",0,0,0,NULL,NULL},
    /* MCP 仅声明前五项，选择只接受本机 Command 传入。 */
    {"turn_input","string",0,1,DC_TURN_MAX,NULL,NULL},
    {"provider","string",1,1,256,NULL,NULL},
    {"model","string",1,1,512,NULL,NULL}
};
static const Field status_fields[]={
    {"task_id","string",1,1,128,NULL,"^[A-Za-z0-9_.:-]+$"},
    {"offset","integer",0,0,LOCAL_RESULT,NULL,NULL},
    {"limit","integer",0,1,65536,NULL,NULL}
};
static const Field continue_fields[]={
    {"task_id","string",1,1,128,NULL,"^[A-Za-z0-9_.:-]+$"},
    {"request_id","string",1,1,128,NULL,"^[A-Za-z0-9_-]+$"}
};
static const Field cancel_fields[]={{"task_id","string",1,1,128,NULL,"^[A-Za-z0-9_.:-]+$"}};
static const Field followup_fields[]={
    {"request_id","string",1,1,128,NULL,"^[A-Za-z0-9_-]+$"},
    {"chat_id","string",1,1,64,NULL,"^[A-Za-z0-9_.:-]+$"},
    {"prompt","string",1,1,16384,NULL,NULL},
    {"tools","string",0,1,4,"ask|none",NULL},
    {"approval","string",0,5,8,"terminal|saved",NULL},
    {"persistent_shell","boolean",0,0,0,NULL,NULL},
    {"ptc_only","boolean",0,0,0,NULL,NULL},
    {"delivery","string",0,65,65,NULL,NULL},
    {"turn_input","string",0,1,DC_TURN_MAX,NULL,NULL}
};
static const Tool command_start={"dunlin_start_task",NULL,start_fields,sizeof start_fields/sizeof *start_fields,0};
static const Tool command_followup={"dunlin_followup_task",NULL,followup_fields,sizeof followup_fields/sizeof *followup_fields,0};
static const Tool tools[]={
    {"dunlin_status","Read local native-owner availability. This does not read Keychain or prove a provider is authenticated.",NULL,0,1},
    {"dunlin_catalog","List registered model and project ids/names for this native identity; no URLs or credential references.",NULL,0,1},
    {"dunlin_start_task","Start one native task using a registered model. Reuse request_id on retries. Tools default to none; ask requires a registered project and native per-call approval. Returns a durable task id, not a task-completion claim.",start_fields,5,0},
    {"dunlin_task_status","Read a task phase and a bounded UTF-8 result page. Completion means a model turn completed; inspect native tool records for effects. Interrupted/unknown outcomes are never automatically replayed.",status_fields,3,1},
    {"dunlin_continue_task","Explicitly continue only a native budget pause. Reuse this distinct request_id on retries. Unknown/interrupted outcomes require native review; this cannot approve tools.",continue_fields,2,0},
    {"dunlin_cancel_task","Request native cancellation, never rollback or approval. Effects may already exist. A pending OS credential prompt may still require native user action.",cancel_fields,1,0}
};
static size_t codepoints(const char *s,size_t n){size_t count=0;for(size_t i=0;i<n;i++)if(((unsigned char)s[i]&0xc0)!=0x80)count++;return count;}
static int enum_value(const char *s,const char *choices){const char *p=choices;for(;;){const char *end=strchr(p,'|');size_t n=end?(size_t)(end-p):strlen(p);if(strlen(s)==n&&!strncmp(s,p,n))return 1;if(!end)return 0;p=end+1;}}
/* 只接纳固定枚举、布尔值和计数，写入和读回时都检查。不得把宿主错误或轨迹直接带入 IPC。 */
static int valid_diagnostic(J *value){
    const char *status=str(value,"status");
    if(!status||strlen(status)!=(size_t)json_object_get_string_len(get(value,"status"))||
       !enum_value(status,"budget|failed|denied|timeout|busy|invalid_arguments|execution_failed|tool_unavailable")||
       !json_object_is_type(get(value,"transportObserved"),json_type_boolean)||
       !json_object_is_type(get(value,"approvalObserved"),json_type_boolean))return 0;
    J *http=get(value,"lastHttpStatus"),*context=get(value,"context");
    if(json_object_object_length(value)!=3+(http!=NULL)+(context!=NULL))return 0;
    if(http&&(!flag(value,"transportObserved")||!json_object_is_type(http,json_type_int)||
              json_object_get_int64(http)<100||json_object_get_int64(http)>599))return 0;
    if(!context)return 1;
    const char *measurement=str(context,"measure");
    if(!equal(status,"budget")||!equal(measurement,"heuristic-token-estimate")||
       strlen(measurement)!=(size_t)json_object_get_string_len(get(context,"measure"))||
       json_object_object_length(context)!=5||
       !json_object_is_type(get(context,"canRaiseWithinLimits"),json_type_boolean))return 0;
    const char *keys[]={"selectedWindow","minimumWindow","maximumWindow"};
    for(size_t i=0;i<sizeof keys/sizeof *keys;i++){
        J *n=get(context,keys[i]);
        if(!json_object_is_type(n,json_type_int)||json_object_get_int64(n)<=0)return 0;
    }
    return 1;
}
/* 状态和按请求号找回共用同一白名单。返回值在持锁期间编码，避免跨线程借用诊断对象。 */
static J *job_view(J *job,size_t offset,size_t limit,int native_command){
    J *value=public_job(job,offset,limit),*facts=get(job,"diagnostic");
    if(native_command&&equal(str(job,"origin"),"command")&&equal(str(job,"state"),"failed")&&valid_diagnostic(facts))
        catalog_put(value,"diagnostic",json_object_get(facts));
    return value;
}
static int valid_arguments(const Tool *tool,J *args){
    if(!json_object_is_type(args,json_type_object))return 0;
    json_object_object_foreach(args,key,value){(void)value;size_t i;for(i=0;i<tool->count;i++)if(equal(tool->fields[i].name,key))break;if(i==tool->count)return 0;}
    for(size_t i=0;i<tool->count;i++){
        const Field *f=&tool->fields[i];J *v=NULL;int present=json_object_object_get_ex(args,f->name,&v);if(!present){if(f->required)return 0;continue;}
        if(equal(f->type,"integer")){if(!json_object_is_type(v,json_type_int)||json_object_get_int64(v)<(int64_t)f->minimum||json_object_get_int64(v)>(int64_t)f->maximum)return 0;continue;}
        if(equal(f->type,"boolean")){if(!json_object_is_type(v,json_type_boolean))return 0;continue;}
        if(!json_object_is_type(v,json_type_string))return 0;const char *text=json_object_get_string(v);size_t n=(size_t)json_object_get_string_len(v);
        if(strlen(text)!=n||codepoints(text,n)<f->minimum||codepoints(text,n)>f->maximum)return 0;
        if(f->enumeration&&!enum_value(text,f->enumeration))return 0;
        if(f->pattern&&!(equal(f->name,"request_id")?request_id(text):identifier(text,f->maximum)))return 0;
    }return 1;
}
static char *tool_catalog(void *unused){
    (void)unused;J *list=json_object_new_array();
    for(size_t i=0;i<sizeof tools/sizeof tools[0];i++){
        const Tool *t=&tools[i];J *tool=json_object_new_object(),*schema=json_object_new_object(),*properties=json_object_new_object(),*required=json_object_new_array(),*annotations=json_object_new_object();
        string(tool,"name",t->name);string(tool,"description",t->description);string(schema,"type","object");boolean(schema,"additionalProperties",0);
        for(size_t j=0;j<t->count;j++){
            const Field *f=&t->fields[j];J *field=json_object_new_object();string(field,"type",f->type);
            json_object_object_add(field,equal(f->type,"integer")?"minimum":"minLength",json_object_new_int64((int64_t)f->minimum));
            json_object_object_add(field,equal(f->type,"integer")?"maximum":"maxLength",json_object_new_int64((int64_t)f->maximum));
            if(f->pattern)string(field,"pattern",f->pattern);
            if(f->enumeration){J *values=json_object_new_array();json_object_array_add(values,json_object_new_string("ask"));json_object_array_add(values,json_object_new_string("none"));json_object_object_add(field,"enum",values);string(field,"default","none");}
            json_object_object_add(properties,f->name,field);if(f->required)json_object_array_add(required,json_object_new_string(f->name));
        }
        json_object_object_add(schema,"properties",properties);json_object_object_add(schema,"required",required);json_object_object_add(tool,"inputSchema",schema);
        boolean(annotations,"readOnlyHint",t->readonly);boolean(annotations,"destructiveHint",!t->readonly);boolean(annotations,"idempotentHint",1);boolean(annotations,"openWorldHint",!t->readonly);
        json_object_object_add(tool,"annotations",annotations);json_object_array_add(list,tool);
    }
    char *raw=copy_json(list);json_object_put(list);return raw;
}
static J *task_input(J *args,int command,const char *target){
    J *input=json_object_new_object();
    const char *keys[]={"prompt","model_id","project_id","tools"};
    for(size_t i=0;i<4;i++){const char *v=str(args,keys[i]);string(input,keys[i],v?v:equal(keys[i],"tools")?"none":"");}
    if(command)string(input,"origin","command");
    if(target)string(input,"target_chat_id",target);
    if(target&&command&&str(args,"delivery"))string(input,"delivery",str(args,"delivery"));
    if(command&&get(args,"approval"))string(input,"approval",str(args,"approval"));
    if(command&&flag(args,"persistent_shell"))boolean(input,"persistent_shell",1);
    if(command&&flag(args,"ptc_only"))boolean(input,"ptc_only",1);
    if(command&&get(args,"turn_input")&&!catalog_put(input,"turn_input",json_object_get(get(args,"turn_input")))){
        json_object_put(input);return NULL;
    }
    return input;
}
static char *call_tool_mode(void *raw,const char *name,const char *arguments,int native_command){
    dc_native_service *s=raw;const Tool *tool=NULL;for(size_t i=0;i<sizeof tools/sizeof tools[0];i++)if(equal(name,tools[i].name))tool=&tools[i];
    int followup=native_command&&equal(name,command_followup.name);
    if(followup)tool=&command_followup;
    if(native_command&&equal(name,command_start.name))tool=&command_start;
    if(!tool)return tool_error("unknown_native_tool");J *args=dunlin_json_parse(arguments,strlen(arguments));
    if(!valid_arguments(tool,args)){json_object_put(args);return tool_error("arguments_do_not_match_advertised_schema");}
    if(get(args,"turn_input")){
        J *selection=native_command?dc_turn_parse(str(args,"turn_input"),followup,
            str(args,"project_id")!=NULL,flag(args,"ptc_only")):NULL;
        if(!selection){json_object_put(args);return tool_error("invalid_turn_input");}
        json_object_put(selection);
    }
    const char *delivery=str(args,"delivery");
    if(delivery&&(!followup||!dc_delivery_valid(delivery)||
       (delivery[0]=='q'&&!equal(str(args,"prompt"),"[queued]")))){
        json_object_put(args);return tool_error("invalid_delivery_selection");
    }
    if(get(args,"approval")&&!equal(str(args,"tools"),"ask")){
        json_object_put(args);return tool_error("terminal_review_requires_tools_ask");
    }
    if(json_object_object_get_ex(args,"ptc_only",NULL)&&
       (!flag(args,"ptc_only")||!equal(str(args,"approval"),"terminal")||
        !equal(str(args,"tools"),"ask")||flag(args,"persistent_shell")||(!followup&&!str(args,"project_id")))){
        json_object_put(args);return tool_error("ptc_requires_terminal_review_and_project");
    }
    if(get(args,"persistent_shell")){
#if defined(__APPLE__) || defined(__linux__)
        if(!flag(args,"persistent_shell")||!equal(str(args,"approval"),"terminal")||!equal(str(args,"tools"),"ask")){
            json_object_put(args);return tool_error("persistent_shell_requires_terminal_review");
        }
#ifdef __APPLE__
        /* 能力来自实际执行的桌面宿主。独立服务不能仅凭参数启用持久命令。
         * 签名检查不占用任务锁，服务线程退出前宿主和适配器均保持有效。 */
        pthread_mutex_lock(&s->mutex);
        const dc_owner_adapter *adapter=s->adapter;
        struct dc_store *owner=s->inbox_owner;
        pthread_mutex_unlock(&s->mutex);
        if(!native_command||!owner||!adapter||!adapter->shell_available||!adapter->shell_available(owner)){
            json_object_put(args);return tool_error("persistent_shell_unavailable");
        }
#endif
#else
        json_object_put(args);return tool_error("persistent_shell_unavailable");
#endif
    }
    if(followup&&!* (str(args,"prompt")+strspn(str(args,"prompt")," \t\r\n"))){
        json_object_put(args);return tool_error("arguments_do_not_match_advertised_schema");
    }
    pthread_mutex_lock(&s->mutex);char *reply=NULL;const char *task_id=str(args,"task_id");J *job=journal_task(s,task_id);
    if(equal(name,"dunlin_status")){
        J *value=json_object_new_object();boolean(value,"native_owner_ready",s->ready&&!s->faulted&&!s->draining);boolean(value,"storage_fault",s->faulted);string(value,"approval","native-only");json_object_object_add(value,"retained_tasks",json_object_new_int64((int64_t)s->mcp_count));json_object_object_add(value,"task_limit",json_object_new_int(LOCAL_JOBS));reply=tool_result(value,0);
    }else if(equal(name,"dunlin_catalog")){reply=mcp_catalog_locked(s);
    }else if(followup||equal(name,"dunlin_start_task")){
        /* 选型、生成原有请求指纹和持久接纳共用同一把锁。借用的行不能越过解锁点。 */
        if(tool==&command_start){
            J *row=NULL;
            if(!s->ready||s->faulted||get(args,"model_id")||
               dc_provider_catalog_find(get(s->command_catalog,"providers"),get(s->command_catalog,"models"),
                                        str(args,"provider"),str(args,"model"),&row)!=DC_CATALOG_MATCH){
                pthread_mutex_unlock(&s->mutex);json_object_put(args);return NULL;
            }
            if(!catalog_put(args,"model_id",json_object_new_string(str(row,"id")))){
                pthread_mutex_unlock(&s->mutex);json_object_put(args);return NULL;
            }
        }
        const char *id=str(args,"request_id");
        J *canonical=task_input(args,native_command,followup?str(args,"chat_id"):NULL);
        if(!canonical){pthread_mutex_unlock(&s->mutex);json_object_put(args);return NULL;}
        char fingerprint[65];const char *body=json_object_to_json_string_ext(canonical,JSON_C_TO_STRING_PLAIN);dc_sha256(body,strlen(body),fingerprint);
        int continuation=0;J *previous=journal_request(s,id,&continuation);
        if(previous)reply=continuation||!equal(str(previous,"fingerprint"),fingerprint)?tool_error("request_id_conflict"):tool_result(public_job(previous,0,16384),0);
        else if(s->faulted||!s->ready||s->draining)reply=tool_error(s->faulted?"native_storage_unavailable":"native_owner_not_ready");
        else if(!native_command&&s->mcp_count>=LOCAL_JOBS)reply=tool_error("native_task_retention_limit");
        else if(!native_command&&equal(str(canonical,"tools"),"ask")&&!str(args,"project_id"))reply=tool_error("registered_project_required_for_tools");
        else{
            int occupied=0;for(size_t i=0;i<s->count;i++)if(!terminal(s->jobs[i])&&!equal(str(s->jobs[i],"state"),"waiting_budget"))occupied=1;
            if(occupied)reply=tool_error("native_task_already_active");
            else if(!journal_room(s))reply=tool_error("native_task_retention_limit");
            else if(!journal_capacity(s))reply=tool_error("native_storage_unavailable");
            else{
                char nonce[33],id_value[48];
                if(!random_id(nonce))reply=tool_error("native_random_unavailable");
                else{
                    snprintf(id_value,sizeof id_value,"task_%s",nonce);J *created=canonical;canonical=NULL;
                    string(created,"id",id_value);string(created,"request_id",id);string(created,"fingerprint",fingerprint);string(created,"state","queued");string(created,"action",followup?"followup":"start");json_object_object_add(created,"continuations",json_object_new_array());
                    json_object_object_add(created,"version",json_object_new_int(1));s->jobs[s->count++]=created;
                    if(!persist(s,created))reply=tool_error("native_storage_unavailable");
                    else{
                        if(!native_command)s->mcp_count++;
                        if(tool==&command_start)s->selected_start=created;
                        reply=tool_result(public_job(created,0,16384),0);
                    }
                }
            }
        }
        json_object_put(previous);json_object_put(canonical);
    }else if(!job){reply=tool_error(s->faulted?"native_storage_unavailable":"native_task_not_found");
    }else if(equal(name,"dunlin_task_status")){
        size_t offset=(size_t)json_object_get_int64(get(args,"offset")),limit=get(args,"limit")?(size_t)json_object_get_int64(get(args,"limit")):16384;
        if(offset>(get(job,"text")?(size_t)json_object_get_string_len(get(job,"text")):0))reply=tool_error("result_offset_out_of_range");
        else reply=tool_result(job_view(job,offset,limit,native_command),0);
    }else if(equal(name,"dunlin_cancel_task")){
        if(!terminal(job)){boolean(job,"cancel_requested",1);if(equal(str(job,"state"),"queued")&&!flag(job,"dispatched"))string(job,"state","cancelled");if(equal(str(job,"state"),"waiting_budget")){string(job,"state","cancelled");boolean(job,"native_recovery_required",1);}persist(s,job);}
        reply=tool_result(public_job(job,0,16384),0);
    }else if(equal(name,"dunlin_continue_task")){
        int continuation=0;const char *id=str(args,"request_id");J *previous=journal_request(s,id,&continuation);
        if(previous)reply=equal(str(previous,"id"),task_id)&&continuation?tool_result(public_job(job,0,16384),0):tool_error("request_id_conflict");
        else if(s->faulted||!s->ready||s->draining)reply=tool_error(s->faulted?"native_storage_unavailable":"native_owner_not_ready");
        else if(!equal(str(job,"state"),"waiting_budget")||flag(job,"native_recovery_required")||flag(job,"cancel_requested"))reply=tool_error("native_review_required_or_not_budget_paused");
        else if(json_object_array_length(get(job,"continuations"))>=64)reply=tool_error("native_continuation_limit");
        else{
            int occupied=0;for(size_t i=0;i<s->count;i++)if(s->jobs[i]!=job&&!terminal(s->jobs[i])&&!equal(str(s->jobs[i],"state"),"waiting_budget"))occupied=1;
            if(occupied)reply=tool_error("native_task_already_active");
            else if(!journal_capacity(s))reply=tool_error("native_storage_unavailable");
            else{
                J *next=json_object_new_string(id);
                if(!next||json_object_array_add(get(job,"continuations"),next)){
                    json_object_put(next);reply=tool_error("native_storage_unavailable");
                }else{
                    string(job,"state","queued");string(job,"action","continue");
                    reply=persist(s,job)?tool_result(public_job(job,0,16384),0):tool_error("native_storage_unavailable");
                }
            }
        }
        json_object_put(previous);
    }
    json_object_put(job);
    pthread_mutex_unlock(&s->mutex);json_object_put(args);return reply?reply:tool_error("native_operation_unavailable");
}

static char *call_tool(void *raw,const char *name,const char *arguments){return call_tool_mode(raw,name,arguments,0);}
/* 入口已验证分页参数。只在锁内借用服务快照，返回字符串不持有任何目录引用。 */
static char *command_catalog(dc_native_service *s,const char *arguments){
    J *args=dunlin_json_parse(arguments,strlen(arguments));
    if(!args)return NULL;
    const char *section=str(args,"section"),*token=str(args,"snapshot"),*error=NULL;
    J *reply=json_object_new_object(),*data=NULL;
    if(!reply){json_object_put(args);return NULL;}
    pthread_mutex_lock(&s->mutex);
    if(!s->ready||s->faulted)error="native_owner_not_ready";
    else if(token&&!equal(token,s->catalog_token))error="catalog_changed";
    else if(!section)data=json_object_get(s->command_catalog);
    else{
        J *rows=get(s->command_catalog,section);
        size_t total=json_object_array_length(rows);
        int64_t offset=json_object_get_int64(get(args,"offset"));
        if(offset<0||(uint64_t)offset>total)error="catalog_offset_out_of_range";
        else{
            size_t pos=(size_t)offset,end=pos+(size_t)json_object_get_int64(get(args,"limit"));
            if(end>total)end=total;
            data=json_object_new_object();
            J *items=json_object_new_array();
            if(!catalog_put(data,section,items))error="native_catalog_unavailable";
            for(;!error&&pos<end;pos++){
                J *row=json_object_get(json_object_array_get_idx(rows,pos));
                if(json_object_array_add(items,row)){json_object_put(row);error="native_catalog_unavailable";break;}
            }
            if(!error&&(!catalog_put(data,"snapshot",json_object_new_string(s->catalog_token))||
                        !catalog_put(data,"next_offset",json_object_new_int64((int64_t)pos))||
                        !catalog_put(data,"has_more",json_object_new_boolean(pos<total))))error="native_catalog_unavailable";
        }
    }
    if(error){json_object_put(data);data=json_object_new_object();catalog_put(data,"error",json_object_new_string(error));}
    int valid=catalog_put(reply,"ok",json_object_new_boolean(!error));
    const char *raw=catalog_put(reply,"data",data)&&valid?json_object_to_json_string_ext(reply,JSON_C_TO_STRING_PLAIN):NULL;
    char *out=raw?strdup(strlen(raw)>=LOCAL_FRAME?DC_CATALOG_TOO_LARGE:raw):NULL;
    json_object_put(reply);
    pthread_mutex_unlock(&s->mutex);
    json_object_put(args);return out;
}
static char *command_call(void *raw,const char *operation,const char *arguments){
 dc_native_service *s=raw;
 if(equal(operation,"catalog"))return command_catalog(s,arguments);
 if(equal(operation,"inbox")){
    /* 宿主在关闭服务并回收本线程后才释放 owner。此处不持有任务锁进行磁盘 I/O。 */
    pthread_mutex_lock(&s->mutex);
    dc_native_inbox_fn submit=s->ready&&!s->faulted&&!atomic_load(&s->stopping)?s->inbox:NULL;
    struct dc_store *owner=s->inbox_owner;
    pthread_mutex_unlock(&s->mutex);
    return submit?submit(owner,s->root,arguments):NULL;
 }
 if(equal(operation,"request")){
    /* 响应丢失后按原请求号找回任务，不重新提交已消费的队首或附件。 */
    J *query=dunlin_json_parse(arguments,strlen(arguments)),*reply=json_object_new_object();
    const char *key=str(query,"request_id");
    int continuation=0;
    pthread_mutex_lock(&s->mutex);
    J *job=request_id(key)?journal_request(s,key,&continuation):NULL;
    J *value=job&&equal(str(job,"origin"),"command")?job_view(job,0,16384,1):NULL;
    json_object_put(job);
    boolean(reply,"ok",value!=NULL);
    if(!value){value=json_object_new_object();string(value,"error",s->faulted?"native_storage_unavailable":"native_request_not_found");}
    json_object_object_add(reply,"data",value);
    char *out=copy_json(reply);
    json_object_put(reply);json_object_put(query);
    pthread_mutex_unlock(&s->mutex);return out;
 }
 const char *tool=equal(operation,"start")?"dunlin_start_task":equal(operation,"followup")?command_followup.name:equal(operation,"status")?"dunlin_task_status":equal(operation,"cancel")?"dunlin_cancel_task":equal(operation,"continue")?"dunlin_continue_task":NULL;
 if(!tool)return NULL;char *encoded=call_tool_mode(s,tool,arguments,1);if(!encoded)return NULL;
 J *envelope=dunlin_json_parse(encoded,strlen(encoded));free(encoded);
 J *content=get(envelope,"content"),*first=json_object_array_get_idx(content,0);const char *text=str(first,"text");J *value=text?dunlin_json_parse(text,strlen(text)):NULL,*reply=json_object_new_object();boolean(reply,"ok",value&&!flag(envelope,"isError"));
 if(value)json_object_object_add(reply,"data",value);char *out=copy_json(reply);json_object_put(reply);json_object_put(envelope);return out;
}
static int valid_stored_job(J *job,const char *filename){
    if(!json_object_is_type(job,json_type_object)||(!json_object_is_type(get(job,"version"),json_type_int)||json_object_get_int(get(job,"version"))!=1))return 0;
    const char *id=str(job,"id"),*request=str(job,"request_id"),*fingerprint=str(job,"fingerprint"),*state=str(job,"state"),*prompt=str(job,"prompt"),*mode=str(job,"tools");
    if(!identifier(id,64)||strncmp(id,"task_",5)||!request_id(request)||!fingerprint||strlen(fingerprint)!=64||strspn(fingerprint,"0123456789abcdef")!=64||!prompt||codepoints(prompt,strlen(prompt))>16384||!enum_value(mode?mode:"","ask|none"))return 0;
    const char *target=str(job,"target_chat_id"),*origin=str(job,"origin"),*action=str(job,"action");
    if(json_object_object_get_ex(job,"turn_input",NULL)){
        const char *project=str(job,"project_id");
        J *selection=equal(origin,"command")?dc_turn_parse(dc_turn_text(get(job,"turn_input")),target!=NULL,
            project&&*project,flag(job,"ptc_only")):NULL;
        if(!selection)return 0;
        json_object_put(selection);
    }
    if(json_object_object_get_ex(job,"delivery",NULL)){
        const char *token=str(job,"delivery");
        if(!target||!dc_delivery_valid(token)||json_object_get_string_len(get(job,"delivery"))!=65||
           (token[0]=='q'&&strcmp(prompt,"[queued]")))return 0;
    }
    if(!str(job,"model_id")||!str(job,"project_id")||(get(job,"origin")&&!equal(origin,"command"))||
       (get(job,"target_chat_id")&&(!identifier(target,64)||!equal(origin,"command")||*str(job,"model_id")||*str(job,"project_id")))||
       (target&&equal(action,"start"))||(!target&&equal(action,"followup")))return 0;
    if(get(job,"approval")&&(!equal(origin,"command")||!equal(mode,"ask")||
       (!equal(str(job,"approval"),"terminal")&&!(target&&equal(str(job,"approval"),"saved")))))return 0;
    J *shell=NULL;
    if(json_object_object_get_ex(job,"persistent_shell",&shell)&&
       (!json_object_is_type(shell,json_type_boolean)||!json_object_get_boolean(shell)||
        !equal(origin,"command")||!equal(mode,"ask")||!equal(str(job,"approval"),"terminal")))return 0;
    J *ptc=NULL;
    if(json_object_object_get_ex(job,"ptc_only",&ptc)&&
       (!json_object_is_type(ptc,json_type_boolean)||!json_object_get_boolean(ptc)||shell||
        !equal(origin,"command")||!equal(mode,"ask")||!equal(str(job,"approval"),"terminal")||
        (!target&&!*str(job,"project_id"))))return 0;
    J *canonical=task_input(job,origin!=NULL,target);
    if(!canonical)return 0;
    const char *body=json_object_to_json_string_ext(canonical,JSON_C_TO_STRING_PLAIN);char actual[65];dc_sha256(body,strlen(body),actual);json_object_put(canonical);if(strcmp(actual,fingerprint))return 0;
    const char *model=str(job,"model_id"),*project=str(job,"project_id");if((*model&&!identifier(model,128))||(*project&&!identifier(project,128))||!strlen(prompt))return 0;
    const char *booleans[]={"cancel_requested","dispatched","execution_started","native_recovery_required","result_truncated","credential_redacted"};
    for(size_t i=0;i<sizeof booleans/sizeof booleans[0];i++){J *v=NULL;if(json_object_object_get_ex(job,booleans[i],&v)&&!json_object_is_type(v,json_type_boolean))return 0;}
    if(!enum_value(action?action:"invalid","start|followup|continue|"))return 0;
    char expected[96];snprintf(expected,sizeof expected,"%s.json",id);if(strcmp(expected,filename))return 0;
    if(!enum_value(state?state:"","queued|running|waiting_credential|waiting_approval|waiting_budget|completed|failed|cancelled|unknown|interrupted"))return 0;
    J *ids=get(job,"continuations");if(!json_object_is_type(ids,json_type_array)||json_object_array_length(ids)>64)return 0;
    for(size_t i=0;i<json_object_array_length(ids);i++){J *item=json_object_array_get_idx(ids,i);if(!json_object_is_type(item,json_type_string)||!request_id(json_object_get_string(item))||equal(json_object_get_string(item),request))return 0;for(size_t k=0;k<i;k++)if(equal(json_object_get_string(item),json_object_get_string(json_object_array_get_idx(ids,k))))return 0;}
    J *text=get(job,"text");if(text&&(!json_object_is_type(text,json_type_string)||json_object_get_string_len(text)>LOCAL_RESULT))return 0;
    return 1;
}
static int load_jobs(dc_native_service *s){
    int duplicate=openat(s->records,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);if(duplicate<0)return 0;DIR *directory=fdopendir(duplicate);if(!directory){close(duplicate);return 0;}int ok=1;
    ok=journal_load(s,directory);
    closedir(directory);
    /* 先核对所有旧请求和原件，再改变可能已派发任务的状态。 */
    for(size_t i=0;ok&&i<s->count;i++){
        J *job=s->jobs[i];
        if(!terminal(job)&&!equal(str(job,"state"),"waiting_budget")){
            string(job,"state","interrupted");string(job,"action","");boolean(job,"native_recovery_required",1);
            if(!persist(s,job)){ok=0;break;}
        }
    }
    return ok;
}
void dc_native_service_drain(dc_native_service *s){
    if(!s)return;
    pthread_mutex_lock(&s->mutex);
    s->draining=1;
    pthread_mutex_unlock(&s->mutex);
}
char *dc_native_service_take(dc_native_service *s){
    if(!s)return NULL;pthread_mutex_lock(&s->mutex);char *result=NULL;
    if(!s->faulted&&!atomic_load(&s->stopping))for(size_t i=0;i<s->count;i++){
        J *job=s->jobs[i];if(!equal(str(job,"state"),"queued"))continue;
        if(flag(job,"cancel_requested")){string(job,"state","cancelled");persist(s,job);continue;}
        if(!s->ready)continue;
        const char *action=str(job,"action");J *work=json_object_new_object();string(work,"operation",action);
        const char *keys[]={"id","prompt","model_id","project_id","tools","chat_id","bound_model_id","bound_project_id","origin","target_chat_id","approval"};
        for(size_t n=0;n<sizeof keys/sizeof keys[0];n++){const char *value=str(job,keys[n]);if(value)string(work,keys[n],value);}
        /* 只有首次继续聊天可以取这份材料。轮数暂停后继续时只读冻结输入。 */
        if(equal(action,"followup")&&str(job,"delivery"))string(work,"delivery",str(job,"delivery"));
        if(!equal(action,"continue")&&get(job,"turn_input")&&
           !catalog_put(work,"turn_input",json_object_get(get(job,"turn_input")))){
            json_object_put(work);break;
        }
#ifdef __APPLE__
        /* GUI 使用字符串字典领取任务。仅转换投递表示，日志与请求指纹仍是布尔值。 */
        if(flag(job,"persistent_shell"))string(work,"persistent_shell","true");
#else
        if(flag(job,"persistent_shell"))boolean(work,"persistent_shell",1);
#endif
        if(flag(job,"ptc_only"))string(work,"ptc_only","true");
        string(job,"state","running");string(job,"action","");boolean(job,"dispatched",1);
        if(persist(s,job))result=copy_json(work);json_object_put(work);break;
    }
    pthread_mutex_unlock(&s->mutex);return result;
}
/* 投影只保留公开标量。引用在安装前由临时视图持有，安装后只在服务锁内使用。 */
static int catalog_selector(J *row,J *source,const char *key){
    J *v=NULL;
    if(!json_object_object_get_ex(source,key,&v))return 1;
    const char *value=str(source,key);
    if(equal(key,"model")?(!value||!*value||strlen(value)>512):!identifier(value,128))return 0;
    return catalog_put(row,key,json_object_get(v));
}
static J *catalog_rows(J *input,const char *section,size_t limit,int command){
    J *rows=json_object_new_array(),*source=NULL;
    if(!rows)return NULL;
    if(!json_object_object_get_ex(input,section,&source)&&equal(section,"providers"))return rows;
    if(!json_object_is_type(source,json_type_array)||json_object_array_length(source)>limit)goto fail;
    for(size_t i=0;i<json_object_array_length(source);i++){
        J *src=json_object_array_get_idx(source,i);
        const char *name=str(src,"name");
        if(!identifier(str(src,"id"),128)||!name||strlen(name)>1024)goto fail;
        J *row=json_object_new_object();
        if(!row||json_object_array_add(rows,row)){json_object_put(row);goto fail;}
        if(!catalog_put(row,"id",json_object_get(get(src,"id")))||
           !catalog_put(row,"name",json_object_get(get(src,"name"))))goto fail;
        if(equal(section,"projects")){
            J *available=NULL;
            if(json_object_object_get_ex(src,"available",&available)&&!json_object_is_type(available,json_type_boolean))goto fail;
            if(!catalog_put(row,"available",json_object_new_boolean(flag(src,"available"))))goto fail;
        }else if(equal(section,"providers")){
            if(!catalog_selector(row,src,"routeID"))goto fail;
        }else if(command&&(!catalog_selector(row,src,"providerID")||!catalog_selector(row,src,"model")))goto fail;
    }
    return rows;
 fail:
    json_object_put(rows);return NULL;
}
int dc_native_service_catalog(dc_native_service *s,const char *raw,int ready){
    if(!s)return 0;
    size_t n=raw?strnlen(raw,CATALOG_BYTES+1):0;
    J *input=n&&n<=CATALOG_BYTES?dunlin_json_parse(raw,n):NULL;
    J *mcp=s->mcp_enabled?json_object_new_object():NULL,*command=json_object_new_object();
    int ok=json_object_is_type(input,json_type_object)&&command&&
        catalog_put(command,"models",catalog_rows(input,"models",1000,1))&&
        catalog_put(command,"projects",catalog_rows(input,"projects",4096,1))&&
        catalog_put(command,"providers",catalog_rows(input,"providers",256,1));
    /* 只启用 Command 的宿主不需要第二份模型视图。 */
    if(ok&&s->mcp_enabled){
        ok=mcp&&catalog_put(mcp,"models",catalog_rows(input,"models",1000,0))&&
           catalog_put(mcp,"projects",json_object_get(get(command,"projects")));
    }
    json_object_put(input);

    pthread_mutex_lock(&s->mutex);
    /* GUI 会反复发布同一目录，字典键顺序或私有字段变化不应使翻页失效。 */
    if(!ok||!s->catalog_token[0]||(s->ready&&!ready)||!json_object_equal(command,s->command_catalog)){
        if(ok&&!random_id(s->catalog_token))ok=0;
        if(!ok)s->catalog_token[0]=0;
        json_object_put(s->catalog);json_object_put(s->command_catalog);
        s->catalog=ok?mcp:NULL;s->command_catalog=ok?command:NULL;
        if(ok){mcp=NULL;command=NULL;}
        /* 单写者最多有一个未绑定的启动请求。换代时终结尚未取走的请求，
         * 已取走的只能拒绝旧绑定，仍由原宿主处理取消和终态。 */
        J *job=s->selected_start;
        s->selected_start=NULL;
        if(job&&equal(str(job,"state"),"queued")&&!flag(job,"dispatched")){
            string(job,"state","failed");string(job,"action","");string(job,"text","catalog_changed");
            if(!persist(s,job))ok=0;
        }
    }
    s->ready=ok&&ready&&!s->faulted;
    pthread_mutex_unlock(&s->mutex);
    json_object_put(mcp);json_object_put(command);
    return ok;
}
int dc_native_service_bind(dc_native_service *s,const char *task,const char *chat,const char *model,const char *project){
    if(!s||!identifier(chat,128)||!identifier(model,128)||(project&&*project&&!identifier(project,128)))return 0;
    pthread_mutex_lock(&s->mutex);J *job=job_by_id(s,task);int ok=job&&!terminal(job)&&
        (!str(job,"chat_id")||equal(str(job,"chat_id"),chat))&&
        (!str(job,"target_chat_id")||equal(str(job,"target_chat_id"),chat));
    if(ok&&equal(str(job,"origin"),"command")&&!get(job,"target_chat_id")&&!get(job,"chat_id")){
        ok=s->ready&&!s->faulted&&s->selected_start==job&&flag(job,"dispatched")&&
           equal(str(job,"model_id"),model)&&equal(str(job,"project_id"),project?project:"");
    }
    if(ok){string(job,"chat_id",chat);string(job,"bound_model_id",model);string(job,"bound_project_id",project);ok=persist(s,job);}
#ifdef __linux__
    if(ok)snprintf(s->bound_chat,sizeof s->bound_chat,"%s",strlen(chat)<=64?chat:"");
#endif
    if(ok&&job==s->selected_start)s->selected_start=NULL;
    pthread_mutex_unlock(&s->mutex);return ok;
}
int dc_native_service_progress(dc_native_service *s,const char *task,const char *phase){
    if(!s||!enum_value(phase?phase:"","running|waiting_approval|waiting_credential"))return 0;
    pthread_mutex_lock(&s->mutex);J *job=job_by_id(s,task);
    int ok=job&&flag(job,"dispatched")&&!terminal(job)&&!s->faulted;
    if(ok){
        const char *previous=str(job,"state");
        int changed=!equal(previous,phase);
        if(equal(phase,"waiting_credential")){
            if(equal(previous,"running")&&!get(job,"execution_started")&&
               !json_object_array_length(get(job,"continuations"))){
                boolean(job,"execution_started",0);
                changed=1;
            }
        }else if(!flag(job,"execution_started")){
            boolean(job,"execution_started",1);
            changed=1;
        }
        if(changed){string(job,"state",phase);ok=persist(s,job);}
    }
    pthread_mutex_unlock(&s->mutex);return ok;
}
int dc_native_service_cancelled(dc_native_service *s,const char *task){
    if(!s)return 1;pthread_mutex_lock(&s->mutex);J *job=job_by_id(s,task);int value=!job||s->faulted||atomic_load(&s->stopping)||flag(job,"cancel_requested")||terminal(job);pthread_mutex_unlock(&s->mutex);return value;
}
static int terminal_review(J *job){
    return equal(str(job,"origin"),"command")&&(equal(str(job,"approval"),"terminal")||
        (str(job,"target_chat_id")&&equal(str(job,"approval"),"saved")));
}
static void review_clear(Review *review){
    free(review->tool);free(review->arguments);*review=(Review){0};
}
static int review_audit(dc_native_service *s,const char *phase){
    Review *r=&s->review;
    J *entry=json_object_new_object();
    if(!entry)return 0;
    string(entry,"id",r->id);string(entry,"tool",r->tool);string(entry,"digest",r->digest);
    string(entry,"state",phase);
    json_object_object_add(r->job,"terminal_review",entry);
    return persist(s,r->job);
}
int dc_native_service_review_begin(dc_native_service *s,const char *task,const char *tool,
                                  const char *arguments,unsigned timeout){
    if(!s||!identifier(tool,256)||!arguments||strlen(arguments)>65536||!timeout||timeout>120000)return 0;
    pthread_mutex_lock(&s->mutex);
    J *job=job_by_id(s,task);Review *r=&s->review;
    int ok=!r->job&&!s->faulted&&!atomic_load(&s->stopping)&&terminal_review(job)&&
        !terminal(job)&&!flag(job,"cancel_requested");
    if(ok){
        if(s->review_owner_job!=job){s->review_owner_job=job;s->review_owner_peer=0;}
        r->job=job;r->tool=strdup(tool);r->arguments=strdup(arguments);
        r->deadline=clock_ms()+timeout;
        dc_sha256(arguments,strlen(arguments),r->digest);
        ok=r->tool&&r->arguments&&random_id(r->id);
        if(ok){boolean(job,"execution_started",1);string(job,"state","waiting_approval");ok=review_audit(s,"waiting");}
        if(!ok)review_clear(r);
    }
    pthread_mutex_unlock(&s->mutex);
    return ok;
}
/* 在任务锁内判断同一个审阅的终止原因。终端观察到超时后可能先于宿主轮询关闭连接。 */
static const char *review_end(dc_native_service *s,int cancelled){
    Review *r=&s->review;
    if(cancelled||flag(r->job,"cancel_requested")||atomic_load(&s->stopping))return "cancelled";
    if(s->faulted||terminal(r->job))return "unavailable";
    if(!r->decision&&clock_ms()>=r->deadline)return "expired";
    return NULL;
}
int dc_native_service_review_poll(dc_native_service *s,const char *task,int cancelled){
    if(!s)return 0;
    pthread_mutex_lock(&s->mutex);
    Review *r=&s->review;int result=0;
    if(r->job&&equal(str(r->job,"id"),task)){
        const char *end=review_end(s,cancelled);
        if(end){if(!s->faulted&&!terminal(r->job))review_audit(s,end);review_clear(r);}
        else if(r->decision){result=r->decision==1;review_clear(r);}
        else result=-1;
    }
    pthread_mutex_unlock(&s->mutex);
    return result;
}
static char *review_call(dc_native_service *s,uint64_t peer,const char *op,const char *raw){
    J *args=dunlin_json_parse(raw,strlen(raw)),*reply=json_object_new_object(),*out=json_object_new_object();
    pthread_mutex_lock(&s->mutex);
    J *job=journal_task(s,str(args,"task_id"));Review *r=&s->review;
    const char *error=NULL;
    int current=r->job&&r->job==job&&!r->decision&&clock_ms()<r->deadline&&
        !flag(job,"cancel_requested")&&!terminal(job);
    if(!terminal_review(job)||s->faulted)error="terminal_review_unavailable";
    else if(equal(op,"review.get")){
        string(out,"state",str(job,"state"));
        /* 传输终态保留 failed。只有诊断和该动作的终端回执都明确拒绝，
         * 才能把终止原因显示为人工拒绝，避免把失联、超时误判成用户决定。 */
        if(equal(str(job,"state"),"failed")&&equal(str(get(job,"diagnostic"),"status"),"denied")&&
           equal(str(get(job,"terminal_review"),"state"),"denied"))boolean(out,"review_denied",1);
        if(current){
            if(s->review_owner_peer&&s->review_owner_peer!=peer)error="terminal_review_taken";
            else{
                if(!r->peer){
                    r->peer=peer;s->review_owner_peer=peer;
                    if(!review_audit(s,"presented"))error="terminal_review_unavailable";
                }
                if(!error){
                    string(out,"review_id",r->id);string(out,"digest",r->digest);
                    string(out,"tool",r->tool);string(out,"arguments",r->arguments);
                    uint64_t now=clock_ms();
                    json_object_object_add(out,"remaining_ms",json_object_new_int64(r->deadline>now?r->deadline-now:0));
                }
            }
        }
    }else if(!current||r->peer!=peer||!equal(str(args,"review_id"),r->id)||!equal(str(args,"digest"),r->digest)){
        error="terminal_review_stale_or_mismatched";
    }else{
        int allowed=flag(args,"allow");
        if(review_audit(s,allowed?"allowed":"denied"))r->decision=allowed?1:-1;
        else error="terminal_review_unavailable";
    }
    json_object_put(job);
    pthread_mutex_unlock(&s->mutex);
    boolean(reply,"ok",!error);
    if(error)string(out,"error",error);
    json_object_object_add(reply,"data",out);
    char *result=copy_json(reply);json_object_put(reply);json_object_put(args);return result;
}
static void review_disconnect(dc_native_service *s,uint64_t peer){
    pthread_mutex_lock(&s->mutex);
    if(s->review_owner_peer==peer){
        if(s->review.peer==peer&&!s->review.decision){
            if(!s->faulted&&!terminal(s->review.job)){
                const char *end=review_end(s,0);
                review_audit(s,end?end:"disconnected");
            }
            s->review.decision=-1;
        }
        s->review_owner_peer=0;
    }
    pthread_mutex_unlock(&s->mutex);
}
int dc_native_service_finish(dc_native_service *s,const char *task,const char *state,const char *text,size_t length,int redacted){
    return dc_native_service_finish_with_diagnostic(s,task,state,text,length,redacted,NULL);
}
int dc_native_service_finish_with_diagnostic(dc_native_service *s,const char *task,const char *state,const char *text,size_t length,int redacted,const char *diagnostic){
    if(!s||!enum_value(state?state:"","completed|waiting_budget|failed|cancelled|unknown")||(!text&&length))return 0;
    pthread_mutex_lock(&s->mutex);J *job=job_by_id(s,task);int ok=job&&!terminal(job)&&!s->faulted;
    if(ok){
        size_t n=length>LOCAL_RESULT?LOCAL_RESULT:length;while(n&&n<length&&((unsigned char)text[n]&0xc0)==0x80)n--;
        json_object_object_add(job,"text",json_object_new_string_len(text?text:"",(int)n));boolean(job,"result_truncated",n<length);boolean(job,"credential_redacted",redacted);
        if(equal(state,"waiting_budget")&&flag(job,"cancel_requested"))state="cancelled";
        if(equal(state,"completed")||equal(state,"waiting_budget")||equal(state,"unknown"))
            boolean(job,"execution_started",1);
        if(equal(state,"failed")&&equal(str(job,"origin"),"command")&&diagnostic){
            size_t bytes=strnlen(diagnostic,1025);
            J *facts=bytes&&bytes<=1024?dunlin_json_parse(diagnostic,bytes):NULL;
            if(valid_diagnostic(facts))catalog_put(job,"diagnostic",facts);
            else json_object_put(facts);
        }
        string(job,"state",state);if(equal(state,"unknown")||(equal(state,"cancelled")&&flag(job,"dispatched")))boolean(job,"native_recovery_required",1);ok=persist(s,job);
    }
    pthread_mutex_unlock(&s->mutex);return ok;
}
const char *dc_native_service_descriptor(dc_native_service *s){return s?s->descriptor:NULL;}

typedef struct {int fd,eof;dc_mcp_server_session *session;char *input,*output;size_t used,sent,output_size;uint64_t last,id;} Peer;
static void peer_close(dc_native_service *s,Peer *p){
    if(p->fd>=0){
#ifdef __linux__
        pthread_mutex_lock(&s->mutex);
        if(s->shell.peer==p->id){
            json_object_put(s->shell.id);
            memset(&s->shell,0,sizeof s->shell);
        }
        pthread_mutex_unlock(&s->mutex);
#endif
        review_disconnect(s,p->id);close(p->fd);
    }
    dc_mcp_server_session_close(p->session);free(p->input);free(p->output);memset(p,0,sizeof *p);p->fd=-1;
}
typedef struct {dc_native_service *service;uint64_t peer;} CommandPeer;
static char *peer_command(void *raw,const char *operation,const char *arguments){
    CommandPeer *peer=raw;
    if(!strncmp(operation,"review.",7))return review_call(peer->service,peer->peer,operation,arguments);
    return command_call(peer->service,operation,arguments);
}
static int socket_options(int fd){
    if(fcntl(fd,F_SETFD,FD_CLOEXEC)<0||fcntl(fd,F_SETFL,fcntl(fd,F_GETFL)|O_NONBLOCK)<0)return 0;
#ifdef SO_NOSIGPIPE
    int one=1;if(setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&one,sizeof one))return 0;
#endif
    return 1;
}
static int peer_output(Peer *p,const char *response){
    size_t n=strlen(response);if(n>=LOCAL_FRAME||p->output_size-p->sent>LOCAL_FRAME-n-1)return 0;
    size_t pending=p->output_size-p->sent;char *next=malloc(pending+n+1);if(!next)return 0;
    if(pending)memcpy(next,p->output+p->sent,pending);memcpy(next+pending,response,n);next[pending+n]='\n';free(p->output);p->output=next;p->output_size=pending+n+1;p->sent=0;return 1;
}
#if defined(__APPLE__) || defined(__linux__)
#include "owner.inc"
#endif
static int peer_read(dc_native_service *s,Peer *p){
    char bytes[8192];ssize_t got=recv(p->fd,bytes,sizeof bytes,0);if(got<0)return errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR;
    if(!got){p->eof=1;return p->used==0;}p->last=clock_ms();
    for(ssize_t i=0;i<got;i++){
        char byte=bytes[i];if(byte=='\n'){
            size_t n=p->used;if(n&&p->input[n-1]=='\r')n--;char *response=NULL;
            if(s->command_enabled&&dc_command_request(p->input,n)){
#if defined(__APPLE__) || defined(__linux__)
                if(!owner_frame(s,p,p->input,n,&response))
#endif
                {CommandPeer connection={s,p->id};dc_command_host_v1 host={&connection,peer_command};response=dc_command_handle_local(&host,p->input,n);}
            }
            else if(s->mcp_enabled)response=dc_mcp_server_handle(p->session,p->input,n);
            else {dc_command_host_v1 host={s,command_call};response=dc_command_handle(&host,p->input,n);}p->used=0;
            if(response){int ok=peer_output(p,response);free(response);if(!ok)return 0;}
        }else{if(p->used==LOCAL_FRAME)return 0;p->input[p->used++]=byte;}
    }return 1;
}
static int peer_write(Peer *p){
#ifdef MSG_NOSIGNAL
    ssize_t n=send(p->fd,p->output+p->sent,p->output_size-p->sent,MSG_NOSIGNAL);
#else
    ssize_t n=send(p->fd,p->output+p->sent,p->output_size-p->sent,0);
#endif
    if(n<0)return errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR;if(!n)return 0;p->sent+=(size_t)n;p->last=clock_ms();
    if(p->sent==p->output_size){free(p->output);p->output=NULL;p->sent=p->output_size=0;}return 1;
}
static void *serve(void *raw){
    dc_native_service *s=raw;Peer peers[LOCAL_PEERS];memset(peers,0,sizeof peers);for(size_t i=0;i<LOCAL_PEERS;i++)peers[i].fd=-1;
    uint64_t next_peer=0;
    dc_mcp_server_host host={s,tool_catalog,call_tool};
    while(!atomic_load(&s->stopping)){
        struct pollfd fds[LOCAL_PEERS+1];fds[0]=(struct pollfd){s->listener,POLLIN,0};
        for(size_t i=0;i<LOCAL_PEERS;i++)fds[i+1]=(struct pollfd){peers[i].fd,(short)((!peers[i].eof?POLLIN:0)|(peers[i].output_size?POLLOUT:0)),0};
        int ready=poll(fds,LOCAL_PEERS+1,50);if(ready<0&&errno!=EINTR)break;
        if(fds[0].revents&POLLIN){
            int fd=accept(s->listener,NULL,NULL);if(fd>=0){
                size_t slot;for(slot=0;slot<LOCAL_PEERS;slot++)if(peers[slot].fd<0)break;
                if(slot==LOCAL_PEERS||!dc_local_peer_is_current_user(fd)||!socket_options(fd))close(fd);
                else{
                    Peer *p=&peers[slot];p->fd=fd;p->id=++next_peer;p->input=malloc(LOCAL_FRAME);p->session=dc_mcp_server_session_open(&host);p->last=clock_ms();
                    if(!p->input||!p->session)peer_close(s,p);
                }
            }
        }
        for(size_t i=0;i<LOCAL_PEERS;i++){
            Peer *p=&peers[i];if(p->fd<0)continue;int ok=1;short events=fds[i+1].revents;
#ifdef __linux__
            if(!shell_response(s,p,events))ok=0;
#endif
            if(ok&&(events&POLLIN))ok=peer_read(s,p);
            if(ok&&(events&POLLOUT)&&p->output_size)ok=peer_write(p);
            if(events&(POLLERR|POLLNVAL))ok=0;
            if((events&POLLHUP)&&!(events&POLLIN))p->eof=1;
            pthread_mutex_lock(&s->mutex);
            int reviewing=s->review_owner_peer==p->id&&s->review.job&&!s->review.decision;
            pthread_mutex_unlock(&s->mutex);
            if(!ok||(p->eof&&!p->output_size)||clock_ms()-p->last>(reviewing?125000:30000))peer_close(s,p);
        }
    }
    for(size_t i=0;i<LOCAL_PEERS;i++)peer_close(s,&peers[i]);return NULL;
}
static int safe_child_directory(int parent,const char *name){
    if(mkdirat(parent,name,0700)&&errno!=EEXIST)return -1;
    int fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(!private_fd(fd,1)){if(fd>=0)close(fd);return -1;}return fd;
}
dc_native_service *dc_native_service_open(const char *directory){return dc_native_service_open_modes(directory,1,0);}
int dc_native_service_set_inbox(dc_native_service *s,struct dc_store *owner,dc_native_inbox_fn inbox){
    if(!s||!owner||!inbox)return 0;
    pthread_mutex_lock(&s->mutex);
    int ok=s->command_enabled&&!s->ready&&!s->inbox&&!s->faulted&&!atomic_load(&s->stopping);
    if(ok){
#if defined(__APPLE__) || defined(__linux__)
        /* 登录时固定数据库文件身份。其他宿主没有桌面库时仍保留原收件箱。 */
        struct stat db;
        s->adapter=dc_owner_for_inbox(inbox);
        if(s->adapter&&!fstatat(s->root,s->adapter->database,&db,AT_SYMLINK_NOFOLLOW)&&S_ISREG(db.st_mode)){
            s->owner_db_dev=db.st_dev;
            s->owner_db_ino=db.st_ino;
        }
#endif
        s->inbox=inbox;s->inbox_owner=owner;
    }
    pthread_mutex_unlock(&s->mutex);
    return ok;
}
dc_native_service *dc_native_service_open_modes(const char *directory,int enable_mcp,int enable_command){
    dc_native_service_options_v1 options={"MCP Jobs","dunlin-mcp",enable_mcp,enable_command};return dc_native_service_open_with_options(directory,&options);
}
dc_native_service *dc_native_service_open_with_options(const char *directory,const dc_native_service_options_v1 *options){
    if(!options||!options->journal_name||!*options->journal_name||strlen(options->journal_name)>64||strspn(options->journal_name,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 _-")!=strlen(options->journal_name)||!options->runtime_namespace||!*options->runtime_namespace||strlen(options->runtime_namespace)>32||strspn(options->runtime_namespace,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")!=strlen(options->runtime_namespace))return NULL;
    int enable_mcp=options->enable_mcp,enable_command=options->enable_command;
    if((enable_mcp!=0&&enable_mcp!=1)||(enable_command!=0&&enable_command!=1)||(!enable_mcp&&!enable_command))return NULL;
    if(!directory||directory[0]!='/')return NULL;dc_native_service *s=calloc(1,sizeof *s);if(!s)return NULL;
    s->mcp_enabled=enable_mcp;s->command_enabled=enable_command;s->root=s->records=s->lease=s->listener=s->runtime=s->index_fd=-1;pthread_mutex_init(&s->mutex,NULL);atomic_init(&s->stopping,0);
    s->root=open(directory,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(!private_fd(s->root,1))goto fail;
    s->records=safe_child_directory(s->root,options->journal_name);if(s->records<0)goto fail;
    s->lease=openat(s->records,"owner.lock",O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);if(!private_fd(s->lease,0)||flock(s->lease,LOCK_EX|LOCK_NB))goto fail;
    s->catalog=json_object_new_object();json_object_object_add(s->catalog,"models",json_object_new_array());json_object_object_add(s->catalog,"projects",json_object_new_array());
    s->command_catalog=json_object_new_object();json_object_object_add(s->command_catalog,"providers",json_object_new_array());json_object_object_add(s->command_catalog,"models",json_object_new_array());
    if(!clean_partial_writes(s->root)||!clean_partial_writes(s->records)||!load_jobs(s)||!random_id(s->instance))goto fail;
    int temporary=open("/tmp",O_RDONLY|O_DIRECTORY|O_CLOEXEC);if(temporary<0)goto fail;
    char runtime_name[64];snprintf(runtime_name,sizeof runtime_name,"%s-%lu",options->runtime_namespace,(unsigned long)geteuid());s->runtime=safe_child_directory(temporary,runtime_name);close(temporary);if(s->runtime<0)goto fail;
    snprintf(s->socket_name,sizeof s->socket_name,"session-%ld-%s.sock",(long)getpid(),s->instance);
    if(snprintf(s->socket_path,sizeof s->socket_path,"/tmp/%s/%s",runtime_name,s->socket_name)>=(int)sizeof s->socket_path)goto fail;
    s->listener=socket(AF_UNIX,SOCK_STREAM,0);if(s->listener<0||!socket_options(s->listener))goto fail;
    struct sockaddr_un address;memset(&address,0,sizeof address);address.sun_family=AF_UNIX;if(strlen(s->socket_path)>=sizeof address.sun_path)goto fail;memcpy(address.sun_path,s->socket_path,strlen(s->socket_path)+1);
    if(bind(s->listener,(struct sockaddr*)&address,sizeof address))goto fail;s->bound=1;
    if(chmod(s->socket_path,0600)||listen(s->listener,LOCAL_PEERS))goto fail;
    struct stat st;
    if(enable_mcp){
     if(snprintf(s->descriptor,sizeof s->descriptor,"%s/mcp-server.json",directory)>=(int)sizeof s->descriptor)goto fail;
     J *descriptor=json_object_new_object();string(descriptor,"protocol","dunlin.mcp.local.v1");string(descriptor,"socket",s->socket_path);string(descriptor,"instance",s->instance);json_object_object_add(descriptor,"pid",json_object_new_int64((int64_t)getpid()));
     int saved=atomic_json(s->root,"mcp-server.json",descriptor);json_object_put(descriptor);if(!saved)goto fail;
     if(fstatat(s->root,"mcp-server.json",&st,AT_SYMLINK_NOFOLLOW))goto fail;s->published=1;s->descriptor_dev=st.st_dev;s->descriptor_ino=st.st_ino;
    }
    if(enable_command){
     if(snprintf(s->command_descriptor,sizeof s->command_descriptor,"%s/command-server.json",directory)>=(int)sizeof s->command_descriptor)goto fail;
     J *descriptor=json_object_new_object();string(descriptor,"protocol","dunlin.command.local.v1");string(descriptor,"socket",s->socket_path);string(descriptor,"instance",s->instance);json_object_object_add(descriptor,"pid",json_object_new_int64((int64_t)getpid()));
     int saved=atomic_json(s->root,"command-server.json",descriptor);json_object_put(descriptor);if(!saved)goto fail;
     if(fstatat(s->root,"command-server.json",&st,AT_SYMLINK_NOFOLLOW))goto fail;s->command_published=1;s->command_dev=st.st_dev;s->command_ino=st.st_ino;
    }
    if(pthread_create(&s->thread,NULL,serve,s))goto fail;s->thread_started=1;return s;
 fail:dc_native_service_close(s);return NULL;
}
void dc_native_service_close(dc_native_service *s){
    if(!s)return;atomic_store(&s->stopping,1);if(s->thread_started)pthread_join(s->thread,NULL);
    pthread_mutex_lock(&s->mutex);
    review_clear(&s->review);
    for(size_t i=0;i<s->count;i++){
        J *job=s->jobs[i];if(s->thread_started&&!terminal(job)&&!equal(str(job,"state"),"waiting_budget")){string(job,"state","interrupted");boolean(job,"native_recovery_required",1);persist(s,job);}json_object_put(job);
    }
    json_object_put(s->catalog);json_object_put(s->command_catalog);pthread_mutex_unlock(&s->mutex);
    if(s->listener>=0)close(s->listener);
    if(s->bound&&s->runtime>=0)unlinkat(s->runtime,s->socket_name,0);
    if(s->published&&s->root>=0){struct stat st;if(!fstatat(s->root,"mcp-server.json",&st,AT_SYMLINK_NOFOLLOW)&&st.st_dev==s->descriptor_dev&&st.st_ino==s->descriptor_ino)unlinkat(s->root,"mcp-server.json",0);}
    if(s->command_published&&s->root>=0){struct stat st;if(!fstatat(s->root,"command-server.json",&st,AT_SYMLINK_NOFOLLOW)&&st.st_dev==s->command_dev&&st.st_ino==s->command_ino)unlinkat(s->root,"command-server.json",0);}
    if(s->index_fd>=0)close(s->index_fd);
    if(s->lease>=0)close(s->lease);if(s->records>=0)close(s->records);if(s->root>=0)close(s->root);if(s->runtime>=0)close(s->runtime);
    pthread_mutex_destroy(&s->mutex);free(s);
}
