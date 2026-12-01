#include "dunlin/local_index_host.h"
#include "dunlin/compact/json.h"

#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
typedef struct {
    const dc_index_callbacks *host;
    void *context;
    J *epoch;
    const char *wire_model;
    int requires_bearer;
    dc_local_embedding connection;
    dc_embed_result result;
} Worker;

static int stopped(void *raw)
{
    Worker *worker=raw;
    return worker->host->cancelled && worker->host->cancelled(worker->context);
}

static char *authorized_request(void *raw,int vector,const char *wire)
{
    Worker *worker=raw;
    if(!vector)return worker->host->request(worker->context,0,wire);
    J *request=dunlin_json_parse(wire,strlen(wire));
    if(!request)return NULL;
    const char *op=json_object_get_string(json_object_object_get(request,"op"));
    char *answer=NULL;
    if(op&&(!strcmp(op,"next")||!strcmp(op,"commit"))){
        J *name=json_object_new_string(!strcmp(op,"next")?"local.next":"local.commit");
        if(name){
            json_object_object_add(request,"op",name);
            json_object_object_add(request,"epoch",json_object_get(worker->epoch));
            answer=worker->host->request(worker->context,1,json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN));
        }
    }
    json_object_put(request);
    return answer;
}

static void release(void *raw,char *response)
{
    Worker *worker=raw;
    worker->host->release(worker->context,response);
}

static int embed(void *raw,const dc_index_binding *binding,const char *text,double *coefficients)
{
    Worker *worker=raw;
    if(worker->requires_bearer&&(!worker->connection.bearer||!*worker->connection.bearer))
        worker->result=DC_EMBED_AUTH;
    else worker->result=dc_local_embedding_generate(&worker->connection,worker->wire_model,text,
                                                    binding->dimensions,coefficients);
    return worker->result==DC_EMBED_OK;
}

dc_index_tick_result dc_local_index_tick(const dc_index_callbacks *host,void *context,
                                         const char *bearer,dc_embed_result *transport)
{
    if(transport)*transport=DC_EMBED_OK;
    if(!host||!host->request||!host->release)return DC_INDEX_INVALID;
    Worker worker={.host=host,.context=context};
    if(stopped(&worker))return DC_INDEX_CANCELLED;
    char *wire=host->request(context,1,"{\"op\":\"local.settings\"}");
    if(!wire)return DC_INDEX_STORE_FAILED;
    J *reply=dunlin_json_parse(wire,strlen(wire));
    host->release(context,wire);
    J *settings=json_object_object_get(reply,"data");
    dc_index_tick_result result=DC_INDEX_STORE_FAILED;
    if(json_object_get_boolean(json_object_object_get(reply,"ok"))){
        J *active=json_object_object_get(settings,"enabled");
        if(json_object_is_type(active,json_type_boolean)){
            result=DC_INDEX_DISABLED;
            if(json_object_get_boolean(active)){
                worker.epoch=json_object_object_get(settings,"epoch");
                worker.wire_model=json_object_get_string(json_object_object_get(settings,"wireModel"));
                int64_t port=json_object_get_int64(json_object_object_get(settings,"port"));
                J *ipv6=json_object_object_get(settings,"ipv6");
                if(!worker.wire_model||!json_object_is_type(worker.epoch,json_type_int)||
                   !json_object_is_type(ipv6,json_type_boolean)||port<1||port>65535)result=DC_INDEX_STORE_FAILED;
                else {
                    J *requires=json_object_object_get(settings,"requiresBearer");
                    worker.requires_bearer=json_object_get_boolean(requires);
                    if(requires&&!worker.requires_bearer)bearer=NULL;
                    worker.connection=(dc_local_embedding){.port=(uint16_t)port,
                        .ipv6=json_object_get_boolean(ipv6),.bearer=bearer,.context=&worker,.cancelled=stopped};
                    dc_index_binding binding={.enabled=1,
                        .model=json_object_get_string(json_object_object_get(settings,"model")),
                        .generation=json_object_get_int64(json_object_object_get(settings,"generation")),
                        .dimensions=(size_t)json_object_get_uint64(json_object_object_get(settings,"dimensions"))};
                    const dc_index_callbacks callbacks={authorized_request,release,embed,stopped};
                    result=dc_knowledge_index_tick(&binding,&callbacks,&worker);
                }
            }
        }
    }
    json_object_put(reply);
    if(transport)*transport=worker.result;
    return result;
}

static J *query_store(Worker *worker,J *request)
{
    if(stopped(worker))return NULL;
    char *wire=worker->host->request(worker->context,1,
        json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN));
    if(!wire)return NULL;
    J *response=dunlin_json_parse(wire,strlen(wire));
    worker->host->release(worker->context,wire);
    return response;
}

