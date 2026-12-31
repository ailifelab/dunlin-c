#define _POSIX_C_SOURCE 200809L
#include "persistent_shell.h"

#if defined(__linux__) || defined(__APPLE__)
#include "dunlin/compact/json.h"
#include "dunlin/content_hash.h"
#include "dunlin/persistent_shell_workspace.h"
#ifdef __APPLE__
#include "../dunlin-compact/platform/macos/workspace_local_command.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
enum { RUN, CLOSE, STATUS, TOOLS, SLOTS=8 };
typedef struct {
    char chat[65],id[65];
    char *root;
    uint64_t device,inode;
    int busy,unusable;
#ifdef __APPLE__
    workspace_local_shell *host;
#else
    dl_workspace_shell *host;
#endif
    dl_shell_session *session;
} shell_slot;
struct dc_shell_pool {
    pthread_mutex_t lock;
    atomic_uint refs;
    shell_slot slots[SLOTS];
};

dc_shell_pool *dc_shell_pool_open(void)
{
    dc_shell_pool *p=calloc(1,sizeof *p);
    if(!p)return NULL;
    if(pthread_mutex_init(&p->lock,NULL)){free(p);return NULL;}
    atomic_init(&p->refs,1);
    return p;
}

dc_shell_pool *dc_shell_pool_retain(dc_shell_pool *p)
{
    if(p)atomic_fetch_add(&p->refs,1);
    return p;
}

static int discard(shell_slot *s)
{
    if(s->session&&!dl_shell_session_close(s->session))return 0;
    s->session=NULL;
#ifdef __APPLE__
    if(s->host&&!workspace_local_shell_close(s->host))return 0;
#else
    if(s->host&&!dl_workspace_shell_close(s->host))return 0;
#endif
    free(s->root);
    *s=(shell_slot){0};
    return 1;
}

void dc_shell_pool_close(dc_shell_pool *p)
{
    if(!p||atomic_fetch_sub(&p->refs,1)!=1)return;
    int clean=1;
    for(size_t i=0;i<SLOTS;i++)if(!discard(&p->slots[i]))clean=0;
    /* Compact retains the scope until it confirms cleanup. */
    if(!clean)return;
    pthread_mutex_destroy(&p->lock);
    free(p);
}

static shell_slot *by_chat(dc_shell_pool *p,const char *chat)
{
    for(size_t i=0;i<SLOTS;i++)
        if(!strcmp(p->slots[i].chat,chat))return &p->slots[i];
    return NULL;
}

int dc_shell_drop_chat(dc_shell_pool *p,const char *chat)
{
    if(!p)return 1;
    pthread_mutex_lock(&p->lock);
    shell_slot *s=by_chat(p,chat);
    int ok=!s||(!s->busy&&discard(s));
    pthread_mutex_unlock(&p->lock);
    return ok;
}

static const char *const names[TOOLS]={"shell_session_run","shell_session_close","shell_session_status"};
static int index_of(const char *name)
{
    for(int i=0;name&&i<TOOLS;i++)if(!strcmp(name,names[i]))return i;
    return -1;
}

int dc_shell_tool_effect(const char *name)
{
    int tool=index_of(name);
    return tool==RUN||tool==CLOSE;
}

static J *get(J *o,const char *key)
{
    J *value=NULL;
    json_object_object_get_ex(o,key,&value);
    return value;
}

static const char *string(J *value)
{
    if(!json_object_is_type(value,json_type_string))return NULL;
    const char *s=json_object_get_string(value);
    return s&&strlen(s)==(size_t)json_object_get_string_len(value)?s:NULL;
}
#ifdef __APPLE__
static int local_available(const dc_shell_tools_run *r) {
    workspace_local_bundle current;
    return r->local_helper&&workspace_local_bundle_resolve(&current)&&
        !strcmp(current.supervisor,r->local_helper->supervisor)&&
        !strcmp(current.runner,r->local_helper->runner);
}
#endif

