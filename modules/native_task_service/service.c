#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "dunlin/native_task_service.h"
#include "dunlin/mcp_server.h"
#include "dunlin/native_command.h"
#include "dunlin/local_transport.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <sys/types.h>
#include <sys/stat.h>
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
#define LOCAL_FRAME 1048576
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
    int thread_started,root,records,lease,listener,bound,published,ready,faulted,mcp_enabled,command_enabled,command_published;
    char command_descriptor[PATH_MAX];dev_t command_dev;ino_t command_ino;
    char descriptor[PATH_MAX],socket_path[108],socket_name[80],instance[33];
    int runtime;
    dev_t descriptor_dev;ino_t descriptor_ino;
    J *catalog,*command_catalog,*jobs[LOCAL_JOBS];size_t count;
    Review review;
    J *review_owner_job;
    uint64_t review_owner_peer;
};
static J *get(J *v,const char *key){J *x=NULL;if(json_object_is_type(v,json_type_object))json_object_object_get_ex(v,key,&x);return x;}
static const char *str(J *v,const char *key){J *x=get(v,key);return json_object_is_type(x,json_type_string)?json_object_get_string(x):NULL;}
static int equal(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
static void string(J *v,const char *key,const char *text){json_object_object_add(v,key,json_object_new_string(text?text:""));}
static void boolean(J *v,const char *key,int value){json_object_object_add(v,key,json_object_new_boolean(value));}
static int flag(J *v,const char *key){return json_object_get_boolean(get(v,key));}
static char *copy_json(J *v){const char *raw=json_object_to_json_string_ext(v,JSON_C_TO_STRING_PLAIN);size_t n=strlen(raw);char *p=malloc(n+1);if(p)memcpy(p,raw,n+1);return p;}
static J *json_copy(J *v){char *raw=copy_json(v);J *copy=raw?dunlin_json_parse(raw,strlen(raw)):NULL;free(raw);return copy;}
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
    int ok=n<=2097152&&write_all(fd,raw,n)&&!fsync(fd);if(close(fd))ok=0;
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
static J *read_json(int directory,const char *name,size_t cap){
    int fd=openat(directory,name,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);struct stat st;char *bytes=NULL;J *result=NULL;
    if(!private_fd(fd,0)||fstat(fd,&st)||st.st_size<1||(uint64_t)st.st_size>cap)goto done;
    size_t n=(size_t)st.st_size,used=0;bytes=malloc(n+1);if(!bytes)goto done;
    while(used<n){ssize_t got=read(fd,bytes+used,n-used);if(got<0&&errno==EINTR)continue;if(got<=0)goto done;used+=(size_t)got;}
    bytes[n]=0;result=dunlin_json_parse(bytes,n);
 done:free(bytes);if(fd>=0)close(fd);return result;
}
static J *job_by_id(dc_native_service *s,const char *id){for(size_t i=0;i<s->count;i++)if(equal(str(s->jobs[i],"id"),id))return s->jobs[i];return NULL;}
static J *job_by_request(dc_native_service *s,const char *id,int *continuation){
    for(size_t i=0;i<s->count;i++){
        J *job=s->jobs[i];if(equal(str(job,"request_id"),id)){*continuation=0;return job;}
        J *ids=get(job,"continuations");for(size_t n=0;n<json_object_array_length(ids);n++)if(equal(json_object_get_string(json_object_array_get_idx(ids,n)),id)){*continuation=1;return job;}
    }return NULL;
}
static int terminal(J *job){const char *v=str(job,"state");return equal(v,"completed")||equal(v,"failed")||equal(v,"cancelled")||equal(v,"unknown")||equal(v,"interrupted");}
static int persist(dc_native_service *s,J *job){
    char name[96];snprintf(name,sizeof name,"%s.json",str(job,"id"));
    if(atomic_json(s->records,name,job))return 1;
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
    {"ptc_only","boolean",0,0,0,NULL,NULL}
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
    {"approval","string",0,8,8,"terminal",NULL},
    {"persistent_shell","boolean",0,0,0,NULL,NULL},
    {"ptc_only","boolean",0,0,0,NULL,NULL}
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
    if(command&&equal(str(args,"approval"),"terminal"))string(input,"approval","terminal");
    if(command&&flag(args,"persistent_shell"))boolean(input,"persistent_shell",1);
    if(command&&flag(args,"ptc_only"))boolean(input,"ptc_only",1);
    return input;
}
static char *call_tool_mode(void *raw,const char *name,const char *arguments,int native_command){
    dc_native_service *s=raw;const Tool *tool=NULL;for(size_t i=0;i<sizeof tools/sizeof tools[0];i++)if(equal(name,tools[i].name))tool=&tools[i];
    int followup=native_command&&equal(name,command_followup.name);
    if(followup)tool=&command_followup;
    if(native_command&&equal(name,command_start.name))tool=&command_start;
    if(!tool)return tool_error("unknown_native_tool");J *args=dunlin_json_parse(arguments,strlen(arguments));
    if(!valid_arguments(tool,args)){json_object_put(args);return tool_error("arguments_do_not_match_advertised_schema");}
    if(get(args,"approval")&&!equal(str(args,"tools"),"ask")){
        json_object_put(args);return tool_error("terminal_review_requires_tools_ask");
    }
    if(json_object_object_get_ex(args,"ptc_only",NULL)&&
       (!flag(args,"ptc_only")||!equal(str(args,"approval"),"terminal")||
        !equal(str(args,"tools"),"ask")||flag(args,"persistent_shell")||(!followup&&!str(args,"project_id")))){
        json_object_put(args);return tool_error("ptc_requires_terminal_review_and_project");
    }
    if(get(args,"persistent_shell")){
#ifdef __linux__
        if(!flag(args,"persistent_shell")||!equal(str(args,"approval"),"terminal")||!equal(str(args,"tools"),"ask")){
            json_object_put(args);return tool_error("persistent_shell_requires_terminal_review");
        }
#else
        json_object_put(args);return tool_error("persistent_shell_unavailable");
#endif
    }
    if(followup&&!* (str(args,"prompt")+strspn(str(args,"prompt")," \t\r\n"))){
        json_object_put(args);return tool_error("arguments_do_not_match_advertised_schema");
    }
    pthread_mutex_lock(&s->mutex);char *reply=NULL;const char *task_id=str(args,"task_id");J *job=job_by_id(s,task_id);
    if(equal(name,"dunlin_status")){
        J *value=json_object_new_object();boolean(value,"native_owner_ready",s->ready&&!s->faulted);boolean(value,"storage_fault",s->faulted);string(value,"approval","native-only");json_object_object_add(value,"retained_tasks",json_object_new_int64((int64_t)s->count));json_object_object_add(value,"task_limit",json_object_new_int(LOCAL_JOBS));reply=tool_result(value,0);
    }else if(equal(name,"dunlin_catalog")){reply=tool_result(json_copy(s->catalog),0);
    }else if(followup||equal(name,"dunlin_start_task")){
        const char *id=str(args,"request_id");
        J *canonical=task_input(args,native_command,followup?str(args,"chat_id"):NULL);
        char fingerprint[65];const char *body=json_object_to_json_string_ext(canonical,JSON_C_TO_STRING_PLAIN);dc_sha256(body,strlen(body),fingerprint);
        int continuation=0;J *previous=job_by_request(s,id,&continuation);
        if(previous)reply=continuation||!equal(str(previous,"fingerprint"),fingerprint)?tool_error("request_id_conflict"):tool_result(public_job(previous,0,16384),0);
        else if(s->faulted||!s->ready)reply=tool_error(s->faulted?"native_storage_unavailable":"native_owner_not_ready");
        else if(s->count==LOCAL_JOBS)reply=tool_error("native_task_retention_limit");
        else if(!native_command&&equal(str(canonical,"tools"),"ask")&&!str(args,"project_id"))reply=tool_error("registered_project_required_for_tools");
        else{
            int occupied=0;for(size_t i=0;i<s->count;i++)if(!terminal(s->jobs[i])&&!equal(str(s->jobs[i],"state"),"waiting_budget"))occupied=1;
            if(occupied)reply=tool_error("native_task_already_active");
            else{
                char nonce[33],id_value[48];
                if(!random_id(nonce))reply=tool_error("native_random_unavailable");
                else{
                    snprintf(id_value,sizeof id_value,"task_%s",nonce);J *created=canonical;canonical=NULL;
                    string(created,"id",id_value);string(created,"request_id",id);string(created,"fingerprint",fingerprint);string(created,"state","queued");string(created,"action",followup?"followup":"start");json_object_object_add(created,"continuations",json_object_new_array());
                    json_object_object_add(created,"version",json_object_new_int(1));s->jobs[s->count++]=created;
                    if(!persist(s,created))reply=tool_error("native_storage_unavailable");else reply=tool_result(public_job(created,0,16384),0);
                }
            }
        }json_object_put(canonical);
    }else if(!job){reply=tool_error("native_task_not_found");
    }else if(equal(name,"dunlin_task_status")){
        size_t offset=(size_t)json_object_get_int64(get(args,"offset")),limit=get(args,"limit")?(size_t)json_object_get_int64(get(args,"limit")):16384;
        if(offset>(get(job,"text")?(size_t)json_object_get_string_len(get(job,"text")):0))reply=tool_error("result_offset_out_of_range");else reply=tool_result(public_job(job,offset,limit),0);
    }else if(equal(name,"dunlin_cancel_task")){
        if(!terminal(job)){boolean(job,"cancel_requested",1);if(equal(str(job,"state"),"queued")&&!flag(job,"dispatched"))string(job,"state","cancelled");if(equal(str(job,"state"),"waiting_budget")){string(job,"state","cancelled");boolean(job,"native_recovery_required",1);}persist(s,job);}
        reply=tool_result(public_job(job,0,16384),0);
    }else if(equal(name,"dunlin_continue_task")){
        int continuation=0;const char *id=str(args,"request_id");J *previous=job_by_request(s,id,&continuation);
        if(previous)reply=previous==job&&continuation?tool_result(public_job(job,0,16384),0):tool_error("request_id_conflict");
        else if(s->faulted||!s->ready)reply=tool_error("native_owner_not_ready");
        else if(!equal(str(job,"state"),"waiting_budget")||flag(job,"native_recovery_required")||flag(job,"cancel_requested"))reply=tool_error("native_review_required_or_not_budget_paused");
        else if(json_object_array_length(get(job,"continuations"))>=64)reply=tool_error("native_continuation_limit");
        else{
            int occupied=0;for(size_t i=0;i<s->count;i++)if(s->jobs[i]!=job&&!terminal(s->jobs[i])&&!equal(str(s->jobs[i],"state"),"waiting_budget"))occupied=1;
            if(occupied)reply=tool_error("native_task_already_active");else{json_object_array_add(get(job,"continuations"),json_object_new_string(id));string(job,"state","queued");string(job,"action","continue");reply=persist(s,job)?tool_result(public_job(job,0,16384),0):tool_error("native_storage_unavailable");}
        }
    }
    pthread_mutex_unlock(&s->mutex);json_object_put(args);return reply?reply:tool_error("native_operation_unavailable");
}

static char *call_tool(void *raw,const char *name,const char *arguments){return call_tool_mode(raw,name,arguments,0);}
static char *command_call(void *raw,const char *operation,const char *arguments){
 dc_native_service *s=raw;
 if(equal(operation,"catalog")){
  pthread_mutex_lock(&s->mutex);J *reply=json_object_new_object();boolean(reply,"ok",s->ready&&!s->faulted);json_object_object_add(reply,"data",json_copy(s->command_catalog));pthread_mutex_unlock(&s->mutex);char *out=copy_json(reply);json_object_put(reply);return out;
 }
 const char *tool=equal(operation,"start")?"dunlin_start_task":equal(operation,"followup")?command_followup.name:equal(operation,"status")?"dunlin_task_status":equal(operation,"cancel")?"dunlin_cancel_task":equal(operation,"continue")?"dunlin_continue_task":NULL;
 if(!tool)return NULL;char *encoded=call_tool_mode(s,tool,arguments,1);J *envelope=encoded?dunlin_json_parse(encoded,strlen(encoded)):NULL;free(encoded);
 J *content=get(envelope,"content"),*first=json_object_array_get_idx(content,0);const char *text=str(first,"text");J *value=text?dunlin_json_parse(text,strlen(text)):NULL,*reply=json_object_new_object();boolean(reply,"ok",value&&!flag(envelope,"isError"));
 if(value)json_object_object_add(reply,"data",value);char *out=copy_json(reply);json_object_put(reply);json_object_put(envelope);return out;
}
static int valid_stored_job(J *job,const char *filename){
    if(!json_object_is_type(job,json_type_object)||(!json_object_is_type(get(job,"version"),json_type_int)||json_object_get_int(get(job,"version"))!=1))return 0;
    const char *id=str(job,"id"),*request=str(job,"request_id"),*fingerprint=str(job,"fingerprint"),*state=str(job,"state"),*prompt=str(job,"prompt"),*mode=str(job,"tools");
    if(!identifier(id,64)||strncmp(id,"task_",5)||!request_id(request)||!fingerprint||strlen(fingerprint)!=64||strspn(fingerprint,"0123456789abcdef")!=64||!prompt||codepoints(prompt,strlen(prompt))>16384||!enum_value(mode?mode:"","ask|none"))return 0;
    const char *target=str(job,"target_chat_id"),*origin=str(job,"origin"),*action=str(job,"action");
    if(!str(job,"model_id")||!str(job,"project_id")||(get(job,"origin")&&!equal(origin,"command"))||
       (get(job,"target_chat_id")&&(!identifier(target,64)||!equal(origin,"command")||*str(job,"model_id")||*str(job,"project_id")))||
       (target&&equal(action,"start"))||(!target&&equal(action,"followup")))return 0;
    if(get(job,"approval")&&(!equal(origin,"command")||!equal(mode,"ask")||
       !equal(str(job,"approval"),"terminal")))return 0;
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
    for(;;){errno=0;struct dirent *entry=readdir(directory);if(!entry){if(errno)ok=0;break;}
        const char *name=entry->d_name;size_t n=strlen(name);if(n<6||strcmp(name+n-5,".json"))continue;
        if(s->count>=LOCAL_JOBS){ok=0;break;}J *job=read_json(s->records,name,2097152);
        if(!valid_stored_job(job,name)||job_by_id(s,str(job,"id"))){json_object_put(job);ok=0;break;}
        int continuation=0;if(job_by_request(s,str(job,"request_id"),&continuation)){json_object_put(job);ok=0;break;}
        J *continuations=get(job,"continuations");for(size_t i=0;i<json_object_array_length(continuations);i++)if(job_by_request(s,json_object_get_string(json_object_array_get_idx(continuations,i)),&continuation)){ok=0;break;}
        if(!ok){json_object_put(job);break;}s->jobs[s->count++]=job;
        if(!terminal(job)&&!equal(str(job,"state"),"waiting_budget")){
            string(job,"state","interrupted");string(job,"action","");boolean(job,"native_recovery_required",1);
            if(!persist(s,job)){ok=0;break;}
        }
    }
    closedir(directory);return ok;
}
char *dc_native_service_take(dc_native_service *s){
    if(!s)return NULL;pthread_mutex_lock(&s->mutex);char *result=NULL;
    if(!s->faulted&&!atomic_load(&s->stopping))for(size_t i=0;i<s->count;i++){
        J *job=s->jobs[i];if(!equal(str(job,"state"),"queued"))continue;
        if(flag(job,"cancel_requested")){string(job,"state","cancelled");persist(s,job);continue;}
        const char *action=str(job,"action");J *work=json_object_new_object();string(work,"operation",action);
        const char *keys[]={"id","prompt","model_id","project_id","tools","chat_id","bound_model_id","bound_project_id","origin","target_chat_id","approval"};
        for(size_t n=0;n<sizeof keys/sizeof keys[0];n++){const char *value=str(job,keys[n]);if(value)string(work,keys[n],value);}
        if(flag(job,"persistent_shell"))boolean(work,"persistent_shell",1);
        if(flag(job,"ptc_only"))string(work,"ptc_only","true");
        string(job,"state","running");string(job,"action","");boolean(job,"dispatched",1);
        if(persist(s,job))result=copy_json(work);json_object_put(work);break;
    }
    pthread_mutex_unlock(&s->mutex);return result;
}
int dc_native_service_catalog(dc_native_service *s,const char *raw,int ready){
    if(!s||!raw||strlen(raw)>131072)return 0;J *input=dunlin_json_parse(raw,strlen(raw)),*out=json_object_new_object();int ok=json_object_is_type(input,json_type_object);
    const char *lists[]={"models","projects"};
    for(size_t i=0;ok&&i<2;i++){
        J *array=get(input,lists[i]),*copy=json_object_new_array();if(!json_object_is_type(array,json_type_array)||json_object_array_length(array)>128)ok=0;
        for(size_t n=0;ok&&n<json_object_array_length(array);n++){
            J *value=json_object_array_get_idx(array,n);const char *id=str(value,"id"),*name=str(value,"name");
            if(!identifier(id,128)||!name||strlen(name)>1024){ok=0;break;}
            J *row=json_object_new_object();string(row,"id",id);string(row,"name",name);if(i==1)boolean(row,"available",flag(value,"available"));json_object_array_add(copy,row);
        }
        json_object_object_add(out,lists[i],copy);
    }
    json_object_put(input);if(!ok){json_object_put(out);pthread_mutex_lock(&s->mutex);s->ready=0;pthread_mutex_unlock(&s->mutex);return 0;}
    J *command=json_copy(out),*providers=json_object_new_array();
    /* Optional provider identities/API model names are public selectors, never
     * URLs, authentication configuration or credential references. */
    J *source=dunlin_json_parse(raw,strlen(raw)),*input_providers=get(source,"providers"),*input_models=get(source,"models"),*command_models=get(command,"models");
    if(input_providers&&!json_object_is_type(input_providers,json_type_array))ok=0;
    size_t provider_count=json_object_is_type(input_providers,json_type_array)?json_object_array_length(input_providers):0;
    if(provider_count>128)ok=0;
    for(size_t i=0;ok&&i<provider_count;i++){
     J *row=json_object_array_get_idx(input_providers,i);const char *id=str(row,"id"),*route=str(row,"routeID"),*name=str(row,"name");
     if(!identifier(id,128)||(route&&!identifier(route,128))||!name||strlen(name)>1024){ok=0;break;}
     J *copy=json_object_new_object();string(copy,"id",id);string(copy,"name",name);if(route)string(copy,"routeID",route);json_object_array_add(providers,copy);
    }
    for(size_t i=0;ok&&i<json_object_array_length(input_models);i++){
     J *row=json_object_array_get_idx(input_models,i),*copy=json_object_array_get_idx(command_models,i);const char *provider=str(row,"providerID"),*model=str(row,"model");
     if((provider&&!identifier(provider,128))||(model&&(!*model||strlen(model)>512))){ok=0;break;}
     if(provider)string(copy,"providerID",provider);if(model)string(copy,"model",model);
    }
    json_object_put(source);json_object_object_add(command,"providers",providers);
    if(!ok){json_object_put(out);json_object_put(command);pthread_mutex_lock(&s->mutex);s->ready=0;pthread_mutex_unlock(&s->mutex);return 0;}
    pthread_mutex_lock(&s->mutex);json_object_put(s->catalog);json_object_put(s->command_catalog);s->catalog=out;s->command_catalog=command;s->ready=ready&&!s->faulted;pthread_mutex_unlock(&s->mutex);return 1;
}
int dc_native_service_bind(dc_native_service *s,const char *task,const char *chat,const char *model,const char *project){
    if(!s||!identifier(chat,128)||!identifier(model,128)||(project&&*project&&!identifier(project,128)))return 0;
    pthread_mutex_lock(&s->mutex);J *job=job_by_id(s,task);int ok=job&&!terminal(job)&&
        (!str(job,"chat_id")||equal(str(job,"chat_id"),chat))&&
        (!str(job,"target_chat_id")||equal(str(job,"target_chat_id"),chat));
    if(ok){string(job,"chat_id",chat);string(job,"bound_model_id",model);string(job,"bound_project_id",project);ok=persist(s,job);}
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
    return equal(str(job,"origin"),"command")&&equal(str(job,"approval"),"terminal");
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
int dc_native_service_review_poll(dc_native_service *s,const char *task,int cancelled){
    if(!s)return 0;
    pthread_mutex_lock(&s->mutex);
    Review *r=&s->review;int result=0;
    if(r->job&&equal(str(r->job,"id"),task)){
        const char *end=NULL;
        if(cancelled||flag(r->job,"cancel_requested")||atomic_load(&s->stopping))end="cancelled";
        else if(s->faulted||terminal(r->job))end="unavailable";
        else if(!r->decision&&clock_ms()>=r->deadline)end="expired";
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
    J *job=job_by_id(s,str(args,"task_id"));Review *r=&s->review;
    const char *error=NULL;
    int current=r->job&&r->job==job&&!r->decision&&clock_ms()<r->deadline&&
        !flag(job,"cancel_requested")&&!terminal(job);
    if(!terminal_review(job)||s->faulted)error="terminal_review_unavailable";
    else if(equal(op,"review.get")){
        string(out,"state",str(job,"state"));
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
            if(!s->faulted)review_audit(s,"disconnected");
            s->review.decision=-1;
        }
        s->review_owner_peer=0;
    }
    pthread_mutex_unlock(&s->mutex);
}
int dc_native_service_finish(dc_native_service *s,const char *task,const char *state,const char *text,size_t length,int redacted){
    if(!s||!enum_value(state?state:"","completed|waiting_budget|failed|cancelled|unknown")||(!text&&length))return 0;
    pthread_mutex_lock(&s->mutex);J *job=job_by_id(s,task);int ok=job&&!terminal(job)&&!s->faulted;
    if(ok){
        size_t n=length>LOCAL_RESULT?LOCAL_RESULT:length;while(n&&n<length&&((unsigned char)text[n]&0xc0)==0x80)n--;
        json_object_object_add(job,"text",json_object_new_string_len(text?text:"",(int)n));boolean(job,"result_truncated",n<length);boolean(job,"credential_redacted",redacted);
        if(equal(state,"waiting_budget")&&flag(job,"cancel_requested"))state="cancelled";
        if(equal(state,"completed")||equal(state,"waiting_budget")||equal(state,"unknown"))
            boolean(job,"execution_started",1);
        string(job,"state",state);if(equal(state,"unknown")||(equal(state,"cancelled")&&flag(job,"dispatched")))boolean(job,"native_recovery_required",1);ok=persist(s,job);
    }
    pthread_mutex_unlock(&s->mutex);return ok;
}
const char *dc_native_service_descriptor(dc_native_service *s){return s?s->descriptor:NULL;}

typedef struct {int fd,eof;dc_mcp_server_session *session;char *input,*output;size_t used,sent,output_size;uint64_t last,id;} Peer;
static void peer_close(dc_native_service *s,Peer *p){if(p->fd>=0){review_disconnect(s,p->id);close(p->fd);}dc_mcp_server_session_close(p->session);free(p->input);free(p->output);memset(p,0,sizeof *p);p->fd=-1;}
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
static int peer_read(dc_native_service *s,Peer *p){
    char bytes[8192];ssize_t got=recv(p->fd,bytes,sizeof bytes,0);if(got<0)return errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR;
    if(!got){p->eof=1;return p->used==0;}p->last=clock_ms();
    for(ssize_t i=0;i<got;i++){
        char byte=bytes[i];if(byte=='\n'){
            size_t n=p->used;if(n&&p->input[n-1]=='\r')n--;char *response=NULL;
            if(s->command_enabled&&dc_command_request(p->input,n)){CommandPeer connection={s,p->id};dc_command_host_v1 host={&connection,peer_command};response=dc_command_handle(&host,p->input,n);}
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
            if(events&POLLIN)ok=peer_read(s,p);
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
dc_native_service *dc_native_service_open_modes(const char *directory,int enable_mcp,int enable_command){
    dc_native_service_options_v1 options={"MCP Jobs","dunlin-mcp",enable_mcp,enable_command};return dc_native_service_open_with_options(directory,&options);
}
dc_native_service *dc_native_service_open_with_options(const char *directory,const dc_native_service_options_v1 *options){
    if(!options||!options->journal_name||!*options->journal_name||strlen(options->journal_name)>64||strspn(options->journal_name,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 _-")!=strlen(options->journal_name)||!options->runtime_namespace||!*options->runtime_namespace||strlen(options->runtime_namespace)>32||strspn(options->runtime_namespace,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")!=strlen(options->runtime_namespace))return NULL;
    int enable_mcp=options->enable_mcp,enable_command=options->enable_command;
    if((enable_mcp!=0&&enable_mcp!=1)||(enable_command!=0&&enable_command!=1)||(!enable_mcp&&!enable_command))return NULL;
    if(!directory||directory[0]!='/')return NULL;dc_native_service *s=calloc(1,sizeof *s);if(!s)return NULL;
    s->mcp_enabled=enable_mcp;s->command_enabled=enable_command;s->root=s->records=s->lease=s->listener=s->runtime=-1;pthread_mutex_init(&s->mutex,NULL);atomic_init(&s->stopping,0);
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
    if(s->lease>=0)close(s->lease);if(s->records>=0)close(s->records);if(s->root>=0)close(s->root);if(s->runtime>=0)close(s->runtime);
    pthread_mutex_destroy(&s->mutex);free(s);
}
