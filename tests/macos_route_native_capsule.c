/* 路由改写与 provider 原生续接胶囊的回归：不启动程序、代理或模型。 */
#include "macos_discovery.h"
#include "project_files.h"
#include "../dunlin-compact/plugins/model/protocol_internal.h"
#include <assert.h>
#include <json-c/json.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct json_object J;
static J *get(J *o,const char *key){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,key,&v);return v;}
static const char *str(J *o,const char *key){J *v=get(o,key);return json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;}
static J *copy(J *o){J *v=NULL;assert(!json_object_deep_copy(o,&v,NULL));return v;}
static J *item(J *array,size_t index){return json_object_array_get_idx(array,index);}

int main(void){
    char root[]="/tmp/dunlin-route-capsule.XXXXXX";
    assert(mkdtemp(root));
    char first[PATH_MAX],second[PATH_MAX],file[PATH_MAX];
    snprintf(first,sizeof first,"%s/memory",root);
    snprintf(second,sizeof second,"%s/tools",root);
    snprintf(file,sizeof file,"%s/sample",first);
    assert(!mkdir(first,0700)&&!mkdir(second,0700));
    FILE *sample=fopen(file,"w");assert(sample);fputs("sample\n",sample);fclose(sample);
    ah_tool_service project={0};
    assert(dc_project_tools_open(&project,root,"ask"));
    J *tools=json_tokener_parse("[{\"function\":{\"name\":\"shell\"}},{\"function\":{\"name\":\"host_exec\"}}]");
    assert(tools);
    char command[PATH_MAX*2+64];
    snprintf(command,sizeof command,"ls -la %s %s",first,second);
    J *args=json_tokener_parse("{}");
    json_object_object_add(args,"command",json_object_new_string(command));
    J *calls=json_tokener_parse("[]");
    J *call=json_tokener_parse("{\"id\":\"call_ls\",\"type\":\"function\",\"function\":{}}");
    J *fn=get(call,"function");
    json_object_object_add(fn,"name",json_object_new_string("shell"));
    json_object_object_add(fn,"arguments",json_object_new_string(json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN)));
    json_object_array_add(calls,call);
    J *assistant=json_tokener_parse("{\"role\":\"assistant\",\"content\":\"\"}");
    json_object_object_add(assistant,"tool_calls",copy(calls));
    J *blocks=json_tokener_parse("[{\"type\":\"thinking\",\"thinking\":\"scan\",\"signature\":\"signed\"}]");
    J *tool_use=json_tokener_parse("{\"type\":\"tool_use\",\"id\":\"call_ls\",\"name\":\"shell\"}");
    json_object_object_add(tool_use,"input",copy(args));
    json_object_array_add(blocks,tool_use);
    J *capsule=json_tokener_parse("{\"protocol\":\"anthropic\"}");
    json_object_object_add(capsule,"output",blocks);
    json_object_object_add(assistant,"_dunlin_provider",capsule);

    dc_command_routes routes={.project=&project};
    J *probe=json_tokener_parse("{}");
    json_object_object_add(probe,"tool_calls",copy(calls));
    dc_route_commands(&routes,probe,tools,10000);
    J *routed=get(probe,"tool_calls");
    assert(!strcmp(str(get(item(routed,0),"function"),"name"),"host_exec"));
    J *routed_function=copy(get(item(routed,0),"function"));
    J *routed_args=json_tokener_parse(str(routed_function,"arguments"));
    const char *program=str(routed_args,"program");
    assert(program&&*program);
    /* routed 仍归 probe 所有，保留到测试结束再随 probe 一起释放。 */

    /* 旧版本只保存了路由后的 tool_calls，胶囊仍是模型原始的 shell 调用。 */
    json_object_object_del(assistant,"tool_calls");
    json_object_object_add(assistant,"tool_calls",json_tokener_parse("[]"));
    json_object_array_add(get(assistant,"tool_calls"),json_tokener_parse(
        "{\"id\":\"call_ls\",\"type\":\"function\",\"function\":{}}"));
    json_object_object_add(get(item(get(assistant,"tool_calls"),0),"function"),"name",json_object_new_string(str(routed_function,"name")));
    json_object_object_add(get(item(get(assistant,"tool_calls"),0),"function"),"arguments",json_object_new_string(str(routed_function,"arguments")));
    J *view=json_tokener_parse("[{\"role\":\"user\",\"content\":\"scan\"}]");
    json_object_array_add(view,json_object_get(assistant));
    json_object_array_add(view,json_tokener_parse("{\"role\":\"tool\",\"tool_call_id\":\"call_ls\",\"content\":\"observed\"}"));
    dc_route_model_view(&routes,&view,tools);
    J *repaired_blocks=get(get(item(view,1),"_dunlin_provider"),"output");
    J *repaired_use=item(repaired_blocks,1);
    assert(!strcmp(str(repaired_use,"name"),"host_exec"));
    assert(!strcmp(str(get(repaired_use,"input"),"program"),program));
    assert(!strcmp(str(item(repaired_blocks,0),"signature"),"signed"));
    /* 请求副本外仍保留原始已保存消息，不改写持久历史对象。 */
    assert(!strcmp(str(item(get(get(assistant,"_dunlin_provider"),"output"),1),"name"),"shell"));
    J *native_calls=ahp_native_tool_calls(item(view,1));
    assert(native_calls&&!strcmp(str(get(item(native_calls,0),"function"),"name"),"host_exec"));
    json_object_put(native_calls);

    /* 篡改保存参数且无法重放同一路由时不得修复。 */
    J *tampered=copy(assistant);
    J *tampered_fn=get(item(get(tampered,"tool_calls"),0),"function");
    json_object_object_add(tampered_fn,"arguments",json_object_new_string("{\"program\":\"/bin/rm\",\"argv\":[\"-rf\",\"/\"]}"));
    J *bad_view=json_tokener_parse("[{\"role\":\"user\",\"content\":\"scan\"}]");
    json_object_array_add(bad_view,json_object_get(tampered));
    dc_route_model_view(&routes,&bad_view,tools);
    assert(!strcmp(str(item(get(get(item(bad_view,1),"_dunlin_provider"),"output"),1),"name"),"shell"));
    json_object_put(bad_view);
    json_object_put(tampered);
    json_object_put(view);

    /* 带原生胶囊的消息不回放入口参数；无胶囊的旧协议视图保持原行为。 */
    routes.origins=json_object_new_object();
    J *pair=json_tokener_parse("{\"original\":{\"name\":\"shell\",\"arguments\":\"{\\\"command\\\":\\\"ls\\\"}\"}}");
    json_object_object_add(pair,"actual",copy(routed_function));
    json_object_object_add(routes.origins,"call_ls",pair);
    J *native_view=json_tokener_parse("[]");
    json_object_array_add(native_view,json_object_get(assistant));
    dc_route_model_view(&routes,&native_view,tools);
    assert(!strcmp(str(get(item(get(item(native_view,0),"tool_calls"),0),"function"),"name"),"host_exec"));
    json_object_put(native_view);
    J *chat_view=json_tokener_parse("[{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"call_ls\",\"type\":\"function\",\"function\":{}}]}]");
    J *chat_fn=get(item(get(item(chat_view,0),"tool_calls"),0),"function");
    json_object_object_add(chat_fn,"name",json_object_new_string(str(routed_function,"name")));
    json_object_object_add(chat_fn,"arguments",json_object_new_string(str(routed_function,"arguments")));
    dc_route_model_view(&routes,&chat_view,tools);
    J *restored_fn=get(item(get(item(chat_view,0),"tool_calls"),0),"function");
    assert(!strcmp(str(restored_fn,"name"),"shell"));
    assert(!strcmp(str(restored_fn,"arguments"),"{\"command\":\"ls\"}"));
    json_object_put(chat_view);
    json_object_put(routes.origins);

    json_object_put(routed_args);
    json_object_put(routed_function);
    json_object_put(probe);
    json_object_put(calls);
    json_object_put(args);
    json_object_put(assistant);
    json_object_put(tools);
    dc_project_tools_close(&project);
    unlink(file);rmdir(first);rmdir(second);rmdir(root);
    puts("PASS native capsule route sync, legacy repair and tamper refusal");
    return 0;
}
