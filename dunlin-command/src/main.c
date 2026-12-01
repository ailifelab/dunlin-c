#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "dunlin/compact/runtime.h"
#include "dunlin/compact/session.h"
#include "input.h"
#include "policy.h"
#include "view.h"
#ifdef DUNLIN_CLI_DESKTOP_SDK
#include "desktop_providers.h"
#endif
#include "dunlin/terminal_display.h"
#include "../../dunlin-compact/platform/random.h"
#include "../../dunlin-compact/platform/clock.h"
#include <dirent.h>
#include <strings.h>
#include <json-c/json.h>
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <sys/stat.h>

static volatile sig_atomic_t interrupted;
static void interrupt(int signo) { (void)signo; interrupted=1; }
static int cancelled(void *unused) { (void)unused; return interrupted; }
typedef struct {
    int interactive,events,json,default_yes,reasoning_open;
    uint64_t deadline;
    struct json_object *grants;
    cli_tools tools;
    cli_view view;
    dunlin_runtime *runtime;
} terminal;
static void end_reasoning(terminal *t) {
    cli_view_clear(&t->view);
    if(t->reasoning_open) {fputc('\n',stderr);fflush(stderr);t->reasoning_open=0;}
}

static void print_json(struct json_object *o) {
    puts(json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN));
    fflush(stdout);
}
static int approve(void *ctx,const char *name,const char *args) {
    terminal *t=ctx;
    end_reasoning(t);
    if(!t->interactive || interrupted || !t->grants) return 0;
    struct json_object *grant=NULL;
    if(json_object_object_get_ex(t->grants,name,&grant) && json_object_get_boolean(grant)) return 1;
    cli_view_heading(&t->view,"需要审批");
    fprintf(stderr,"Approval required for tool %s with exactly these arguments?\n",name);
    /* Preserve readable UTF-8/JSON, escape terminal-control and bidi bytes. */
    if(t->view.enabled) fputs("  ",stderr);
    dc_terminal_display(stderr,args);
    fprintf(stderr,"\nAllow once? [%s] (y/n, a=allow ALL %s arguments for this chat process)\n",t->default_yes?"Yes/no":"yes/No",name);
    fputs("Type yes to allow once: ",stderr); fflush(stderr);
    struct pollfd fd={STDIN_FILENO,POLLIN,0};
    for(;;) {
        if(interrupted) return 0;
        int wait_ms=250;
        if(t->deadline) {
            uint64_t now=ah_os_now_ms(NULL);
            if(now>=t->deadline) return 0;
            if(t->deadline-now<(uint64_t)wait_ms)wait_ms=(int)(t->deadline-now);
        }
        int ready=poll(&fd,1,wait_ms);
        if(ready<0 || interrupted) return 0;
        if(ready>0)break;
    }
    char line[32];
    if(!fgets(line,sizeof(line),stdin)) return 0;
    if(!strchr(line,'\n')) {int c; while((c=getchar())!='\n' && c!=EOF) {}}
    line[strcspn(line,"\r\n")]=0;
    if(interrupted) return 0;
    if(!strcasecmp(line,"a") || !strcasecmp(line,"all") || !strcasecmp(line,"session")) {
        struct json_object *value=json_object_new_boolean(1);
        if(!value) {fputs("Cannot record chat grant. Denied.\n",stderr);return 0;}
        json_object_object_add(t->grants,name,value);
        if(!json_object_object_get_ex(t->grants,name,&grant) || !json_object_get_boolean(grant)) {
            fputs("Cannot record chat grant. Denied.\n",stderr);return 0;
        }
        fprintf(stderr,"Allowed %s for this chat process. /permissions reset revokes it.\n",name);
        return 1;
    }
    return !strcasecmp(line,"y") || !strcasecmp(line,"yes") || (!*line && t->default_yes);
}
static void observe(void *ctx,const char *type,const char *data,size_t n) {
    terminal *t=ctx;
    int kind=!strcmp(type,"reasoning.delta")?1:!strcmp(type,"reasoning.summary")?2:0;
    if(t->view.enabled) {
        if(kind && n && t->runtime && dunlin_show_reasoning(t->runtime)) cli_view_reason(&t->view,data,n);
        else if(!strcmp(type,"exec.progress") || !strcmp(type,"model.progress")) cli_view_wait(&t->view);
        return;
    }
    if(!t->json && kind && n && t->runtime && dunlin_show_reasoning(t->runtime)) {
        if(t->reasoning_open!=kind) {
            end_reasoning(t);
            fputs(kind==1?"[Reasoning] ":"[Reasoning summary] ",stderr);
            t->reasoning_open=kind;
        }
        /* Provider adapters emit complete UTF-8 strings, borrowed for n bytes. */
        dc_terminal_display_n(stderr,data,n);fflush(stderr);
    } else if(!kind) end_reasoning(t);
    if(!t->events) return;
    struct json_object *o=json_object_new_object();
    json_object_object_add(o,"event",json_object_new_string(type));
    json_object_object_add(o,"data",json_object_new_string_len(data,(int)n));
    print_json(o); json_object_put(o);
}
static const char help_text[]=
    "Dunlin Command\n"
    "Usage: dunlin [OPTIONS] COMMAND [PROMPT]\n"
    "Commands: help, version, init, validate, doctor, plugins, tools, models, sessions, run, chat, resume\n"
