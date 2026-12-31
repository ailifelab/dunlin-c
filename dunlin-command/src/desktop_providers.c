#define _XOPEN_SOURCE 700
#include "language.h"
#include "desktop_providers.h"

#ifdef DUNLIN_CLI_DESKTOP_SDK
#include "dunlin/compact/json.h"
#include "dunlin/compact/runtime.h"
#include "dunlin/agent_goal.h"
#include "dunlin/content_hash.h"
#include "dunlin/desktop.h"
#include "dunlin/identity.h"
#include "dunlin/local_transport.h"
#include "dunlin/provider_catalog.h"
#include "../../dunlin-compact/platform/clock.h"
#include <json-c/json.h>
#include <stdio.h>
#include <stdint.h>
#include <limits.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <poll.h>
#include <time.h>
#include <errno.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <signal.h>
#include <stdatomic.h>
#include <termios.h>

typedef struct json_object Json;
int cli_desktop_id(const char *id){
    return id&&*id&&strlen(id)<=64&&!id[strspn(id,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")];
}
int64_t cli_desktop_number(const char *text,int64_t maximum){
    size_t n=strlen(text);
    if(!n||n>(maximum<=INT_MAX?10u:19u)||strspn(text,"0123456789")!=n)return -1;
    /* 最长 19 个十进制数字，不会超出 unsigned long long。 */
    unsigned long long value=strtoull(text,NULL,10);
    return value>(unsigned long long)maximum?-1:(int64_t)value;
}
static Json *field(Json *object,const char *name) {
    Json *value=NULL;
    return json_object_is_type(object,json_type_object)&&
        json_object_object_get_ex(object,name,&value)?value:NULL;
}
static Json *desktop_response(char *raw){
    Json *object=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
    dc_free(raw);
    return object;
}
static Json *reply(char *raw) {
    Json *object=desktop_response(raw);
    Json *result=json_object_get_boolean(field(object,"ok"))?json_object_get(field(object,"data")):NULL;
    json_object_put(object);
    return result;
}
static Json *selected(Json *identities) {
    if(!json_object_is_type(identities,json_type_array))return NULL;
    Json *selection=NULL;
    for(size_t index=0;index<json_object_array_length(identities);index++){
        Json *entry=json_object_array_get_idx(identities,index);
        if(!json_object_get_boolean(field(entry,"selected")))continue;
        if(selection||json_object_get_boolean(field(entry,"hidden"))||
           !json_object_is_type(field(entry,"id"),json_type_string)||
           !json_object_is_type(field(entry,"directory"),json_type_string)||
           !json_object_is_type(field(entry,"epoch"),json_type_int))return NULL;
        selection=entry;
    }
    return selection;
}
/* 客户端进入访客模式前先落盘锁定。重启后的命令也必须等管理员在宿主解除锁定，
 * 访问失败或遇到链接时不将其误判为原身份已开放。 */
static int desktop_profile_available(const char *root){
#ifdef __APPLE__
    int dir=open(root,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(dir<0)return 0;
    struct stat st;
    int ok=fstatat(dir,"guest.locked",&st,AT_SYMLINK_NOFOLLOW)<0&&errno==ENOENT;
    close(dir);
    return ok;
#else
    (void)root;
    return 1;
#endif
}
Json *cli_desktop_identity(const cli_desktop_target *target){
    if(!desktop_profile_available(target->root))return NULL;
    Json *snapshot=reply(dc_identity_snapshot(target->root)),*entry=selected(snapshot);
    const char *kind=json_object_get_string(field(entry,"kind"));
    const char *id=json_object_get_string(field(entry,"id"));
    /* 目录由身份目录服务用已规范化根路径生成。不能再跨链接解析成其他身份。 */
    const char *directory=json_object_get_string(field(entry,"directory"));
    char *resolved=directory?realpath(directory,NULL):NULL;
    Json *identity=resolved&&!strcmp(resolved,directory)&&kind&&(!strcmp(kind,"person")||!strcmp(kind,"shared"))&&id&&
        (!target->expected||!strcmp(id,target->expected))?json_object_get(entry):NULL;
    free(resolved);json_object_put(snapshot);
    return identity;
}
static int same_identity(const cli_desktop_target *target,Json *identity){
    Json *current=cli_desktop_identity(target);
    int same=current&&json_object_equal(current,identity);
    json_object_put(current);
    return same;
}
/* 状态只转发已知枚举，私有文本、扩展对象或带内嵌 NUL 的值都不能混入摘要。 */
static int text_is(Json *value,const char *expected){
    return json_object_is_type(value,json_type_string)&&
        (size_t)json_object_get_string_len(value)==strlen(expected)&&
        !strcmp(json_object_get_string(value),expected);
}
static const char *desktop_id_value(Json *value){
    if(!json_object_is_type(value,json_type_string))return NULL;
    const char *id=json_object_get_string(value);
    return cli_desktop_id(id)&&text_is(value,id)?id:NULL;
}
static int known_value(Json *value,const char *const *names){
    for(size_t i=0;names[i];i++)if(text_is(value,names[i]))return 1;
    return 0;
}
#include "desktop_views.inc"

static int command_connect(const cli_desktop_target *target,Json **identity) {
    *identity=NULL;
    Json *first=cli_desktop_identity(target);
    if(!first)return -1;
    char descriptor[4096];
    int length=snprintf(descriptor,sizeof descriptor,"%s/command-server.json",
                        json_object_get_string(field(first,"directory")));
    if(length<0||(size_t)length>=sizeof descriptor){json_object_put(first);return -1;}
    int error=0,peer=dc_local_connect(descriptor,CLI_ORIGINAL_notice_dunlin_command_local_808cd530,1000,&error);
    if(peer>=0&&!same_identity(target,first)){close(peer);peer=-1;}
    if(peer>=0)*identity=first;
    else json_object_put(first);
    return peer;
}
static Json *command_exchange_for(int peer,const char *operation,Json *arguments,unsigned timeout,int *error){
        char method[128];
        snprintf(method,sizeof method,"dunlin/command/%s",operation);
        Json *request=json_object_new_object();
        if(!add_text(request,"jsonrpc","2.0")||!add_value(request,"id",json_object_new_int(1))||
           !add_text(request,"method",method)||!add_value(request,"params",json_object_get(arguments))){
            json_object_put(request);return NULL;
        }
        const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
        if(!wire){json_object_put(request);return NULL;}
        char *raw=dc_local_request(peer,wire,strlen(wire),timeout,error);
        Json *response=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
        Json *result=NULL;
        if(json_object_is_type(response,json_type_object)&&
           json_object_is_type(field(response,"id"),json_type_int)&&
           json_object_get_int(field(response,"id"))==1)
            result=json_object_get(field(response,"error")?response:field(response,"result"));
        free(raw);json_object_put(response);json_object_put(request);
        return result;
}
static Json *command_exchange(int peer,const char *operation,Json *arguments){
    int error=0;
    return command_exchange_for(peer,operation,arguments,5000,&error);
}
/* 即使还在排队，损坏或错配的状态也必须立即停止轮询。 */
static int wait_job_valid(Json *job,const char *task){
    Json *chat=field(job,"chat_id");
    return text_is(field(job,"id"),task)&&!field(job,"result_error")&&
        (!chat||desktop_id_value(chat))&&
        json_object_is_type(field(job,"cancel_requested"),json_type_boolean)&&
        json_object_is_type(field(job,"effects_may_have_occurred"),json_type_boolean)&&
        json_object_is_type(field(job,"native_recovery_required"),json_type_boolean);
}
/* 只转发已核对的状态字段。已绑定的聊天可直接用来查询回执。 */
static Json *wait_result(Json *job,const char *error){
    Json *out=json_object_new_object(),*data=json_object_new_object();
    int ok=add_value(out,"ok",json_object_new_boolean(!error))&&data;
    if(error)ok=ok&&add_text(data,"error",error);
    if(job){
        ok=ok&&copy_field(data,"id",job)&&copy_field(data,"state",job)&&
            (!field(job,"chat_id")||copy_field(data,"chat_id",job))&&
            copy_field(data,"cancel_requested",job)&&copy_field(data,"effects_may_have_occurred",job)&&
            copy_field(data,"native_recovery_required",job);
    }
    if(ok)ok=add_value(out,"data",data);
    else json_object_put(data);
    if(ok)return out;
    json_object_put(out);
    return NULL;
}
Json *cli_desktop_wait(const cli_desktop_target *target,const char *task,unsigned seconds,int *code){
    static const char *const pending[]={"queued","running","waiting_credential",NULL};
    static const char *const stopped[]={"waiting_approval","waiting_budget","completed","failed",
                                       "cancelled","unknown","interrupted",NULL};
    *code=69;
    uint64_t now=ah_os_now_ms(NULL);
    if(!now||!seconds||seconds>3600)return NULL;
    uint64_t deadline=now+seconds*1000u;
    Json *identity=NULL,*result=NULL,*query=NULL;
    int peer=command_connect(target,&identity);
    if(peer<0)return NULL;
    query=json_object_new_object();
    /* 共享 status 没有纯状态模式。只请求能容纳任一 UTF-8 首字符的最小页。 */
    if(!add_text(query,"task_id",task)||!add_value(query,"limit",json_object_new_int(4)))goto done;
    for(;;){
        if(!same_identity(target,identity)||(now=ah_os_now_ms(NULL))==0)break;
        if(now>=deadline){*code=124;result=wait_result(NULL,"wait_timeout");break;}
        unsigned remaining=(unsigned)(deadline-now);
        int error=DC_LOCAL_INVALID;
        Json *response=command_exchange_for(peer,"status",query,remaining<5000?remaining:5000,&error);
        if(!same_identity(target,identity)){json_object_put(response);break;}
        if(!response){
            /* 完整帧无法解析，或响应不属于本次请求，按坏响应处理。 */
            if(error==DC_LOCAL_OK||error==DC_LOCAL_PROTOCOL||error==DC_LOCAL_LIMIT)*code=1;
            if(error==DC_LOCAL_TIMEOUT&&remaining<=5000){*code=124;result=wait_result(NULL,"wait_timeout");}
            break;
        }
        Json *job=field(response,"data"),*state=field(job,"state"),*ok=field(response,"ok");
        int valid=json_object_is_type(ok,json_type_boolean)&&json_object_get_boolean(ok)&&wait_job_valid(job,task);
        int running=valid&&known_value(state,pending);
        if(!running){
            *code=1;
            if(valid&&known_value(state,stopped)){
                result=wait_result(job,NULL);
                if(result)*code=0;
            }else if(json_object_is_type(ok,json_type_boolean)&&!json_object_get_boolean(ok)&&
                     text_is(field(job,"error"),"native_task_not_found"))
                result=wait_result(NULL,"native_task_not_found");
            json_object_put(response);
            break;
        }
        json_object_put(response);
        now=ah_os_now_ms(NULL);
        if(!now)break;
        if(now>=deadline)continue;
        remaining=(unsigned)(deadline-now);
        /* 空闲期间断线立即退出。只复用原连接，不能悄悄改连重启或切换后的宿主。 */
        struct pollfd monitor={peer,POLLIN,0};
        if(poll(&monitor,1,remaining<200?(int)remaining:200)!=0)break;
    }
done:
    close(peer);
    json_object_put(query);json_object_put(identity);
    return result;
}
/* 长度按 UTF-8 字节计。返回的快照和路由必须能原样作为下一次命令的参数。 */
static int catalog_text(Json *value,size_t limit,int allow_empty){
    if(!json_object_is_type(value,json_type_string))return 0;
    size_t length=json_object_get_string_len(value);
    return (allow_empty||length)&&length<=limit&&strlen(json_object_get_string(value))==length;
}
/* 宿主可能尚未升级。整表响应不可冒充一页，翻页时须核对同一快照和行偏移。 */
static int catalog_page_valid(Json *result,Json *arguments){
    const char *section=json_object_get_string(field(arguments,"section"));
    Json *data=field(result,"data"),*rows=field(data,section);
    Json *token=field(data,"snapshot"),*expected=field(arguments,"snapshot");
    Json *next=field(data,"next_offset"),*more=field(data,"has_more");
    if(!json_object_is_type(field(result,"ok"),json_type_boolean)||json_object_object_length(result)!=2||
       !json_object_is_type(rows,json_type_array)||json_object_object_length(data)!=4||
       !catalog_text(token,128,0)||(expected&&!json_object_equal(expected,token))||
       !json_object_is_type(next,json_type_int)||!json_object_is_type(more,json_type_boolean))return 0;
    size_t count=json_object_array_length(rows);
    int64_t offset=json_object_get_int64(field(arguments,"offset")),end=json_object_get_int64(next);
    if(end<offset||(uint64_t)(end-offset)!=count||count>(size_t)json_object_get_int(field(arguments,"limit"))||
       (!count&&json_object_get_boolean(more)))return 0;
    /* 仅接收公开的标量，配置中新增的私有字段不能随分页结果输出。 */
    for(size_t i=0;i<count;i++){
        Json *row=json_object_array_get_idx(rows,i);
        if(!catalog_text(field(row,"id"),128,0)||!catalog_text(field(row,"name"),1024,1))return 0;
        if(!strcmp(section,"projects")&&!json_object_is_type(field(row,"available"),json_type_boolean))return 0;
        json_object_object_foreach(row,key,value){
            if(!strcmp(section,"projects")&&!strcmp(key,"available"))continue;
            if(!strcmp(key,"id")||!strcmp(key,"name"))continue;
            if(!catalog_text(value,!strcmp(key,"model")?512:128,0))return 0;
            if(!strcmp(section,"providers")&&!strcmp(key,"routeID"))continue;
            if(!strcmp(section,"models")&&(!strcmp(key,"model")||!strcmp(key,"providerID")))continue;
            return 0;
        }
    }
    return 1;
}
#include "desktop_turn.inc"
Json *cli_desktop_command(const cli_desktop_target *target,const char *operation,Json *arguments) {
    if(!cli_attach_turn(target,operation,arguments))return NULL;
    Json *identity=NULL;
    int peer=command_connect(target,&identity);
    if(peer<0)return NULL;
    Json *result=command_exchange(peer,operation,arguments);
    close(peer);
    if(!same_identity(target,identity)){json_object_put(result);result=NULL;}
    json_object_put(identity);
    if(!strcmp(operation,"catalog")&&field(arguments,"section")&&
       json_object_get_boolean(field(result,"ok"))&&!catalog_page_valid(result,arguments)){
        json_object_put(result);
        static const char failed[]="{\"ok\":false,\"data\":{\"error\":\"catalog_invalid_page\"}}";
        return dunlin_json_parse(failed,sizeof(failed)-1);
    }
    /* 旧宿主可能对切到半个字符的页返回 ok=true。禁止脚本重复读取同一偏移。 */
    if(!strcmp(operation,"status")&&json_object_get_boolean(field(result,"ok"))){
        Json *data=field(result,"data");
        int stalled=json_object_get_boolean(field(data,"has_more"))&&
            json_object_get_int64(field(data,"next_offset"))<=json_object_get_int64(field(arguments,"offset"));
        if(stalled||field(data,"result_error")){
            if(!add_value(result,"ok",json_object_new_boolean(0))||
               (stalled&&!field(data,"result_error")&&!add_text(data,"result_error","result_limit_too_small"))){
                json_object_put(result);return NULL;
            }
        }
    }
    return result;
}
static void print_review_arguments(const char *raw){
    /* Keep interactive terminal control and bidi formatting out of the
       prompt while retaining readable UTF-8 for ordinary file contents. */
    for(const unsigned char *p=(const unsigned char *)raw;*p;){
        if(*p<32||*p==127){fprintf(stderr,"\\x%02x",*p++);continue;}
        if(p[0]==0xc2&&p[1]>=0x80&&p[1]<=0x9f){
            fprintf(stderr,"\\u%04x",p[1]);p+=2;continue;
        }
        if(p[0]==0xe2&&((p[1]==0x80&&((p[2]>=0xaa&&p[2]<=0xae)||p[2]==0x8e||p[2]==0x8f))||
                       (p[1]==0x81&&p[2]>=0xa6&&p[2]<=0xa9))){
            fprintf(stderr,"\\u%04x",0x2000|((p[1]&63)<<6)|(p[2]&63));p+=3;continue;
        }
        fputc(*p++,stderr);
    }
}
#include "desktop_settings.inc"
#include "desktop_features.inc"

/* 前台对话的信号可能由写线程收到，信号处理器不执行 I/O。 */
static atomic_int dialog_interrupt,dialog_exit;
_Static_assert(ATOMIC_INT_LOCK_FREE==2,"前台信号需要无锁标志");
static int review_input_ready(int peer,Json *query,const char *review,const char *digest,int timeout){
    struct pollfd input={STDIN_FILENO,POLLIN,0};
    while(timeout>0&&timeout<=120000){
        if(atomic_load(&dialog_interrupt))return 0;
        int ready=poll(&input,1,timeout<250?timeout:250);
        if(ready!=0)return ready>0&&(input.revents&POLLIN);

        /* Recheck the displayed proposal on the connection that presented it. */
        Json *reply=command_exchange(peer,"review.get",query),*data=field(reply,"data");
        const char *current_review=json_object_get_string(field(data,"review_id"));
        const char *current_digest=json_object_get_string(field(data,"digest"));
        int pending=json_object_get_boolean(field(reply,"ok"))&&current_review&&current_digest&&
            !strcmp(current_review,review)&&!strcmp(current_digest,digest);
        timeout=json_object_get_int(field(data,"remaining_ms"));
        json_object_put(reply);
        if(!pending){
            fputs(CLI_UI(label_approval_longer_pending_e67d4516),stderr);
            return 0;
        }
    }
    return 0;
}
static int review_task(const cli_desktop_target *target,const char *task,Json *expected,int text_only){
    if(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO)){fputs(CLI_UI(label_desktop_approval_requires_interac_4ae134e4),stderr);return 64;}
    Json *identity=NULL;
    int peer=command_connect(target,&identity);
    if(peer<0||(expected&&!json_object_equal(identity,expected))){
        if(peer>=0)close(peer);
        json_object_put(identity);
        fputs(CLI_UI(label_native_desktop_owner_unavailable_6985b8b0),stderr);return 69;
    }
    int code=1;
    Json *query=json_object_new_object();
    json_object_object_add(query,"task_id",json_object_new_string(task));
    int cancelling=0;
    while(same_identity(target,identity)){
        if(expected&&!cancelling&&atomic_exchange(&dialog_interrupt,0)){
            Json *ack=command_exchange(peer,"cancel",query);
            cancelling=json_object_get_boolean(field(ack,"ok"));
            json_object_put(ack);
            fputs(cancelling?CLI_UI(label_cancellation_requested_1c4c1fa8):CLI_UI(label_cancellation_was_not_confirmed_735ba6aa),stderr);
            if(!cancelling)break;
        }
        /* 禁用工具时没有审批通道。只查询原任务状态，仍保留身份复核和 Ctrl-C 取消。 */
        Json *reply=command_exchange(peer,text_only?"status":"review.get",query),*data=field(reply,"data");
        if(text_only&&(!json_object_get_boolean(field(reply,"ok"))||!wait_job_valid(data,task))){
            json_object_put(reply);
            break;
        }
        if(!json_object_get_boolean(field(reply,"ok"))){
            const char *error=json_object_get_string(field(data,"error"));
            fprintf(stderr,CLI_UI(label_approval_unavailable_d88b3be3),error?error:CLI_UI(label_connection_lost_fbe3bc3f));
            json_object_put(reply);break;
        }
        const char *review=text_only?NULL:json_object_get_string(field(data,"review_id"));
        const char *state=json_object_get_string(field(data,"state"));
        if(!state||!strcmp(state,"completed")||!strcmp(state,"failed")||!strcmp(state,"cancelled")||
           !strcmp(state,"unknown")||!strcmp(state,"interrupted")||!strcmp(state,"waiting_budget")){
            if(state&&!strcmp(state,"failed")&&json_object_get_boolean(field(data,"review_denied")))
                fputs(CLI_UI(label_tool_request_declined_terminal_726ffd4f),stderr);
            else if(state&&(!expected||strcmp(state,"completed")))fprintf(stderr,CLI_UI(label_native_task_state_217fa4d0),CLI_DIAGNOSTIC(state));
            code=state&&!strcmp(state,"completed")?0:1;
            json_object_put(reply);break;
        }
        if(!review){json_object_put(reply);struct timespec delay={0,250000000};nanosleep(&delay,NULL);continue;}
        const char *tool=json_object_get_string(field(data,"tool"));
        const char *arguments=json_object_get_string(field(data,"arguments"));
        const char *digest=json_object_get_string(field(data,"digest"));
        if(!tool||!arguments||!digest){json_object_put(reply);break;}
        /* 不接受上一行末尾或粘贴正文中多出的同意。先丢弃过期输入，再呈现本次动作。 */
        if(tcflush(STDIN_FILENO,TCIFLUSH)){json_object_put(reply);break;}
        fputs(CLI_UI(label_native_tool_5104d638),stderr);print_review_arguments(tool);fputc('\n',stderr);print_review_arguments(arguments);
        /* 临时路径批准按运行保存，目录范围内的后续匹配访问可以复用，文件操作本身另行判定。 */
        if(!strcmp(tool,"temporary_path_access"))
            fputs(CLI_UI(label_matching_requests_may_reuse_1460fb3d),stderr);
        else fputs(CLI_UI(label_allow_this_exact_call_b8188be1),stderr);
        fflush(stderr);
        int timeout=json_object_get_int(field(data,"remaining_ms"));
        char decision[16];
        if(!review_input_ready(peer,query,review,digest,timeout)||
           !fgets(decision,sizeof decision,stdin)||!same_identity(target,identity)){
            json_object_put(reply);
            if(expected&&atomic_load(&dialog_interrupt)){clearerr(stdin);continue;}
            break;
        }
        if(!strchr(decision,'\n')){tcflush(STDIN_FILENO,TCIFLUSH);decision[0]=0;}
        Json *answer=json_object_new_object();
        json_object_object_add(answer,"task_id",json_object_new_string(task));
        json_object_object_add(answer,"review_id",json_object_new_string(review));
        json_object_object_add(answer,"digest",json_object_new_string(digest));
        json_object_object_add(answer,"allow",json_object_new_boolean(!strcmp(decision,"y\n")||!strcmp(decision,"yes\n")));
        json_object_put(reply);reply=command_exchange(peer,"review.decide",answer);json_object_put(answer);
        int accepted=json_object_get_boolean(field(reply,"ok"));json_object_put(reply);
        if(!accepted){fputs(CLI_UI(label_decision_expired_was_not_4c48682c),stderr);break;}
    }
    json_object_put(query);json_object_put(identity);close(peer);return code;
}
int cli_desktop_review(const cli_desktop_target *target,const char *task){
    return review_task(target,task,NULL,0);
}
#include "desktop_dialog.inc"

#endif
