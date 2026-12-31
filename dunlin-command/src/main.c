#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "language.h"
#include "dunlin/compact/runtime.h"
#include "dunlin/compact/session.h"
#include "input.h"
#include "policy.h"
#include "view.h"
#ifdef DUNLIN_CLI_DESKTOP_SDK
#include "desktop_providers.h"
#include "../../modules/native_task_service/turn.h"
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
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <sys/stat.h>

#ifdef DUNLIN_CLI_LANGUAGES
#include "language_macos.inc"
#endif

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
    cli_view_heading(&t->view,CLI_UI(label_478847e6));
    fprintf(stderr,CLI_UI(label_approval_required_for_tool_ffe3b907),name);
    /* Preserve readable UTF-8/JSON, escape terminal-control and bidi bytes. */
    if(t->view.enabled) fputs("  ",stderr);
    dc_terminal_display(stderr,args);
    fprintf(stderr,CLI_UI(label_allow_once_allow_arguments_4cf1c8d5),t->default_yes?"Yes/no":"yes/No",name);
    fputs(CLI_UI(label_type_yes_allow_once_3997a780),stderr); fflush(stderr);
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
        if(!value) {fputs(CLI_UI(label_cannot_record_chat_grant_6ea63ffb),stderr);return 0;}
        json_object_object_add(t->grants,name,value);
        if(!json_object_object_get_ex(t->grants,name,&grant) || !json_object_get_boolean(grant)) {
            fputs(CLI_UI(label_cannot_record_chat_grant_6ea63ffb),stderr);return 0;
        }
        fprintf(stderr,CLI_UI(label_allowed_for_this_chat_69c10581),name);
        return 1;
    }
    return !strcasecmp(line,"y") || !strcasecmp(line,"yes") || (!*line && t->default_yes);
}
static void observe(void *ctx,const char *type,const char *data,size_t n) {
    terminal *t=ctx;
#ifdef __APPLE__
    /* Retain the failed-call event only after the pair has been committed. */
    if(t->tools.executor_missing && !strcmp(type,"tool.finalized")) {
        t->tools.executor_missing=0;
        observe(ctx,"tool.execution_failed",data,n);
    }
#endif
    int kind=!strcmp(type,"reasoning.delta")?1:!strcmp(type,"reasoning.summary")?2:0;
    if(t->view.enabled) {
        if(kind && n && t->runtime && dunlin_show_reasoning(t->runtime)) cli_view_reason(&t->view,data,n);
        else if(!strcmp(type,"turn.start") || !strcmp(type,"exec.progress") ||
                !strcmp(type,"model.progress")) cli_view_wait(&t->view);
        return;
    }
    if(!t->json && kind && n && t->runtime && dunlin_show_reasoning(t->runtime)) {
        if(t->reasoning_open!=kind) {
            end_reasoning(t);
            fputs(kind==1?CLI_UI(label_reasoning_ca54ef0c):CLI_UI(label_reasoning_summary_100ac95e),stderr);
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
static const char command_help[]=
    CLI_ORIGINAL_help_dunlin_command_6871623e
    CLI_ORIGINAL_help_usage_dunlin_fa21ee20
    CLI_ORIGINAL_help_commands_help_version_init_78bd4e07
    CLI_ORIGINAL_help_session_history_read_committed_ed92f9d2
    CLI_ORIGINAL_help_session_owner_separate_compact_b2246d7d
    CLI_ORIGINAL_help_stdin_run_resume_read_fc8903ff
#ifdef DUNLIN_CLI_DESKTOP_SDK
    CLI_ORIGINAL_help_desktop_dunlin_desktop_data_41a35daf
    CLI_ORIGINAL_help_providers_public_inventory_one_15e3a75e
    CLI_ORIGINAL_help_models_projects_sessions_pages_79b5b050
    CLI_ORIGINAL_help_model_model_show_public_7d4870d8
    CLI_ORIGINAL_help_session_project_show_one_a8a29673
    CLI_ORIGINAL_help_with_identity_draft_read_56c80b92
    CLI_ORIGINAL_help_with_identity_and_writer_8bab0532
    CLI_ORIGINAL_help_with_identity_and_writer_654fbb8b
    CLI_ORIGINAL_help_permissions_progress_saved_chat_32c57d1a
    CLI_ORIGINAL_help_messages_user_and_assistant_54b9926d
    CLI_ORIGINAL_help_actions_tool_stages_and_18b3f5a2
    CLI_ORIGINAL_help_receipts_grants_file_effects_c7c48526
    CLI_ORIGINAL_help_goal_saved_goal_phase_2db546ae
    CLI_ORIGINAL_help_with_identity_goal_detail_a7163ca4
    CLI_ORIGINAL_help_goal_changes_need_idle_8b132e1e
    CLI_ORIGINAL_help_stdin_goal_create_025fcb3f
    CLI_ORIGINAL_help_revision_stdin_goal_edit_1f36dea3
    CLI_ORIGINAL_help_revision_goal_limit_d761b9be
    CLI_ORIGINAL_help_revision_goal_pause_goal_b87d02a6
    CLI_ORIGINAL_help_schedules_active_reminders_earlie_a7aff04a
    CLI_ORIGINAL_help_with_identity_revision_and_29ce604f
    CLI_ORIGINAL_help_provider_add_auth_none_36e93203
#ifdef __APPLE__
    CLI_ORIGINAL_help_discover_model_fetch_inventory_47d3c958
#endif
    CLI_ORIGINAL_help_discover_fetch_model_and_682e0bdc
    CLI_ORIGINAL_help_model_add_model_edit_c9cd7091
    CLI_ORIGINAL_help_model_add_batch_99f6de28
    CLI_ORIGINAL_help_add_explicit_choices_one_da5c5b89
    CLI_ORIGINAL_help_switch_model_interactive_92d4af35
    CLI_ORIGINAL_help_project_rename_session_add_f2e395fd
    CLI_ORIGINAL_help_with_identity_and_the_aa663e53
    CLI_ORIGINAL_help_project_add_session_add_e5f9c604
    CLI_ORIGINAL_help_session_rename_session_archive_86f20af7
    CLI_ORIGINAL_help_session_pin_session_unpin_f5cbafdd
    CLI_ORIGINAL_help_with_identity_permissions_interac_428d703e
    CLI_ORIGINAL_help_use_request_agent_full_e2417280
    CLI_ORIGINAL_help_add_stdin_before_start_ed216039
    CLI_ORIGINAL_help_catalog_providers_models_projects_5cc03ccf
    CLI_ORIGINAL_help_status_cancel_6d241378
    CLI_ORIGINAL_help_wait_read_state_until_d927dd6c
    CLI_ORIGINAL_help_start_d1fea7fa
    CLI_ORIGINAL_help_continue_cbcbd885
    CLI_ORIGINAL_help_followup_ask_none_321c8a46
    CLI_ORIGINAL_help_terminal_approval_start_66f3d296
    CLI_ORIGINAL_help_terminal_approval_followup_ask_f697c58b
    CLI_ORIGINAL_help_identity_chat_permissions_followu_869d1f66
    CLI_ORIGINAL_help_use_saved_chat_policy_7d23e728
    CLI_ORIGINAL_help_add_ptc_only_terminal_7a154620
#if defined(__APPLE__) || defined(__linux__)
    CLI_ORIGINAL_help_add_persistent_shell_terminal_2653054a
#endif
#endif
    ;
/* 保持原帮助顺序，避免 C11 的单个字符串超过 4095 字节。 */
static const char command_options[]=
#ifdef DUNLIN_CLI_DESKTOP_SDK
    CLI_ORIGINAL_help_review_7676cb82
    CLI_ORIGINAL_help_owner_3c6f13e1
    CLI_ORIGINAL_help_local_knowledge_owner_d884f958
    CLI_ORIGINAL_help_compat_assets_owner_restore_760a7669
    CLI_ORIGINAL_help_desktop_start_uses_the_8946e0cc
#endif
    CLI_ORIGINAL_help_options_config_session_model_39a8a0e1;
/* 分开存放，避免桌面版帮助超过 C11 单个字符串的可移植长度。 */
static const char chat_help[]=
#ifdef DUNLIN_CLI_LANGUAGES
    CLI_ORIGINAL_help_language_use_system_hans_d833472d
#endif
#ifdef DUNLIN_CLI_DESKTOP_SDK
    CLI_ORIGINAL_help_desktop_chat_desktop_data_ca1de423
    CLI_ORIGINAL_help_identity_chat_talk_desktop_2e65ae1a
    CLI_ORIGINAL_help_uses_running_copilot_command_7695466f
    CLI_ORIGINAL_help_add_terminal_approval_review_1ba0a7b3
    CLI_ORIGINAL_help_one_turn_only_requires_067c9b6c
    CLI_ORIGINAL_help_reference_select_one_previewed_0d36b09d
#ifdef __APPLE__
    CLI_ORIGINAL_help_reinclude_use_history_sources_79dbda4c
    CLI_ORIGINAL_help_digest_alone_must_unique_55391b4e
#else
    CLI_ORIGINAL_help_reinclude_select_original_text_2adf1c5d
#endif
    CLI_ORIGINAL_help_project_inbox_run_queued_6707f1fa
    CLI_ORIGINAL_help_desktop_delivery_online_owner_85a1650c
    CLI_ORIGINAL_help_attachment_send_ask_none_79c9a7ea
    CLI_ORIGINAL_help_queue_send_ask_none_f2dc0577
    CLI_ORIGINAL_help_request_look_submitted_task_be04ecca
    CLI_ORIGINAL_help_confirm_images_binary_files_749510fb
#endif
    CLI_ORIGINAL_help_permissions_permissions_request_a_2f2ea24f
    CLI_ORIGINAL_help_approval_default_yes_default_f9c2453d
    CLI_ORIGINAL_help_chat_commands_local_model_0fd0ee36
    CLI_ORIGINAL_help_help_show_this_help_31b2a6e2
    CLI_ORIGINAL_help_pwd_full_configured_tool_8a71c7e9
    CLI_ORIGINAL_help_files_actual_workspace_entries_2de5eef1
    CLI_ORIGINAL_help_last_last_executed_tool_221e680f
    CLI_ORIGINAL_help_models_configured_model_aliases_b0709cd5
    CLI_ORIGINAL_help_model_show_switch_model_1948b684
    CLI_ORIGINAL_help_reasoning_off_show_hide_d08a9116
    CLI_ORIGINAL_help_effort_default_none_low_184c900b
    CLI_ORIGINAL_help_permissions_current_native_mode_ab582e9d
    CLI_ORIGINAL_help_permissions_mode_request_agent_ac8f07bf
    CLI_ORIGINAL_help_permissions_reset_revoke_current_e9c83e69
    CLI_ORIGINAL_help_permissions_yes_set_approval_c9d70a7e
    CLI_ORIGINAL_help_tool_require_tool_for_255371cb
    CLI_ORIGINAL_help_quit_exit_leave_chat_81021964
    CLI_ORIGINAL_help_editing_arrows_home_end_6c475e50
    CLI_ORIGINAL_help_approval_yes_once_deny_79e73cdb
    CLI_ORIGINAL_help_enter_chooses_the_capitalized_8dfba5eb
    CLI_ORIGINAL_help_read_only_automatic_execution_c2e4a08e
    CLI_ORIGINAL_help_request_mode_asks_before_05404e2e
    CLI_ORIGINAL_help_full_access_skips_normal_83f82357
    CLI_ORIGINAL_help_inline_source_via_not_d58bac61
    CLI_ORIGINAL_help_each_launch_creates_new_d2084ae3;
static void usage_part(const char *s){
#ifdef __APPLE__
#ifdef DUNLIN_CLI_LANGUAGES
    char *translated=cli_language_help(s);
    cli_view_help(stderr,translated?translated:s);
    free(translated);
#else
    cli_view_help(stderr,s);
#endif
#else
    fputs(s,stderr);
#endif
}
static void show_usage(void){
    usage_part(command_help);
    usage_part(command_options);
#ifdef DUNLIN_CLI_DESKTOP_SDK
    for(const cli_desktop_group *g=cli_desktop_groups();g->help;g++)usage_part(g->help());
#endif
    usage_part(chat_help);
}
static int usage(void) {show_usage();return 64;}
static int issue(int json,const char *text,int code) {
    if(json) {
        struct json_object *o=json_object_new_object();
        json_object_object_add(o,"status",json_object_new_string("error"));
        json_object_object_add(o,"text",json_object_new_string(text));
        print_json(o); json_object_put(o);
    } else {
#ifdef DUNLIN_CLI_LANGUAGES
        text=cli_language_message(text);
#endif
        fprintf(stderr,"%s\n",text);
    }
    return code;
}
static void ack(const char *command,const char *value,int json) {
    if(!json) {puts(value);return;}
    struct json_object *o=json_object_new_object();
    json_object_object_add(o,command,json_object_new_string(value)); print_json(o); json_object_put(o);
}
static int show_help(int json){
    size_t size=sizeof command_help+sizeof command_options+sizeof chat_help-2;
#ifdef DUNLIN_CLI_DESKTOP_SDK
    for(const cli_desktop_group *g=cli_desktop_groups();g->help;g++)size+=strlen(g->help());
#endif
    char *text=malloc(size);
    if(!text)return issue(json,CLI_ORIGINAL_notice_cannot_allocate_command_help_9eacd515,1);
    memcpy(text,command_help,sizeof command_help-1);
    char *next=text+sizeof command_help-1;
    memcpy(next,command_options,sizeof command_options-1);
    next+=sizeof command_options-1;
#ifdef DUNLIN_CLI_DESKTOP_SDK
    for(const cli_desktop_group *g=cli_desktop_groups();g->help;g++){
        const char *part=g->help();
        size_t len=strlen(part);
        memcpy(next,part,len);next+=len;
    }
#endif
    memcpy(next,chat_help,sizeof chat_help);
#ifdef DUNLIN_CLI_LANGUAGES
    char *localized=cli_language_help(text);
    if (localized) {free(text);text=localized;}
#endif
#ifdef __APPLE__
    if(!json&&isatty(STDOUT_FILENO))cli_view_help(stdout,text);
    else
#endif
    ack("help",text,json);
    free(text);
    return 0;
}
/* 一次读取一条完整任务。额外一字节用于判定越界，禁止把截断的前缀送入模型。 */
static char *read_stdin_bounded(size_t limit,int allow_blank) {
    if(isatty(STDIN_FILENO) || !limit || limit==SIZE_MAX) return NULL;
    char *value=malloc(limit+1);
    if(!value) return NULL;
    size_t length=0;
    while(!interrupted && length<=limit) {
        ssize_t n=read(STDIN_FILENO,value+length,limit+1-length);
        if(n<0 && errno==EINTR) continue;
        if(n<0) {free(value);return NULL;}
        if(!n) break;
        length+=(size_t)n;
    }
    if(interrupted || length>limit || !ah_utf8_text(value,length)) {free(value);return NULL;}
    value[length]=0;
    if(!length||(!allow_blank&&!value[strspn(value," \t\r\n")])) {free(value);return NULL;}
    return value;
}
static char *read_stdin_text(size_t limit,int allow_blank){
    return limit<=1024*1024?read_stdin_bounded(limit,allow_blank):NULL;
}
static char *read_prompt(size_t limit){return read_stdin_text(limit,0);}
#ifdef DUNLIN_CLI_DESKTOP_SDK
/* 草稿可只含空行。空管道不视为主动清空，不能把读取失败当作空正文保存。 */
static char *read_draft_input(void){return read_stdin_text(65536,1);}
static char *read_goal_input(void){return read_stdin_text(16384,0);}
char *cli_desktop_input(size_t limit){return read_stdin_text(limit,0);}
#ifdef __APPLE__
/* 仅签名目录和离线归档使用较大传输上限。保留原始字节供摘要校验，解析及验签仍由目录服务负责。 */
char *cli_desktop_catalog_input(int archive){
    char *raw=read_stdin_bounded(archive?12u*1024*1024:4u*1024*1024,0);
    if(raw&&archive&&raw[strspn(raw," \t\r\n")]!='{'){
        free(raw);
        return NULL;
    }
    return raw;
}
#endif
#endif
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
#ifdef __APPLE__
    /* Only the model loop would otherwise retry a missing executor.
     * Direct policy clients receive the actual AH_DENIED tool status. */
    t->tools.fail_unconfigured_turn = 1;
#endif
    cli_view_clear(&t->view);t->view.started=0;t->view.last_draw=0;t->view.used=0;t->view.executing=0;
    t->view.partial[0]=t->view.latest[0]=0;
    cli_view_heading(&t->view,CLI_UI(label_e5ce5f6d));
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
        cli_view_heading(&t->view,result.status==AH_DONE?CLI_UI(label_28275eff):CLI_UI(label_6707de42));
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
    if(!dir) {if(fd>=0) close(fd);fputs(CLI_UI(label_cannot_list_the_configured_d95e3ed6),stderr);return;}
#ifdef __APPLE__
    cli_view_record(CLI_UI(label_workspace_entries_4d41ec5c),workspace);
#else
    fprintf(stderr,CLI_UI(label_workspace_entries_efb20469),workspace);
#endif
    size_t count=0;
    struct dirent *entry;
    while((entry=readdir(dir))) {
        if(!strcmp(entry->d_name,".") || !strcmp(entry->d_name,"..")) continue;
        if(count++==100) {fputs(CLI_UI(label_first_entries_shown_6e64b9be),stderr);break;}
        size_t size=strlen(workspace)+strlen(entry->d_name)+2;
        char *path=malloc(size);
        if(!path) break;
        snprintf(path,size,"%s/%s",workspace,entry->d_name);
        dc_terminal_display(stderr,path);
        fputc('\n',stderr);free(path);
    }
    if(!count) fputs(CLI_UI(label_empty_0d7fa107),stderr);
    closedir(dir);
}
static const char *command_value(const char *line,const char *command) {
    size_t n=strlen(command);
    if(strncmp(line,command,n) || (line[n] && line[n]!=' ' && line[n]!='\t')) return NULL;
    return line+n+strspn(line+n," \t");
}
static void show_model(dunlin_runtime *r) {
#ifdef __APPLE__
    cli_view_record(CLI_UI(label_model_33f4e531),dunlin_current_model(r));
#else
    fputs(CLI_UI(label_model_33f4e531),stderr);dc_terminal_display(stderr,dunlin_current_model(r));fputc('\n',stderr);
#endif
}
static void models(dunlin_runtime *r) {
    struct json_object *list=dunlin_models(r);
    if(!list) {fputs(CLI_UI(label_model_inventory_unavailable_3b427170),stderr);return;}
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
        show_usage();
    else if(!strcmp(line,"/pwd")) {dc_terminal_display(stderr,dunlin_workspace(r));fputc('\n',stderr);}
    else if(!strcmp(line,"/files")) files(dunlin_workspace(r));
    else if((value=command_value(line,"/models"))) {
        if(*value) fputs(CLI_UI(label_use_models_db4a54bf),stderr); else models(r);
    } else if((value=command_value(line,"/model"))) {
        if(!*value || !strcmp(value,"status")) show_model(r);
        else {
            char error[180];
            if(!dunlin_select_model(r,value,error,sizeof error)) {dc_terminal_display(stderr,error);fputc('\n',stderr);}
            else {
                show_model(r);
                fputs(CLI_UI(label_each_model_uses_its_1154c34e),stderr);
            }
        }
    } else if((value=command_value(line,"/reasoning"))) {
        if(*value && strcmp(value,"on") && strcmp(value,"off")) {
            fputs(CLI_UI(label_use_reasoning_off_8aec9ed7),stderr);return 1;
        }
        if(*value && !dunlin_set_show_reasoning(r,!strcmp(value,"on"))) {
            fputs(CLI_UI(label_cannot_change_reasoning_display_102ecf97),stderr);return 1;
        }
        fprintf(stderr,CLI_UI(label_reasoning_display_only_provider_f45dbac1),
            dunlin_show_reasoning(r)?"on":"off");
    } else if((value=command_value(line,"/effort"))) {
        char error[180];
        if(*value && !dunlin_set_reasoning_effort(r,value,error,sizeof error)) {
            dc_terminal_display(stderr,error);fputc('\n',stderr);
        }
        fputs(CLI_UI(label_reasoning_effort_ae67cec4),stderr);dc_terminal_display(stderr,dunlin_reasoning_effort(r));fputc('\n',stderr);
    }
    else if(!strcmp(line,"/last")) {
        if(!t->tools.last_name) fputs(CLI_UI(label_tool_has_executed_this_b3216587),stderr);
        else {
            fprintf(stderr,CLI_UI(label_last_executed_tool_status_059627e7),
                t->tools.last_name,ah_status_name(t->tools.last_status),dunlin_workspace(r));
            dc_terminal_display(stderr,t->tools.last_args?t->tools.last_args:"unavailable");
            fputs(CLI_UI(label_actual_result_f28a13bd),stderr);
            dc_terminal_display(stderr,t->tools.last_result?t->tools.last_result:"unavailable");
            fputs(CLI_UI(label_use_files_verify_saved_6c0bcc7f),stderr);
        }
    } else if(!strncmp(line,"/permissions",12) && (!line[12] || line[12]==' ')) {
        const char *value=line+12;value+=strspn(value," ");
        if(!strncmp(value,"mode ",5)) {
            dunlin_permission_mode mode;
            if(!dunlin_permission_mode_parse(value+5,&mode)||!dunlin_set_permission_mode(r,mode)) {
                fputs(CLI_UI(label_use_permissions_mode_request_4515db87),stderr);return 1;
            }
        }
        else if(!strcmp(value,"reset")) {json_object_put(t->grants);t->grants=json_object_new_object();}
        else if(!strcmp(value,"yes")) t->default_yes=1;
        else if(!strcmp(value,"no")) t->default_yes=0;
        else if(*value) {fputs(CLI_UI(label_use_permissions_mode_request_f922abec),stderr);return 1;}
        fprintf(stderr,CLI_UI(label_mode_read_only_shell_9b24ff4d),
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
#ifdef __APPLE__
        cli_view_record(CLI_UI(label_workspace_68256a37),dunlin_workspace(r));
        show_model(r);
        cli_view_help(stderr,CLI_UI(label_type_help_for_commands_390df1eb));
#else
        fprintf(stderr,CLI_UI(label_workspace_73baa7f9),dunlin_workspace(r));show_model(r);
        fputs(CLI_UI(label_type_help_for_commands_390df1eb),stderr);
#endif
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
                issue(json,status==-2?CLI_ORIGINAL_notice_invalid_input_please_enter_f7bac5f8:
                    status==-3?CLI_ORIGINAL_notice_input_exceeds_byte_limit_d2a778fc:CLI_ORIGINAL_notice_terminal_input_failed_a7dbede2,
                    status==-3?AH_BUDGET:AH_FAILED);
                continue;
            }
            n=strlen(edited);memcpy(line,edited,n+1);free(edited);
            ch='\n';
        } else {
            while((ch=getchar())!=EOF && ch!='\n') {
                if(n==size || !ch) {code=issue(json,CLI_ORIGINAL_notice_input_exceeds_byte_limit_d2a778fc,AH_BUDGET);goto done;}
                line[n++]=(char)ch;
            }
        }
        if(interrupted) {code=AH_CANCELLED;break;}
        if(!n && ch==EOF) break;
        if(!n) continue;
        line[n]=0;
        if(tty && !ah_utf8_text(line,n)) {
            issue(json,CLI_ORIGINAL_notice_invalid_input_please_enter_f7bac5f8,AH_FAILED);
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
                issue(json,CLI_ORIGINAL_notice_expected_tool_within_the_4cf29c78,64);
                continue;
            }
        }
        if(tty && operator_line[0]=='/' && !scoped) {
            issue(json,CLI_ORIGINAL_notice_unknown_local_command_use_ee6be4fc,64);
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
        const char *variable=model?model->config.key_env:NULL;
        const char *value=variable?getenv(variable):NULL;
        json_object_object_add(v,"key_available",json_object_new_boolean(model&&(!variable||(value&&*value))));
        json_object_object_add(v,"network_probed",json_object_new_boolean(0));
    }
    if(!v) return issue(json,CLI_ORIGINAL_notice_requested_service_unavailable_b1c72f3c,AH_FAILED);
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
#ifdef DUNLIN_CLI_DESKTOP_SDK
#include "desktop_options.inc"
#endif
int main(int argc,char **argv) {
#ifdef DUNLIN_CLI_LANGUAGES
    int language_option=0;
    cli_initialize_language();
#endif
#ifdef __APPLE__
    /* 仅在交互输出时初始化字符宽度，在桌面工作线程启动前完成。 */
    if(isatty(STDOUT_FILENO)||isatty(STDERR_FILENO))cli_view_locale();
#endif
#ifdef DUNLIN_CLI_DESKTOP_SDK
    cli_desktop_target desktop={0};
    int64_t revision=-1;
    const char *compat_assets=NULL;
    int terminal_approval=0,persistent_shell=0,ptc_only=0,local_knowledge=0;
#endif
    const char *cfg=NULL,*session=NULL,*image_path=NULL,*required=NULL,*model=NULL;
    const char *permission_option=NULL,*approval_option=NULL;
    const char *session_owner=NULL;
    int i=1,json=0,automatic=1,from_stdin=0;
    dunlin_permission_mode permission_mode=DUNLIN_PERMISSION_REQUEST;
    terminal t={0};
    for(;i<argc;i++) {
        if(strncmp(argv[i],"--",2)&&strcmp(argv[i],"-h")){
#ifdef DUNLIN_CLI_DESKTOP_SDK
            /* 等所有选项解析完再交付草稿输入，确保选项顺序无关，且不走发送或审批路径。 */
            if(desktop.root&&from_stdin&&!strcmp(argv[i],"draft-save")){
                desktop.read_draft=read_draft_input;
                from_stdin=0;
            }
            if(desktop.root&&from_stdin&&(!strcmp(argv[i],"goal-create")||!strcmp(argv[i],"goal-edit"))){
                desktop.read_goal=read_goal_input;
                from_stdin=0;
            }
#endif
            break;
        }
#ifdef DUNLIN_CLI_LANGUAGES
        if(!strcmp(argv[i],"--language")||!strcmp(argv[i],"--lang")){
            if(language_option || i+1>=argc || !cli_select_language(argv[++i]))
                return issue(json,CLI_ORIGINAL_label_unsupported_language_choose_syste_fceab4c3,64);
            language_option=1;
            continue;
        }
#endif
        if(!strcmp(argv[i],"--config") && i+1<argc) cfg=argv[++i];
#ifdef DUNLIN_CLI_DESKTOP_SDK
        else if(!strcmp(argv[i],"--desktop-data") && i+1<argc && !desktop.root) desktop.root=argv[++i];
        else if(!strcmp(argv[i],"--identity") && i+1<argc && !desktop.expected) desktop.expected=argv[++i];
        else if(!strcmp(argv[i],"--reference")&&i+2<argc&&desktop.path_count<24){
            const char *path=argv[++i],*hash=argv[++i];
            if(!dc_turn_path(path)||!dc_turn_sha(hash))return usage();
            for(size_t j=0;j<desktop.path_count;j++)if(!strcmp(path,desktop.paths[j]))return usage();
            desktop.paths[desktop.path_count]=path;
            desktop.hashes[desktop.path_count++]=hash;
        }
        else if(!strcmp(argv[i],"--reinclude")&&i+2<argc&&desktop.digest_count<32){
            int64_t record=cli_desktop_number(argv[++i],INT64_MAX);
            const char *hash=argv[++i];
            if(record<=0||(desktop.record&&desktop.record!=record)||!dc_turn_original(hash))return usage();
            for(size_t j=0;j<desktop.digest_count;j++)if(!strcmp(hash,desktop.digests[j]))return usage();
            desktop.record=record;
            desktop.digests[desktop.digest_count++]=hash;
        }
        else if(!strcmp(argv[i],"--project-inbox")&&!desktop.inbox)desktop.inbox=1;
        else if(!strcmp(argv[i],"--revision")&&i+1<argc&&revision<0){
            revision=cli_desktop_number(argv[++i],INT64_MAX);
            if(revision<0)return usage();
        }
        else if(!strcmp(argv[i],"--terminal-approval")&&!terminal_approval) terminal_approval=CLI_REVIEW_EACH;
        else if(!strcmp(argv[i],"--chat-permissions")&&!terminal_approval) terminal_approval=CLI_REVIEW_CHAT;
        else if(!strcmp(argv[i],"--ptc-only")&&!ptc_only) ptc_only=1;
        else if(!strcmp(argv[i],"--local-knowledge")&&!local_knowledge) local_knowledge=1;
        else if(!strcmp(argv[i],"--compat-assets")&&i+1<argc&&!compat_assets) compat_assets=argv[++i];
#if defined(__APPLE__) || defined(__linux__)
        else if(!strcmp(argv[i],"--persistent-shell")&&!persistent_shell) persistent_shell=1;
#endif
#endif
        else if(!strcmp(argv[i],"--require-tool") && i+1<argc) required=argv[++i];
        else if(!strcmp(argv[i],"--image") && i+1<argc) image_path=argv[++i];
        else if(!strcmp(argv[i],"--permissions") && i+1<argc) {
            permission_option=argv[++i];
            if(!strcmp(permission_option,"strict")){automatic=0;permission_mode=DUNLIN_PERMISSION_REQUEST;}
            else if(!strcmp(permission_option,"read-only")){automatic=1;permission_mode=DUNLIN_PERMISSION_REQUEST;}
            else if(!dunlin_permission_mode_parse(permission_option,&permission_mode))return usage();
        }
        else if(!strcmp(argv[i],"--approval-default") && i+1<argc) {
            approval_option=argv[++i];
            if(strcasecmp(approval_option,"yes") && strcasecmp(approval_option,"no")) return usage();
            t.default_yes=!strcasecmp(approval_option,"yes");
        }
        else if(!strcmp(argv[i],"--session") && i+1<argc) session=argv[++i];
        else if(!strcmp(argv[i],"--session-owner") && i+1<argc && !session_owner) session_owner=argv[++i];
        else if(!strcmp(argv[i],"--stdin") && !from_stdin) from_stdin=1;
        else if(!strcmp(argv[i],"--model") && i+1<argc) model=argv[++i];
        else if(!strcmp(argv[i],"--json")) json=1;
        else if(!strcmp(argv[i],"--events")) {t.events=1;json=1;}
        else if(!strcmp(argv[i],"--version")) {ack("version",DUNLIN_VERSION,json);return 0;}
        else if(!strcmp(argv[i],"--help") || !strcmp(argv[i],"-h")){
#if defined(DUNLIN_CLI_LANGUAGES) && defined(DUNLIN_CLI_DESKTOP_SDK)
            cli_identity_language(&desktop);
#endif
            return show_help(json);
        }
        else return usage();
    }
    if(i>=argc) return usage();
    const char *cmd=argv[i++];
#ifdef DUNLIN_CLI_DESKTOP_SDK
    /* 显式传入默认值也代表用户选择了 Compact 配置。共享任务不能静默丢弃这些选项。 */
    if(desktop.root&&(permission_option||approval_option))
        return issue(json,CLI_ORIGINAL_notice_permissions_and_approval_default_2365bbd1,64);
    if(desktop.root&&cfg)
        return issue(json,CLI_ORIGINAL_notice_config_compact_only_use_62e0a82a,64);
    if(desktop.expected&&(!desktop.root||!*desktop.expected||strlen(desktop.expected)>64||
       desktop.expected[strspn(desktop.expected,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")]))return usage();
#ifdef DUNLIN_CLI_LANGUAGES
    cli_identity_language(&desktop);
#endif
    if((terminal_approval||revision>=0)&&!desktop.root)return usage();
    if(desktop.path_count||desktop.digest_count||desktop.inbox){
        int start=!strcmp(cmd,"start");
        if(!desktop.root||!desktop.expected||(start&&(desktop.record||argc-i!=(from_stdin?4:5)))||
           (desktop.inbox&&ptc_only)||(!start&&strcmp(cmd,"followup")&&
            strcmp(cmd,"queue-send")&&strcmp(cmd,"attachment-send")&&strcmp(cmd,"chat")))return usage();
    }
    int interactive_run=!strcmp(cmd,"goal-run")||!strcmp(cmd,"team-run")||!strcmp(cmd,"agent-run")||
        !strcmp(cmd,"recovery-resume")||!strcmp(cmd,"recovery-retry");
    if(interactive_run){
        if(ptc_only||persistent_shell)return usage();
        desktop.review_policy=terminal_approval;
    }
    if(terminal_approval==CLI_REVIEW_CHAT&&!interactive_run&&(!desktop.expected||persistent_shell||ptc_only||
       (strcmp(cmd,"followup")&&strcmp(cmd,"attachment-send")&&strcmp(cmd,"queue-send")&&strcmp(cmd,"chat"))))return usage();
    if(persistent_shell&&(!desktop.root||!terminal_approval))return usage();
    if(ptc_only&&(!desktop.root||!terminal_approval||persistent_shell))return usage();
    if(compat_assets){
        if(!desktop.root||compat_assets[0]!='/')return usage();
#ifdef __APPLE__
        if(!strcmp(cmd,"agent-run")||!strcmp(cmd,"team-run"))desktop.compat_assets=compat_assets;
        else
#endif
        if(strcmp(cmd,"owner"))return usage();
    }
    if(local_knowledge&&(!desktop.root||strcmp(cmd,"owner")))return usage();
    if(!strcmp(cmd,"providers")||desktop.root){
        if(!desktop.root||desktop.root[0]!='/'||session||session_owner||model||required||image_path||t.events)
            return usage();
        if(!strcmp(cmd,"chat")){
            if(!desktop.expected||argc-i!=1||!cli_desktop_id(argv[i])||from_stdin||revision>=0||
               json||ptc_only||persistent_shell)return usage();
            return cli_desktop_chat(&desktop,argv[i],terminal_approval==CLI_REVIEW_EACH);
        }
        if(!strcmp(cmd,"queue-send")||!strcmp(cmd,"attachment-send")){
            if(revision>=0)return usage();
            int code=1;
            const char *error=NULL;
            struct json_object *out=cli_desktop_delivery(&desktop,!strcmp(cmd,"queue-send"),argc-i,argv+i,
                from_stdin,terminal_approval,ptc_only,persistent_shell,&code,&error);
            if(!out)return issue(json,error,code);
            print_json(out);json_object_put(out);return code;
        }
        const cli_desktop_group *group=desktop_group(cmd);
        if(group){
            if(terminal_approval&&!interactive_run)return usage();
            return desktop_manage(group,&desktop,cmd,argc-i,argv+i,revision,from_stdin,json);
        }
        if((from_stdin||terminal_approval)&&strcmp(cmd,"start")&&strcmp(cmd,"followup"))return usage();
        if(!strcmp(cmd,"discover")){
            if(argc-i!=1||!desktop.expected||revision<0||(!cli_desktop_id(argv[i])&&!cli_inventory_model(argv[i])))return usage();
            int code=1;
            const char *error=NULL;
            struct json_object *listing=cli_desktop_discover(&desktop,argv[i],revision,&code,&error);
            if(!listing)return issue(json,error,code);
            print_json(listing);json_object_put(listing);
            return code;
        }
        int fields=desktop_edit_fields(cmd,argc-i);
        if(fields){
            if(argc-i!=fields)return usage();
            int code=1;
            const char *error=NULL;
            struct json_object *saved=cli_desktop_update(&desktop,cmd,fields,argv+i,revision,&code,&error);
            if(!saved)return issue(json,error,code);
            print_json(saved);json_object_put(saved);
            return 0;
        }
        if(revision>=0)return usage();
        if(!strcmp(cmd,"owner"))return i==argc&&!json?cli_desktop_owner(&desktop,compat_assets,local_knowledge):usage();
        if(!strcmp(cmd,"review"))return argc-i==1&&!json?cli_desktop_review(&desktop,argv[i]):usage();
        if(!strcmp(cmd,"wait"))return desktop_wait(&desktop,argc-i,argv+i,json);
        if(!strcmp(cmd,"providers")||!strcmp(cmd,"models")||!strcmp(cmd,"model")||
           !strcmp(cmd,"projects")||!strcmp(cmd,"project")||!strcmp(cmd,"sessions")||
           !strcmp(cmd,"session")||!strcmp(cmd,"messages")||!strcmp(cmd,"receipts")||
           !strcmp(cmd,"grants")||!strcmp(cmd,"goal")||!strcmp(cmd,"schedules")||
           !strcmp(cmd,"permissions")||!strcmp(cmd,"progress")||!strcmp(cmd,"actions"))
            return desktop_view(&desktop,cmd,argc-i,argv+i,json);
        return desktop_task(&desktop,cmd,argc-i,argv+i,json,from_stdin,terminal_approval,ptc_only,persistent_shell);
    }
#endif
    if(!cfg)cfg="dunlin.json";
    int run=!strcmp(cmd,"run"), resume=!strcmp(cmd,"resume"), interact=!strcmp(cmd,"chat");
    int history=!strcmp(cmd,"history");
    int args=argc-i;
    if(from_stdin && ((!run && !resume) || args)) return usage();
    if(session_owner && !run && !resume && !interact && !history && strcmp(cmd,"sessions")) return usage();
    if(required && !run && !resume && !interact) return usage();
    if(image_path && ((!run && !resume) || args+from_stdin!=1)) return usage();
    if((run && args+from_stdin!=1) || (resume && (!session || args>1)) ||
       (history && !session) || (!run && !resume && args!=0)) return usage();
    char error[180],id[35];
    if(session && (!*session || strlen(session)>64 || session[strspn(session,
       "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")]))
        return issue(json,CLI_ORIGINAL_notice_invalid_session_4a65d51c,64);
    if(!strcmp(cmd,"help"))return args?usage():show_help(json);
    if(!strcmp(cmd,"version")) {ack("version",DUNLIN_VERSION,json);return 0;}
    if(!strcmp(cmd,"init")) {
        if(!dunlin_init_config(cfg,error,sizeof(error))) return issue(json,error,64);
        ack("config",cfg,json);return 0;
    }
    if(!run && !resume && !interact && !history && strcmp(cmd,"validate") && strcmp(cmd,"doctor") &&
        strcmp(cmd,"sessions") && strcmp(cmd,"tools") && strcmp(cmd,"plugins") && strcmp(cmd,"models")) return usage();
    struct sigaction sa={0};
    sa.sa_handler=interrupt; sigemptyset(&sa.sa_mask); sigaction(SIGINT,&sa,NULL);
    t.interactive=(interact || resume) && isatty(STDIN_FILENO) && isatty(STDERR_FILENO);
    setvbuf(stdin,NULL,_IONBF,0);
    ah_hooks hooks={.cancelled=cancelled,.approve=approve,.event=observe,.user=&t};
    dunlin_runtime *r=dunlin_open(cfg,&hooks,error,sizeof(error));
    if(!r) return issue(json,error,64);
    if(session_owner && !dunlin_set_session_owner(r,session_owner)) {
        dunlin_close(r);return issue(json,CLI_ORIGINAL_notice_invalid_session_owner_token_9ab54153,64);
    }
    if(!dunlin_set_permission_mode(r,permission_mode)){dunlin_close(r);return issue(json,CLI_ORIGINAL_notice_cannot_set_permission_mode_11032e08,64);}
    t.runtime=r;t.json=json;
    cli_view_init(&t.view,t.interactive && !json && !t.events);
    if(model && !dunlin_select_model(r,model,error,sizeof error)) {dunlin_close(r);return issue(json,error,64);}
    if(required && !dunlin_require_tool(r,required)) {dunlin_close(r); return issue(json,CLI_ORIGINAL_notice_required_tool_unavailable_7bf0ab77,64);}
    int rc=0;
    if(history) {
        struct json_object *events=dunlin_session_events(r,session,error,sizeof error);
        if(events) {print_json(events);json_object_put(events);}
        else rc=issue(json,error,AH_FAILED);
    } else if(run || resume || interact) {
        t.grants=json_object_new_object();
        const ah_tool_service *base=ak_get(dunlin_scope(r),"tools",1);
        if(!t.grants || !cli_tools_open(&t.tools,base,dunlin_workspace(r),automatic)) {
            json_object_put(t.grants);dunlin_close(r);return issue(json,CLI_ORIGINAL_notice_cannot_initialize_tool_adapter_cc6d5e06,AH_FAILED);
        }

        t.tools.activity=cli_view_activity;t.tools.activity_user=&t.view;
        if(t.tools.native_commands)dunlin_set_parallel_tools(r,&t.tools.parallel);
        if(!session && fresh_id(id)) session=id;
        if(!session) rc=issue(json,CLI_ORIGINAL_notice_cannot_create_session_6a9e70f2,AH_FAILED);
        else {
            if(!json) {
#ifdef __APPLE__
                if(interact&&isatty(STDERR_FILENO))cli_view_record(CLI_UI(label_session_74934d05),session);
                else
#endif
                fprintf(stderr,CLI_UI(label_session_00f5fef4),session);
            }
            ah_png image={0};
            unsigned char *bytes=NULL;
            if(image_path) bytes=read_image(image_path,dunlin_limits(r)->max_message_bytes,&image);
            if(image_path && !bytes) rc=issue(json,CLI_ORIGINAL_notice_cannot_read_within_configured_928af83f,AH_FAILED);
            else {
                char *body=from_stdin?read_prompt(dunlin_limits(r)->max_message_bytes):NULL;
                if(from_stdin && !body) rc=issue(json,CLI_ORIGINAL_notice_stdin_requires_one_nonempty_001bbb63,
                                               interrupted?AH_CANCELLED:64);
                else rc=interact?chat(r,&hooks,session,json,required):turn(r,&hooks,session,args?argv[i]:body,json,bytes?&image:NULL);
                free(body);
            }
            free(bytes);
        }
    } else if(!strcmp(cmd,"validate")) ack("status","valid",json);
    else rc=inventory(r,cmd,json);
    if(run || resume || interact) {cli_tools_close(&t.tools);json_object_put(t.grants);}
    dunlin_close(r);
    return rc;
}
