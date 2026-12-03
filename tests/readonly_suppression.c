#define _POSIX_C_SOURCE 200809L
#include "dunlin/compact/readonly_command.h"
#include "../dunlin-compact/platform/readonly_command_internal.h"
#include "dunlin/environment_inventory.h"
#include <json-c/json.h>
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
typedef struct json_object J;
static J *get(J *o,const char *key){J *v=NULL;assert(json_object_object_get_ex(o,key,&v));return v;}
static J *normalize(const char *command){J *a=json_object_new_object();json_object_object_add(a,"command",json_object_new_string(command));J *r=dc_readonly_command("shell",a);json_object_put(a);return r;}
int main(void){
 const char *accepted[]={"ls -d /opt/homebrew/bin/node /usr/local/bin/node 2>/dev/null; echo probe-done",
  "echo \"check-exit=$?\"; echo '$?'", "echo $? 2>&1", "echo literal >/dev/null 2>&1",
  "echo '$USER' 2>/dev/null && echo done", "echo \"$?$?\"; echo \"x\\$?\""};
 for(size_t i=0;i<sizeof accepted/sizeof *accepted;i++){J *p=dc_literal_shell_segments(accepted[i]);assert(p);json_object_put(p);}
 const char *bad[]={"echo x > out","echo x >>/dev/null","echo x 2>/tmp/out","echo x >/dev/null/out",
  "echo x 2>&2","echo x 3>/dev/null","echo x 2>&1foo","echo x 2>&1 >out","echo x 2>/dev/null extra",
  "echo x 2>/dev/null$(touch out)","echo `id`","echo $HOME","echo ${?}","echo $((1))","echo $(id)",
  "pwd $?","/tmp/echo $?","echo x | echo y","echo x & echo y","echo x\necho y","echo x </dev/null"};
 for(size_t i=0;i<sizeof bad/sizeof *bad;i++){J *p=dc_literal_shell_segments(bad[i]);if(p)fprintf(stderr,"unexpected parse: %s\n",bad[i]);assert(!p);json_object_put(p);}
 J *p=dc_literal_shell_segments("echo '$?' \"check-exit=$?\" \\$?");
 assert(!p); /* unquoted ? remains a wildcard when $ was escaped */
 p=dc_literal_shell_segments("echo '$?' \"check-exit=$?\"");
 J *positions=get(json_object_array_get_idx(p,0),"statusVariables");assert(json_object_array_length(positions)==1);
 J *at=json_object_array_get_idx(positions,0);assert(json_object_get_int(get(at,"argument"))==2&&json_object_get_int(get(at,"byteOffset"))==11);json_object_put(p);
 J *n=normalize("echo \"check-exit=$?\" 2>&1");assert(n&&strstr(json_object_get_string(get(n,"command")),"\"$?\""));json_object_put(n);
 n=normalize("echo '$?' >/dev/null");assert(n&&!strstr(json_object_get_string(get(n,"command")),"\"$?\""));json_object_put(n);
 n=normalize("ls -d /opt/homebrew/bin/node /usr/local/bin/node 2>/dev/null");assert(n);json_object_put(n);
 int directory=open(".",O_RDONLY|O_DIRECTORY);assert(directory>=0);
 J *names=json_tokener_parse("[\"sh\"]");J *facts=dl_environment_inventory(directory,"/bin:/usr/bin",NULL,names,NULL,32768);assert(facts);
 J *programs=get(facts,"programs"),*program=json_object_array_get_idx(programs,0);
 const char *path=json_object_get_string(get(program,"path"));assert(*path=='/');
 J *argv=json_object_new_array();json_object_array_add(argv,json_object_new_string(path));json_object_array_add(argv,json_object_new_string("--version"));
 assert(dc_inventory_program_probe(argv,NULL)==0&&dc_inventory_program_probe(argv,programs)==1);
 json_object_array_put_idx(argv,0,json_object_new_string("/tmp/model-claimed-program"));assert(!dc_inventory_program_probe(argv,programs));
 json_object_array_put_idx(argv,0,json_object_new_int(1));assert(!dc_inventory_program_probe(argv,programs));
 json_object_put(argv);json_object_put(facts);json_object_put(names);close(directory);
 puts("PASS independent unchanged C parser/inventory: exact suppression and echo status metadata, real observed path provenance; other redirects/substitution/variables/operators/unobserved paths denied");
}