static J *schema(void *opaque)
{
    dc_shell_tools_run *r=opaque;
    J *tools=r->base->schema(r->base->ctx);
    if(!json_object_is_type(tools,json_type_array)){json_object_put(tools);return NULL;}
    static const char *const desc[]={
        "Run an approved command in a persistent Bash session. Omit session_id to start a fresh session, and use the returned ID for later commands. It preserves directory and Bash state until closed, reset or the owner stops. Use shell_session_status to find the current session.",
        "Request approval to close the exact persistent Bash session.",
        "Inspect the persistent Bash session for this conversation. Returns its current ID and availability."
    };
    for(int i=0;i<TOOLS;i++){
        const char *fields=i==RUN?"\"command\":{\"type\":\"string\",\"maxLength\":32768},\"session_id\":{\"type\":\"string\"}":
            i==CLOSE?"\"session_id\":{\"type\":\"string\"}":"";
        const char *required=i==RUN?"\"command\"":i==CLOSE?"\"session_id\"":"";
        char raw[1024];
        int n=snprintf(raw,sizeof raw,
            "{\"type\":\"function\",\"function\":{\"name\":\"%s\",\"description\":\"%s\",\"parameters\":{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{%s},\"required\":[%s]}}}",
            names[i],desc[i],fields,required);
        J *definition=n>0&&(size_t)n<sizeof raw?dunlin_json_parse(raw,(size_t)n):NULL;
        if(!definition||json_object_array_add(tools,definition)){
            json_object_put(definition);
            json_object_put(tools);
            return NULL;
        }
    }
    return tools;
}

static ah_status check(void *opaque,const char *name,J *args,int *approval,int *effect,char *error,size_t cap)
{
    dc_shell_tools_run *r=opaque;
    int tool=index_of(name);
    if(tool<0)return r->base->check(r->base->ctx,name,args,approval,effect,error,cap);
    *approval=*effect=tool!=STATUS;
    if(!json_object_is_type(args,json_type_object))goto invalid;
    if(tool==STATUS){
        if(json_object_object_length(args))goto invalid;
        return AH_DONE;
    }
    J *id=NULL;
    int has_id=json_object_object_get_ex(args,"session_id",&id);
    const char *text=string(id);
    if(has_id&&(!text||strlen(text)!=64||strspn(text,"0123456789abcdef")!=64))goto invalid;
    if(tool==CLOSE){
        if(!has_id||json_object_object_length(args)!=1)goto invalid;
        return AH_DONE;
    }
#ifdef __APPLE__
    if(!local_available(r)){
        *approval=*effect=0;
        snprintf(error,cap,"Command executor unavailable. 请在设置中检查本机命令组件。若应用刚更新或重建，请重新打开应用。");
        return AH_TOOL_UNAVAILABLE;
    }
#endif
    const char *command=string(get(args,"command"));
    if(!command||!*command||strlen(command)>32768||json_object_object_length(args)!=1+has_id)goto invalid;
    J *plain=json_object_new_object();
    if(!plain)return AH_FAILED;
    if(json_object_object_add(plain,"command",json_object_get(get(args,"command")))){
        json_object_put(get(args,"command"));
        json_object_put(plain);
        return AH_FAILED;
    }
    int ignored_approval=0,ignored_effect=0;
    ah_status rc=r->base->check(r->base->ctx,"shell",plain,&ignored_approval,&ignored_effect,error,cap);
    json_object_put(plain);
    return rc;
invalid:
    snprintf(error,cap,"Invalid persistent shell arguments");
    return AH_INVALID_ARGUMENTS;
}

static ah_status message(char **out,ah_status rc,const char *text)
{
    *out=strdup(text);
    return rc;
}

static J *state(const char *id,const char *status)
{
    J *value=json_object_new_object();
    if(value){
        json_object_object_add(value,"state",json_object_new_string(status));
        if(id)json_object_object_add(value,"session_id",json_object_new_string(id));
    }
    return value;
}

static ah_status encode(J *value,size_t cap,char **out,ah_status rc)
{
    const char *raw=value?json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN):NULL;
    if(raw&&strlen(raw)<=cap)*out=strdup(raw);
    json_object_put(value);
    return *out?rc:AH_UNKNOWN;
}

