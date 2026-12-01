#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "async_model.h"
#include "../../platform/tool_workers.h"
#ifdef DUNLIN_POSIX_TOOL_WORKERS
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

struct async_model_request {
    dunlin_tool_worker worker;
    atomic_bool cancelled, streaming;
    dunlin_model_fn complete;
    const dunlin_model_config *config;
    struct json_object *history, *schemas, *answer;
    dunlin_model_events observer;
    dunlin_model_status status;
    char error[512];
};

static int cancelled(void *user) {
    async_model_request *r=user;
    return atomic_load(&r->cancelled) ||
        (r->observer.cancelled && r->observer.cancelled(r->observer.user));
}

static void delta(void *user,const char *value,size_t size) {
    async_model_request *r=user;
    if(size)atomic_store(&r->streaming,1);
    r->observer.delta(r->observer.user,value,size);
}

static void *run(void *user) {
    async_model_request *r=user;
    const dunlin_model_events events={r,cancelled,r->observer.delta?delta:NULL};
    r->status=r->complete(r->config,r->history,r->schemas,&events,&r->answer,r->error,sizeof r->error);
    atomic_store(&r->worker.done,1);
    return NULL;
}

ah_status async_model_start(dunlin_model_fn complete,const dunlin_model_config *config,
    struct json_object *history,struct json_object *schemas,const dunlin_model_events *events,
    async_model_request **out) {
    if(!out)return AH_FAILED;
    *out=NULL;
    if(!complete||!config)return AH_FAILED;
    async_model_request *r=calloc(1,sizeof *r);
    if(!r)return AH_FAILED;
    atomic_init(&r->cancelled,0);
    atomic_init(&r->streaming,0);
    r->complete=complete;r->config=config;r->history=history;r->schemas=schemas;
    if(events)r->observer=*events;
    if(!dunlin_tool_worker_start(&r->worker,run,r)){free(r);return AH_FAILED;}
    *out=r;
    return AH_DONE;
}

async_model_state async_model_poll(async_model_request *r) {
    if(!r)return ASYNC_MODEL_ERROR;
    if(!atomic_load(&r->worker.done))return atomic_load(&r->streaming)?ASYNC_MODEL_STREAMING:ASYNC_MODEL_PENDING;
    return r->status==DUNLIN_MODEL_OK?ASYNC_MODEL_COMPLETE:
        r->status==DUNLIN_MODEL_CANCELLED?ASYNC_MODEL_CANCELLED:ASYNC_MODEL_ERROR;
}

dunlin_model_status async_model_complete(async_model_request *r,struct json_object **assistant,
    char *error,size_t size) {
    if(assistant)*assistant=NULL;
    if(!r||!assistant||!atomic_load(&r->worker.done))return DUNLIN_MODEL_INVALID;
    if(error&&size&&r->error[0])snprintf(error,size,"%s",r->error);
    if(r->status==DUNLIN_MODEL_OK){*assistant=r->answer;r->answer=NULL;}
    return r->status;
}

void async_model_cancel(async_model_request *r) {
    if(r)atomic_store(&r->cancelled,1);
}

void async_model_free(async_model_request *r) {
    if(!r)return;
    async_model_cancel(r);
    dunlin_tool_worker_join(&r->worker);
    json_object_put(r->answer);
    free(r);
}
#endif
