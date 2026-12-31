/* Same executable contract for the old and new desktop adapter. No dispatch. */
#include "extension_tools.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>

typedef struct json_object J;
static J *schema(void *ctx) { (void)ctx; return json_object_new_array(); }
static ah_status miss(void *ctx,const char *name,J *args,int *approve,int *effect,char *err,size_t n)
{
    (void)ctx;(void)name;(void)args;(void)approve;(void)effect;(void)err;(void)n;
    return AH_DENIED;
}

int main(void)
{
    dc_store *store = dc_open("state");
    assert(store);
    ah_tool_service base = {.ctx=store,.schema=schema,.check=miss}, tools;
    J *rows=json_object_new_array(), *args=json_object_new_object();
    char alias[65], raw[512], err[128];
    for (int i=0;i<128;i++) {
        snprintf(raw,sizeof raw,"{\"digest\":\"%020d%044d\",\"schema\":{\"name\":\"test\","
            "\"parameters\":{\"type\":\"object\"},\"deferLoading\":true},\"version\":\"1\"}",i,i);
        J *row=json_tokener_parse(raw);
        assert(dc_extension_tool_alias(row,alias));
        assert(!json_object_array_add(rows,row));
    }
    J *last=json_object_array_get_idx(rows,127);
    assert(!json_object_array_add(rows,json_object_get(last)));
    assert(!dc_extension_tools_open(store,"test",&base,rows,&tools));
    assert(!json_object_array_del_idx(rows,128,1));
    clock_t start=clock();
    for(int i=0;i<100;i++) {
        assert(dc_extension_tools_open(store,"test",&base,rows,&tools));
        J *list=tools.schema(tools.ctx);
        assert(json_object_array_length(list)==128);
        json_object_put(list);
        dc_extension_tools_close(&tools);
    }
    clock_t built=clock();
    assert(dc_extension_tools_open(store,"test",&base,rows,&tools));
    json_object_object_del(last,"schema");
    json_object_put(rows);
    int approval=0,effect=0;
    for(int i=0;i<50000;i++)
        assert(tools.check(tools.ctx,alias,args,&approval,&effect,err,sizeof err)==AH_DONE);
    assert(approval && effect);
    clock_t looked=clock();
    assert(tools.check(tools.ctx,"unknown",args,&approval,&effect,err,sizeof err)==AH_DENIED);
    for(int i=0;i<2;i++) {
        J *list=tools.schema(tools.ctx);
        J *fn=json_object_object_get(json_object_array_get_idx(list,127),"function");
        assert(!strcmp(json_object_get_string(json_object_object_get(fn,"name")),alias));
        assert(!json_object_object_get(fn,"deferLoading"));
        assert(json_object_object_get(fn,"parameters"));
        json_object_object_del(fn,"parameters");
        json_object_put(list);
    }
    struct rusage usage;
    assert(!getrusage(RUSAGE_SELF,&usage));
    printf("open_schema_ms=%.3f lookup_ms=%.3f maxrss=%ld\n",
        (built-start)*1000.0/CLOCKS_PER_SEC,(looked-built)*1000.0/CLOCKS_PER_SEC,usage.ru_maxrss);
    json_object_put(args);
    dc_extension_tools_close(&tools);
    dc_close(store);
}
