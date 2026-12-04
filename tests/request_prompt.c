/* Standalone C host. old_prompt below freezes only the pure assembly expressions
 * from runtime-before.c captured in the parent chat-preview stage. It does not
 * call helper internals or share its constants. Oracle runs without fault hooks.
 * Compile only the production translation unit with the stage fault-hooks.h to
 * exercise fallible allocation/insert boundaries against actual pinned json-c.
 */
#include "dunlin/compact/request_prompt.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
static unsigned checks;
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"CHECK failed %s:%d: %s\n",__FILE__,__LINE__,#x); abort(); } ++checks; } while(0)
static J *member(J *o,const char *name) {
    J *v=NULL;
    if(o) json_object_object_get_ex(o,name,&v);
    return v;
}
static const char *function_name(J *item) {
    return json_object_get_string(member(member(item,"function"),"name"));
}
static char *copyjson(J *j) {
    const char *s=json_object_to_json_string_ext(j,JSON_C_TO_STRING_PLAIN);
    char *copy=strdup(s);
    CHECK(copy);
    return copy;
}
static J *parse(const char *s) {
    J *j=json_tokener_parse(s);
    CHECK(j);
    return j;
}
static dunlin_model_status old_prompt(const char *profile_arg,
        const char *required_tool,const char *result_prompt,J *history,J *tools,
        J **out_request,J **out_system,J **out_followup,char *error,size_t size) {
    int require=required_tool!=NULL,after_tools=result_prompt!=NULL;
    if(!profile_arg) profile_arg="";
    *out_request=*out_system=*out_followup=NULL;
    if(!require&&!*profile_arg&&!after_tools) {
        *out_request=json_object_get(history);
        return DUNLIN_MODEL_OK;
    }
    J *first=json_object_array_length(history)?json_object_array_get_idx(history,0):NULL,*role=NULL;
    if(first&&json_object_object_get_ex(first,"role",&role)&&
       json_object_is_type(role,json_type_string)&&!strcmp(json_object_get_string(role),"system")) {
        *out_request=json_object_get(history);
        return DUNLIN_MODEL_OK;
    }
    struct json_object *request=json_object_new_array(),*system=json_object_new_object();
    json_object_object_add(system,"role",json_object_new_string("system"));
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
    for(size_t i=0;tools&&i<json_object_array_length(tools);i++){
        const char *name=function_name(json_object_array_get_idx(tools,i));if(name&&!strcmp(name,"shell"))has_shell=1;
    }
    const char *guide=has_shell?inventory_guide:"";
    size_t profile_size=strlen(profile_arg)+strlen(guide)+1;
    char *profile_buffer=malloc(profile_size);
    if(!profile_buffer) {json_object_put(request);json_object_put(system);return DUNLIN_MODEL_LIMIT;}
    snprintf(profile_buffer,profile_size,"%s%s",profile_arg,guide);
    const char *profile=profile_buffer;
    if(require) {
        const char *format="%s Local task. First call %s to do the requested work. A text-only answer cannot complete this task.";
        size_t size_prompt=strlen(profile)+strlen(format)+strlen(required_tool)+1;
        char *combined=malloc(size_prompt);
        if(!combined) {
            free(profile_buffer);
            json_object_put(system); json_object_put(request);
            *out_request=NULL;
            if(error && size) snprintf(error,size,"cannot prepare tool instructions");
            return DUNLIN_MODEL_INVALID;
        }
        snprintf(combined,size_prompt,format,profile,required_tool);
        json_object_object_add(system,"content",json_object_new_string(combined));
        free(combined);
    } else json_object_object_add(system,"content",json_object_new_string(profile));
    free(profile_buffer);
    json_object_array_add(request,system);
    size_t n=json_object_array_length(history);
    for(size_t i=0;i<n;i++) json_object_array_add(request,json_object_get(json_object_array_get_idx(history,i)));
    struct json_object *followup=NULL;
    if(after_tools) {
        /* Guidance is policy, never an additional user task. Keep the actual
         * latest user message authoritative while retaining reference history. */
        const char *format="仅处理历史中最后一条 user 消息的请求。更早回合只用于解析必要引用，"
            "不要复述无关历史事实或继续旧任务。以下检查仅针对这条用户请求：\n%s"
            "\n若当前任务是查询开发环境，且工具输出已有各程序路径和 missing from PATH 标记，"
            "查询已经完成，现在直接用中文汇总这些结果。缺失项无需修复，不再调用盘点命令。"
            "\n若当前任务是安装或版本验证：command -v 只观察路径，不包含版本。"
            "若已经查明目标程序缺失，下一步应安装，不能重复查询缺失状态。"
            "仅当程序路径已找到或安装命令成功后，没有目标程序 --version 的真实输出时，"
            "下一步才调用 shell 执行该程序 --version。不能猜测版本。"
            "安装失败且环境不支持时，只报告实际阻碍。";
        size_t guidance_size=strlen(format)+strlen(result_prompt)+1;
        char *guidance=malloc(guidance_size);
        if(!guidance) {
            json_object_put(request);
            *out_request=NULL;
            if(error && size) snprintf(error,size,"cannot prepare tool-result guidance");
            return DUNLIN_MODEL_LIMIT;
        }
        snprintf(guidance,guidance_size,format,result_prompt);
        followup=json_object_new_object();
        json_object_object_add(followup,"role",json_object_new_string("system"));
        json_object_object_add(followup,"content",json_object_new_string(guidance));
        free(guidance);
        json_object_array_add(request,followup);
    }
    *out_request=request;
    *out_system=system;
    *out_followup=followup;
    return DUNLIN_MODEL_OK;
}

