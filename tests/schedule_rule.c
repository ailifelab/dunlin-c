#include "dunlin/schedule_rule.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

int main(int argc,char **argv)
{
    assert(argc==2);
    FILE *input=fopen(argv[1],"r");
    assert(input);
    char line[256];
    unsigned cases=0;
    while(fgets(line,sizeof line,input)){
        char id[64],method[8],kind[8],extra;
        int64_t value,target,now;
        assert(sscanf(line,"%63s %7s %7s %" SCNd64 " %" SCNd64 " %" SCNd64 " %c",
                      id,method,kind,&value,&target,&now,&extra)==6);
        assert(!strcmp(kind,"after")||!strcmp(kind,"at")||!strcmp(kind,"every"));
        dl_schedule_kind rule=!strcmp(kind,"after")?DL_SCHEDULE_AFTER:
            !strcmp(kind,"at")?DL_SCHEDULE_AT:DL_SCHEDULE_EVERY;
        dl_schedule_status status;
        int64_t occurrence=-123,next=-456;
        int has_next=0;
        if(!strcmp(method,"first")){
            status=dl_schedule_first(rule,value,now,&occurrence);
            if(status!=DL_SCHEDULE_OK)assert(occurrence==-123);
        }else{
            assert(!strcmp(method,"due"));
            dl_schedule_occurrence result={.occurrence_ms=-123,.next_ms=-456,.has_next=-1};
            status=dl_schedule_due(rule,value,target,now,&result);
            if(status==DL_SCHEDULE_OK){
                occurrence=result.occurrence_ms;
                has_next=result.has_next;
                next=result.next_ms;
            }else assert(result.occurrence_ms==-123&&result.next_ms==-456&&result.has_next==-1);
        }
        printf("{\"id\":\"%s\",\"accepted\":%s",id,status==DL_SCHEDULE_OK?"true":"false");
        if(status==DL_SCHEDULE_OK){
            printf(",\"occurrenceMs\":%" PRId64,occurrence);
            if(has_next)printf(",\"nextMs\":%" PRId64,next);
        }
        puts("}");
        cases++;
    }
    assert(cases==20&&!ferror(input));
    fclose(input);
    return 0;
}
