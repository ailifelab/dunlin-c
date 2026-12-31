/* 只验证普通聊天的旧命令如何选路，不启动程序、代理或远程连接。 */
#include "macos_discovery.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <string.h>

typedef struct json_object J;
static void expect(dc_command_routes *routes,J *tools,const char *name,const char *args,const char *expected){
    J *answer=json_tokener_parse("{\"tool_calls\":[{\"id\":\"call\",\"function\":{}}]}");
    J *call=json_object_array_get_idx(json_object_object_get(answer,"tool_calls"),0);
    J *fn=json_object_object_get(call,"function");
    json_object_object_add(fn,"name",json_object_new_string(name));
    json_object_object_add(fn,"arguments",json_object_new_string(args));
    dc_route_commands(routes,answer,tools,10000);
    const char *actual=json_object_get_string(json_object_object_get(fn,"name"));
    printf("%s %s -> %s (expected %s)\n",name,args,actual,expected);
    assert(!strcmp(actual,expected));
    if(!strcmp(name,expected))assert(!strcmp(args,json_object_get_string(json_object_object_get(fn,"arguments"))));
    json_object_put(answer);
}

int main(int argc,char **argv){
    assert(argc==3);
    setbuf(stdout,NULL);
    ah_tool_service project={0};
    dc_temporary_paths *paths=dc_temporary_paths_open();
    assert(paths&&dc_project_tools_open(&project,"","ask"));
    assert(dc_project_tools_temporary(&project,paths,"owned",argv[2],NULL,NULL));
    dc_command_routes routes={.project=&project,.ordinary=1,
        .targets=json_tokener_parse("[{\"name\":\"fixture\",\"user\":\"owned\",\"host\":\"127.0.0.1\"}]")};
    J *tools=json_tokener_parse("[{\"function\":{\"name\":\"host_exec\"}},{\"function\":{\"name\":\"ssh_exec\"}}]");
    expect(&routes,tools,"exec","{\"executable\":\"/usr/bin/cksum\",\"argv\":[\"sample\"]}","host_exec");
    expect(&routes,tools,"shell","{\"command\":\"ssh fixture hostname\"}","ssh_exec");
    expect(&routes,tools,"shell","{\"command\":\"cat '/outside/笔记 1.txt'\"}","shell");
    expect(&routes,tools,"exec","{\"executable\":\"/bin/cat\",\"argv\":[\"/outside/note.txt\"]}","exec");
    expect(&routes,tools,"exec","{\"executable\":\"/usr/bin/cksum\",\"argv\":[\"../note.txt\"]}","exec");
    expect(&routes,tools,"shell","{\"command\":\"cksum --file=/outside/note.txt\"}","shell");
    expect(&routes,tools,"host_exec","{\"program\":\"cat\",\"argv\":[\"/outside/note.txt\"]}","host_exec");
    json_object_put(tools);
    json_object_put(routes.targets);
    dc_project_tools_close(&project);
    dc_temporary_paths_close(paths);
    puts("PASS temporary scope, local and SSH aliases");
}