static void parity(void) {
    const char *profiles[]={NULL,"","Profile text","中文\nquoted \"prompt\" \\ path","%s %n"};
    const char *required[]={NULL,"","shell","tool\"中\n"};
    const char *results[]={NULL,"","Result guidance","结果\n\"引号\" %s"};
    const char *histories[]={"[]","[{\"role\":\"user\",\"content\":\"问\\n\\\"\"}]",
        "[{\"role\":\"system\",\"content\":\"already\"},{\"role\":\"user\",\"content\":\"x\"}]",
        "[{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"1\",\"type\":\"function\",\"function\":{\"name\":\"shell\",\"arguments\":\"{}\"}}]},{\"role\":\"tool\",\"tool_call_id\":\"1\",\"content\":\"路径 /bin/x missing from PATH\"}]",
        "[null,{\"role\":3,\"content\":[]},{\"role\":\"system\",\"content\":\"later\"}]"};
    const char *schemas[]={NULL,"[]","[{\"type\":\"function\",\"function\":{\"name\":\"shell\"}}]",
        "[{\"function\":{\"name\":\"Shell\"}},{\"function\":{\"name\":\"echo\"}}]",
        "[null,{}, {\"function\":{}}, {\"function\":{\"name\":\"shell\"}}, {\"function\":{\"name\":\"shell\"}}]"};
    unsigned cases=0;
    for(size_t p=0;p<sizeof profiles/sizeof *profiles;p++)
    for(size_t q=0;q<sizeof required/sizeof *required;q++)
    for(size_t r=0;r<sizeof results/sizeof *results;r++)
    for(size_t h=0;h<sizeof histories/sizeof *histories;h++)
    for(size_t t=0;t<sizeof schemas/sizeof *schemas;t++) {
        J *history=parse(histories[h]),*tools=schemas[t]?parse(schemas[t]):NULL;
        char *before=copyjson(history),*tool_before=tools?copyjson(tools):NULL;
        J *request=NULL,*system=NULL,*followup=NULL,*expected=NULL,*es=NULL,*ef=NULL;
        char error[128]="unchanged";
        CHECK(old_prompt(profiles[p],required[q],results[r],history,tools,&expected,&es,&ef,error,sizeof error)==DUNLIN_MODEL_OK);
        CHECK(dunlin_request_prompt(profiles[p],required[q],results[r],history,tools,&request,&system,&followup,error,sizeof error)==DUNLIN_MODEL_OK);
        CHECK(!strcmp(error,"unchanged"));
        CHECK(!strcmp(json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN),json_object_to_json_string_ext(expected,JSON_C_TO_STRING_PLAIN)));
        CHECK((system==NULL)==(es==NULL)); CHECK((followup==NULL)==(ef==NULL));
        CHECK(!strcmp(before,json_object_to_json_string_ext(history,JSON_C_TO_STRING_PLAIN)));
        CHECK(!tools||!strcmp(tool_before,json_object_to_json_string_ext(tools,JSON_C_TO_STRING_PLAIN)));
        if(!system) CHECK(request==history);
        else {
            CHECK(system==json_object_array_get_idx(request,0));
            CHECK(!strcmp(json_object_to_json_string_ext(system,JSON_C_TO_STRING_PLAIN),json_object_to_json_string_ext(es,JSON_C_TO_STRING_PLAIN)));
            for(size_t i=0;i<json_object_array_length(history);i++)
                CHECK(json_object_array_get_idx(request,i+1)==json_object_array_get_idx(history,i));
        }
        if(followup) {
            CHECK(followup==json_object_array_get_idx(request,json_object_array_length(request)-1));
            CHECK(!strcmp(json_object_to_json_string_ext(followup,JSON_C_TO_STRING_PLAIN),json_object_to_json_string_ext(ef,JSON_C_TO_STRING_PLAIN)));
        }
        /* Dropping caller ownership leaves request + borrowed outputs usable. */
        json_object_put(expected); expected=NULL;
        json_object_put(history); json_object_put(tools);
        CHECK(json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN));
        if(system) CHECK(!strcmp(json_object_get_string(member(system,"role")),"system"));
        if(followup) CHECK(!strcmp(json_object_get_string(member(followup,"role")),"system"));
        json_object_put(expected);json_object_put(request);free(before);free(tool_before);
        ++cases;
    }
    printf("byte oracle / input immutability / lifetime: %u cases\n",cases);
}

