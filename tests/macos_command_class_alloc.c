#include "dunlin/compact/readonly_command.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
static unsigned operation,fail_at;
static int fails(void){return ++operation==fail_at;}
int fixture_class_array_add(struct json_object *a,struct json_object *v){return fails()?-1:json_object_array_add(a,v);}
int fixture_class_object_add(struct json_object *o,const char *k,struct json_object *v){return fails()?-1:json_object_object_add(o,k,v);}
struct json_object *fixture_class_string(const char *s){return fails()?NULL:json_object_new_string(s);}
int main(void){
 struct json_object *args=json_tokener_parse("{\"command\":\"docker context ls\"}"),*value=NULL;
 assert(args);fail_at=0;operation=0;
 struct json_object *expected=dc_macos_command_class("shell",args,"/System","/System");assert(expected);
 assert(json_object_object_get_ex(expected,"target",&value));
 struct json_object *target=json_tokener_parse(json_object_get_string(value));assert(target&&json_object_array_length(target)==2);
 assert(!strcmp(json_object_get_string(json_object_array_get_idx(target,0)),"/System"));
 assert(json_object_equal(json_object_array_get_idx(target,1),args));json_object_put(target);
 unsigned operations=operation;
 for(unsigned i=1;i<=operations;i++){
  fail_at=i;operation=0;struct json_object *actual=dc_macos_command_class("shell",args,"/System","/System");
  if(actual&&!json_object_equal(actual,expected))fprintf(stderr,"incomplete authorization key at injected operation %u\n",i);
  assert(!actual||json_object_equal(actual,expected));json_object_put(actual);
 }
 json_object_put(expected);json_object_put(args);
 printf("PASS %u injected JSON construction boundaries: complete command key or no reusable authorization\n",operations);return 0;
}
