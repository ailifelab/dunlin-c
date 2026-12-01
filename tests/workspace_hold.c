#define _POSIX_C_SOURCE 200809L
#include "dunlin/compact/tools.h"
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t now(void *unused) {
    (void)unused;
    struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000+t.tv_nsec/1000000;
}
int main(int argc,char **argv) {
    ah_tool_service service;
    if(argc!=2 || ah_linux_tools(&service,argv[1]))return 2;
    if(ah_linux_tool_enable(&service,"shell",1))return 2;
    puts("ready");fflush(stdout);
    char *line=NULL;size_t size=0;ssize_t len;
    ah_hooks hooks={.now_ms=now};
    while((len=getline(&line,&size,stdin))>=0) {
        if(len && line[len-1]=='\n')line[len-1]=0;
        struct json_object *args=json_object_new_object();
        json_object_object_add(args,"command",json_object_new_string(line));
        char *out=NULL;
        ah_status st=service.call(service.ctx,"shell",args,&hooks,2048,60000,&out);
        struct json_object *reply=json_object_new_object();
        json_object_object_add(reply,"status",json_object_new_int(st));
        json_object_object_add(reply,"output",json_object_new_string(out?out:""));
        puts(json_object_to_json_string(reply));fflush(stdout);
        json_object_put(reply);free(out);json_object_put(args);
    }
    free(line);ah_linux_tools_close(&service);return 0;
}
