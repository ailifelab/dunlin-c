/* Link with desktop/extension_tools.c, discarding unused functions. The
 * request fixture returns fresh, unshared rows like model_tools(). */
#define _POSIX_C_SOURCE 200809L
#include "extension_tools.h"
#include "extensions.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

typedef struct json_object J;
static int count;
static char payload[4097];

J *dc_extensions_request(dc_store *store,J *request,const dc_hooks *hooks)
{
    assert(!store && !hooks && !strcmp(json_object_get_string(json_object_object_get(request,"op")),"extensions.tools"));
    J *result=json_object_new_object(),*items=json_object_new_array();
    json_object_object_add(result,"ok",json_object_new_boolean(count>=0));
    json_object_object_add(result,"data",items);
    for(int i=0;i<count;i++) {
        J *row=json_object_new_object();
        char name[32];
        snprintf(name,sizeof name,"name-%03d/工具",(i*37+3)%128);
        json_object_object_add(row,"name",json_object_new_string(name));
        json_object_object_add(row,"description",json_object_new_string(payload));
        assert(!json_object_array_add(items,row));
    }
    return result;
}

int main(void)
{
    count=-1;
    assert(!dc_extension_tools_snapshot(NULL));
    memset(payload,'p',sizeof payload-1);
    payload[12]='\n';
    clock_t start=clock();
    for(int round=0;round<42;round++) {
        count=round<2 ? round : 128;
        J *snapshot=dc_extension_tools_snapshot(NULL);
        assert(snapshot && json_object_array_length(snapshot)==(size_t)count);
        for(int i=0;i<count;i++) {
            J *row=json_object_array_get_idx(snapshot,i);
            char expected[32];
            snprintf(expected,sizeof expected,"name-%03d/工具",count==1 ? 3 : i);
            assert(!strcmp(expected,json_object_get_string(json_object_object_get(row,"name"))));
            assert(!strcmp(payload,json_object_get_string(json_object_object_get(row,"description"))));
        }
        json_object_put(snapshot);
    }
    struct rusage usage;
    assert(!getrusage(RUSAGE_SELF,&usage));
    printf("PASS snapshot empty/singleton/40x128 ordering, CPU_ms=%.3f peak_rss=%ld\n",
           (clock()-start)*1000.0/CLOCKS_PER_SEC,usage.ru_maxrss);
}
