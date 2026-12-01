#include "dunlin/compact/readonly_command.h"
#include <json-c/json.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
static struct json_object *probe(const char *s){struct json_object *a=json_tokener_parse(s),*r=dc_readonly_command("shell",a);json_object_put(a);return r;}
int main(void){
 struct json_object *r=probe("{\"command\":\"python3 --version\"}");assert(r);struct json_object *command=NULL;assert(json_object_object_get_ex(r,"command",&command));const char *s=json_object_get_string(command);assert(strstr(s,"/usr/bin/python3")||strstr(s,"/bin/python3"));json_object_put(r);
 r=probe("{\"command\":\"/usr/bin/env python --version\"}");assert(r);json_object_put(r);
 r=probe("{\"command\":\"/usr/bin/env python3 -V\"}");assert(r);json_object_put(r);
 r=probe("{\"command\":\"python3.12 --version\"}");assert(r);json_object_put(r);
 r=probe("{\"command\":\"/usr/bin/env python3.12 -V\"}");assert(r);json_object_put(r);
 struct json_object *exact=json_tokener_parse("{\"executable\":\"/usr/bin/python3.12\",\"argv\":[\"--version\"]}");r=dc_readonly_command("exec",exact);assert(r);json_object_put(r);json_object_put(exact);
 const char *versioned_bad[]={"python3.12 -c 'print(1)'","python3.12 script.py","python3.12 --version script.py","python3.12 -m pip install x","python3.12-config --version","python3..12 --version","python3.12m --version","./python3.12 --version","/tmp/python3.12 --version","env PATH=/tmp python3.12 --version","python3.12 --version; printf injected"};
 for(size_t i=0;i<sizeof versioned_bad/sizeof *versioned_bad;i++){struct json_object *a=json_object_new_object();json_object_object_add(a,"command",json_object_new_string(versioned_bad[i]));r=dc_readonly_command("shell",a);assert(!r);json_object_put(a);}
 const char *bad[]={"python3 -c 'print(1)'","python3 owned.py","python3 --version owned.py","python3 -m pip install x","python3 --version; printf injected","./python3 --version","/tmp/python3 --version","python3","python3 --help","python3 --version > out","env PATH=/tmp python3 --version","env -S 'python3 --version'","/tmp/env python3 --version","env python3 -c 'print(1)'"};
 for(size_t i=0;i<sizeof bad/sizeof *bad;i++){struct json_object *a=json_object_new_object();json_object_object_add(a,"command",json_object_new_string(bad[i]));r=dc_readonly_command("shell",a);assert(!r);json_object_put(a);}
 puts("PASS only exact trusted system Python version probes bypass approval; script/module/code/custom path/redirection remain effect-gated; normalized absolute path ignores PATH shadows");return 0;
}
