#define _GNU_SOURCE
#include "destructive_guard.h"
#include "installation_guard.h"
#include "dunlin/compact/readonly_command.h"
#include "dunlin/compact/tools.h"
#include "http_get.h"
#include "process_progress.h"
#include "process_preview.h"
#include <json-c/json.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __linux__
#include <sys/random.h>
#include <sys/prctl.h>
#endif
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <limits.h>
#include "workspace_registry.h"
#ifndef __APPLE__
#include "closefrom.h"
#include "write_scope.h"
#endif
#include "workspace_operation.h"

typedef struct json_object J;
typedef enum { ECHO, CALC, READ_FILE, WRITE_FILE, EXEC, HTTP_GET, SHELL, COUNT } tool_id;
typedef struct { ah_process_preview observe; void *user; } process_preview;
typedef struct { int dir; unsigned enabled; char *child_path, *child_home; int registration; const workspace_peers *peers; const char *temporary; const ah_process_output_v1 *process_output; } tool_state;
#ifdef __APPLE__
#define COMMAND_REMOTE_GUIDANCE " For a short wait use standalone sleep 0–120 (integer seconds). For a TCP listener use standalone lsof -nP -iTCP:PORT -sTCP:LISTEN. Read the tool receipt for the exit code instead of appending shell commands. For a Node syntax check, use inspect_environment to discover node, then exec with that absolute executable and argv [\"--check\", \"/absolute/workspace/file.js\"]. For a registered SSH alias, use ssh_exec when offered and read job_status/job_output. A literal SSH invocation needs explicit -i /absolute/key and -oUserKnownHostsFile=/absolute/known_hosts before the destination, then the entire remote command as one argv item. Ask for missing references or registration. Remote commands are reviewed as remote operations. Do not replay an unknown SSH effect."
#else
#define COMMAND_REMOTE_GUIDANCE ""
#endif
#define COMMAND_PROBE_GUIDANCE " Receipts include exit_code and an absolute cwd. Do not append echo $? to collect the exit code. Do not add 2>/dev/null: output is already merged and bounded. Multi-target probes may be written on one line. For node/npm/python versions, first inspect_environment, then use the actual reported path with --version." COMMAND_REMOTE_GUIDANCE
static const struct {
    const char *name, *desc, *params;
    unsigned count;
} catalog[COUNT] = {
    {"echo", "Return text verbatim.", "{\"text\":{\"type\":\"string\"}}", 1},
    {"calc", "Compute a binary arithmetic operation.", "{\"op\":{\"type\":\"string\",\"enum\":[\"add\",\"sub\",\"mul\",\"div\"]},\"a\":{\"type\":\"number\"},\"b\":{\"type\":\"number\"}}", 3},
    {"read_file", "Read a UTF-8 regular file by basename in the authorized directory.", "{\"path\":{\"type\":\"string\"}}", 1},
    {"write_file", "Atomically replace a UTF-8 regular file by basename. Requires approval.", "{\"path\":{\"type\":\"string\"},\"text\":{\"type\":\"string\"}}", 2},
    {"exec", "Run an absolute executable with literal argv (excluding argv[0]) in the workspace. Recognized trusted system-information and version-only probes run without approval; other commands require the configured approval policy. For a version query use the program's version flag, not an interpreter script. Interpreter -c scripts are arbitrary code and require review, even if intended to print metadata. Literal read-only probes may be combined with ; and &&; each segment is checked independently." COMMAND_PROBE_GUIDANCE, "{\"executable\":{\"type\":\"string\"},\"argv\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}}}", 2},
    {"http_get", "Read bounded UTF-8 text from a public HTTPS URL. GET only; no credentials, headers, body or redirects; no approval. Use this instead of shell/curl for public web reads.", "{\"url\":{\"type\":\"string\"}}", 1},
    {"shell",
#ifdef __APPLE__
        "Run a synchronous workspace command. Call shell once, then wait. It returns output and exit_code directly, never a job_id. "
        "Recognized literal read-only probes run without approval. "
        "Literal read-only probes may be combined with ; and &&; each segment is checked independently. "
        "Prefer inspect_environment for program/OS inventory when that read-only tool is advertised. "
        "Other commands require the configured approval policy. "
#else
        "Execute the exact command string with /bin/sh -c in the workspace. Recognized literal read-only probes run without approval. Literal read-only probes may be combined with ; and &&; each segment is checked independently. Other commands require the configured approval policy. "
        "Prefer inspect_environment for program/OS inventory when that read-only tool is advertised. "
        "Use actual observed paths for independent checks. "
#endif
        "Do not repeatedly probe administrator or desktop capabilities already declared unavailable. "
        "A pipeline reports the last command status, so exit_code=0 with empty output does not prove tools exist. "
        "After an empty inventory result, change the diagnostic command or summarize the observation; "
        "never repeat the same inventory command unchanged. Report the actual execution environment, including containers." COMMAND_PROBE_GUIDANCE, "{\"command\":{\"type\":\"string\"}}", 1}
};
static int find_tool(const char *name) {
    for (int i=0; i<COUNT; ++i) if (name && !strcmp(name,catalog[i].name)) return i;
    return -1;
}
static J *schemas(void *p) {
    tool_state *s = p;
    J *array = json_object_new_array();
    for (int i=0; i<COUNT; ++i) {
        if (!(s->enabled & (1u<<i))) continue;
        J *entry=json_object_new_object(), *fn=json_object_new_object(), *par=json_object_new_object();
        J *props=json_tokener_parse(catalog[i].params), *req=json_object_new_array();
        json_object_object_foreach(props, key, value) {
            (void)value;
            json_object_array_add(req,json_object_new_string(key));
        }
#ifdef __APPLE__
        if(i==EXEC||i==SHELL)
            json_object_object_add(props,"timeout_ms",json_tokener_parse(
                "{\"type\":\"integer\",\"minimum\":1,\"maximum\":3600000,\"description\":\"Optional duration up to tool_timeout_ms. Wait for the result before choosing another action.\"}"));
#endif
        /* 把文件冲突保护移到统一执行入口：以工作区相对路径声明执行前的当前哈希。 */
        if(i==EXEC||i==SHELL)
            json_object_object_add(props,"expected_sha256",json_tokener_parse(
                "{\"type\":\"object\",\"description\":\"Optional workspace-relative path to current SHA-256 digest, or new for an absent file. Checked before dispatch; a mismatch returns file_version_conflict without running the command.\",\"additionalProperties\":{\"type\":\"string\",\"pattern\":\"^(new|[0-9a-f]{64})$\"},\"maxProperties\":16}"));
        json_object_object_add(par,"type",json_object_new_string("object"));
        json_object_object_add(par,"properties",props);
        json_object_object_add(par,"required",req);
        json_object_object_add(par,"additionalProperties",json_object_new_boolean(0));
        json_object_object_add(fn,"name",json_object_new_string(catalog[i].name));
        json_object_object_add(fn,"description",json_object_new_string(catalog[i].desc));
        json_object_object_add(fn,"parameters",par);
        json_object_object_add(entry,"type",json_object_new_string("function"));
        json_object_object_add(entry,"function",fn);
        json_object_array_add(array,entry);
    }
    return array;
}
static const char *string(J *obj) {
    if (!json_object_is_type(obj,json_type_string)) return NULL;
    const char *s=json_object_get_string(obj);
    return s && strlen(s)==(size_t)json_object_get_string_len(obj) ? s : NULL;
}
static J *get(J *o,const char *k) {
    J *value=NULL;
    if(json_object_is_type(o,json_type_object)) json_object_object_get_ex(o,k,&value);
    return value;
}
static const char *field(J *obj,const char *key) { return string(get(obj,key)); }
/* 冲突前置条件只用工作区相对路径，禁止越出根、点分量和托管暂存前缀。 */
static int expected_path_ok(const char *path) {
    if(!path||!*path||*path=='/'||strchr(path,'\\')||strlen(path)>1024||!ah_utf8_text(path,strlen(path)))
        return 0;
    for(const char *part=path;*part;) {
        const char *slash=strchr(part,'/');
        size_t n=slash?(size_t)(slash-part):strlen(part);
        if(!n||n>NAME_MAX||(n==1&&*part=='.')||(n==2&&!memcmp(part,"..",2))||
           !strncmp(part,".dunlin-",8)||!strncmp(part,".dunlin-tmp-",10)) return 0;
        if(!slash) break;
        part=slash+1;
        if(!*part) return 0;
    }
    return 1;
}
static const char *expected_field_error(J *expected) {
    if(!json_object_is_type(expected,json_type_object))
        return "expected_sha256 must be an object mapping workspace-relative paths to sha256 or new";
    int count=json_object_object_length(expected);
    if(count<1||count>16)
        return "expected_sha256 must contain between 1 and 16 workspace-relative paths";
    json_object_object_foreach(expected,key,value) {
        if(!expected_path_ok(key))
            return "expected_sha256 keys must be workspace-relative paths without dot components or reserved .dunlin prefixes";
        const char *digest=string(value);
        if(!digest||(strcmp(digest,"new")&&(strlen(digest)!=64||strspn(digest,"0123456789abcdef")!=64)))
            return "expected_sha256 values must be new or 64 lowercase hex characters";
    }
    return NULL;
}
static int basename_ok(const char *path) {
    return path && *path && !strchr(path,'/') && strcmp(path,".") && strcmp(path,"..") &&
        strncmp(path,".dunlin-tmp-",10) && strlen(path)<=NAME_MAX;
}
static int number(J *obj) { return (json_object_is_type(obj,json_type_int) ||
    json_object_is_type(obj,json_type_double)) && isfinite(json_object_get_double(obj)); }