static shell_slot *allocate(dc_shell_pool *p,dc_shell_tools_run *r)
{
    for(size_t i=0;i<SLOTS;i++){
        shell_slot *s=&p->slots[i];
        if(*s->chat)continue;
        s->root=strdup(r->root);
        if(!s->root)return NULL;
        unsigned char nonce[32];
        sqlite3_randomness(sizeof nonce,nonce);
        dc_sha256(nonce,sizeof nonce,s->id);
        snprintf(s->chat,sizeof s->chat,"%s",r->turn->chat);
        s->device=r->device;
        s->inode=r->inode;
        return s;
    }
    return NULL;
}

static int start(shell_slot *s,dc_shell_tools_run *r)
{
    dl_shell_transport_v1 transport;
#ifdef __APPLE__
    if(!local_available(r))return 0;
    int fd=open(s->root,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    struct stat info;
    if(fd<0)return 0;
    if(fstat(fd,&info)||(uint64_t)info.st_dev!=s->device||(uint64_t)info.st_ino!=s->inode){close(fd);return 0;}
    s->host=workspace_local_shell_open(r->local_helper,fd,&transport);
    close(fd);
#else
    (void)r;
    s->host=dl_workspace_shell_open(s->root,s->device,s->inode,&transport);
#endif
    if(s->host)s->session=dl_shell_session_open(&transport);
    return s->session!=NULL;
}

static J *result_value(const char *id,const char *label,const dl_shell_result *result)
{
    J *value=state(id,label);
    if(!value)return NULL;
    json_object_object_add(value,"reset",json_object_new_boolean(result->reset));
    json_object_object_add(value,"truncated",json_object_new_boolean(result->truncated));
    if(result->exit_code>=0)json_object_object_add(value,"exit_code",json_object_new_int(result->exit_code));
    const char *bytes=result->output?(const char *)result->output:"";
    int utf8=ah_utf8_text(bytes,result->length);
    J *payload=NULL;
    if(utf8)payload=json_object_new_string_len(bytes,(int)result->length);
    else{
        static const char hex[]="0123456789abcdef";
        char *buffer=malloc(result->length*2);
        if(buffer){
            for(size_t i=0;i<result->length;i++){
                buffer[2*i]=hex[result->output[i]>>4];
                buffer[2*i+1]=hex[result->output[i]&15];
            }
            payload=json_object_new_string_len(buffer,(int)(result->length*2));
            free(buffer);
        }
    }
    if(!payload){json_object_put(value);return NULL;}
    json_object_object_add(value,"output",payload);
    json_object_object_add(value,"encoding",json_object_new_string(utf8?"utf8":"hex"));
    return value;
}

static int same_root(const shell_slot *s,const dc_shell_tools_run *r)
{
    return s->device==r->device&&s->inode==r->inode&&!strcmp(s->root,r->root);
}

static ah_status call(void *opaque,const char *name,J *args,const ah_hooks *hooks,
    size_t cap,unsigned timeout,char **out)
{
    dc_shell_tools_run *r=opaque;
    int tool=index_of(name);
    if(tool<0)return r->base->call(r->base->ctx,name,args,hooks,cap,timeout,out);
    *out=NULL;
    int approval=0,effect=0;
    char error[128]={0};
    ah_status checked=check(r,name,args,&approval,&effect,error,sizeof error);
    if(checked!=AH_DONE)return message(out,checked,error);
    if(effect&&!dc_exact_tool_approval(r->turn,name,args))
        return message(out,AH_DENIED,"No matching durable one-shot approval for this shell operation");
    if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))return AH_CANCELLED;
    if(cap<512)return AH_BUDGET;
    dc_shell_pool *p=r->turn->store->shell_pool;
    const char *requested=string(get(args,"session_id"));
    pthread_mutex_lock(&p->lock);
    shell_slot *s=by_chat(p,r->turn->chat);
    if(tool==STATUS){
        J *value=s?state(s->id,s->busy?"busy":s->unusable||!same_root(s,r)?"unavailable":"ready"):
            state(NULL,"absent");
        pthread_mutex_unlock(&p->lock);
        ah_status recorded=encode(value,cap,out,AH_DONE);
        return recorded==AH_DONE?AH_DONE:AH_READ_FAILED;
    }
    if(requested&&(!s||strcmp(s->id,requested))){
        pthread_mutex_unlock(&p->lock);
        return message(out,AH_FAILED,"Shell session is unavailable in this conversation; inspect the current session");
    }
    if(s&&(s->busy||(!requested&&same_root(s,r)))){
        pthread_mutex_unlock(&p->lock);
        return message(out,AH_FAILED,"Shell session already exists or is busy; inspect or close it before starting another");
    }
    if(s&&tool==RUN&&!same_root(s,r)){
        int closed=discard(s);
        pthread_mutex_unlock(&p->lock);
        return message(out,closed?AH_FAILED:AH_UNKNOWN,
            "Workspace changed; inspect session status before starting a fresh shell");
    }
    if(s&&tool==RUN&&s->unusable){
        pthread_mutex_unlock(&p->lock);
        return message(out,AH_FAILED,"Shell cleanup remains unconfirmed; close the existing session before reuse");
    }
    int fresh=!s;
    if(fresh)s=allocate(p,r);
    if(!s){
        pthread_mutex_unlock(&p->lock);
        return message(out,AH_FAILED,"Persistent shell capacity is exhausted");
    }
    char id[65];
    memcpy(id,s->id,sizeof id);
    if(tool==CLOSE){
        int closed=discard(s);
        if(!closed)s->unusable=1;
        pthread_mutex_unlock(&p->lock);
        return encode(state(id,closed?"closed":"unknown"),cap,out,closed?AH_DONE:AH_UNKNOWN);
    }
    s->busy=1;
    pthread_mutex_unlock(&p->lock);
    dl_shell_result observed={.exit_code=-1};
    const char *command=string(get(args,"command"));
    size_t limit=(cap-360)/6;
    if(limit>65536)limit=65536;
    int started=s->session||start(s,r);
    dl_shell_status rc=started?dl_shell_session_run(s->session,command,
        strlen(command),timeout,limit,hooks?hooks->cancelled:NULL,hooks?hooks->user:NULL,&observed):
        DL_SHELL_UNAVAILABLE;
    int before_dispatch=rc==DL_SHELL_TIMEOUT_BEFORE_DISPATCH||rc==DL_SHELL_CANCELLED_BEFORE_DISPATCH;
    pthread_mutex_lock(&p->lock);
    if(observed.reset||!started||(fresh&&before_dispatch)){
        if(!discard(s)){s->busy=0;s->unusable=1;}
    }else{
        s->busy=0;
        if(rc!=DL_SHELL_COMPLETED&&!before_dispatch)s->unusable=1;
    }
    pthread_mutex_unlock(&p->lock);
    static const char *const labels[]={"completed","exited","timeout","cancelled","unknown","busy","invalid","unavailable",
        "timeout_before_dispatch","cancelled_before_dispatch"};
    J *value=result_value(fresh&&before_dispatch?NULL:id,labels[rc],&observed);
    dl_shell_result_clear(&observed);
    ah_status status=rc==DL_SHELL_UNKNOWN||rc==DL_SHELL_TIMEOUT||rc==DL_SHELL_CANCELLED?
        AH_UNKNOWN:AH_DONE;
