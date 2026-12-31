#define _DARWIN_C_SOURCE 1
#include "remote_ssh.h"
#ifdef __APPLE__
#include "../dunlin-compact/platform/destructive_guard.h"
#endif
#include <json-c/json.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct json_object J;
enum { ARG_MAX_COUNT=65, REQUEST_BYTES=16384 };
typedef struct {
    const char *v[ARG_MAX_COUNT+1];
    size_t n;
    char *storage;
    const char *port, *login, *identity, *known;
    size_t host;
#ifdef __APPLE__
    int separator_after_host;
    char *remote_command;
#endif
    const char *options[10];
    size_t option_count;
    char error[192];
} request;

static int destination(const char *s);
/* Only a completed, syntactically positioned host ends the local prelude.
 * Option arguments (including separated -o values) cannot become hosts. */
static int prelude_complete(const request *r) {
    if(!r->n || (strcmp(r->v[0],"ssh") && strcmp(r->v[0],"/usr/bin/ssh")))return 0;
    for(size_t i=1;i<r->n;i++) {
        const char *s=r->v[i];
        if(!strcmp(s,"--"))return i+1<r->n && destination(r->v[i+1]);
        if(*s!='-')return destination(s);
        if(!s[1] || !strchr("plio",s[1]))return 0;
        if(!s[2] && ++i>=r->n)return 0;
    }
    return 0;
}
static int bad_option(request *r,const char *s) {
    size_t n=strcspn(s,"= \t");
    char key[81];if(n>80)n=80;
    for(size_t i=0;i<n;i++)key[i]=(unsigned char)s[i]>=33&&(unsigned char)s[i]<127?s[i]:'?';
    key[n]=0;
    snprintf(r->error,sizeof r->error,"Unsupported or invalid SSH option %s",key);
    return -1;
}

static int ssh_name(const char *s) {
    return s && (!strcmp(s,"ssh") || !strcmp(s,"/usr/bin/ssh"));
}
static const char *jstring(J *v) {
    if(!json_object_is_type(v,json_type_string))return NULL;
    const char *s=json_object_get_string(v);
    return s && strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;
}
static J *field(J *o,const char *key) {
    J *v=NULL;
    if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,key,&v);
    return v;
}
/* Deliberately smaller than a shell: only literal quoting/escaping. No shell is
 * ever launched, including for rejected inputs or to normalize arguments. */