#ifdef DUNLIN_CLI_DESKTOP_SDK
    "Desktop SDK: dunlin --desktop-data DIR providers (offline, selected identity, public fields)\n"
    "             dunlin --desktop-data DIR catalog|status TASK_ID [OFFSET [LIMIT]]|cancel TASK_ID\n"
    "             dunlin --desktop-data DIR start PROVIDER MODEL REQUEST_ID PROMPT [PROJECT_ID]\n"
    "             dunlin --desktop-data DIR continue TASK_ID REQUEST_ID\n"
    "             dunlin --desktop-data DIR followup CHAT_ID REQUEST_ID PROMPT [ask|none]\n"
    "             dunlin --desktop-data DIR --terminal-approval start ... PROJECT_ID\n"
    "             dunlin --desktop-data DIR --terminal-approval followup ... ask\n"
    "             Add --ptc-only to terminal-approved project start or followup to expose only run_code.\n"
#ifdef __linux__
    "             Add --persistent-shell to terminal-approved start or followup to enable persistent Bash.\n"
#endif
    "             dunlin --desktop-data DIR review TASK_ID\n"
    "             dunlin --desktop-data DIR owner\n"
    "             dunlin --desktop-data DIR --local-knowledge owner\n"
    "             dunlin --desktop-data DIR --compat-assets DIR owner (restore the enabled DSH engine and plugins)\n"
    "Desktop start uses the native owner's saved model and approval UI. Reuse REQUEST_ID after an uncertain submission.\n"
#endif
#ifdef __APPLE__
    "Standalone macOS workspace commands: --workspace-guest TEMPLATE STATE\n"
#endif
    "Options: --config FILE, --session ID, --model ID, --image PNG, --require-tool NAME, --json, --events\n"
    "Permissions: --permissions request|agent|full-access (legacy read-only|strict accepted)\n"
    "             --approval-default yes|no (default no; noninteractive risky calls deny)\n"
    "Chat commands (local, no model request):\n"
    "  /help, /h, /?       Show this help\n"
    "  /pwd                Full configured tool workspace\n"
    "  /files              Actual workspace entries with full paths\n"
    "  /last               Last executed tool, actual arguments and result\n"
    "  /models             Configured model aliases (no credentials or URLs)\n"
    "  /model [ID]         Show or switch model at the idle prompt\n"
    "  /reasoning [on|off]  Show or hide provider-returned reasoning/summary\n"
    "  /effort [LEVEL]     default, none, low, medium, high, xhigh; supported models only\n"
    "  /permissions        Current native mode, grants and approval default\n"
    "  /permissions mode request|agent|full-access\n"
    "  /permissions reset  Revoke current chat grants\n"
    "  /permissions yes|no Set approval default for this chat\n"
    "  /tool NAME REQUEST  Require a tool for one turn\n"
    "  /q, /quit, /exit    Leave chat; Ctrl-D also exits\n"
    "Editing: arrows, Home/End, Ctrl-A/E, Ctrl-U (erase before cursor), Ctrl-W, Backspace/Delete.\n"
    "Approval: y/yes once, n/no deny, a/all allow this tool with ALL arguments for this chat process.\n"
    "          Enter chooses the capitalized Yes/no or yes/No default. Restart resets grants.\n"
    "Read-only automatic execution uses fixed system programs and literal arguments only.\n"
    "Code execution, writes and unrecognized commands require approval. /permissions reset revokes grants.\n"
    "Inline source via -c is not itself a saved script. Use /last, /pwd and /files for actual evidence.\n"
    "Each launch creates a new session unless --session ID is supplied; resume requires an ID.\n";
