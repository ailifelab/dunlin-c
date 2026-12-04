#include "project_files.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
int main(int argc,char **argv) {
    assert(argc==2);
    const char *policies[]={"ask","readOnly","noTools"};
    const char *arguments[]={
        "{}", "{\"programs\":[]}",
        "{\"programs\":[\"sh\",\"g++\",\"_tool\",\"+tool\",\"a.b\",\"9bin\"]}",
        "{\"programs\":[\"Google Chrome\"]}", "{\"programs\":[\"sh\",\"sh\"]}",
        "{\"programs\":[\"/bin/sh\"]}", "{\"programs\":[\"../sh\"]}",
        "{\"programs\":[\"-v\"]}", "{\"programs\":[\".hidden\"]}",
        "{\"programs\":[\"a\\u0000b\"]}", "{\"programs\":[\"中文\"]}",
        "{\"programs\":[1]}", "{\"programs\":{}}", "{\"programs\":null}",
        "{\"programs\":1}", "{\"programs\":[],\"extra\":1}"
    };
    J *out=json_object_new_array();assert(out);
    for(size_t p=0;p<sizeof policies/sizeof *policies;p++) {
        ah_tool_service tools={0};assert(dc_project_tools_open(&tools,argv[1],policies[p]));
        for(size_t i=0;i<sizeof arguments/sizeof *arguments;i++) {
            J *args=json_tokener_parse(arguments[i]);assert(args);
            int approval=-1,effect=-1;char error[256]={0};
            ah_status status=tools.check(tools.ctx,"inspect_environment",args,&approval,&effect,error,sizeof error);
            assert(status==(p<2&&i<3?AH_DONE:AH_INVALID_ARGUMENTS));
            if(status==AH_DONE)assert(!approval&&!effect);
            J *row=json_object_new_object();assert(row);
            json_object_object_add(row,"policy",json_object_new_string(policies[p]));
            json_object_object_add(row,"case",json_object_new_int((int)i));
            json_object_object_add(row,"status",json_object_new_int(status));
            json_object_object_add(row,"approval",json_object_new_int(approval));
            json_object_object_add(row,"effect",json_object_new_int(effect));
            json_object_object_add(row,"error",json_object_new_string(error));
            json_object_array_add(out,row);json_object_put(args);
        }
        dc_project_tools_close(&tools);
    }
    puts(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN));json_object_put(out);
    return 0;
}