static void string_lifetime(void) {
    J *history=parse("[{\"role\":\"user\",\"content\":\"latest\"}]"),*r,*s,*f;
    char *profile=strdup("临时配置 \"quoted\""),*required=strdup("工具"),*result=strdup("临时结果 %s");
    CHECK(profile&&required&&result);
    J *expected,*es,*ef;
    CHECK(old_prompt(profile,required,result,history,NULL,&expected,&es,&ef,NULL,0)==DUNLIN_MODEL_OK);
    char *wire=copyjson(expected);
    json_object_put(expected);
    CHECK(dunlin_request_prompt(profile,required,result,history,NULL,&r,&s,&f,NULL,0)==DUNLIN_MODEL_OK);
    free(profile);free(required);free(result);json_object_put(history);
    CHECK(!strcmp(wire,json_object_to_json_string_ext(r,JSON_C_TO_STRING_PLAIN)));
    CHECK(s&&f);json_object_put(r);free(wire);
}

static void invalid(void) {
    J *h=parse("[]"),*bad=parse("{}"),*r,*s,*f;
    char e[80];
    for(int i=0;i<8;i++) {
        r=s=f=h; memset(e,'x',sizeof e);
        J **rp=&r,**sp=&s,**fp=&f;
        if(i==0)rp=NULL;
        if(i==1)sp=NULL;
        if(i==2)fp=NULL;
        if(i==3)sp=rp;
        if(i==4)fp=rp;
        if(i==5)fp=sp;
        CHECK(dunlin_request_prompt("p",NULL,NULL,i==6?NULL:h,i==7?bad:NULL,rp,sp,fp,e,sizeof e)==DUNLIN_MODEL_INVALID);
        CHECK(!rp||!*rp);CHECK(!sp||!*sp);CHECK(!fp||!*fp);
        CHECK(!strcmp(e,"missing preset model configuration or messages"));
    }
    r=s=f=h;
    char one='x';
    CHECK(dunlin_request_prompt("p",NULL,NULL,bad,NULL,&r,&s,&f,&one,1)==DUNLIN_MODEL_INVALID);
    CHECK(!r&&!s&&!f&&one==0);
    CHECK(dunlin_request_prompt(NULL,NULL,NULL,NULL,NULL,&r,&s,&f,NULL,99)==DUNLIN_MODEL_INVALID);
    CHECK(dunlin_request_prompt(NULL,NULL,NULL,NULL,NULL,&r,&s,&f,&one,0)==DUNLIN_MODEL_INVALID);
    json_object_put(h);json_object_put(bad);
}