static int usage(void) {fputs(help_text,stderr);return 64;}
static int issue(int json,const char *text,int code) {
    if(json) {
        struct json_object *o=json_object_new_object();
        json_object_object_add(o,"status",json_object_new_string("error"));
        json_object_object_add(o,"text",json_object_new_string(text));
        print_json(o); json_object_put(o);
    } else fprintf(stderr,"%s\n",text);
    return code;
}
static void ack(const char *command,const char *value,int json) {
    if(!json) {puts(value);return;}
    struct json_object *o=json_object_new_object();
    json_object_object_add(o,command,json_object_new_string(value)); print_json(o); json_object_put(o);
}
static int fresh_id(char id[35]) {
    unsigned char random[16];
    if(!ah_os_random(random,sizeof(random))) return 0;
    id[0]='s'; for(unsigned i=0;i<sizeof(random);i++) snprintf(id+1+2*i,3,"%02x",random[i]);
    return 1;
}
static int turn(dunlin_runtime *r,const ah_hooks *hooks,const char *session,const char *input,int json,const ah_png *image) {
    terminal *t=hooks->user;
    unsigned timeout=dunlin_limits(r)->task_timeout_ms;
    t->deadline=timeout?ah_os_now_ms(NULL)+timeout:0;
    cli_tools_begin_turn(&t->tools,input);
    cli_view_clear(&t->view);t->view.started=0;t->view.last_draw=0;t->view.used=0;t->view.executing=0;
    t->view.partial[0]=t->view.latest[0]=0;
    cli_view_heading(&t->view,"助手");
    ah_result result=dunlin_turn_for_model(r,hooks,session,input,image,&t->tools.service);
    end_reasoning(t);
    const char *message=result.text?result.text:"";
    if(json) {
        struct json_object *o=json_object_new_object();
        json_object_object_add(o,"status",json_object_new_string(ah_status_name(result.status)));
        json_object_object_add(o,"session",json_object_new_string(session));
        json_object_object_add(o,"text",json_object_new_string(message));
        print_json(o); json_object_put(o);
    } else {
        FILE *dest=result.status==AH_DONE?stdout:stderr;
        if(result.status!=AH_DONE) fprintf(dest,"%s ",ah_status_name(result.status));
        cli_view_heading(&t->view,result.status==AH_DONE?"答复":"未完成");
        if(t->view.enabled && isatty(fileno(dest))) {
            const char *line=message;
            do {
                size_t size=strcspn(line,"\n");fputs("  ",dest);dc_terminal_display_n(dest,line,size);fputc('\n',dest);
                line+=size;
                if(!*line) break;
                line++;
            } while(*line);
        } else {dc_terminal_display(dest,message);fputc('\n',dest);}
    }
    free(result.text);
    return result.status;
}
/* Standalone commands belong to the interactive terminal. Preserve all other
 * input verbatim, including whitespace in ordinary conversation and scripts. */
