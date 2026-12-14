#define _DARWIN_C_SOURCE 1
#include "remote_ssh.h"
#include "dunlin/desktop.h"
#include <json-c/json.h>
#include <assert.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_ms(void) {
    struct timespec t;assert(!clock_gettime(CLOCK_MONOTONIC,&t));
    return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
}
typedef struct {uint64_t start;long after;int approvals;} host;
static int cancelled(void *p) {
    host *h=p;return h->after>=0 && now_ms()-h->start>=(uint64_t)h->after;
}
static int approve(void *p,const char *name,const char *args) {
    (void)name;(void)args;((host *)p)->approvals++;return 0;
}
static int descriptor_count(void) {
    int count=0;
    for(int fd=0;fd<4096;fd++)if(fcntl(fd,F_GETFD)>=0)count++;
    return count;
}
/* Standalone unchanged-source C host. It never authorizes anything: fixtures
 * supply already-admitted synthetic operation identities to exercise transport.
 * No dependency on the App, registry, runtime or model. */
int main(int argc,char **argv) {
    if(argc==4 && !strcmp(argv[1],"diagnose")) {
        struct json_object *a=json_tokener_parse(argv[3]),*out=json_object_new_object();char error[192];
        int match=dc_remote_ssh_request_detail(argv[2],a,error,sizeof error);
        json_object_object_add(out,"match",json_object_new_int(match));
        json_object_object_add(out,"reason",json_object_new_string(error));
        char *target=dc_ssh_class_target(argv[2],argv[3]);
        if(target)json_object_object_add(out,"target",json_tokener_parse(target));
        puts(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN));
        free(target);json_object_put(a);json_object_put(out);return 0;
    }
    if(argc==4 && !strcmp(argv[1],"classify")) {
        struct json_object *a=json_tokener_parse(argv[3]);
        printf("%d\n",dc_remote_ssh_request(argv[2],a));json_object_put(a);return 0;
    }
    if(argc!=8 || strcmp(argv[1],"execute"))return 2;
    struct json_object *a=json_tokener_parse(argv[3]);
    if(!a)return 3;
    const char *v[67]={0};
    if(!strcmp(argv[2],"shell")) {
        struct json_object *c=NULL;json_object_object_get_ex(a,"command",&c);
        if(!json_object_is_type(c,json_type_string))return 4;
        v[0]="/bin/sh";v[1]="-c";v[2]=json_object_get_string(c);
    } else {
        struct json_object *e=NULL,*items=NULL;
        json_object_object_get_ex(a,"executable",&e);json_object_object_get_ex(a,"argv",&items);
        if(!json_object_is_type(e,json_type_string) || !json_object_is_type(items,json_type_array) ||
            json_object_array_length(items)>64)return 5;
        v[0]=json_object_get_string(e);
        for(size_t i=0;i<json_object_array_length(items);i++) {
            struct json_object *s=json_object_array_get_idx(items,i);
            if(!json_object_is_type(s,json_type_string))return 6;
            v[i+1]=json_object_get_string(s);
        }
    }
    int fd=open(argv[4],O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    host h={.start=now_ms(),.after=strtol(argv[7],NULL,10)};
    ah_hooks hooks={.user=&h,.cancelled=cancelled,.approve=approve};
    char *result=NULL;
    int before=descriptor_count();
    ah_status status=dc_remote_ssh_execute(NULL,fd,
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",v,0,
        &hooks,(size_t)strtoul(argv[5],NULL,10),(unsigned)strtoul(argv[6],NULL,10),&result);
    struct json_object *o=json_object_new_object();
    json_object_object_add(o,"descriptor_delta",json_object_new_int(descriptor_count()-before));
    json_object_object_add(o,"status",json_object_new_int(status));
    json_object_object_add(o,"approvals",json_object_new_int(h.approvals));
    json_object_object_add(o,"result",result?json_tokener_parse(result):NULL);
    printf("%s\n",json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN));
    free(result);if(fd>=0)close(fd);json_object_put(o);json_object_put(a);
    return 0;
}