#ifdef REQUEST_PROMPT_FAULT_TEST
void prompt_fault_begin(size_t nth);
size_t prompt_fault_end(void);
size_t prompt_fault_live_json(void);
static void faults(void) {
    J *h=json_object_new_array(),*tools=parse("[{\"function\":{\"name\":\"shell\"}}]");
    /* Exceed json-c's initial array capacity, checking failed history appends. */
    for(int i=0;i<40;i++) CHECK(json_object_array_add(h,parse("{\"role\":\"user\",\"content\":\"中\"}"))==0);
    char *before=copyjson(h),*tb=copyjson(tools);
    unsigned failures=0,invalid_count=0;
    for(int mode=0;mode<4;mode++) {
        const char *required=mode&1?"shell":NULL,*result=mode&2?"结果":NULL;
        J *r=NULL,*s=NULL,*f=NULL; char error[128]="";
        prompt_fault_begin(0);
        CHECK(dunlin_request_prompt("Profile",required,result,h,tools,&r,&s,&f,error,sizeof error)==DUNLIN_MODEL_OK);
        size_t count=prompt_fault_end(); json_object_put(r);
        CHECK(prompt_fault_live_json()==0);
        CHECK(count>0);
        for(size_t nth=1;nth<=count;nth++) {
            r=s=f=h; error[0]=0;
            prompt_fault_begin(nth);
            dunlin_model_status status=dunlin_request_prompt("Profile",required,result,h,tools,&r,&s,&f,error,sizeof error);
            size_t reached=prompt_fault_end();
            CHECK(prompt_fault_live_json()==0);
            CHECK(reached>=nth); CHECK(!r&&!s&&!f); CHECK(error[0]);
            if(status==DUNLIN_MODEL_INVALID) {
                CHECK(required);CHECK(!strcmp(error,"cannot prepare tool instructions")); ++invalid_count;
            } else CHECK(status==DUNLIN_MODEL_LIMIT);
            CHECK(!strcmp(before,json_object_to_json_string_ext(h,JSON_C_TO_STRING_PLAIN)));
            CHECK(!strcmp(tb,json_object_to_json_string_ext(tools,JSON_C_TO_STRING_PLAIN)));
            ++failures;
        }
    }
    /* Both bypasses perform no hooked allocations/insertions. */
    for(int i=0;i<2;i++) {
        J *input=i?parse("[{\"role\":\"system\",\"content\":\"existing\"}]"):h;
        J *r=NULL,*s=NULL,*f=NULL;
        prompt_fault_begin(1);
        CHECK(dunlin_request_prompt(i?"p":NULL,i?"shell":NULL,i?"r":NULL,input,tools,&r,&s,&f,NULL,0)==DUNLIN_MODEL_OK);
        CHECK(prompt_fault_end()==0); CHECK(r==input&&!s&&!f);json_object_put(r);
        if(i)json_object_put(input);
    }
    CHECK(invalid_count==2);
    printf("fault boundaries: %u failures, %u legacy INVALID buffer failures\n",failures,invalid_count);
    free(before);free(tb);json_object_put(h);json_object_put(tools);
}
#endif
int main(void) {
    parity();string_lifetime();invalid();
#ifdef REQUEST_PROMPT_FAULT_TEST
    faults();
#endif
    printf("request_prompt: %u checks passed\n",checks);
    return 0;
}
