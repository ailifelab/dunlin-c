#define _POSIX_C_SOURCE 200809L
#include "dunlin/agent_progress.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static struct json_object *get(struct json_object *o,const char *k){struct json_object *v=NULL;json_object_object_get_ex(o,k,&v);return v;}
int main(void){char *line=NULL;size_t cap=0;ssize_t n;while((n=getline(&line,&cap,stdin))>0){if(n>1048576){free(line);return 2;}struct json_object *q=dunlin_json_parse(line,(size_t)n);if(!q){free(line);return 2;}struct json_object *v=dl_agent_progress_normalize(get(q,"input"),json_object_get_boolean(get(q,"parallel")),1048576,NULL,0),*r=json_object_new_object();if(!r){json_object_put(q);json_object_put(v);free(line);return 2;}json_object_object_add(r,"id",json_object_get(get(q,"id")));json_object_object_add(r,"accepted",json_object_new_boolean(v!=NULL));if(v)json_object_object_add(r,"value",v);puts(json_object_to_json_string_ext(r,JSON_C_TO_STRING_PLAIN));json_object_put(r);json_object_put(q);}free(line);return ferror(stdin)?2:0;}
