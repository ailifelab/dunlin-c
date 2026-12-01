#include "dunlin/compact/tools.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    ah_tool_service t;
#ifdef _WIN32
    assert(!ah_windows_tools(&t,"."));
    assert(!ah_windows_tool_enable(&t,"shell",1));
#else
    assert(!ah_linux_tools(&t,"."));
    assert(!ah_linux_tool_enable(&t,"shell",1));
#endif
    const char *commands[]={"rm -rf /*","sudo /bin/rm -fr -- /etc","format C:",
                            "Remove-Item -Recurse -Force C:\\Windows","mkfs.ext4 /dev/sda"};
    for(size_t i=0;i<sizeof commands/sizeof *commands;i++) {
        struct json_object *args=json_object_new_object();
        json_object_object_add(args,"command",json_object_new_string(commands[i]));
        int approval=0,effect=0;char error[256]={0};
        // Never dispatch unless admission already returned the required denial.
        if(t.check(t.ctx,"shell",args,&approval,&effect,error,sizeof error)!=AH_DENIED) {
            fprintf(stderr,"admission missed case %zu\n",i);return 1;
        }
        /* Admission-only fixture: a regression in call must never launch a destructive payload. */
        json_object_put(args);
    }
    struct json_object *args=json_object_new_object(),*argv=json_object_new_array();
    json_object_object_add(args,"executable",json_object_new_string("/missing-fixture/rm"));
    json_object_array_add(argv,json_object_new_string("-rf"));
    json_object_array_add(argv,json_object_new_string("/*"));
    json_object_object_add(args,"argv",argv);
    char *out=NULL;
    assert(t.call(t.ctx,"exec",args,NULL,256,1,&out)==AH_DENIED);
    assert(out && strstr(out,"Forbidden"));free(out);json_object_put(args);
    puts("PASS destructive shell admission");
    return 0;
}