static J *query_vector(Worker *worker,J *request,J *settings,
                       int (*credential)(void *,const char *,const char **))
{
    const char *model=json_object_get_string(json_object_object_get(settings,"model"));
    const char *wire_model=json_object_get_string(json_object_object_get(settings,"wireModel"));
    const char *query=json_object_get_string(json_object_object_get(request,"query"));
    int64_t dims=json_object_get_int64(json_object_object_get(settings,"dimensions"));
    int64_t port=json_object_get_int64(json_object_object_get(settings,"port"));
    J *requires=json_object_object_get(settings,"requiresBearer");
    const char *token=NULL;
    if(!model||!wire_model||!query||dims<1||dims>4096||port<1||port>65535||stopped(worker))return NULL;
    if((!requires||json_object_get_boolean(requires))&&credential&&
       !credential(worker->context,model,&token))return NULL;
    if(json_object_get_boolean(requires)&&(!token||!*token))return NULL;
    J *current=query_store(worker,request);
    int unchanged=json_object_get_boolean(json_object_object_get(current,"ok"))&&
        json_object_equal(settings,json_object_object_get(current,"data"));
    json_object_put(current);
    if(!unchanged)return NULL;
    double *values=malloc((size_t)dims*sizeof *values);
    if(!values)return NULL;
    dc_local_embedding options={.port=(uint16_t)port,
        .ipv6=json_object_get_boolean(json_object_object_get(settings,"ipv6")),
        .bearer=token,.context=worker,.cancelled=stopped};
    dc_embed_result result=dc_local_embedding_generate(&options,wire_model,query,(size_t)dims,values);
    J *vector=NULL;
    if(result==DC_EMBED_OK&&!stopped(worker)){
        vector=json_object_new_array_ext((int)dims);
        for(int64_t i=0;vector&&i<dims;i++){
            J *coefficient=json_object_new_double(values[i]);
            if(!coefficient||json_object_array_add(vector,coefficient)){
                json_object_put(coefficient);
                json_object_put(vector);
                vector=NULL;
            }
        }
    }
    free(values);
    if(!vector)return NULL;
    const char *fields[]={"queryBinding","epoch","model","generation"};
    for(size_t i=0;i<sizeof fields/sizeof *fields;i++)
        json_object_object_add(request,fields[i],json_object_get(json_object_object_get(settings,fields[i])));
    return vector;
}

static char *query_rank(Worker *worker,J *request,J *settings,
                       int (*credential)(void *,const char *,const char **))
{
    J *vector=query_vector(worker,request,settings,credential);
    if(!vector)return NULL;
    json_object_object_add(request,"op",json_object_new_string("local.query"));
    json_object_object_add(request,"vector",vector);
    if(stopped(worker))return NULL;
    char *wire=worker->host->request(worker->context,1,
        json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN));
    if(!wire)return NULL;
    J *response=dunlin_json_parse(wire,strlen(wire));
    J *data=json_object_object_get(response,"data");
    const char *semantic=json_object_get_string(json_object_object_get(data,"semantic"));
    int fused=json_object_get_boolean(json_object_object_get(response,"ok"))&&semantic&&!strcmp(semantic,"used");
    json_object_put(response);
    if(fused&&!stopped(worker))return wire;
    worker->host->release(worker->context,wire);
    return NULL;
}

char *dc_local_index_query(const dc_index_callbacks *host,void *context,const char *page,
                           int (*credential)(void *,const char *,const char **))
{
    if(!host||!host->request||!host->release||!page||strlen(page)>1048576)return NULL;
    Worker worker={.host=host,.context=context};
    if(stopped(&worker))return NULL;
    J *request=dunlin_json_parse(page,strlen(page));
    const char *op=json_object_get_string(json_object_object_get(request,"op"));
    if(!op||strcmp(op,"knowledge.search.page")){json_object_put(request);return NULL;}
    char *wire=NULL;
    if(!json_object_object_get_ex(request,"cursor",NULL)){
        json_object_object_add(request,"op",json_object_new_string("local.query.settings"));
        J *response=query_store(&worker,request),*settings=json_object_object_get(response,"data");
        if(json_object_get_boolean(json_object_object_get(response,"ok"))&&
           json_object_get_boolean(json_object_object_get(settings,"enabled")))
            wire=query_rank(&worker,request,settings,credential);
        json_object_put(response);
    }
    json_object_put(request);
    if(!wire&&!stopped(&worker))wire=host->request(context,0,page);
    if(wire&&stopped(&worker)){host->release(context,wire);wire=NULL;}
    return wire;
}


char *dc_local_index_prepare_agent(const dc_index_callbacks *host,void *context,
                                   const char *chat,const char *prompt,
                                   int (*credential)(void *,const char *,const char **))
{
    if(!host||!host->request||!host->release||!chat||!prompt||
       strlen(chat)>128||strlen(prompt)>4096)return NULL;
    Worker worker={.host=host,.context=context};
    J *request=json_object_new_object();
    if(!request)return NULL;
    json_object_object_add(request,"op",json_object_new_string("agent.query.settings"));
    json_object_object_add(request,"chat",json_object_new_string(chat));
    json_object_object_add(request,"query",json_object_new_string(prompt));
    J *response=query_store(&worker,request),*settings=json_object_object_get(response,"data");
    J *vector=NULL;
    if(json_object_get_boolean(json_object_object_get(response,"ok"))&&
       json_object_get_boolean(json_object_object_get(settings,"enabled")))
        vector=query_vector(&worker,request,settings,credential);
    char *packet=NULL;
    if(vector){
        /* Keep only the model/epoch binding and coefficients across admission. */
        json_object_object_del(request,"op");
        json_object_object_del(request,"chat");
        json_object_object_del(request,"query");
        json_object_object_add(request,"vector",vector);
        if(!stopped(&worker)){
            const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
            if(wire){
                size_t length=strlen(wire)+1;
                packet=malloc(length);
                if(packet)memcpy(packet,wire,length);
            }
        }
    }
    json_object_put(response);
    json_object_put(request);
    return packet;
}
