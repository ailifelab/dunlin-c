#include "desktop_providers.h"

#ifdef DUNLIN_CLI_DESKTOP_SDK
#include "dunlin/compact/json.h"
#include "dunlin/desktop.h"
#include "dunlin/identity.h"
#include "dunlin/local_transport.h"
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <poll.h>
#include <time.h>

typedef struct json_object Json;
static Json *field(Json *object,const char *name) {
    Json *value=NULL;
    return json_object_object_get_ex(object,name,&value)?value:NULL;
}
static Json *reply(char *raw) {
    Json *object=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
    dc_free(raw);
    Json *result=json_object_get_boolean(field(object,"ok"))?json_object_get(field(object,"data")):NULL;
    json_object_put(object);
    return result;
}
static Json *selected(Json *identities) {
    if(!json_object_is_type(identities,json_type_array))return NULL;
    Json *selection=NULL;
    for(size_t index=0;index<json_object_array_length(identities);index++){
        Json *entry=json_object_array_get_idx(identities,index);
        if(!json_object_get_boolean(field(entry,"selected")))continue;
        if(selection||json_object_get_boolean(field(entry,"hidden"))||
           !json_object_is_type(field(entry,"id"),json_type_string)||
           !json_object_is_type(field(entry,"directory"),json_type_string)||
           !json_object_is_type(field(entry,"epoch"),json_type_int))return NULL;
        selection=entry;
    }
    return selection;
}
Json *cli_desktop_identity(const char *root){
    Json *snapshot=reply(dc_identity_snapshot(root)),*identity=json_object_get(selected(snapshot));
    json_object_put(snapshot);return identity;
}
static Json *public_rows(Json *rows,const char *const *names) {
    if(!json_object_is_type(rows,json_type_array))return NULL;
    Json *result=json_object_new_array();
    if(!result)return NULL;
    for(size_t index=0;index<json_object_array_length(rows);index++){
        Json *source=json_object_array_get_idx(rows,index),*row=json_object_new_object();
        if(!row){json_object_put(result);return NULL;}
        for(size_t column=0;names[column];column++){
            Json *value=field(source,names[column]);
            if(value&&(json_object_is_type(value,json_type_string)||json_object_is_type(value,json_type_boolean)))
                json_object_object_add(row,names[column],json_object_get(value));
        }
        json_object_array_add(result,row);
    }
    return result;
}
static int command_connect(const char *root,Json **identity) {
    *identity=NULL;
    Json *before=reply(dc_identity_snapshot(root)),*first=selected(before);
    if(!first){json_object_put(before);return -1;}
    char descriptor[4096];
    int length=snprintf(descriptor,sizeof descriptor,"%s/command-server.json",
                        json_object_get_string(field(first,"directory")));
    if(length<0||(size_t)length>=sizeof descriptor){json_object_put(before);return -1;}
    int error=0,peer=dc_local_connect(descriptor,"dunlin.command.local.v1",1000,&error);
    Json *after=reply(dc_identity_snapshot(root)),*last=selected(after);
    int unchanged=last&&json_object_equal(first,last);
    if(peer>=0&&!unchanged){close(peer);peer=-1;}
    if(peer>=0)*identity=json_object_get(first);
    json_object_put(after);json_object_put(before);
    return peer;
}
static Json *command_exchange(int peer,const char *operation,Json *arguments){
        char method[128];
        snprintf(method,sizeof method,"dunlin/command/%s",operation);
        Json *request=json_object_new_object();
        json_object_object_add(request,"jsonrpc",json_object_new_string("2.0"));
        json_object_object_add(request,"id",json_object_new_int(1));
        json_object_object_add(request,"method",json_object_new_string(method));
        json_object_object_add(request,"params",json_object_get(arguments));
        const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
        int error=0;
        char *raw=dc_local_request(peer,wire,strlen(wire),5000,&error);
        Json *response=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
        Json *result=NULL;
        if(json_object_is_type(response,json_type_object)&&
           json_object_is_type(field(response,"id"),json_type_int)&&
           json_object_get_int(field(response,"id"))==1)
            result=json_object_get(field(response,"error")?response:field(response,"result"));
        free(raw);json_object_put(response);json_object_put(request);
        return result;
}
Json *cli_desktop_command(const char *root,const char *operation,Json *arguments) {
    Json *identity=NULL;
    int peer=command_connect(root,&identity);
    if(peer<0)return NULL;
    Json *result=command_exchange(peer,operation,arguments);
    close(peer);json_object_put(identity);
    return result;
}
static int same_identity(const char *root,Json *identity){
    Json *snapshot=reply(dc_identity_snapshot(root)),*current=selected(snapshot);
    int same=current&&json_object_equal(current,identity);
    json_object_put(snapshot);return same;
}
static void print_review_arguments(const char *raw){
    /* Keep interactive terminal control and bidi formatting out of the
       prompt while retaining readable UTF-8 for ordinary file contents. */
    for(const unsigned char *p=(const unsigned char *)raw;*p;){
        if(*p<32||*p==127){fprintf(stderr,"\\x%02x",*p++);continue;}
        if(p[0]==0xc2&&p[1]>=0x80&&p[1]<=0x9f){
            fprintf(stderr,"\\u%04x",p[1]);p+=2;continue;
        }
        if(p[0]==0xe2&&((p[1]==0x80&&((p[2]>=0xaa&&p[2]<=0xae)||p[2]==0x8e||p[2]==0x8f))||
                       (p[1]==0x81&&p[2]>=0xa6&&p[2]<=0xa9))){
            fprintf(stderr,"\\u%04x",0x2000|((p[1]&63)<<6)|(p[2]&63));p+=3;continue;
        }
        fputc(*p++,stderr);
    }
}
static int review_input_ready(int peer,Json *query,const char *review,const char *digest,int timeout){
    struct pollfd input={STDIN_FILENO,POLLIN,0};
    while(timeout>0&&timeout<=120000){
        int ready=poll(&input,1,timeout<250?timeout:250);
        if(ready!=0)return ready>0&&(input.revents&POLLIN);

        /* Recheck the displayed proposal on the connection that presented it. */
        Json *reply=command_exchange(peer,"review.get",query),*data=field(reply,"data");
        const char *current_review=json_object_get_string(field(data,"review_id"));
        const char *current_digest=json_object_get_string(field(data,"digest"));
        int pending=json_object_get_boolean(field(reply,"ok"))&&current_review&&current_digest&&
            !strcmp(current_review,review)&&!strcmp(current_digest,digest);
        timeout=json_object_get_int(field(data,"remaining_ms"));
        json_object_put(reply);
        if(!pending){
            fputs("\nApproval no longer pending.\n",stderr);
            return 0;
        }
    }
    return 0;
}
int cli_desktop_review(const char *root,const char *task){
    if(!isatty(STDIN_FILENO)){fputs("Desktop approval requires an interactive terminal.\n",stderr);return 64;}
    Json *identity=NULL;
    int peer=command_connect(root,&identity);
    if(peer<0){fputs("Native desktop owner unavailable.\n",stderr);return 69;}
    int code=1;
    Json *query=json_object_new_object();
    json_object_object_add(query,"task_id",json_object_new_string(task));
    while(same_identity(root,identity)){
        Json *reply=command_exchange(peer,"review.get",query),*data=field(reply,"data");
        if(!json_object_get_boolean(field(reply,"ok"))){
            const char *error=json_object_get_string(field(data,"error"));
            fprintf(stderr,"Approval unavailable (%s).\n",error?error:"connection lost");
            json_object_put(reply);break;
        }
        const char *review=json_object_get_string(field(data,"review_id"));
        const char *state=json_object_get_string(field(data,"state"));
        if(!state||!strcmp(state,"completed")||!strcmp(state,"failed")||!strcmp(state,"cancelled")||
           !strcmp(state,"unknown")||!strcmp(state,"interrupted")||!strcmp(state,"waiting_budget")){
            if(state)fprintf(stderr,"Native task state: %s\n",state);
            code=state&&!strcmp(state,"completed")?0:1;
            json_object_put(reply);break;
        }
        if(!review){json_object_put(reply);struct timespec delay={0,250000000};nanosleep(&delay,NULL);continue;}
        const char *tool=json_object_get_string(field(data,"tool"));
        const char *arguments=json_object_get_string(field(data,"arguments"));
        const char *digest=json_object_get_string(field(data,"digest"));
        if(!tool||!arguments||!digest){json_object_put(reply);break;}
        fprintf(stderr,"\nNative tool %s\n",tool);print_review_arguments(arguments);
        fputs("\nAllow this exact call once? [y/N] ",stderr);fflush(stderr);
        int timeout=json_object_get_int(field(data,"remaining_ms"));
        char decision[16];
        if(!review_input_ready(peer,query,review,digest,timeout)||
           !fgets(decision,sizeof decision,stdin)||!same_identity(root,identity)){
            json_object_put(reply);break;
        }
        Json *answer=json_object_new_object();
        json_object_object_add(answer,"task_id",json_object_new_string(task));
        json_object_object_add(answer,"review_id",json_object_new_string(review));
        json_object_object_add(answer,"digest",json_object_new_string(digest));
        json_object_object_add(answer,"allow",json_object_new_boolean(!strcmp(decision,"y\n")||!strcmp(decision,"yes\n")));
        json_object_put(reply);reply=command_exchange(peer,"review.decide",answer);json_object_put(answer);
        int accepted=json_object_get_boolean(field(reply,"ok"));json_object_put(reply);
        if(!accepted){fputs("Decision expired or was not accepted.\n",stderr);break;}
    }
    json_object_put(query);json_object_put(identity);close(peer);return code;
}
Json *cli_desktop_providers(const char *root) {
    static const char *const provider_fields[]={"id","name","protocolName","authentication",NULL};
    static const char *const model_fields[]={"id","name","model","providerID","protocolName","chatVisible",NULL};
    Json *before=reply(dc_identity_snapshot(root)),*first=selected(before),*result=NULL;
    if(!first){json_object_put(before);return NULL;}
    Json *config=reply(dc_read_view(json_object_get_string(field(first,"directory")),"{\"op\":\"config.list\"}"));
    Json *after=reply(dc_identity_snapshot(root)),*last=selected(after);
    if(config&&last&&json_object_equal(field(first,"id"),field(last,"id"))&&
       json_object_equal(field(first,"epoch"),field(last,"epoch"))&&
       json_object_equal(field(first,"directory"),field(last,"directory"))&&
       json_object_is_type(field(config,"revision"),json_type_int)){
        Json *providers=public_rows(field(config,"providers"),provider_fields);
        Json *models=public_rows(field(config,"models"),model_fields);
        if(providers&&models)result=json_object_new_object();
        if(result){
            json_object_object_add(result,"identity",json_object_get(field(first,"id")));
            json_object_object_add(result,"revision",json_object_get(field(config,"revision")));
            json_object_object_add(result,"providers",providers);
            json_object_object_add(result,"models",models);
        }else{json_object_put(providers);json_object_put(models);}
    }
    json_object_put(after);json_object_put(config);json_object_put(before);
    return result;
}
#endif
