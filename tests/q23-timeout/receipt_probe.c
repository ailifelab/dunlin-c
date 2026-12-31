#include "dunlin/agent_presentation.h"
#include "dunlin/compact/agent.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 只调用公开的纯呈现函数。所有输入均为合成计数，不派发工具或打开数据库。 */
typedef char *(*summarize)(int, const char *, const dc_agent_run_observations *);
typedef struct {
    const char *name;
    int status;
    dc_agent_run_observations facts;
} sample;

static const sample cases[] = {
    {"empty", AH_TIMEOUT, {.records_complete=1}},
    {"skipped", AH_TIMEOUT, {.records_complete=1, .not_executed=1}},
    {"two-skipped", AH_TIMEOUT, {.records_complete=1, .not_executed=2, .last_action="合成未执行提案"}},
    {"success", AH_TIMEOUT, {.records_complete=1, .executed=1}},
    {"success-skipped", AH_TIMEOUT, {.records_complete=1, .executed=2, .not_executed=1}},
    {"failed-skipped", AH_TIMEOUT, {.records_complete=1, .executed=1, .failed=1, .not_executed=1}},
    {"unknown-skipped", AH_TIMEOUT, {.records_complete=1, .unknown=1, .not_executed=1}},
    {"mixed", AH_TIMEOUT, {.records_complete=1, .executed=1, .unknown=1, .not_executed=1}},
    {"unknown-status", AH_UNKNOWN, {.records_complete=1, .not_executed=1}},
    {"denied-skipped", AH_TIMEOUT, {.records_complete=1, .denied=1, .not_executed=1}},
    {"incomplete", AH_TIMEOUT, {.not_executed=1}},
    {"cancelled", AH_CANCELLED, {.records_complete=1, .not_executed=1}},
    {"denied-status", AH_DENIED, {.records_complete=1, .denied=1, .not_executed=1}},
    {"failed-status", AH_FAILED, {.records_complete=1, .not_executed=1}},
    {"budget-status", AH_BUDGET, {.records_complete=1, .not_executed=1}}
};

static int verify(const sample *s, const char *body) {
    if (!body) return 0;
    const dc_agent_run_observations *o = &s->facts;
    char counts[160];
    if (o->records_complete) {
        snprintf(counts,sizeof counts,"已保存 %u 次工具结果，其中 %u 次失败；另有 %u 次未执行",
                 o->executed,o->failed,o->not_executed);
        if (!strstr(body,counts)) return 0;
        snprintf(counts,sizeof counts,"%u 次结果待核对",o->unknown);
        if (!strstr(body,counts)) return 0;
        if (o->denied && !strstr(body,"1 次未获授权")) return 0;
    } else if (!strstr(body,"部分收据尚不能完整关联")) return 0;
    if (o->last_action && !strstr(body,o->last_action)) return 0;
    int none = strstr(body,"尚未取得工具结果") != NULL;
    int reuse = strstr(body,"依据已有结果继续") != NULL;
    int uncertain = strstr(body,"不要重新发送相同执行") != NULL;
    if (o->unknown || s->status == AH_UNKNOWN) return uncertain && !none && !reuse;
    if (uncertain) return 0;
    if (s->status != AH_TIMEOUT || !o->records_complete || o->denied) return !none;
    return o->executed ? reuse && !none : none && !reuse;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    void *image = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!image) { fprintf(stderr,"%s\n",dlerror()); return 2; }
    summarize project = (summarize)dlsym(image,"dc_agent_run_summary");
    if (!project) { fprintf(stderr,"%s\n",dlerror()); return 2; }
    unsigned failures = 0;
    for (size_t i=0; i<sizeof cases/sizeof cases[0]; i++) {
        const sample *s = &cases[i];
        char *body = project(s->status,s->status==AH_TIMEOUT ? "timeout" : "",&s->facts);
        int ok = verify(s,body);
        printf("%s\t%s\t",s->name,ok ? "pass" : "fail");
        if (body) for (const char *p=body; *p; p++) putchar(*p=='\n' ? '|' : (unsigned char)*p);
        putchar('\n');
        free(body);
        if (!ok) failures++;
    }
    return failures ? 1 : 0;
}