static const char *calc(J *args, double *answer) {
    J *a=get(args,"a"), *b=get(args,"b");
    const char *op=field(args,"op");
    if (!number(a)) return "calc.a must be a finite JSON number";
    if (!number(b)) return "calc.b must be a finite JSON number";
    if (!op) return "calc.op must be a string: add, sub, mul, or div";
    double x=json_object_get_double(a), y=json_object_get_double(b);
    if (!strcmp(op,"add")) *answer=x+y;
    else if (!strcmp(op,"sub")) *answer=x-y;
    else if (!strcmp(op,"mul")) *answer=x*y;
    else if (!strcmp(op,"div")) {
        if (y==0) return "calc.b must be nonzero for div";
        *answer=x/y;
    } else return "calc.op must be exactly add, sub, mul, or div (no embedded quotes)";
    return isfinite(*answer)?NULL:"calc result must be finite";
}
static const char *argument_error(int id,J *a) {
    if (!json_object_is_type(a,json_type_object)) return "arguments must be a JSON object";
    switch (id) {
    case ECHO:
        if (!field(a,"text")) return "echo.text must be a string";
        break;
    case CALC: {
        double value;
        const char *why=calc(a,&value);
        if (why) return why;
        break;
    }
    case WRITE_FILE:
        if (!field(a,"text")) return "write_file.text must be a string";
        /* fall through */
    case READ_FILE:
        if (!basename_ok(field(a,"path"))) return "path must be an authorized basename without slashes, dot paths or reserved prefixes";
        break;
    case HTTP_GET:
        if(!field(a,"url")) return "http_get.url must be a string";
        break;
    case SHELL:
        if(!field(a,"command") || !*field(a,"command")) return "shell.command must be a nonempty command string";
        break;
    case EXEC: {
        const char *exe=field(a,"executable");
        J *argv=get(a,"argv");
        if (!exe || *exe!='/') return "exec.executable must be an absolute path";
        if (!json_object_is_type(argv,json_type_array) || json_object_array_length(argv)>64)
            return "exec.argv must be an array with at most 64 strings";
        for (size_t i=0;i<(size_t)json_object_array_length(argv);i++)
            if (!string(json_object_array_get_idx(argv,i))) return "every exec.argv item must be a string";
        break;
    }
    default: return "unknown tool";
    }
    unsigned fields=catalog[id].count;
    int expected_present=0;
    if(id==EXEC||id==SHELL){
        J *expected=get(a,"expected_sha256");
        if(expected){
            const char *why=expected_field_error(expected);
            if(why)return why;
            expected_present=1;
        }
    }
#ifdef __APPLE__
    J *timeout=get(a,"timeout_ms");
    if((id==EXEC||id==SHELL)&&timeout){
        if(!json_object_is_type(timeout,json_type_int)||json_object_get_int64(timeout)<1||
           json_object_get_int64(timeout)>3600000)return "timeout_ms must be an integer within 1..3600000 and no greater than tool_timeout_ms";
        fields++;
    }
#endif
    if(expected_present)fields++;
    return (unsigned)json_object_object_length(a)==fields?NULL:"remove fields not listed in the tool schema";
}
static ah_status check(void *ctx,const char *name,J *a,int *approval,int *effect,char *err,size_t len) {
    int id=find_tool(name);
    tool_state *s=ctx;
    if (id<0 || !(s->enabled & (1u<<id))) {
        snprintf(err,len,"unknown or disabled tool"); return AH_FAILED;
    }
    const char *why=argument_error(id,a);
    if (why) {
        snprintf(err,len,"%s",why);
        /* A quoted enum is a common model error. Name the precise field edit,
         * using only schema literals. The proposed arguments remain untouched. */
        const char *op=id==CALC?field(a,"op"):NULL;
        if(op && number(get(a,"a")) && number(get(a,"b")) && strlen(op)==5 && op[0]=='"' && op[4]=='"') {
            static const char *const ops[]={"add","sub","mul","div"};
            for(size_t i=0;i<sizeof ops/sizeof *ops;i++) {
                if(!memcmp(op+1,ops[i],3)) {
                    snprintf(err,len,"calc.op contains extra quotes. Send the field as {\"op\":\"%s\"}. "
                        "Use %s as the plain value with no embedded quotes. Keep a and b numeric and unchanged",ops[i],ops[i]);
                    break;
                }
            }
        }
        return AH_INVALID_ARGUMENTS;
    }
    int install=0;
    if(id==SHELL)install=installation_shell(field(a,"command"),0);
    else if(id==EXEC){
        J *values=get(a,"argv");const char *argv[65];
        size_t count=json_object_array_length(values);
        argv[0]=field(a,"executable");
        for(size_t i=0;i<count;i++)argv[i+1]=string(json_object_array_get_idx(values,i));
        install=installation_argv(argv,count+1,0);
    }
#ifndef __APPLE__
    if(install){
        snprintf(err,len,"%s",install>0?
            "Automatic package installation is unavailable. Report missing dependencies and ask the user before arranging installation. Continue independent work.":
            "Cannot inspect package-installation arguments; simplify the command and ask the user before arranging installation.");
        return install>0?AH_DENIED:AH_INVALID_ARGUMENTS;
    }
#endif
#ifdef __APPLE__
    (void)install;
    char protected_workspace[PATH_MAX];
    const char *protected_root=fcntl(s->dir,F_GETPATH,protected_workspace)<0?NULL:protected_workspace;
    if((id==SHELL&&destructive_workspace_request(field(a,"command"),NULL,protected_root))||
       (id==EXEC&&destructive_workspace_request(field(a,"executable"),get(a,"argv"),protected_root))){
        /* This guard also reserves Docker CLI for the signed host broker;
         * do not report every refusal as an attempted destructive effect. */
        snprintf(err,len,"Forbidden: direct Docker CLI or destructive op. Use signed host broker: capabilities docker.version then host_exec /usr/local/bin/docker [compose,-f,ABS_PATH,stop,SERVICE]. docker_compose_down removes. dunlin-project rm/rmi by full ID.");return AH_DENIED;
    }
#endif
    if((id==SHELL && destructive_request(field(a,"command"),NULL)) ||
       (id==EXEC && destructive_request(field(a,"executable"),get(a,"argv")))) {
        snprintf(err,len,"Forbidden: destructive system operation. General execution approval cannot override this policy.");
        return AH_DENIED;
    }
    if(id==HTTP_GET && !ah_https_url_check(field(a,"url"),err,len)) return AH_INVALID_ARGUMENTS;
    *approval = *effect = id==WRITE_FILE || id==EXEC || id==SHELL;
#ifdef __APPLE__
    if(id==EXEC||id==SHELL){
        char workspace[PATH_MAX];
        J *plan=fcntl(s->dir,F_GETPATH,workspace)<0?NULL:dc_macos_readonly_plan(name,a,workspace,getenv("HOME"));
        if(plan)*approval=0;
        json_object_put(plan);
    }
#else
    if(id==EXEC||id==SHELL){J *normalized=dc_readonly_command(name,a);if(normalized)*approval=0;json_object_put(normalized);}
#endif
    return AH_DONE;
}
static ah_status result(char **out,ah_status st,const char *message) {
    *out=strdup(message);
    return *out ? st : AH_FAILED;
}
static ah_status read_file(tool_state *s,const char *path,size_t cap,char **out) {
#ifdef __APPLE__
    struct stat st;
    if(fstatat(s->dir,path,&st,AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode) || st.st_nlink!=1)
        return result(out,AH_FAILED,"expected a regular file with one hard link");
    int fd=openat(s->dir,path,O_NOFOLLOW|O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOCTTY);
    struct stat actual;
    if(fd>=0 && (fstat(fd,&actual) || actual.st_dev!=st.st_dev || actual.st_ino!=st.st_ino ||
                 !S_ISREG(actual.st_mode) || actual.st_nlink!=1)) { close(fd); fd=-1; }
#else
    int pinned=openat(s->dir,path,O_PATH|O_NOFOLLOW|O_CLOEXEC);
    struct stat st;
    if (pinned<0 || fstat(pinned,&st) || !S_ISREG(st.st_mode) || st.st_nlink!=1) {
        if(pinned>=0) close(pinned);
        return result(out,AH_FAILED,"expected a regular file with one hard link");
    }
    char proc_path[48];
    snprintf(proc_path,sizeof proc_path,"/proc/self/fd/%d",pinned);
    int fd=open(proc_path,O_RDONLY|O_CLOEXEC|O_NONBLOCK);
    close(pinned);
#endif
    if(fd<0) return result(out,AH_FAILED,"cannot open pinned file");
    char *buf=malloc(cap+1);
    if (!buf) { close(fd); return AH_FAILED; }
    size_t used=0;
    int failed=0;
    while (used<=cap) {
        ssize_t n=read(fd,buf+used,cap+1-used);
        if (n<0 && errno==EINTR) continue;
        if (n<=0) { failed=n<0; break; }
        used+=(size_t)n;
    }
    close(fd);
    if (failed || used>cap || !ah_utf8_text(buf,used)) {
        free(buf);
        return result(out,used>cap?AH_BUDGET:AH_FAILED,used>cap?"file exceeds output limit":"invalid UTF-8 file");
    }
    buf[used]=0; *out=buf; return AH_DONE;
}
static ah_status write_file(tool_state *s,const char *path,const char *data,char **out) {
    struct stat st;
    if (fstatat(s->dir,path,&st,AT_SYMLINK_NOFOLLOW)==0) {
        if (!S_ISREG(st.st_mode) || st.st_nlink!=1) return result(out,AH_FAILED,"unsafe target");
    } else if(errno!=ENOENT) return result(out,AH_FAILED,"cannot inspect target");
    unsigned char nonce[12];
#ifdef __APPLE__
    arc4random_buf(nonce,sizeof nonce);
#else
    if (getrandom(nonce,sizeof nonce,0)!=(ssize_t)sizeof nonce) return result(out,AH_FAILED,"entropy unavailable");
#endif
    char temp[48]=".dunlin-tmp-";
    for(size_t i=0;i<sizeof nonce;i++) snprintf(temp+10+2*i,3,"%02x",nonce[i]);
    int fd=openat(s->dir,temp,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
    if (fd<0) return result(out,AH_FAILED,"cannot create new file");
    size_t len=strlen(data),pos=0;
    while (pos<len) {
        ssize_t n=write(fd,data+pos,len-pos);
        if(n<0 && errno==EINTR) continue;
        if(n<=0) break;
        pos+=(size_t)n;
    }
    int ok=pos==len && !fsync(fd);
    if(close(fd)) ok=0;
    if(!ok || renameat(s->dir,temp,s->dir,path)) {
        unlinkat(s->dir,temp,0); return result(out,AH_FAILED,"cannot replace file");
    }
    if(fsync(s->dir)) return result(out,AH_UNKNOWN,"rename observed; durability unknown");
    return result(out,AH_DONE,"written");
}

#ifndef __APPLE__
static _Noreturn void supervision_failed(void) {
    kill(getpid(),SIGKILL);
    _exit(125);
}
#ifdef __linux__
/* This process is a dedicated per-command subreaper, not the embedding host.
 * A namespace init or daemon may change process groups. Reap all adopted
 * children here, using only the kernel's direct-child list for kill targets.
 * Unreaped child pids cannot be reused between this read and the signal. */
static int reap_owned_children(void){
    for(;;){
        int ignored;pid_t child;
        do {child=waitpid(-1,&ignored,WNOHANG);} while(child>0||(child<0&&errno==EINTR));
        if(child<0)return errno==ECHILD?0:-1;
        char path[96],bytes[4096];snprintf(path,sizeof path,"/proc/self/task/%ld/children",(long)getpid());
        int fd=open(path,O_RDONLY|O_CLOEXEC);if(fd<0)return -1;
        ssize_t n;do {n=read(fd,bytes,sizeof bytes-1);} while(n<0&&errno==EINTR);close(fd);
        if(n<0)return -1;bytes[n]=0;
        /* Never interpret a truncated numeric suffix as a different pid. */
        char *end=strrchr(bytes,' ');if(end)end[1]=0;else bytes[0]=0;
        char *p=bytes;int killed=0;
        while(*p){char *next;errno=0;long pid=strtol(p,&next,10);if(next==p||errno||pid<=1||pid>INT_MAX)return -1;
            if(kill((pid_t)pid,SIGKILL)&&errno!=ESRCH)return -1;killed=1;p=next;while(*p==' ')p++;
        }
        if(!killed){struct timespec pause={0,2000000};nanosleep(&pause,NULL);continue;}
        do {child=waitpid(-1,&ignored,0);} while(child<0&&errno==EINTR);
        if(child<0&&errno!=ECHILD)return -1;
    }
}
#endif
/* On Linux a per-command subreaper owns this process tree. The embedding process never
 * adopts plugin children or changes its SIGCHLD policy. EOF on control also
 * requests cleanup if the embedding process disappears. */
static _Noreturn void supervise(tool_state *s,int control,int input,int output,int settlement,
    const char *exe,char *const argv[]) {
#ifdef __linux__
    if(prctl(PR_SET_CHILD_SUBREAPER,1)) supervision_failed();
#endif
    if(setpgid(0,0) || signal(SIGCHLD,SIG_DFL)==SIG_ERR)
        supervision_failed();
    pid_t leader=fork();
    if(!leader) {
        if(setpgid(0,0) || fchdir(s->dir) || dup2(output,1)<0 || dup2(output,2)<0) _exit(126);
        int in=input>=0?input:open("/dev/null",O_RDONLY);
        if(in<0 || dup2(in,0)<0) _exit(126);
        int restricted=restrict_workspace_writes(s->dir,s->peers);
#ifdef __linux__
        if(restricted==-2){
            char cwd[PATH_MAX],temporary[PATH_MAX+8];if(!getcwd(cwd,sizeof cwd))_exit(126);
            snprintf(temporary,sizeof temporary,"TMPDIR=%s",s->temporary?s->temporary:cwd);
            char *env[]={s->child_path,"LANG=C",temporary,s->child_home,NULL};
            linux_bwrap_exec(s->dir,s->peers,exe,argv,env);
        }
#endif
        if(restricted) {
            static const char why[]="Forbidden: child workspace write protection unavailable\n";
            (void)write(2,why,sizeof why-1);_exit(126);
        }
        close_from(3);
        char cwd[PATH_MAX],tmp_env[PATH_MAX+8];
        if(!getcwd(cwd,sizeof cwd))_exit(126);
        snprintf(tmp_env,sizeof tmp_env,"TMPDIR=%s",s->temporary?s->temporary:cwd);
        char *env[]={s->child_path,"LANG=C",tmp_env,s->child_home,NULL};
        execve(exe,argv,env);
        int missing=errno==ENOENT;
        const char *why=missing?"exec: executable or interpreter not found\n":"exec: executable could not be started\n";
        (void)write(2,why,strlen(why)); _exit(missing?127:126);
    }
    if(leader<0) supervision_failed();
    setpgid(leader,leader);
    close(output);
    if(input>=0)close(input);
    if(control!=3) { if(dup2(control,3)<0) supervision_failed(); close(control); }
    if(settlement>=0&&settlement!=4) {
        if(dup2(settlement,4)<0)supervision_failed();
        close(settlement);
    }
    /* Preserve the owner-lifetime channel, and the optional cleanup receipt. */
    int control_fd=3;
    close_from(settlement>=0?5:4);
    for(;;) {
        siginfo_t si={0};
        if(waitid(P_PID,leader,&si,WEXITED|WNOHANG|WNOWAIT)) {
            if(errno==EINTR) continue;
            break;
        }
        if(si.si_pid) break;
        struct pollfd notice={control_fd,POLLIN,0};
        if(poll(&notice,1,10)>0) break;
    }
    kill(-leader,SIGKILL);
    kill(leader,SIGKILL);
    int status=0;
    pid_t w;
    do { w=waitpid(leader,&status,0); } while(w<0 && errno==EINTR);
    /* Adopted descendants, including a namespace init's separate group. */
#ifdef __linux__
    if(reap_owned_children())supervision_failed();
#else
    for(;;) {
        int ignored;
        pid_t child=waitpid(-leader,&ignored,0);
        if(child<0 && errno==EINTR) continue;
        if(child<0) break;
    }
#endif
    if(w!=leader)supervision_failed();
    if(settlement>=0){
        int code=WIFEXITED(status)?WEXITSTATUS(status):-1;
        if(write(4,&code,sizeof code)!=(ssize_t)sizeof code)supervision_failed();
        _exit(0);
    }
    if(!WIFEXITED(status))supervision_failed();
    _exit(WEXITSTATUS(status));
}
static int create_pipe(int fd[2]) {
    return pipe2(fd,O_CLOEXEC);
}
static ah_status execute_supervised(tool_state *s,char *const argv[],int include_status,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out,const process_preview *preview) {
    /* A completed shell may report a marked preview. Bound the extra bytes
     * consumed while waiting for exit, independently of the retained result. */
    size_t capture=cap;
    const ah_process_output_v1 *sink=s->process_output;
    char *data=sink?NULL:malloc(capture+1);
    unsigned char chunk[8192];
    int fds[2];
    if ((!sink&&!data) || create_pipe(fds)) { free(data); return result(out,AH_FAILED,"pipe allocation failed"); }
    int control[2];
    if(create_pipe(control)) {
        free(data); close(fds[0]); close(fds[1]); return result(out,AH_FAILED,"control pipe failed");
    }
    uint64_t start=hooks->now_ms(hooks->user);
    pid_t pid=fork();
    if(!pid) {
        close(control[1]); close(fds[0]);
        supervise(s,control[0],-1,fds[1],-1,argv[0],argv);
    }
    close(control[0]); close(fds[1]);
    if(pid<0) {
        close(control[1]); close(fds[0]); free(data); return result(out,AH_FAILED,"fork failed");
    }
    int flags=fcntl(fds[0],F_GETFL);
    int bad=flags<0 || fcntl(fds[0],F_SETFL,flags|O_NONBLOCK)<0;
    int exited=0,eof=0;
    size_t used=0;
    uint64_t last_progress=start;
    const char *reason=NULL;
    while (!bad) {
        if (hooks->cancelled && hooks->cancelled(hooks->user)) { reason="cancelled"; break; }
        if (hooks->now_ms(hooks->user)-start>=timeout) { reason="timeout"; break; }
        ssize_t n=sink?read(fds[0],chunk,sizeof chunk):read(fds[0],data+used,capture+1-used);
        if(preview && (n>0 || (n<0 && errno==EAGAIN))) {
            int saved=errno;
            if(n>0) preview->observe(preview->user,"output",data+used,(size_t)n);
            else preview->observe(preview->user,"tick",NULL,0);
            errno=saved;
        }
        if(n>0) {
            if((size_t)n>SIZE_MAX-used) { reason="output counter limit exceeded"; break; }
            if(sink&&!sink->output(sink->user,chunk,(size_t)n)) { reason="output sink failed"; break; }
            used+=(size_t)n;
            if(!sink&&used>capture) {
                if(!include_status || capture!=cap) { reason="output limit exceeded"; break; }
                capture=cap+64*1024;
                char *expanded=realloc(data,capture+1);
                if(!expanded) { reason="capture allocation failed"; break; }
                data=expanded;
            }
        } else if (!n) eof=1;
        else if(errno!=EAGAIN && errno!=EINTR) { bad=1; break; }
        if(!exited) {
            siginfo_t si={0};
            if(waitid(P_PID,pid,&si,WEXITED|WNOHANG|WNOWAIT)) {
                if(errno==EINTR) continue;
                bad=1; break;
            }
            exited=si.si_pid!=0;

        }
        if(exited && eof) break;
        uint64_t now=hooks->now_ms(hooks->user);
        process_progress(hooks, start, now, &last_progress, used);
        if(n<=0) {
            struct pollfd pfd={fds[0],POLLIN,0};
            poll(&pfd,eof?0:1,10);
        }
    }
    close(control[1]);
    int status=0;
    pid_t reaped;
    do { reaped=waitpid(pid,&status,0); } while(reaped<0 && errno==EINTR);
    close(fds[0]);
    if(reason || bad || reaped<0) {
        free(data);
        char detail[128];
        snprintf(detail,sizeof detail,"%s; process group terminated; external result unknown",reason?reason:"supervision failure");
        return result(out,AH_UNKNOWN,detail);
    }
    if(!sink&&!ah_utf8_text(data,used)) { free(data); return result(out,AH_UNKNOWN,"process ran but output is not UTF-8; external result unknown"); }
    if (!WIFEXITED(status)) {
        free(data); return result(out,AH_UNKNOWN,"abnormal process exit; external result unknown");
    }
    int exit_code=WEXITSTATUS(status);
    char label[48];
    int header=snprintf(label,sizeof label,"exit_code=%d\n",exit_code);
    if(sink)return result(out,exit_code?AH_EXEC_FAILED:AH_DONE,label);
    data[used]=0;
    static const char marker[]="\n[output truncated]\n";
    if(include_status && (size_t)header+used>cap && cap>=(size_t)header+sizeof marker-1) {
        size_t room=cap-(size_t)header-(sizeof marker-1);
        size_t head=room/2, tail=used-(room-head);
        while(head && ((unsigned char)data[head]&0xc0)==0x80) --head;
        while(tail<used && ((unsigned char)data[tail]&0xc0)==0x80) ++tail;
        memmove(data+head+sizeof marker-1,data+tail,used-tail);
        memcpy(data+head,marker,sizeof marker-1);
        used=head+sizeof marker-1+used-tail;
        data[used]=0;
    }
    char *observation=malloc((size_t)header+used+1);
    if(!observation) { free(data); return result(out,AH_UNKNOWN,"cannot retain command observation"); }
    memcpy(observation,label,(size_t)header);
    memcpy(observation+header,data,used+1);
    if((include_status || exit_code) && used+(size_t)header>cap) { free(data); free(observation); return result(out,AH_UNKNOWN,"exit status and output exceed budget"); }
    if(hooks->event) hooks->event(hooks->user,"exec.result",observation,(size_t)header+used);
    if(include_status || exit_code) {
        free(data);
        *out=observation;
    } else { free(observation); *out=data; }
    return exit_code ? AH_EXEC_FAILED : AH_DONE;
}
#endif
/* The optional normalized JSON owns argv strings until the command returns. */
static J *process_argv(int id,const char *name,J *args,char *argv[66]) {
    J *normalized=dc_readonly_command(name,args);
    if(id==SHELL || normalized){
        argv[0]="/bin/sh";
        argv[1]="-c";
        argv[2]=(char *)field(normalized?normalized:args,"command");
        argv[3]=NULL;
    }else{
        argv[0]=(char *)field(args,"executable");
        J *items=get(args,"argv");
        size_t count=json_object_array_length(items);
        for(size_t i=0;i<count;i++)argv[i+1]=(char *)string(json_object_array_get_idx(items,i));
        argv[count+1]=NULL;
    }
    return normalized;
}
static ah_status call_scoped(void *ctx,const char *name,J *a,const ah_hooks *h,size_t cap,unsigned timeout,char **out,const process_preview *preview) {
#ifdef __APPLE__
    (void)preview;
#endif
    int approve,effect; char error[80]={0};
    *out=NULL;
    ah_status checked=check(ctx,name,a,&approve,&effect,error,sizeof error);
    if(checked!=AH_DONE) return result(out,checked==AH_DENIED?AH_DENIED:AH_FAILED,error);
    if (!h || !h->now_ms || cap==0 || cap>16*1024*1024) return result(out,AH_FAILED,"invalid tool limits");
    if(h->cancelled && h->cancelled(h->user)) return result(out,AH_CANCELLED,"cancelled");
    char answer[64]; double value=0; const char *txt=NULL;
    switch(find_tool(name)) {
    case READ_FILE: return read_file(ctx,field(a,"path"),cap,out);
    case WRITE_FILE:
        if(cap < strlen("written")) return result(out,AH_BUDGET,"output limit exceeded");
        return write_file(ctx,field(a,"path"),field(a,"text"),out);
    case HTTP_GET: return ah_https_get(field(a,"url"),h,cap,timeout,out);
    case SHELL:
    case EXEC: {
#ifdef __APPLE__
        return result(out,AH_DENIED,"macOS workspace execution requires an authenticated local executor. 请在设置中检查本机命令组件。若应用刚更新或重建，请重新打开应用");
#else
        char *argv[66];
        int id=find_tool(name);
        J *normalized=process_argv(id,name,a,argv);
        ah_status status=execute_supervised(ctx,argv,id==SHELL,h,cap,timeout,out,preview);
        json_object_put(normalized);
        return status;
#endif
    }
    case CALC: calc(a,&value); snprintf(answer,sizeof answer,"%.17g",value); txt=answer; break;
    default: txt=field(a,"text"); break;
    }
    return strlen(txt)<=cap ? result(out,AH_DONE,txt) : result(out,AH_BUDGET,"output limit exceeded");
}
static ah_status call_observed(void *ctx,const char *name,J *a,const ah_hooks *h,size_t cap,unsigned timeout,char **out,const process_preview *preview) {
    int id=find_tool(name);
    if(id!=READ_FILE && id!=WRITE_FILE && id!=EXEC && id!=SHELL)
        return call_scoped(ctx,name,a,h,cap,timeout,out,preview);
    workspace_operation op={0};
    ah_status status=workspace_operation_begin(((tool_state *)ctx)->dir,h,timeout,&op);
    if(status!=AH_DONE)return result(out,status,"workspace operation could not acquire its turn");
    workspace_peers peers;
    if(workspace_peers_load(((tool_state *)ctx)->dir,&peers))status=result(out,AH_DENIED,"workspace registry unavailable");
    else {
        tool_state scoped=*(tool_state *)ctx;scoped.peers=&peers;
#if defined(__linux__)
        char root[PATH_MAX],scratch[PATH_MAX];
        if(workspace_fd_path(scoped.dir,root))status=result(out,AH_DENIED,"workspace path changed");
        else {
            /* On a Landlock-only host the parent of a nested root has no
             * create grant. Give compilers a dedicated writable scratch dir. */
            if(id==EXEC || id==SHELL)for(size_t i=0;i<peers.count;i++){
                size_t n=strlen(root);
                if(!strncmp(root,peers.paths[i],n) && peers.paths[i][n]=='/'){
                    if(snprintf(scratch,sizeof scratch,"%s/.dunlin-tmp-XXXXXX",root)>=(int)sizeof scratch ||
                       !mkdtemp(scratch))status=result(out,AH_FAILED,"cannot create workspace compiler scratch");
                    else scoped.temporary=scratch;
                    break;
                }
            }
            if(status==AH_DONE)status=call_scoped(&scoped,name,a,h,cap,timeout,out,preview);
            if(scoped.temporary)rmdir(scoped.temporary);
        }
#else
        status=call_scoped(&scoped,name,a,h,cap,timeout,out,preview);
#endif
        workspace_peers_free(&peers);
    }
    workspace_operation_end(&op);
    return status;
}
static ah_status call(void *ctx,const char *name,J *a,const ah_hooks *h,size_t cap,unsigned timeout,char **out) {
    return call_observed(ctx,name,a,h,cap,timeout,out,NULL);
}
#ifndef __APPLE__
ah_status ah_posix_preview_call(const ah_tool_service *service,const char *name,J *args,
    const ah_hooks *hooks,size_t cap,unsigned timeout,char **out,ah_process_preview observe,void *user) {
    if(!service || service->call!=call || !service->ctx || !name || !out ||
       (strcmp(name,"shell") && strcmp(name,"exec"))) return AH_INVALID_ARGUMENTS;
    process_preview preview={observe,user};
    return call_observed(service->ctx,name,args,hooks,cap,timeout,out,observe?&preview:NULL);
}
#endif
ah_status ah_linux_process_run(const ah_tool_service *service,const char *name,J *args,
    const ah_hooks *hooks,unsigned timeout,const ah_process_output_v1 *output,char **out)
{
    if(!out)return AH_INVALID_ARGUMENTS;
    *out=NULL;
    if(!service||service->call!=call||!service->ctx||!name||!args||!hooks||!hooks->now_ms||
       !timeout||!output||!output->output||(strcmp(name,"exec")&&strcmp(name,"shell")))
        return result(out,AH_INVALID_ARGUMENTS,"invalid supervised process request");
    tool_state process=*(tool_state *)service->ctx;
    process.process_output=output;
    return call(&process,name,args,hooks,64,timeout,out);
}
ah_status ah_posix_approved_process(const ah_tool_service *service,const char *operation,
    const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,
    ah_workspace_command_executor executor,void *user,char **out) {
    if(!out)return AH_INVALID_ARGUMENTS;
    *out=NULL;
    int id=find_tool(name);
    if(!service || service->call!=call || service->check!=check || service->schema!=schemas ||
       !service->ctx || (id!=EXEC && id!=SHELL) || !executor || !operation ||
       strlen(operation)!=64 || strspn(operation,"0123456789abcdef")!=64 ||
       !hooks || !hooks->now_ms || !timeout || !cap || cap>16*1024*1024)
        return result(out,AH_INVALID_ARGUMENTS,"invalid approved workspace process request");
    if(hooks->cancelled && hooks->cancelled(hooks->user))
        return result(out,AH_CANCELLED,"cancelled");
    int approval,effect;
    char why[256];
    ah_status admitted=check(service->ctx,name,args,&approval,&effect,why,sizeof why);
    if(admitted!=AH_DONE)return result(out,admitted,why);
    char *argv[66];
    J *normalized=process_argv(id,name,args,argv);
    const tool_state *state=service->ctx;
    ah_status status=executor(user,state->dir,operation,(const char *const *)argv,id==SHELL,
        hooks,cap,timeout,out);
    json_object_put(normalized);
    return status;
}
int ah_linux_tools(ah_tool_service *out,const char *workspace) {
    if(!out || !workspace) return -1;
    int dir=open(workspace,O_RDONLY|O_NOFOLLOW|O_DIRECTORY|O_CLOEXEC);
    if(dir<0) return -1;
    tool_state *s=malloc(sizeof(*s));
    if(!s) { close(dir); return -1; }
    const char *path="/usr/bin:/bin";
#ifdef __APPLE__
    const char *launch_path=getenv("PATH");
    if(launch_path && *launch_path) path=launch_path;
#endif
    size_t path_length=strlen(path);
    char *child_path=malloc(path_length+6);
    if(!child_path) {close(dir); free(s); return -1;}
    memcpy(child_path,"PATH=",5);
    memcpy(child_path+5,path,path_length+1);
    const char *launch_home=getenv("HOME");
    char *child_home=NULL;
    if(launch_home && *launch_home) {
        size_t home_length=strlen(launch_home);
        child_home=malloc(home_length+6);
        if(!child_home) { close(dir); free(child_path); free(s); return -1; }
        memcpy(child_home,"HOME=",5);
        memcpy(child_home+5,launch_home,home_length+1);
    }
    int registration=workspace_register(dir);
    if(registration<0){free(child_home);free(child_path);close(dir);free(s);return -1;}
    *s=(tool_state){.dir=dir,.enabled=(1u<<SHELL)-1,.child_path=child_path,
        .child_home=child_home,.registration=registration};
    *out=(ah_tool_service){s,schemas,check,call};
    return 0;
}
int ah_linux_tools_root_identity(const ah_tool_service *service,uint64_t *device,uint64_t *inode) {
    if(device)*device=0;
    if(inode)*inode=0;
    if(!service||!service->ctx||!device||!inode||service->schema!=schemas||service->check!=check||service->call!=call)return 0;
    const tool_state *s=service->ctx;struct stat st;
    if(fstat(s->dir,&st)||!S_ISDIR(st.st_mode))return 0;
    *device=(uint64_t)st.st_dev;*inode=(uint64_t)st.st_ino;return 1;
}
const char *ah_linux_tools_search_path(const ah_tool_service *service){
    if(!service||!service->ctx||service->schema!=schemas||service->check!=check||service->call!=call)return NULL;
    const tool_state *s=service->ctx;return s->child_path?s->child_path+5:NULL;
}
int ah_linux_tool_enable(ah_tool_service *service,const char *name,int enable) {
    int id=find_tool(name);
    if(!service || !service->ctx || id<0) return -1;
    tool_state *s=service->ctx;
    if(enable) s->enabled|=1u<<id; else s->enabled&=~(1u<<id);
    return 0;
}
void ah_linux_tools_close(ah_tool_service *out) {
    if(out && out->ctx) {
        tool_state *s=out->ctx;
        workspace_unregister(s->registration); close(s->dir); free(s->child_path); free(s->child_home); free(s); *out=(ah_tool_service){0};
    }
}

#include "persistent_shell_linux.inc"