static int chat_exit_requested(const char *line) {
    static const char *const names[]={"/q","/quit","/exit"};
    const char *word=line+strspn(line," \t\r");
    size_t len=strcspn(word," \t\r");
    if(word[len+strspn(word+len," \t\r")]) return 0;
    for(size_t i=0;i<sizeof names/sizeof *names;i++)
        if(strlen(names[i])==len && !strncmp(word,names[i],len)) return 1;
    return 0;
}
static void files(const char *workspace) {
    int fd=open(workspace,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    DIR *dir=fd>=0?fdopendir(fd):NULL;
    if(!dir) {if(fd>=0) close(fd);fputs("Cannot list the configured workspace.\n",stderr);return;}
    fprintf(stderr,"Workspace entries in %s\n",workspace);
    size_t count=0;
    struct dirent *entry;
    while((entry=readdir(dir))) {
        if(!strcmp(entry->d_name,".") || !strcmp(entry->d_name,"..")) continue;
        if(count++==100) {fputs("(first 100 entries shown)\n",stderr);break;}
        size_t size=strlen(workspace)+strlen(entry->d_name)+2;
        char *path=malloc(size);
        if(!path) break;
        snprintf(path,size,"%s/%s",workspace,entry->d_name);
        dc_terminal_display(stderr,path);
        fputc('\n',stderr);free(path);
    }
    if(!count) fputs("(empty)\n",stderr);
    closedir(dir);
}
static const char *command_value(const char *line,const char *command) {
    size_t n=strlen(command);
    if(strncmp(line,command,n) || (line[n] && line[n]!=' ' && line[n]!='\t')) return NULL;
    return line+n+strspn(line+n," \t");
}
static void show_model(dunlin_runtime *r) {
    fputs("Model: ",stderr);dc_terminal_display(stderr,dunlin_current_model(r));fputc('\n',stderr);
}
static void models(dunlin_runtime *r) {
    struct json_object *list=dunlin_models(r);
    if(!list) {fputs("Model inventory unavailable.\n",stderr);return;}
    size_t count=json_object_array_length(list);
    for(size_t i=0;i<count;i++) {
        struct json_object *entry=json_object_array_get_idx(list,i),*value;
        int active=json_object_object_get_ex(entry,"active",&value) && json_object_get_boolean(value);
        fputs(active?"* ":"  ",stderr);
        static const char *const fields[]={"id","model","protocol"};
        for(size_t j=0;j<sizeof fields/sizeof *fields;j++) {
            if(j) fputs("  ",stderr);
            if(json_object_object_get_ex(entry,fields[j],&value)) dc_terminal_display(stderr,json_object_get_string(value));
        }
        fputc('\n',stderr);
    }
    json_object_put(list);
}
static int local_command(dunlin_runtime *r,terminal *t,const char *line) {
    const char *value;
    if(!strcmp(line,"/help") || !strcmp(line,"/h") || !strcmp(line,"/?"))
        fputs(help_text,stderr);
    else if(!strcmp(line,"/pwd")) {dc_terminal_display(stderr,dunlin_workspace(r));fputc('\n',stderr);}
    else if(!strcmp(line,"/files")) files(dunlin_workspace(r));
    else if((value=command_value(line,"/models"))) {
        if(*value) fputs("Use /models\n",stderr); else models(r);
    } else if((value=command_value(line,"/model"))) {
        if(!*value || !strcmp(value,"status")) show_model(r);
        else {
            char error[180];
            if(!dunlin_select_model(r,value,error,sizeof error)) {dc_terminal_display(stderr,error);fputc('\n',stderr);}
            else {
                show_model(r);
                fputs("Each model uses its own history. First use starts fresh; switching back resumes that model.\n",stderr);
            }
        }
    } else if((value=command_value(line,"/reasoning"))) {
        if(*value && strcmp(value,"on") && strcmp(value,"off")) {
            fputs("Use /reasoning [on|off]\n",stderr);return 1;
        }
        if(*value && !dunlin_set_show_reasoning(r,!strcmp(value,"on"))) {
            fputs("Cannot change reasoning display while a turn is active.\n",stderr);return 1;
        }
        fprintf(stderr,"Reasoning display: %s (only provider-returned text or summaries)\n",
            dunlin_show_reasoning(r)?"on":"off");
    } else if((value=command_value(line,"/effort"))) {
        char error[180];
        if(*value && !dunlin_set_reasoning_effort(r,value,error,sizeof error)) {
            dc_terminal_display(stderr,error);fputc('\n',stderr);
        }
        fputs("Reasoning effort: ",stderr);dc_terminal_display(stderr,dunlin_reasoning_effort(r));fputc('\n',stderr);
    }
    else if(!strcmp(line,"/last")) {
        if(!t->tools.last_name) fputs("No tool has executed in this process.\n",stderr);
        else {
            fprintf(stderr,"Last executed tool: %s; status: %s\nWorkspace: %s\nActual arguments: ",
                t->tools.last_name,ah_status_name(t->tools.last_status),dunlin_workspace(r));
            dc_terminal_display(stderr,t->tools.last_args?t->tools.last_args:"unavailable");
            fputs("\nActual result: ",stderr);
            dc_terminal_display(stderr,t->tools.last_result?t->tools.last_result:"unavailable");
            fputs("\nUse /files to verify saved files; executing inline source does not imply a script was saved.\n",stderr);
        }
    } else if(!strncmp(line,"/permissions",12) && (!line[12] || line[12]==' ')) {
        const char *value=line+12;value+=strspn(value," ");
        if(!strncmp(value,"mode ",5)) {
            dunlin_permission_mode mode;
            if(!dunlin_permission_mode_parse(value+5,&mode)||!dunlin_set_permission_mode(r,mode)) {
                fputs("Use /permissions mode request|agent|full-access\n",stderr);return 1;
            }
        }
        else if(!strcmp(value,"reset")) {json_object_put(t->grants);t->grants=json_object_new_object();}
        else if(!strcmp(value,"yes")) t->default_yes=1;
        else if(!strcmp(value,"no")) t->default_yes=0;
        else if(*value) {fputs("Use /permissions [mode request|agent|full-access|reset|yes|no]\n",stderr);return 1;}
        fprintf(stderr,"Mode: %s; read-only shell policy: %s; approval [%s]; current process grants: %s\n",
            dunlin_permission_mode_name(dunlin_get_permission_mode(r)),t->tools.automatic?"automatic":"strict",t->default_yes?"Yes/no":"yes/No",
            json_object_to_json_string_ext(t->grants,JSON_C_TO_STRING_PLAIN));
    } else return 0;
    return 1;
}
static int chat(dunlin_runtime *r,const ah_hooks *hooks,const char *session,int json,const char *required) {
    size_t size=dunlin_limits(r)->max_message_bytes;
    char *line=malloc(size+1);
    if(!line) return AH_FAILED;
    int tty=isatty(STDIN_FILENO);
    cli_input editor={0};
    if(tty && !cli_input_open(&editor,&interrupted)) {free(line);return AH_FAILED;}
    if(tty) {
        fprintf(stderr,"Workspace: %s\n",dunlin_workspace(r));show_model(r);
        fputs("Type /help for commands, /q to leave.\n",stderr);
    }
    int code=0,ch;
    for(;;) {
        if(interrupted) {code=AH_CANCELLED;break;}
        size_t n=0;
        if(tty) {
            char *edited=NULL;
            int status=cli_input_read(&editor,size,&edited);
            if(status<=0) {
                free(edited);
                if(interrupted) {code=AH_CANCELLED;break;}
                if(!status) break;
                issue(json,status==-2?"invalid UTF-8 input. Please re-enter this line":
                    status==-3?"input exceeds byte limit or contains NUL":"terminal input failed",
                    status==-3?AH_BUDGET:AH_FAILED);
                continue;
            }
            n=strlen(edited);memcpy(line,edited,n+1);free(edited);
            ch='\n';
        } else {
            while((ch=getchar())!=EOF && ch!='\n') {
                if(n==size || !ch) {code=issue(json,"input exceeds byte limit or contains NUL",AH_BUDGET);goto done;}
                line[n++]=(char)ch;
            }
        }
        if(interrupted) {code=AH_CANCELLED;break;}
        if(!n && ch==EOF) break;
        if(!n) continue;
        line[n]=0;
        if(tty && !ah_utf8_text(line,n)) {
            issue(json,"invalid UTF-8 input. Please re-enter this line",AH_FAILED);
            continue;
        }
        const char *operator_line=line+strspn(line," \t");
        if(tty && chat_exit_requested(operator_line)) break;
        if(tty && local_command(r,hooks->user,operator_line)) continue;
        char *input=line;
        int scoped=tty && !strncmp(operator_line,"/tool",5) && (!operator_line[5] || operator_line[5]==' ' || operator_line[5]=='\t');
        if(scoped) {
            char *name=line+(operator_line-line)+5;
            name+=strspn(name," \t");
            char *end=name+strcspn(name," \t");
            if(*end) *end++=0;
            input=end+strspn(end," \t");
            if(!*input || (required && strcmp(name,required)) || !dunlin_require_tool(r,name)) {
                issue(json,"expected /tool ENABLED_NAME REQUEST within the current tool policy",64);
                continue;
            }
        }
        if(tty && operator_line[0]=='/' && !scoped) {
            issue(json,"unknown local command; use /help",64);
            continue;
        }
        code=turn(r,hooks,session,input,json,NULL);
        if(scoped && !required) dunlin_require_tool(r,NULL);
        if(code && !tty) break;
        /* The turn has reported its own outcome. A TTY stays open for fresh input. */
        code=0;
    }
done:
    if(tty) cli_input_close(&editor);
    free(line); return code;
}
static int inventory(dunlin_runtime *r,const char *cmd,int json) {
    ak_scope *scope=dunlin_scope(r);
    struct json_object *v=NULL;
    if(!strcmp(cmd,"sessions")) v=dunlin_conversations(r);
    else if(!strcmp(cmd,"tools")) {
        const ah_tool_service *tools=ak_get(scope,"tools",1);
        if(tools) v=tools->schema(tools->ctx);
    } else if(!strcmp(cmd,"plugins")) v=dunlin_plugins(r);
    else if(!strcmp(cmd,"models")) v=dunlin_models(r);
    else {
        const dunlin_model_v1 *model=ak_get(scope,"model",1);
        v=json_object_new_object();
        json_object_object_add(v,"version",json_object_new_string(DUNLIN_VERSION));
        json_object_object_add(v,"curl",json_object_new_string(curl_version()));
        json_object_object_add(v,"plugins",dunlin_plugins(r));
        json_object_object_add(v,"model_configured",json_object_new_boolean(model!=NULL));
        json_object_object_add(v,"key_available",json_object_new_boolean(model &&
            (!model->config.key_env || (getenv(model->config.key_env) && *getenv(model->config.key_env)))));
        json_object_object_add(v,"network_probed",json_object_new_boolean(0));
    }
    if(!v) return issue(json,"requested service unavailable",AH_FAILED);
    print_json(v); json_object_put(v); return 0;
}
static unsigned char *read_image(const char *path,size_t cap,ah_png *image) {
    int fd=open(path,O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW);
    if(fd<0) return NULL;
    struct stat st;
    unsigned char *data=NULL;
    if(!fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_size>0 && (uintmax_t)st.st_size<=cap && st.st_size<=1024*1024) {
        size_t n=(size_t)st.st_size,used=0;
        data=malloc(n);
        while(data && used<n) {
            ssize_t got=read(fd,data+used,n-used);
            if(got<0 && errno==EINTR) continue;
            if(got<=0) {free(data); data=NULL; break;}
            used+=(size_t)got;
        }
        if(data) *image=(ah_png){data,n};
    }
    close(fd);
    return data;
}
int main(int argc,char **argv) {
#ifdef DUNLIN_CLI_DESKTOP_SDK
    const char *desktop_root=NULL;
    const char *compat_assets=NULL;
    int terminal_approval=0,persistent_shell=0,ptc_only=0,local_knowledge=0;
#endif
#ifdef __APPLE__
    const char *guest_template=NULL,*guest_state=NULL;
#endif
    const char *cfg="dunlin.json",*session=NULL,*image_path=NULL,*required=NULL,*model=NULL;
    int i=1,json=0,automatic=1;
    dunlin_permission_mode permission_mode=DUNLIN_PERMISSION_REQUEST;
    terminal t={0};
    for(;i<argc && (!strncmp(argv[i],"--",2) || !strcmp(argv[i],"-h"));i++) {
        if(!strcmp(argv[i],"--config") && i+1<argc) cfg=argv[++i];
#ifdef DUNLIN_CLI_DESKTOP_SDK
        else if(!strcmp(argv[i],"--desktop-data") && i+1<argc && !desktop_root) desktop_root=argv[++i];
        else if(!strcmp(argv[i],"--terminal-approval")&&!terminal_approval) terminal_approval=1;
        else if(!strcmp(argv[i],"--ptc-only")&&!ptc_only) ptc_only=1;
        else if(!strcmp(argv[i],"--local-knowledge")&&!local_knowledge) local_knowledge=1;
        else if(!strcmp(argv[i],"--compat-assets")&&i+1<argc&&!compat_assets) compat_assets=argv[++i];
#ifdef __linux__
        else if(!strcmp(argv[i],"--persistent-shell")&&!persistent_shell) persistent_shell=1;
#endif
#endif
#ifdef __APPLE__
        else if(!strcmp(argv[i],"--workspace-guest") && i+2<argc && !guest_template) {
            guest_template=argv[++i];
            guest_state=argv[++i];
        }
#endif
        else if(!strcmp(argv[i],"--require-tool") && i+1<argc) required=argv[++i];
        else if(!strcmp(argv[i],"--image") && i+1<argc) image_path=argv[++i];
        else if(!strcmp(argv[i],"--permissions") && i+1<argc) {
            const char *mode=argv[++i];
            if(!strcmp(mode,"strict")){automatic=0;permission_mode=DUNLIN_PERMISSION_REQUEST;}
            else if(!strcmp(mode,"read-only")){automatic=1;permission_mode=DUNLIN_PERMISSION_REQUEST;}
            else if(!dunlin_permission_mode_parse(mode,&permission_mode))return usage();
        }
        else if(!strcmp(argv[i],"--approval-default") && i+1<argc) {
            const char *value=argv[++i];
            if(strcasecmp(value,"yes") && strcasecmp(value,"no")) return usage();
            t.default_yes=!strcasecmp(value,"yes");
        }
        else if(!strcmp(argv[i],"--session") && i+1<argc) session=argv[++i];
        else if(!strcmp(argv[i],"--model") && i+1<argc) model=argv[++i];
        else if(!strcmp(argv[i],"--json")) json=1;
        else if(!strcmp(argv[i],"--events")) {t.events=1;json=1;}
        else if(!strcmp(argv[i],"--version")) {ack("version",DUNLIN_VERSION,json);return 0;}
        else if(!strcmp(argv[i],"--help") || !strcmp(argv[i],"-h")) {ack("help",help_text,json);return 0;}
        else return usage();
    }
    if(i>=argc) return usage();
    const char *cmd=argv[i++];
#ifdef __APPLE__
    if(guest_template && (guest_template[0]!='/' || guest_state[0]!='/' ||
        (strcmp(cmd,"run") && strcmp(cmd,"resume") && strcmp(cmd,"chat"))))return usage();
#endif
#ifdef DUNLIN_CLI_DESKTOP_SDK
    if(terminal_approval&&!desktop_root)return usage();
    if(persistent_shell&&(!desktop_root||!terminal_approval))return usage();
    if(ptc_only&&(!desktop_root||!terminal_approval||persistent_shell))return usage();
    if(compat_assets&&(!desktop_root||compat_assets[0]!='/'||strcmp(cmd,"owner")))return usage();
    if(local_knowledge&&(!desktop_root||strcmp(cmd,"owner")))return usage();
    if(!strcmp(cmd,"providers")||desktop_root){
        if(!desktop_root||desktop_root[0]!='/'||
           strcmp(cfg,"dunlin.json")||session||model||required||image_path||t.events||t.default_yes||
           !automatic||permission_mode!=DUNLIN_PERMISSION_REQUEST) return usage();
        if(terminal_approval&&strcmp(cmd,"start")&&strcmp(cmd,"followup"))return usage();
        if(!strcmp(cmd,"owner"))return i==argc&&!json?cli_desktop_owner(desktop_root,compat_assets,local_knowledge):usage();
        if(!strcmp(cmd,"review"))
            return argc-i==1&&!json?cli_desktop_review(desktop_root,argv[i]):usage();
        if(!strcmp(cmd,"providers")){
            if(i!=argc)return usage();
            struct json_object *providers=cli_desktop_providers(desktop_root);
            if(!providers) return issue(json,"desktop provider inventory unavailable or identity changed",64);
            print_json(providers);json_object_put(providers);return 0;
        }
        int arguments=argc-i;
        struct json_object *params=json_object_new_object();
        if(!strcmp(cmd,"catalog")&&arguments==0){}
        else if((!strcmp(cmd,"status")&&arguments>=1&&arguments<=3)||
                (!strcmp(cmd,"cancel")&&arguments==1)){
            json_object_object_add(params,"task_id",json_object_new_string(argv[i]));
            const char *keys[]={"offset","limit"};
            for(int index=1;index<arguments;index++){
                const char *number=argv[i+index];
                if(!*number||strlen(number)>18||strspn(number,"0123456789")!=strlen(number)){
                    json_object_put(params);return usage();
                }
                json_object_object_add(params,keys[index-1],json_object_new_int64((int64_t)strtoull(number,NULL,10)));
            }
        }
        else if(!strcmp(cmd,"followup")&&(arguments==3||arguments==4)){
            const char *keys[]={"chat_id","request_id","prompt","tools"};
            for(int index=0;index<arguments;index++)json_object_object_add(params,keys[index],json_object_new_string(argv[i+index]));
        }
        else if(!strcmp(cmd,"continue")&&arguments==2){
            json_object_object_add(params,"task_id",json_object_new_string(argv[i]));
            json_object_object_add(params,"request_id",json_object_new_string(argv[i+1]));
        }
        else if(!strcmp(cmd,"start")&&(arguments==4||arguments==5)){
            const char *keys[]={"provider","model","request_id","prompt","project_id"};
            for(int index=0;index<arguments;index++)
                json_object_object_add(params,keys[index],json_object_new_string(argv[i+index]));
            json_object_object_add(params,"tools",json_object_new_string(arguments==5?"ask":"none"));
        }else{json_object_put(params);return usage();}
        if(terminal_approval){
            const char *tools=json_object_get_string(json_object_object_get(params,"tools"));
            if(!tools||strcmp(tools,"ask")){json_object_put(params);return usage();}
            json_object_object_add(params,"approval",json_object_new_string("terminal"));
        }
        if(persistent_shell)json_object_object_add(params,"persistent_shell",json_object_new_boolean(1));
        if(ptc_only)json_object_object_add(params,"ptc_only",json_object_new_boolean(1));
        struct json_object *result=cli_desktop_command(desktop_root,cmd,params);
        json_object_put(params);
        if(!result)return issue(json,"native desktop owner unavailable or submission unconfirmed; reuse the request ID to query or resubmit",69);
        struct json_object *ok=NULL;
        json_object_object_get_ex(result,"ok",&ok);
        int code=json_object_get_boolean(ok)?0:1;
        print_json(result);json_object_put(result);return code;
    }
#endif
    int run=!strcmp(cmd,"run"), resume=!strcmp(cmd,"resume"), interact=!strcmp(cmd,"chat");
    int args=argc-i;
    if(required && !run && !resume && !interact) return usage();
    if(image_path && ((!run && !resume) || args!=1)) return usage();
    if((run && args!=1) || (resume && (!session || args>1)) || (!run && !resume && args!=0)) return usage();
    char error[180],id[35];
    if(session && (!*session || strlen(session)>64 || session[strspn(session,
       "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")]))
        return issue(json,"invalid session id",64);
    if(!strcmp(cmd,"help")) {if(args) return usage();ack("help",help_text,json);return 0;}
    if(!strcmp(cmd,"version")) {ack("version",DUNLIN_VERSION,json);return 0;}
    if(!strcmp(cmd,"init")) {
        if(!dunlin_init_config(cfg,error,sizeof(error))) return issue(json,error,64);
        ack("config",cfg,json);return 0;
    }
    if(!run && !resume && !interact && strcmp(cmd,"validate") && strcmp(cmd,"doctor") &&
        strcmp(cmd,"sessions") && strcmp(cmd,"tools") && strcmp(cmd,"plugins") && strcmp(cmd,"models")) return usage();
    struct sigaction sa={0};
    sa.sa_handler=interrupt; sigemptyset(&sa.sa_mask); sigaction(SIGINT,&sa,NULL);
    t.interactive=(interact || resume) && isatty(STDIN_FILENO) && isatty(STDERR_FILENO);
    setvbuf(stdin,NULL,_IONBF,0);
    ah_hooks hooks={.cancelled=cancelled,.approve=approve,.event=observe,.user=&t};
    dunlin_runtime *r=dunlin_open(cfg,&hooks,error,sizeof(error));
    if(!r) return issue(json,error,64);
    if(!dunlin_set_permission_mode(r,permission_mode)){dunlin_close(r);return issue(json,"cannot set permission mode",64);}
    t.runtime=r;t.json=json;
    cli_view_init(&t.view,t.interactive && !json && !t.events);
    if(model && !dunlin_select_model(r,model,error,sizeof error)) {dunlin_close(r);return issue(json,error,64);}
    if(required && !dunlin_require_tool(r,required)) {dunlin_close(r); return issue(json,"required tool unavailable",64);}
    int rc=0;
#ifdef __APPLE__
    workspace_guest_host_store guest;
    ah_approved_effects_v1 guest_effects;
    if(guest_template && !workspace_guest_host_store_open(&guest,guest_state,guest_template,dunlin_workspace(r))) {
        dunlin_close(r);
        return issue(json,"macOS guest requires private state and an installed template on one volume, both disjoint from the workspace",64);
    }
#endif
    if(run || resume || interact) {
        t.grants=json_object_new_object();
        const ah_tool_service *base=ak_get(dunlin_scope(r),"tools",1);
        if(!t.grants || !cli_tools_open(&t.tools,base,dunlin_workspace(r),automatic)) {
#ifdef __APPLE__
            if(guest_template)workspace_guest_host_store_close(&guest);
#endif
            json_object_put(t.grants);dunlin_close(r);return issue(json,"cannot initialize CLI tool adapter",AH_FAILED);
        }

        t.tools.activity=cli_view_activity;t.tools.activity_user=&t.view;
        if(t.tools.native_commands)dunlin_set_parallel_tools(r,&t.tools.parallel);
#ifdef __APPLE__
        if(guest_template) {
            guest_effects=cli_tools_guest_effects(&t.tools,&guest);
            if(!dunlin_set_approved_effects(r,&guest_effects)) {
                cli_tools_close(&t.tools);json_object_put(t.grants);dunlin_close(r);
                workspace_guest_host_store_close(&guest);
                return issue(json,"cannot attach the approved guest execution adapter",AH_FAILED);
            }
        }
#endif
        if(!session && fresh_id(id)) session=id;
        if(!session) rc=issue(json,"cannot create session id",AH_FAILED);
        else {
            if(!json) fprintf(stderr,"session %s\n",session);
            ah_png image={0};
            unsigned char *bytes=NULL;
            if(image_path) bytes=read_image(image_path,dunlin_limits(r)->max_message_bytes,&image);
            if(image_path && !bytes) rc=issue(json,"cannot read PNG within configured byte limit",AH_FAILED);
            else rc=interact?chat(r,&hooks,session,json,required):turn(r,&hooks,session,args?argv[i]:NULL,json,bytes?&image:NULL);
            free(bytes);
        }
    } else if(!strcmp(cmd,"validate")) ack("status","valid",json);
    else rc=inventory(r,cmd,json);
    if(run || resume || interact) {cli_tools_close(&t.tools);json_object_put(t.grants);}
    dunlin_close(r);
#ifdef __APPLE__
    if(guest_template)workspace_guest_host_store_close(&guest);
#endif
    return rc;
}
