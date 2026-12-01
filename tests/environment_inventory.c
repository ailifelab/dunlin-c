#define _POSIX_C_SOURCE 200809L
#include "dunlin/environment_inventory.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
static struct json_object *get(struct json_object *o,const char *k){struct json_object *v=NULL;json_object_object_get_ex(o,k,&v);return v;}
static int cancel(void *p){(void)p;return 1;}
int main(int argc,char **argv){assert(argc==2);assert(!mkdir(argv[1],0700));int root=open(argv[1],O_RDONLY|O_DIRECTORY);assert(root>=0);assert(!mkdirat(root,"bin",0700));int fd=openat(root,"bin/fixture-tool",O_WRONLY|O_CREAT|O_EXCL,0700);assert(fd>=0);const char *script="#!/bin/sh\necho executed > should-not-exist\n";assert(write(fd,script,strlen(script))==(ssize_t)strlen(script));close(fd);assert(!symlinkat("fixture-tool",root,"bin/fixture-link"));
 struct json_object *names=json_tokener_parse("[\"fixture-tool\",\"fixture-link\",\"missing-tool\"]"),*o=dl_environment_inventory(root,"bin",NULL,names,NULL,8192);assert(o);struct json_object *rows=get(o,"programs");assert(json_object_array_length(rows)==3);assert(json_object_get_boolean(get(json_object_array_get_idx(rows,0),"available")));assert(json_object_get_boolean(get(json_object_array_get_idx(rows,1),"available")));assert(!json_object_get_boolean(get(json_object_array_get_idx(rows,2),"available")));assert(!strcmp(json_object_get_string(get(json_object_array_get_idx(rows,0),"path")),"bin/fixture-tool"));assert(faccessat(root,"should-not-exist",F_OK,0));json_object_put(o);
 assert(!dl_environment_inventory(root,"bin",NULL,names,NULL,32));ah_hooks h={.cancelled=cancel};assert(!dl_environment_inventory(root,"bin",NULL,names,&h,8192));
 const char *bad[]={"[\"../outside\"]","[\"--version\"]","[\"/bin/sh\"]","[\"x\",\"x\"]","[\"x\\u0000y\"]","[1]","{}"};for(size_t i=0;i<sizeof bad/sizeof *bad;i++){struct json_object *v=json_tokener_parse(bad[i]);assert(!dl_environment_programs_valid(v));json_object_put(v);}
 json_object_put(names);unlinkat(root,"bin/fixture-link",0);unlinkat(root,"bin/fixture-tool",0);unlinkat(root,"bin",AT_REMOVEDIR);close(root);assert(!rmdir(argv[1]));puts("PASS unchanged-source independent POSIX host: injected PATH/cwd, executable availability and symlinks without executing code, missing is an observation, invalid names/duplicates/NUL rejected, output budget and cancellation");return 0;}
