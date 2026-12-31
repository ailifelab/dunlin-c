/* Read the isolated data created by tests/person_session_purge.c.
 * Compile this consumer against both the original and candidate SDK. */
#include <dunlin/compact/runtime.h>
#include <dunlin/compact/http.h>
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static dunlin_http_result offline(void *ctx,const dunlin_http_request *request,long *status)
{
    (void)ctx; (void)request; (void)status;
    abort();
}

static void read_owner(dunlin_runtime *runtime,const char *owner,const char *want,const char *other)
{
    assert(dunlin_set_session_owner(runtime,owner));
    struct json_object *events=dunlin_session_events(runtime,"same",NULL,0);
    const char *order[]={"session.started","message.user","message.assistant","session.ended"};
    assert(events && json_object_array_length(events)==4);
    for (size_t i=0;i<4;i++) {
        struct json_object *event=json_object_array_get_idx(events,i);
        assert(!strcmp(json_object_get_string(json_object_object_get(event,"type")),order[i]));
    }
    const char *wire=json_object_to_json_string_ext(events,JSON_C_TO_STRING_PLAIN);
    assert(wire && strstr(wire,want) && !strstr(wire,other));
    puts(wire);
    json_object_put(events);
}

int main(int argc,char **argv)
{
    assert(argc==2 && !chdir(argv[1]));
    const dunlin_http_v1 transport={offline,NULL};
    char error[256];
    dunlin_runtime *runtime=dunlin_open_with_transports("flat.json",NULL,&transport,NULL,error,sizeof error);
    assert(runtime);
    read_owner(runtime,NULL,"LEGACY_FLAT","OWNED_FLAT");
    read_owner(runtime,"person-a","OWNED_FLAT","LEGACY_FLAT");
    assert(dunlin_set_session_owner(runtime,"person-b"));
    assert(!dunlin_session_events(runtime,"same",NULL,0));
    assert(!dunlin_close(runtime));
    return 0;
}
