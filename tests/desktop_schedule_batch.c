/* Real desktop offer, no model, credentials or external effects. */
#include "schedules.h"
#include "internal.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
static size_t in_use(void)
{
    malloc_statistics_t stats;
    malloc_zone_statistics(NULL,&stats);
    return stats.size_in_use;
}
#endif

static void configure(dc_store *store, const char *input)
{
    char *reply=dc_workspace_request(store,input);
    assert(reply&&strstr(reply,"\"ok\":true"));
    dc_free(reply);
}

int main(int argc,char **argv)
{
    assert(argc==3);
    dc_store *store=dc_open(argv[1]);
    assert(store&&dc_add_chat(store,"test","Test",argv[2]));
    configure(store,"{\"op\":\"config.save\",\"revision\":0,\"providers\":[],\"models\":["
        "{\"id\":\"fixture\",\"name\":\"Fixture\",\"model\":\"fixture\",\"protocolName\":\"chat\","
        "\"endpoint\":\"http://127.0.0.1:1/v1\",\"maxOutput\":512,\"authentication\":\"none\"}]}");
    configure(store,"{\"op\":\"chats.update\",\"id\":\"test\",\"field\":\"model\",\"value\":\"fixture\"}");
    char prompt[16385];
    dl_schedule_scope scope={"local","test"};
    dl_schedule_definition def={"Reminder",prompt,"{\"kind\":\"at\",\"utcMs\":60000}",60000,0};
    for(int i=0;i<64;i++){
        char id[16];
        snprintf(id,sizeof id,"id-%02d",i);
        memset(prompt,'a'+i%26,sizeof prompt-1);
        prompt[sizeof prompt-1]=0;
        assert(dl_schedule_store_add(store->db,scope,id,&def,0)==DL_SCHEDULE_STORE_OK);
    }
    int changes=sqlite3_total_changes(store->db);
    for(int pass=0;pass<3;pass++){
        dc_schedule_batch batch={0};
#ifdef __APPLE__
        size_t start=in_use();
#endif
        assert(!dc_schedule_offer(store,"test","fixture",60000,&batch));
#ifdef __APPLE__
        printf("batch bytes %zu live malloc delta %lld\n",sizeof batch,(long long)in_use()-(long long)start);
#endif
        assert(batch.count==3);
        const char *p=batch.prompt;
        for(size_t i=0;i<batch.count;i++){
            const char *prefix=i?"\n\n[Scheduled reminder] Reminder\n":"[Scheduled reminder] Reminder\n";
            assert(!strncmp(p,prefix,strlen(prefix)));
            p+=strlen(prefix);
            for(int j=0;j<16384;j++)assert(*p++=='a'+(int)i);
            char id[16];
            snprintf(id,sizeof id,"id-%02d",(int)i);
            assert(!strcmp(batch.deliveries[i].id,id)&&batch.deliveries[i].revision==1);
        }
        assert(!*p);
        dc_schedule_batch_clear(&batch);
    }
    assert(sqlite3_total_changes(store->db)==changes);
    assert(sqlite3_exec(store->db,"UPDATE session_schedules SET rule='{}' WHERE id='id-01'",NULL,NULL,NULL)==SQLITE_OK);
    dc_schedule_batch bad={0};
    const char *error=dc_schedule_offer(store,"test","fixture",60000,&bad);
    assert(error&&!strcmp(error,"schedule_unusable_rule"));
    dc_schedule_batch_clear(&bad);
    dc_close(store);
    puts("PASS repeated offers preserve three complete prompts and IDs without consuming them");
}
