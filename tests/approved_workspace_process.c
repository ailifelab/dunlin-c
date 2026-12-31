#include "../desktop/project_files.h"

#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char operation[] =
    "0123456789abcdef0123456789abcdef"
    "fedcba9876543210fedcba9876543210";

typedef struct {
    struct stat root;
    const ah_hooks *hooks;
    const char *const *arguments;
    int include_status, cancelled, calls;
} context;

static uint64_t now(void *unused) {
    (void)unused;
    return 1;
}

static int cancelled(void *user) {
    return ((context *)user)->cancelled;
}

static ah_status receive(void *user,int fd,const char *id,const char *const argv[],
    int include_status,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out) {
    context *state=user;
    struct stat root;
    assert(!fstat(fd,&root));
    assert(root.st_dev==state->root.st_dev && root.st_ino==state->root.st_ino);
    assert(!strcmp(id,operation) && hooks==state->hooks && include_status==state->include_status);
    assert(cap==8192 && timeout==732 && *out==NULL);
    size_t i=0;
    for(;state->arguments[i];i++)assert(argv[i]&&!strcmp(argv[i],state->arguments[i]));
    assert(!argv[i]);
    assert((*out=strdup("fixture result"))!=NULL);
    state->calls++;
    return AH_EXEC_FAILED;
}

static void route(const ah_tool_service *service,int desktop,const char *id,const char *name,
    const char *json,context *state,ah_status expected) {
    struct json_object *args=json_tokener_parse(json);
    assert(args);
    char *out=NULL;
    int prior=state->calls;
    ah_status status=desktop
        ? dc_project_tools_approved_process(service,id,name,args,state->hooks,8192,732,receive,state,&out)
        : ah_posix_approved_process(service,id,name,args,state->hooks,8192,732,receive,state,&out);
    assert(status==expected && out);
    assert(state->calls==prior+(expected==AH_EXEC_FAILED));
    if(expected==AH_EXEC_FAILED)assert(!strcmp(out,"fixture result"));
    json_object_put(args);
    free(out);
}

int main(int argc,char **argv) {
    assert(argc==3);
    const char *root=argv[1],*moved=argv[2];
    assert(mkdir(root,0700)==0);
    context state={0};
    assert(stat(root,&state.root)==0);
    ah_hooks hooks={.user=&state,.now_ms=now,.cancelled=cancelled};
    state.hooks=&hooks;
    ah_tool_service direct,project,read_only;
    assert(ah_linux_tools(&direct,root)==0);
    assert(dc_project_tools_open(&project,root,"ask"));
    assert(dc_project_tools_open(&read_only,root,"readOnly"));
#ifdef __APPLE__
    assert(dc_project_tools_bound_reads(&project,root));
    dc_project_tools_require_isolated_commands(&project,0);
    struct json_object *base64=json_object_new_object(),*operands=json_object_new_array();
    char input[4096],output[4096];
    assert(snprintf(input,sizeof input,"%s/input",root)<(int)sizeof input);
    assert(snprintf(output,sizeof output,"%s/output",root)<(int)sizeof output);
    json_object_object_add(base64,"executable",json_object_new_string("/usr/bin/base64"));
    json_object_object_add(base64,"argv",operands);
    const char *absolute[]={"-i",input,"-o",output,NULL};
    for(size_t i=0;absolute[i];i++)json_object_array_add(operands,json_object_new_string(absolute[i]));
    const char *mapped[]={"/usr/bin/base64","-i","./input","-o","./output",NULL};
    state.arguments=mapped;
    route(&project,1,operation,"exec",json_object_to_json_string(base64),&state,AH_EXEC_FAILED);
    json_object_put(base64);
#endif
    assert(rename(root,moved)==0 && mkdir(root,0700)==0);

    const char *literal[]={ "/usr/bin/awk", "%s", "literal; $(false)", "", NULL };
    state.arguments=literal;
    const char *exec="{\"executable\":\"/usr/bin/awk\",\"argv\":[\"%s\",\"literal; $(false)\",\"\"]}";
    route(&direct,0,operation,"exec",exec,&state,AH_EXEC_FAILED);
    route(&project,1,operation,"exec",exec,&state,AH_EXEC_FAILED);
    route(&read_only,1,operation,"exec",exec,&state,AH_FAILED);
    route(&project,1,"bad-id","exec",exec,&state,AH_INVALID_ARGUMENTS);
    route(&direct,0,operation,"exec","{\"executable\":\"relative\",\"argv\":[]}",&state,AH_INVALID_ARGUMENTS);
    route(&project,1,operation,"exec","{\"executable\":\"/bin/rm\",\"argv\":[\"-rf\",\"/\"]}",&state,AH_DENIED);
    state.cancelled=1;
    route(&direct,0,operation,"exec",exec,&state,AH_CANCELLED);
    state.cancelled=0;
#ifdef __APPLE__
    assert(ah_linux_tool_enable(&direct,"shell",1)==0);
    const char *names[]={"exec","shell","shell"};
    const char *requests[]={
        "{\"executable\":\"/bin/touch\",\"argv\":[\"escaped\"]}",
        "{\"command\":\"printf escaped > escaped\"}",
        "{\"command\":\"xcodebuild -scheme Fixture -derivedDataPath Built > build.log\"}"
    };
    char manifest[4096];
    assert(snprintf(manifest,sizeof manifest,"%s/Package.swift",moved)<(int)sizeof manifest);
    FILE *package=fopen(manifest,"w");
    assert(package && fputs("// swift-tools-version: 5.9\n",package)>=0 && fclose(package)==0);
    for(size_t i=0;i<sizeof names/sizeof names[0];i++){
        struct json_object *args=json_tokener_parse(requests[i]);
        char *out=NULL;
        assert(args && direct.call(direct.ctx,names[i],args,&hooks,8192,732,&out)==AH_DENIED);
        assert(out && strstr(out,"authenticated local executor"));
        free(out);
        json_object_put(args);
    }
    assert(unlink(manifest)==0); /* Final rmdir also checks that nothing was written. */
    puts("PASS: macOS direct workspace and Xcode commands require authenticated isolation");
#endif
    assert(ah_linux_tool_enable(&direct,"exec",0)==0);
    route(&direct,0,operation,"exec",exec,&state,AH_FAILED);

    const char *shell[]={ "/bin/sh", "-c", "printf '%s' 'literal; text'; true", NULL };
    state.arguments=shell;
    state.include_status=1;
    route(&project,1,operation,"shell","{\"command\":\"printf '%s' 'literal; text'; true\"}",&state,AH_EXEC_FAILED);
    dc_project_tools_close(&read_only);
    dc_project_tools_close(&project);
    ah_linux_tools_close(&direct);
    assert(rmdir(root)==0 && rmdir(moved)==0);
    puts("PASS: bound root, literal command, forwarded operation and limits, project policy and no rejected dispatch");
    return 0;
}