static int tokenize(const char *s,request *r) {
    if(!s)return -1;
    size_t length=strnlen(s,REQUEST_BYTES);
    r->storage=malloc(length+1);
    if(!r->storage)return -2;
    char *w=r->storage, quote=0;
    int word=0,remote=0;
    size_t i=0;
    for(;;i++) {
        if(i>length)goto invalid;
        unsigned char c=(unsigned char)s[i];
        if(i==length && c)goto invalid;
        if(!c || (!quote && (c==' ' || c=='\t'))) {
            if(word){*w++=0;word=0;if(!remote)remote=prelude_complete(r);}
            if(!c){if(quote)goto invalid;break;}
            continue;
        }
        if(c<32 || c==127)goto invalid;
        if(!word) {
            if(r->n==ARG_MAX_COUNT)goto invalid;
            r->v[r->n++]=w;word=1;
        }
        if(c=='\\' && quote!='\'') {
            if(i+1>=length)goto invalid;
            unsigned char next=(unsigned char)s[i+1];
            if(!next || next<32 || next==127)goto invalid;
            if(quote!='"' || next=='"' || next=='\\' || next=='$' || next=='`') {
                c=next;
                i++;
            }
        } else if(c=='\'' || c=='"') {
            if(!quote){quote=(char)c;continue;}
            if(quote==(char)c){quote=0;continue;}
        } else if(quote!='\'' && (c=='$' || c=='`'))goto invalid;
        else if(!quote && !remote && strchr(";&|<>()#*?[]{}~",c))goto invalid;
        *w++=(char)c;
    }
    return 0;
invalid:
    snprintf(r->error,sizeof r->error,"Unsupported SSH character or quoting at byte %zu (0x%02x)",i,(unsigned char)s[i<=length?i:length]);
    *w=0;
    return -1;
}
static int literal_path(const char *s) {
    if(!s || *s!='/' || strlen(s)>=PATH_MAX)return 0;
    for(;*s;s++)if((unsigned char)*s<=32 || (unsigned char)*s==127 ||
        strchr("\"'\\~$%",*s))return 0;
    return 1;
}
static int login_name(const char *s) {
    return s && *s && *s!='-' && strspn(s,
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")==strlen(s);
}
static int destination(const char *s) {
    if(!s || !*s || *s=='-' || strlen(s)>1024)return 0;
    const char *at=strchr(s,'@');
    if(at) {
        if(at==s || !at[1] || at[1]=='-' || strchr(at+1,'@'))return 0;
        for(const char *p=s;p<at;p++)if(!strchr(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-",*p))return 0;
        s=at+1;
    }
    return strspn(s,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-:[]")==strlen(s);
}
static int digits(const char *s,unsigned maximum) {
    unsigned n=0;
    if(!*s)return 0;
    for(;*s;s++) {
        if(*s<'0'||*s>'9'||n>maximum/10)return 0;
        n=n*10+(unsigned)(*s-'0');
        if(n>maximum)return 0;
    }
    return n>0;
}
static int option(request *r,const char *value,unsigned *bit) {
    static const char *const names[]={"UserKnownHostsFile","IdentitiesOnly","BatchMode","ConnectTimeout",
        "ServerAliveInterval","ServerAliveCountMax","StrictHostKeyChecking","PreferredAuthentications",
        "PasswordAuthentication","PubkeyAuthentication"};
    const char *equal=strchr(value,'=');
    if(!equal)return bad_option(r,value);
    size_t key=(size_t)(equal-value),index=0;
    for(;index<sizeof names/sizeof *names;index++)
        if(strlen(names[index])==key && !memcmp(value,names[index],key))break;
    /* Never accept local execution hooks (ProxyCommand, LocalCommand,
     * PermitLocalCommand, KnownHostsCommand, Match/exec), agent redirection
     * (IdentityAgent), or implicit remote commands (RemoteCommand). None may
     * enter the spawn argv through prefix matching or configuration files. */
    if(index==sizeof names/sizeof *names)return bad_option(r,value);
    const char *v=equal+1;
    int valid=index==0?literal_path(v):
        (index==1||index==2||index==9)?(!strcmp(v,"yes")||!strcmp(v,"no")):
        index==3?digits(v,300):index==4?digits(v,3600):index==5?digits(v,10):
        index==6?(!strcmp(v,"yes")||!strcmp(v,"accept-new")):
        index==7?!strcmp(v,"publickey"):!strcmp(v,"no");
    if(!valid)return bad_option(r,value);
    *bit=8u<<index;
    if(index==0)r->known=v;
    else r->options[r->option_count++]=value;
    return 1;
}
static int validate(request *r) {
    if(!r->n || !ssh_name(r->v[0]))return 0;
    unsigned seen=0;
    size_t i=1;
    for(;i<r->n && r->v[i][0]=='-';i++) {
        const char *s=r->v[i],*value=NULL;
        unsigned bit=0;
        if(!strcmp(s,"--")){i++;break;}
        if(!s[1] || !strchr("plio",s[1]))return bad_option(r,s);
        value=s+2;
        if(!*value){if(++i==r->n)return bad_option(r,s);value=r->v[i];}
        if(s[1]=='p') {
            bit=1;
            if(!*value || strlen(value)>5 || strspn(value,"0123456789")!=strlen(value))return bad_option(r,"-p");
            unsigned long port=strtoul(value,NULL,10);
            if(!port || port>65535)return bad_option(r,"-p");
            r->port=value;
        } else if(s[1]=='l') {
            bit=2;if(!login_name(value))return bad_option(r,"-l");r->login=value;
        } else if(s[1]=='i') {
            bit=4;if(!literal_path(value))return bad_option(r,"-i");r->identity=value;
        } else if(option(r,value,&bit)<0)return -1;
        if(seen&bit)return bad_option(r,s[1]=='o'?value:s);
        seen|=bit;
    }
    if(i>=r->n || !destination(r->v[i])) {
        snprintf(r->error,sizeof r->error,"Missing or invalid SSH destination at argument %zu",i);return -1;
    }
#ifdef __APPLE__
    /* OpenSSH accepts its option terminator after the destination as well.
     * Normalize only this exact marker for existing command validation; never
     * reinterpret subsequent command text as local options. */
    if(i+1<r->n&&!strcmp(r->v[i+1],"--")){
        r->separator_after_host=1;
        for(size_t at=i+1;at+1<r->n;at++)r->v[at]=r->v[at+1];
        r->v[--r->n]=NULL;
    }
#endif
    if(i+1>=r->n || !*r->v[i+1] || r->v[i+1][0]=='-') {
        snprintf(r->error,sizeof r->error,"Missing or invalid SSH remote command at argument %zu",i+1);return -1;
    }
    if(r->login && strchr(r->v[i],'@'))return bad_option(r,"-l");
#ifdef __APPLE__
    /* OpenSSH 用空格拼接目标后的参数。兼容入口和代理执行前检查同一段远端命令。 */
    char command[REQUEST_BYTES+1];
    size_t used=0;
    for(size_t at=i+1;at<r->n;at++){
        int n=snprintf(command+used,sizeof command-used,"%s%s",used?" ":"",r->v[at]);
        if(n<0||(size_t)n>=sizeof command-used)return bad_option(r,"command length");
        used+=(size_t)n;
    }
    if(mac_remote_refusal(command)){
        snprintf(r->error,sizeof r->error,"hard-refusal: prohibited remote system operation");
        return -1;
    }
    if(r->remote_command)memcpy(r->remote_command,command,used+1);
#endif
    r->host=i;
    return 1;
}
static int from_argv(const char *const *v,request *r) {
    if(!v || !v[0])return 0;
    if(!ssh_name(v[0])) {
        if(strcmp(v[0],"/bin/sh") || !v[1] || strcmp(v[1],"-c") || !v[2] || v[3])return 0;
        int parsed=tokenize(v[2],r);
        if(parsed)return parsed==-2 || (r->n && ssh_name(r->v[0]))?-1:0;
        return validate(r);
    }
    size_t bytes=0,n=0;
    while(v[n]) {
        if(n==ARG_MAX_COUNT)return -1;
        size_t len=strlen(v[n]);
        if(len>REQUEST_BYTES || bytes>REQUEST_BYTES-len)return -1;
        bytes+=len;
        for(const char *p=v[n];*p;p++)if((unsigned char)*p<32 || (unsigned char)*p==127)return -1;
        n++;
    }
    for(size_t i=0;i<n;i++)r->v[r->n++]=v[i];
    return validate(r);
}
static int request_parse(const char *tool,J *args,request *r) {
    if(!tool)return 0;
    const char *v[ARG_MAX_COUNT+1]={0};
    if(!strcmp(tool,"shell")) {
        v[0]="/bin/sh";v[1]="-c";v[2]=jstring(field(args,"command"));
        if(!v[2])return 0;
    } else if(!strcmp(tool,"exec")) {
        v[0]=jstring(field(args,"executable"));
        J *a=field(args,"argv");
        if(!v[0])return 0;
        if(!json_object_is_type(a,json_type_array))return ssh_name(v[0])?-1:0;
        size_t count=json_object_array_length(a);
        if(count>=ARG_MAX_COUNT)return -1;
        for(size_t i=0;i<count;i++)if(!(v[i+1]=jstring(json_object_array_get_idx(a,i))))return -1;
    } else return 0;
    return from_argv(v,r);
}
#ifdef __APPLE__
const char *dc_remote_ssh_reference_error(const char *tool,J *args){
 request r={0};
 int parsed=request_parse(tool,args,&r);
 int missing=parsed==1&&(!r.identity||!r.known);
 free(r.storage);
 if(parsed<0&&!strncmp(r.error,"hard-refusal:",13))return "hard-refusal: prohibited remote system operation";
 return missing?"SSH 未运行。请用 ssh_exec 和已登记别名，或显式提供 -i /绝对路径/私钥 与 -oUserKnownHostsFile=/绝对路径/known_hosts":NULL;
}
int dc_remote_ssh_reviewable(const char *tool,J *args){
 request r={0};int valid=request_parse(tool,args,&r)==1&&r.identity&&r.known&&r.n==r.host+2;
 if(valid){
  const char *command=r.v[r.host+1];const char *probes[]={"true","pwd","hostname","id","whoami","uname","uptime"};valid=0;
  for(size_t i=0;i<sizeof probes/sizeof *probes;i++)if(!strcmp(command,probes[i]))valid=1;
  for(size_t i=0;i<r.option_count;i++)if(!strcmp(r.options[i],"StrictHostKeyChecking=accept-new"))valid=0;
 }
 free(r.storage);return valid;
}
#endif
int dc_remote_ssh_request_detail(const char *tool,J *args,char *error,size_t size) {
    request r={0};int match=request_parse(tool,args,&r);
    if(error && size)snprintf(error,size,"%s",r.error[0]?r.error:"Invalid SSH destination, arguments or remote command");
    free(r.storage);return match;
}
int dc_remote_ssh_request(const char *tool,J *args) {
    return dc_remote_ssh_request_detail(tool,args,NULL,0);
}
char *dc_ssh_class_target(const char *tool,const char *json) {
    if(!json || strlen(json)>65536)return NULL;
    struct json_tokener *parser=json_tokener_new();
    if(!parser)return NULL;
    json_tokener_set_flags(parser,JSON_TOKENER_STRICT|JSON_TOKENER_VALIDATE_UTF8);
    J *args=json_tokener_parse_ex(parser,json,(int)strlen(json));
    int valid=json_tokener_get_error(parser)==json_tokener_success;
    json_tokener_free(parser);
    request r={0};
    if(!valid || request_parse(tool,args,&r)!=1 || !r.identity || !r.known){free(r.storage);json_object_put(args);return NULL;}
    J *target=json_object_new_object();
    const char *host=r.v[r.host],*at=strchr(host,'@');
    char user[1025]={0},normalized[1025];
    if(at){memcpy(user,host,(size_t)(at-host));host=at+1;}
    else if(r.login)snprintf(user,sizeof user,"%s",r.login);
    size_t i=0;for(;host[i];i++)normalized[i]=host[i]>='A'&&host[i]<='Z'?(char)(host[i]+'a'-'A'):host[i];normalized[i]=0;
    if(target){
        json_object_object_add(target,"host",json_object_new_string(normalized));
        json_object_object_add(target,"user",json_object_new_string(user));
        json_object_object_add(target,"port",json_object_new_int(r.port?(int)strtoul(r.port,NULL,10):22));
        json_object_object_add(target,"identity",json_object_new_string(r.identity));
        json_object_object_add(target,"knownHosts",json_object_new_string(r.known));
    }
    const char *encoded=target?json_object_to_json_string_ext(target,JSON_C_TO_STRING_PLAIN):NULL;
    char *out=encoded?strdup(encoded):NULL;
    json_object_put(target);json_object_put(args);free(r.storage);return out;
}
static ah_status message(char **out,ah_status status,const char *why) {
    if(out)*out=NULL;
    J *o=json_object_new_object(),*s=json_object_new_string(why);
    if(!o || !s){json_object_put(o);json_object_put(s);return status;}
    if(json_object_object_add(o,"error",s)){json_object_put(s);json_object_put(o);return status;}
    const char *encoded=json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN);
    if(out && encoded)*out=strdup(encoded);
    json_object_put(o);return status;
}
#ifdef __APPLE__
static ah_status missing_references(char **out,size_t cap) {
    static const char body[]="{\"error\":\"invalid_arguments\",\"effectApplied\":false,\"message\":\"SSH 未运行：请显式提供 -i /绝对路径/私钥 和 -oUserKnownHostsFile=/绝对路径/known_hosts；不会使用默认身份、SSH 配置、agent 或钥匙串。核对引用后提交新的批准请求。\"}";
    if(sizeof body-1>cap)return message(out,AH_BUDGET,"no output budget for SSH preflight receipt");
    *out=strdup(body);
    return *out?AH_TOOL_REPORTED_FAILURE:AH_FAILED;
}
static size_t utf8_prefix(const char *data,size_t length) {
    size_t i=0;
    while(i<length) {
        unsigned char first=(unsigned char)data[i];
        if(first<128){i++;continue;}
        unsigned width=first>=0xc2 && first<=0xdf?2:
            first>=0xe0 && first<=0xef?3:first>=0xf0 && first<=0xf4?4:0;
        if(!width || length-i<width)return i;
        uint32_t value=first&((1u<<(7-width))-1);
        for(unsigned j=1;j<width;j++) {
            unsigned char c=(unsigned char)data[i+j];
            if((c&0xc0)!=0x80)return i;
            value=(value<<6)|(c&0x3f);
        }
        if((width==2 && value<0x80) || (width==3 && value<0x800) ||
            (width==4 && value<0x10000) || (value>=0xd800 && value<=0xdfff) || value>0x10ffff)return i;
        i+=width;
    }
    return i;
}
static uint64_t monotonic_ms(void) {
    struct timespec t;
    if(clock_gettime(CLOCK_MONOTONIC,&t))return 0;
    return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
}
static int add(J *o,const char *k,J *v) {
    if(!v)return -1;
    if(json_object_object_add(o,k,v)){json_object_put(v);return -1;}
    return 0;
}
static ah_status receipt(char **out,ah_status status,int code,const char *cwd,
    const char *data,size_t length,const char *why) {
    J *o=json_object_new_object();
    if(!o)return AH_UNKNOWN;
    /* JSON-C represents null with NULL, so insert that field directly. */
    int failed=code<0?json_object_object_add(o,"exit_code",NULL):
        add(o,"exit_code",json_object_new_int(code));
    failed|=add(o,"cwd",json_object_new_string(cwd));
    failed|=add(o,"output",json_object_new_string_len(data,(int)length));
    if(status==AH_UNKNOWN) {
        failed|=add(o,"remoteEffectsConfirmed",json_object_new_boolean(0));
        failed|=add(o,"noReplay",json_object_new_boolean(1));
        failed|=add(o,"error",json_object_new_string(why));
    }
    const char *encoded=failed?NULL:json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN);
    *out=encoded?strdup(encoded):NULL;
    json_object_put(o);
    return *out?status:AH_UNKNOWN;
}
static void stop_owned(pid_t pid,int *wait_status,int *reaped) {
    if(!*reaped) {
        /* The unreaped PID cannot be reused. No process-group/descendant signals. */
        kill(pid,SIGKILL);
        pid_t got;
        do{got=waitpid(pid,wait_status,0);}while(got<0 && errno==EINTR);
        *reaped=got==pid;
    }
}
static int above_stdio(int fd) {
    if(fd<0 || fd>=3)return fd;
    int moved=fcntl(fd,F_DUPFD_CLOEXEC,3);
    close(fd);return moved;
}
#endif
#ifdef __APPLE__
ah_status dc_remote_ssh_execute_input(int input_fd,int workspace_fd,const char *operation,
    const char *const argv[],int include_exit_status,const ah_hooks *hooks,
    size_t cap,unsigned timeout,char **out,int *spawned,
    int (*emit)(void *,const char *,size_t),void *emit_context)
#else
ah_status dc_remote_ssh_execute(void *user,int workspace_fd,const char *operation,
    const char *const argv[],int include_exit_status,const ah_hooks *hooks,
    size_t cap,unsigned timeout,char **out)
#endif
{
#ifndef __APPLE__
    (void)user;
#endif
    (void)include_exit_status;
#ifdef __APPLE__
    if(!spawned)return AH_INVALID_ARGUMENTS;*spawned=0;
#endif
    if(!out)return AH_INVALID_ARGUMENTS;
    *out=NULL;
    if(!operation || strlen(operation)!=64 || strspn(operation,"0123456789abcdef")!=64 ||
        !hooks || !timeout || !cap || cap>16*1024*1024)
        return message(out,AH_INVALID_ARGUMENTS,"invalid SSH executor bounds or admission identity");
    request r={0};int match=from_argv(argv,&r);
    if(match!=1){ah_status status=message(out,AH_DENIED,r.error[0]?r.error:"Invalid SSH destination or remote command; no host fallback");free(r.storage);return status;}
#ifndef __APPLE__
    (void)workspace_fd;
    free(r.storage);return message(out,AH_FAILED,"SSH host adapter requires macOS");
#else
    ah_status answer=AH_FAILED;
    int cwd=-1,nullfd=-1,pipes[2]={-1,-1},actions_ready=0,attr_ready=0;
    char *output=NULL,*known=NULL;
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    struct stat st;
    char cwd_path[PATH_MAX];
    if(hooks->cancelled && hooks->cancelled(hooks->user)) {
        free(r.storage);return message(out,AH_CANCELLED,"cancelled before SSH spawn; no remote effect");
    }
    if(!r.identity || !r.known) {
        free(r.storage);return missing_references(out,cap);
    }
    cwd=fcntl(workspace_fd,F_DUPFD_CLOEXEC,3);
    if(cwd<0 || fstat(cwd,&st) || !S_ISDIR(st.st_mode) || fcntl(cwd,F_GETPATH,cwd_path))goto before_failure;
    if(utf8_prefix(cwd_path,strlen(cwd_path))!=strlen(cwd_path))goto before_failure;
    output=malloc(cap+1);
    const char *known_path=r.known?r.known:"/dev/null";
    size_t known_size=strlen(known_path)+20;
    known=malloc(known_size);
    if(!output || !known)goto before_failure;
    snprintf(known,known_size,"UserKnownHostsFile=%s",known_path);
    nullfd=input_fd<0?above_stdio(open("/dev/null",O_RDONLY|O_CLOEXEC)):fcntl(input_fd,F_DUPFD_CLOEXEC,3);
    if(nullfd<0 || pipe(pipes))goto before_failure;
    for(int i=0;i<2;i++)if((pipes[i]=above_stdio(pipes[i]))<0)goto before_failure;
    for(int i=0;i<2;i++)if(fcntl(pipes[i],F_SETFD,FD_CLOEXEC))goto before_failure;
    if(fcntl(pipes[0],F_SETFL,O_NONBLOCK))goto before_failure;
    if(posix_spawn_file_actions_init(&actions))goto before_failure;
    actions_ready=1;
    /* macOS 10.15+ entry point; retain compatibility with the shipped target. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    int directory_action=posix_spawn_file_actions_addfchdir_np(&actions,cwd);
#pragma clang diagnostic pop
    if(directory_action ||
       posix_spawn_file_actions_adddup2(&actions,nullfd,STDIN_FILENO) ||
       posix_spawn_file_actions_adddup2(&actions,pipes[1],STDOUT_FILENO) ||
       posix_spawn_file_actions_adddup2(&actions,pipes[1],STDERR_FILENO))goto before_failure;
    if(posix_spawnattr_init(&attr))goto before_failure;
    attr_ready=1;
    sigset_t empty,defaults;
    sigemptyset(&empty);sigemptyset(&defaults);
    sigaddset(&defaults,SIGPIPE);sigaddset(&defaults,SIGINT);
    sigaddset(&defaults,SIGTERM);sigaddset(&defaults,SIGHUP);sigaddset(&defaults,SIGQUIT);
    if(posix_spawnattr_setsigmask(&attr,&empty) || posix_spawnattr_setsigdefault(&attr,&defaults) ||
       posix_spawnattr_setflags(&attr,POSIX_SPAWN_CLOEXEC_DEFAULT|POSIX_SPAWN_SETSIGMASK|POSIX_SPAWN_SETSIGDEF))goto before_failure;
    const char *fixed[]={
        "BatchMode=yes","StrictHostKeyChecking=yes","PermitLocalCommand=no",
        "ProxyCommand=none","ProxyJump=none","ControlMaster=no","ControlPath=none",
        "ControlPersist=no","ForkAfterAuthentication=no","ClearAllForwardings=yes",
        "CanonicalizeHostname=no","EscapeChar=none","IdentityAgent=none",
        "IdentitiesOnly=yes","IdentityFile=none","CertificateFile=none",
        "GlobalKnownHostsFile=/dev/null","KnownHostsCommand=none","UpdateHostKeys=no",
        "VerifyHostKeyDNS=no","AddKeysToAgent=no","UseKeychain=no","PKCS11Provider=none",
        "SecurityKeyProvider=none","EnableSSHKeysign=no","ForwardAgent=no",
        "ForwardX11=no","Tunnel=no","PasswordAuthentication=no",
        "KbdInteractiveAuthentication=no","GSSAPIAuthentication=no",
        "HostbasedAuthentication=no","PreferredAuthentications=publickey"
    };
    char *spawn_argv[2*ARG_MAX_COUNT+80];size_t n=0;
    spawn_argv[n++]="/usr/bin/ssh";spawn_argv[n++]="-F";spawn_argv[n++]="/dev/null";
    spawn_argv[n++]="-T";
    for(size_t i=0;i<sizeof fixed/sizeof *fixed;i++) {
        int overridden=0;size_t key=strcspn(fixed[i],"=");
        for(size_t j=0;j<r.option_count;j++)if(strcspn(r.options[j],"=")==key && !memcmp(r.options[j],fixed[i],key))overridden=1;
        if(overridden)continue;
        spawn_argv[n++]="-o";spawn_argv[n++]=(char *)fixed[i];
    }
    for(size_t i=0;i<r.option_count;i++){spawn_argv[n++]="-o";spawn_argv[n++]=(char *)r.options[i];}
    spawn_argv[n++]="-o";spawn_argv[n++]=known;
    if(r.port){spawn_argv[n++]="-p";spawn_argv[n++]=(char *)r.port;}
    if(r.login){spawn_argv[n++]="-l";spawn_argv[n++]=(char *)r.login;}
    if(r.identity){spawn_argv[n++]="-i";spawn_argv[n++]=(char *)r.identity;}
    if(!r.separator_after_host)spawn_argv[n++]="--";
    for(size_t i=r.host;i<r.n;i++){
        spawn_argv[n++]=(char *)r.v[i];
        if(i==r.host&&r.separator_after_host)spawn_argv[n++]="--";
    }
    spawn_argv[n]=NULL;
    char *environment[]={"PATH=/usr/bin:/bin","LANG=C","LC_ALL=C","SSH_ASKPASS_REQUIRE=never",NULL};
    uint64_t start=monotonic_ms();
    if(!start)goto before_failure;
    if(hooks->cancelled && hooks->cancelled(hooks->user)) {
        answer=AH_CANCELLED;goto before_failure;
    }
    pid_t pid;
    if(posix_spawn(&pid,"/usr/bin/ssh",&actions,&attr,spawn_argv,environment))goto before_failure;
    *spawned=1;
    close(pipes[1]);pipes[1]=-1;
    int wait_status=0,reaped=0,eof=0,code=-1;
    size_t used=0;
    const char *why=NULL;
    for(;;) {
        /* A bounded read turn ensures an endless producer cannot starve cancel/deadline. */
        char buffer[4096];ssize_t got=read(pipes[0],buffer,sizeof buffer);
        if(got>0) {
            size_t amount=(size_t)got;
            if(amount>cap-used){why="SSH output limit exceeded";break;}
            memcpy(output+used,buffer,amount);used+=amount;
            if(emit&&!emit(emit_context,buffer,amount)){why="SSH output receiver stopped";break;}
        } else if(!got)eof=1;
        else if(errno!=EAGAIN && errno!=EWOULDBLOCK && errno!=EINTR){why="SSH output transport lost";break;}
        if(!reaped) {
            pid_t got_pid=waitpid(pid,&wait_status,WNOHANG);
            if(got_pid==pid)reaped=1;
            else if(got_pid<0 && errno!=EINTR) {
                /* A host SIGCHLD reaper may have consumed the child. Never
                 * signal a PID after ECHILD: it might already have been reused. */
                if(errno==ECHILD)reaped=1;
                why="SSH child receipt lost";break;
            }
        }
        if(eof && reaped)break;
        if(hooks->cancelled && hooks->cancelled(hooks->user)){why="SSH cancelled after spawn";break;}
        uint64_t now=monotonic_ms();
        if(!now || now-start>=timeout){why="SSH deadline elapsed after spawn";break;}
        struct pollfd p={.fd=eof?-1:pipes[0],.events=POLLIN};
        if(poll(&p,1,got>0?0:20)<0 && errno!=EINTR){why="SSH output polling lost";break;}
    }
    if(why)stop_owned(pid,&wait_status,&reaped);
    if(!why && WIFEXITED(wait_status))code=WEXITSTATUS(wait_status);
    size_t valid=utf8_prefix(output,used);
    if(valid!=used) {
        used=valid;
        if(!why)why="SSH output is not a complete UTF-8 receipt";
    }
    if(why || code<0 || code==255) {
        answer=AH_UNKNOWN;
        char reason[320];
        snprintf(reason,sizeof reason,"%s; remote effects are not confirmed. Do not replay; inspect the remote state before a new approved action.",
            why?why:code==255?"SSH exit 255: connection or remote receipt uncertain":"SSH terminated without an exit receipt");
        answer=receipt(out,answer,code,cwd_path,output,used,reason);
    } else answer=receipt(out,code?AH_EXEC_FAILED:AH_DONE,code,cwd_path,output,used,NULL);
    goto cleanup;
before_failure:
    message(out,answer,answer==AH_CANCELLED?"cancelled before SSH spawn; no remote effect":"SSH host setup failed before spawn; no remote effect");
cleanup:
    if(actions_ready)posix_spawn_file_actions_destroy(&actions);
    if(attr_ready)posix_spawnattr_destroy(&attr);
    if(cwd>=0)close(cwd);
    if(nullfd>=0)close(nullfd);
    for(int i=0;i<2;i++)if(pipes[i]>=0)close(pipes[i]);
    free(output);free(known);free(r.storage);
    return answer;
#endif
}

#ifdef __APPLE__
ah_status dc_remote_ssh_execute_observed(void *user,int workspace_fd,const char *operation,
    const char *const argv[],int include_exit_status,const ah_hooks *hooks,
    size_t cap,unsigned timeout,char **out,int *spawned,
    int (*emit)(void *,const char *,size_t),void *emit_context)
{
 (void)user;
 return dc_remote_ssh_execute_input(-1,workspace_fd,operation,argv,include_exit_status,hooks,cap,timeout,out,spawned,emit,emit_context);
}
ah_status dc_remote_ssh_execute(void *user,int fd,const char *operation,
 const char *const argv[],int include_exit_status,const ah_hooks *hooks,
 size_t cap,unsigned timeout,char **out){
 int spawned=0;return dc_remote_ssh_execute_observed(user,fd,operation,argv,include_exit_status,hooks,cap,timeout,out,&spawned,NULL,NULL);
}
/* Registered fields use exactly the existing SSH parser/target validator. */
static J *registered_destination(J *targets,const request *r){
    const char *dest=r->v[r->host],*at=strchr(dest,'@');
    const char *host=at?at+1:dest;
    J *match=NULL;
    for(size_t i=0;i<json_object_array_length(targets);i++){
        J *row=json_object_array_get_idx(targets,i);
        const char *user=jstring(field(row,"user"));
        if(strcmp(host,jstring(field(row,"name")))&&strcmp(host,jstring(field(row,"host"))))continue;
        if(at&&(strlen(user)!=(size_t)(at-dest)||strncmp(user,dest,(size_t)(at-dest))))continue;
        if(r->login&&strcmp(user,r->login))continue;
        if(r->port&&atoi(r->port)!=json_object_get_int(field(row,"port")))continue;
        if(r->identity&&strcmp(r->identity,jstring(field(row,"identity"))))continue;
        if(r->known&&strcmp(r->known,jstring(field(row,"known_hosts"))))continue;
        if(match)return NULL;
        match=row;
    }
    return match;
}

J *dc_registered_command(J *targets,J *words,unsigned timeout){
    if(!json_object_is_type(targets,json_type_array)||!json_object_is_type(words,json_type_array))return NULL;
    size_t count=json_object_array_length(words);
    if(count<3||count>ARG_MAX_COUNT)return NULL;
    const char *argv[ARG_MAX_COUNT+1]={0};
    for(size_t i=0;i<count;i++){
        argv[i]=jstring(json_object_array_get_idx(words,i));
        if(!argv[i])return NULL;
    }
    /* 仅转换单向单文件上传，源文件与远端新建约束由上传代理复核。 */
    int upload=!strcmp(argv[0],"scp")||!strcmp(argv[0],"/usr/bin/scp");
    const char *source=NULL,*path=NULL;
    char destination_text[1200];
    if(upload){
        source=argv[count-2];
        const char *colon=strchr(argv[count-1],':');
        if(!colon||colon==argv[count-1]||(size_t)(colon-argv[count-1])>=sizeof destination_text||
           !*source||*source=='-'||strchr(source,':')||colon[1]!='/')return NULL;
        path=colon+1;
        snprintf(destination_text,sizeof destination_text,"%.*s",(int)(colon-argv[count-1]),argv[count-1]);
        argv[0]="ssh";
        for(size_t i=1;i<count-2;i++){
            if(!strcmp(argv[i],"--")&&i==count-3)break;
            if(strcmp(argv[i],"-P")&&strcmp(argv[i],"-i")&&strcmp(argv[i],"-o"))return NULL;
            if(!strcmp(argv[i],"-P"))argv[i]="-p";
            if(++i>=count-2)return NULL;
        }
        argv[count-2]=destination_text;
        argv[count-1]="upload";
    }
    if(!ssh_name(argv[0]))return NULL;
    char command[REQUEST_BYTES+1];
    request r={.remote_command=command};
    if(from_argv(argv,&r)!=1)return NULL;
    J *target=registered_destination(targets,&r);
    if(!target)return NULL;
    J *args=json_object_new_object();
    if(!args)return NULL;
    json_object_object_add(args,"target",json_object_get(field(target,"name")));
    json_object_object_add(args,"timeout_ms",json_object_new_int64(timeout&&timeout<86400000?timeout:86400000));
    if(upload){
        J *body=json_object_new_object();
        if(!body){json_object_put(args);return NULL;}
        json_object_object_add(body,"source",json_object_new_string(source));
        json_object_object_add(body,"path",json_object_new_string(path));
        json_object_object_add(args,"upload",body);
    }else{
        json_object_object_add(args,"command",json_object_new_string(command));
    }
    return args;
}

int dc_remote_ssh_target_valid(J *target){
 const char *host=jstring(field(target,"host")),*user=jstring(field(target,"user")),*identity=jstring(field(target,"identity")),*known=jstring(field(target,"known_hosts"));
 J *port=field(target,"port");if(!host||!user||!identity||!known||!json_object_is_type(port,json_type_int))return 0;
 int64_t number=json_object_get_int64(port);if(number<1||number>65535||strchr(host,'@')||!login_name(user))return 0;
 char destination_text[1200],port_text[8],known_text[PATH_MAX+32];
 if(snprintf(destination_text,sizeof destination_text,"%s@%s",user,host)>=(int)sizeof destination_text||snprintf(known_text,sizeof known_text,"UserKnownHostsFile=%s",known)>=(int)sizeof known_text)return 0;
 snprintf(port_text,sizeof port_text,"%d",(int)number);
 const char *argv[]={"/usr/bin/ssh","-i",identity,"-o",known_text,"-p",port_text,destination_text,"hostname",NULL};
 request parsed={0};int ok=from_argv(argv,&parsed)==1&&parsed.identity&&parsed.known;free(parsed.storage);return ok;
}
#endif