#ifdef __APPLE__
    if(rc==DL_SHELL_TIMEOUT_BEFORE_DISPATCH)status=AH_TOOL_TIMEOUT_BEFORE_EFFECT;
#else
    if(rc==DL_SHELL_TIMEOUT_BEFORE_DISPATCH)status=AH_TIMEOUT;
#endif
    if(rc==DL_SHELL_CANCELLED_BEFORE_DISPATCH)status=AH_CANCELLED;
    if(rc==DL_SHELL_UNAVAILABLE)status=AH_TOOL_UNAVAILABLE;
    return encode(value,cap,out,status);
}

int dc_shell_tools(dc_shell_tools_run *r,ah_tool_service *out)
{
    if(!r||!out||!r->base||!r->root||!r->inode||!r->turn->store->shell_pool)return 0;
    J *tools=r->base->schema(r->base->ctx);
    if(!json_object_is_type(tools,json_type_array)){json_object_put(tools);return 0;}
    int available=1;
    for(size_t i=0;i<json_object_array_length(tools);i++)
        if(index_of(string(get(get(json_object_array_get_idx(tools,i),"function"),"name")))>=0)
            available=0;
    json_object_put(tools);
    if(!available)return 0;
    *out=(ah_tool_service){r,schema,check,call};
    return 1;
}
#endif
