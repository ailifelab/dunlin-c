#include "dunlin/compact/request_prompt.h"
#include <json-c/json.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct json_object *member(struct json_object *o, const char *name) {
    struct json_object *v=NULL;
    if(o) json_object_object_get_ex(o,name,&v);
    return v;
}
static const char *function_name(struct json_object *item) {
    return json_object_get_string(member(member(item,"function"),"name"));
}
/* json-c transfers the value only on successful insertion. */
static int add_string(struct json_object *object,const char *key,const char *text) {
    struct json_object *value=json_object_new_string(text);
    if(!value) return -1;
    if(json_object_object_add(object,key,value)<0) {
        json_object_put(value);
        return -1;
    }
    return 0;
}
static int joined_size(size_t a,size_t b,size_t c,size_t *out) {
    if(a>SIZE_MAX-b || a+b==SIZE_MAX || c>SIZE_MAX-a-b-1) return 0;
    *out=a+b+c+1;
    return 1;
}

dunlin_model_status dunlin_request_prompt(const char *profile,
        const char *required_tool,const char *result_prompt,
        struct json_object *history,struct json_object *tools,
        struct json_object **out_request,struct json_object **out_system,
        struct json_object **out_followup,char *error,size_t size) {
    if(out_request) *out_request=NULL;
    if(out_system) *out_system=NULL;
    if(out_followup) *out_followup=NULL;
    if(!out_request || !out_system || !out_followup ||
       out_request==out_system || out_request==out_followup || out_system==out_followup ||
       !json_object_is_type(history,json_type_array) ||
       (tools&&!json_object_is_type(tools,json_type_array))) {
        if(error&&size) snprintf(error,size,"missing preset model configuration or messages");
        return DUNLIN_MODEL_INVALID;
    }
    if(!profile) profile="";
    struct json_object *first=json_object_array_length(history)?json_object_array_get_idx(history,0):NULL,*role=NULL;
    if((!required_tool&&!*profile&&!result_prompt) ||
       (first&&json_object_object_get_ex(first,"role",&role)&&
        json_object_is_type(role,json_type_string)&&!strcmp(json_object_get_string(role),"system"))) {
        *out_request=json_object_get(history);
        return DUNLIN_MODEL_OK;
    }
    dunlin_model_status status=DUNLIN_MODEL_LIMIT;
    const char *diagnostic="cannot prepare profile instructions";
    struct json_object *request=json_object_new_array(),*system=json_object_new_object(),*followup=NULL;
    struct json_object *system_view=system,*followup_view=NULL;
    char *profile_buffer=NULL,*combined=NULL,*guidance=NULL;
    if(!request||!system) goto failed;
    if(add_string(system,"role","system")<0) goto failed;
    const char *inventory_guide=
        "\n环境盘点规则：用户询问本地有哪些开发软件或工具时，必须逐项检查并输出存在路径或未找到。"
        "使用 for t in python3 python node npm pip pip3 go rustc cargo java javac gcc g++ make cmake git docker kubectl jq curl wget; "
        "do if p=$(command -v \"$t\"); then printf '%s = %s\\n' \"$t\" \"$p\"; "
        "else printf '%s = missing from PATH\\n' \"$t\"; fi; done。"
        "不要使用 which，不要用 && 串联独立检查。缺失项是正常盘点结果。"
        "得到结果后直接汇总已观察的软件与缺失项，不重复执行相同盘点。容器中只报告容器环境。"
        "用户随后要求安装软件时，这是新的安装任务；‘那node呢’或‘那wget呢’继承最近安装意图。"
        "安装前检查 uname、id、包管理器、文件系统写权限及目标版本来源。"
        "不要假定精简容器支持系统安装，或旧发行版仓库提供 python3.12。"
        "只读或权限不足时明确报告阻碍和所需环境，不用无关版本查询冒充安装或安装纠正。"
        "安装完成后必须执行目标程序 --version 核验；实际输出前不得声称安装成功。"
        "长安装使用任务预算内的工具执行；超时结果未知时不得重复安装，应先由宿主核验外部状态。";
    int has_shell=0;
    for(size_t i=0;tools&&i<json_object_array_length(tools);i++) {
        const char *name=function_name(json_object_array_get_idx(tools,i));
        if(name&&!strcmp(name,"shell")) has_shell=1;
    }
    const char *guide=has_shell?inventory_guide:"";
    size_t profile_size;
    if(!joined_size(strlen(profile),strlen(guide),0,&profile_size)) goto failed;
    profile_buffer=malloc(profile_size);
    if(!profile_buffer) goto failed;
    snprintf(profile_buffer,profile_size,"%s%s",profile,guide);
    if(required_tool) {
        const char *format="%s Local task. First call %s to do the requested work. A text-only answer cannot complete this task.";
        size_t size_prompt;
        if(!joined_size(strlen(profile_buffer),strlen(format),strlen(required_tool),&size_prompt) ||
           !(combined=malloc(size_prompt))) {
            status=DUNLIN_MODEL_INVALID;
            diagnostic="cannot prepare tool instructions";
            goto failed;
        }
        snprintf(combined,size_prompt,format,profile_buffer,required_tool);
        if(add_string(system,"content",combined)<0) goto failed;
    } else if(add_string(system,"content",profile_buffer)<0) goto failed;
    free(combined); combined=NULL;
    free(profile_buffer); profile_buffer=NULL;
    if(json_object_array_add(request,system)<0) goto failed;
    system=NULL;
    size_t n=json_object_array_length(history);
    for(size_t i=0;i<n;i++) {
        struct json_object *item=json_object_get(json_object_array_get_idx(history,i));
        if(json_object_array_add(request,item)<0) {
            json_object_put(item);
            goto failed;
        }
    }
    if(result_prompt) {
        diagnostic="cannot prepare tool-result guidance";
        const char *result_format="仅处理历史中最后一条 user 消息的请求。更早回合只用于解析必要引用，"
            "不要复述无关历史事实或继续旧任务。以下检查仅针对这条用户请求：\n%s"
            "\n若当前任务是查询开发环境，且工具输出已有各程序路径和 missing from PATH 标记，"
            "查询已经完成，现在直接用中文汇总这些结果。缺失项无需修复，不再调用盘点命令。"
            "\n若当前任务是安装或版本验证：command -v 只观察路径，不包含版本。"
            "若已经查明目标程序缺失，下一步应安装，不能重复查询缺失状态。"
            "仅当程序路径已找到或安装命令成功后，没有目标程序 --version 的真实输出时，"
            "下一步才调用 shell 执行该程序 --version。不能猜测版本。"
            "安装失败且环境不支持时，只报告实际阻碍。";
        size_t guidance_size;
        if(!joined_size(strlen(result_format),strlen(result_prompt),0,&guidance_size)) goto failed;
        guidance=malloc(guidance_size);
        if(!guidance) goto failed;
        snprintf(guidance,guidance_size,result_format,result_prompt);
        followup=json_object_new_object();
        if(!followup) goto failed;
        if(add_string(followup,"role","system")<0 || add_string(followup,"content",guidance)<0) goto failed;
        free(guidance); guidance=NULL;
        if(json_object_array_add(request,followup)<0) goto failed;
        followup_view=followup;
        followup=NULL;
    }
    *out_request=request;
    *out_system=system_view;
    *out_followup=followup_view;
    return DUNLIN_MODEL_OK;
failed:
    free(profile_buffer);
    free(combined);
    free(guidance);
    json_object_put(system);
    json_object_put(followup);
    json_object_put(request);
    if(error&&size) snprintf(error,size,"%s",diagnostic);
    return status;
}
