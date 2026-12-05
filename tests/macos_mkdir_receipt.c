#define _POSIX_C_SOURCE 200809L
#include "project_files.h"

#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef DUNLIN_TEST_MKDIR_ALLOCATION
static int fail_allocation;
static unsigned allocation_refusals;
void *dunlin_test_mkdir_malloc(size_t size) {
    if(fail_allocation){
        ++allocation_refusals;
        return NULL;
    }
    return malloc(size);
}
#endif

static int cancelled(void *user) {
    (void)user;
    return 1;
}

static int directory_exists(const char *root,const char *relative) {
    char path[4096];
    assert(snprintf(path,sizeof path,"%s/%s",root,relative)<(int)sizeof path);
    struct stat stat_result;
    if(lstat(path,&stat_result)==0)return S_ISDIR(stat_result.st_mode);
    assert(errno==ENOENT);
    return 0;
}

static ah_status create(ah_tool_service *service,const char *path,size_t cap,
                        const ah_hooks *hooks,char **output) {
    struct json_object *args=json_object_new_object();
    assert(args&&!json_object_object_add(args,"path",json_object_new_string(path)));
    int approval=0,effect=0;
    char error[256];
    assert(service->check(service->ctx,"mkdir_workspace",args,&approval,&effect,
                          error,sizeof error)==AH_DONE&&approval&&effect);
    ah_status status=service->call(service->ctx,"mkdir_workspace",args,hooks,cap,1000,output);
    json_object_put(args);
    return status;
}

static void prove_direct_route(ah_tool_service *tools,const char *root) {
    struct stat root_stat;
    assert(stat(root,&root_stat)==0);
    char device[32],inode[32];
    snprintf(device,sizeof device,"%ju",(uintmax_t)root_stat.st_dev);
    snprintf(inode,sizeof inode,"%ju",(uintmax_t)root_stat.st_ino);
    struct json_object *valid=json_tokener_parse("{\"path\":\"proof-only\"}");
    struct json_object *wrong_shape=json_tokener_parse("{\"path\":\"proof-only\",\"extra\":1}");
    struct json_object *wrong_path=json_tokener_parse("{\"path\":\"\"}");
    assert(dc_project_tools_mkdir_receipt_bound(tools,device,inode,valid)==255);
    assert(dc_project_tools_mkdir_receipt_bound(tools,device,"0",valid)==0);
    assert(dc_project_tools_mkdir_receipt_bound(tools,"",inode,valid)==0);
    assert(dc_project_tools_mkdir_receipt_bound(tools,device,inode,wrong_shape)==0);
    assert(dc_project_tools_mkdir_receipt_bound(tools,device,inode,wrong_path)==0);
    assert(dc_project_tools_mkdir_receipt_bound(tools,device,inode,NULL)==0);
    ah_tool_service wrapped=*tools;
    wrapped.call=NULL;
    assert(dc_project_tools_mkdir_receipt_bound(&wrapped,device,inode,valid)==0);
    const char *const policies[]={"readOnly","noTools"};
    for(size_t i=0;i<sizeof policies/sizeof *policies;i++){
        ah_tool_service denied={0};
        assert(dc_project_tools_open(&denied,root,policies[i]));
        assert(dc_project_tools_mkdir_receipt_bound(&denied,device,inode,valid)==0);
        dc_project_tools_close(&denied);
    }
    ah_tool_service unbound={0};
    assert(dc_project_tools_open(&unbound,"","ask"));
    assert(dc_project_tools_mkdir_receipt_bound(&unbound,device,inode,valid)==0);
    dc_project_tools_close(&unbound);
    assert(!directory_exists(root,"proof-only"));
    json_object_put(wrong_path);
    json_object_put(wrong_shape);
    json_object_put(valid);
    puts("native mkdir receipt proof requires the direct service, valid pinned roots and write policy PASS");
}

int main(int argc,char **argv) {
    assert(argc==2);
    const char *root=argv[1];
    ah_tool_service service={0};
    assert(dc_project_tools_open(&service,root,"ask"));
    prove_direct_route(&service,root);
    /* 91 excludes the terminating NUL. It is the largest original receipt
     * among these fixed body branches, including operational failure. */
    const size_t capacity=91;
    char *output=NULL;
#ifdef DUNLIN_TEST_MKDIR_ALLOCATION
    fail_allocation=1;
    assert(create(&service,"allocation-failed",capacity,NULL,&output)==AH_FAILED);
    fail_allocation=0;
    assert(allocation_refusals==1&&!output&&!directory_exists(root,"allocation-failed"));
    puts("native mkdir receipt allocation failure refuses before effect PASS");
#endif
    ah_status status=create(&service,"undersized",capacity-1,NULL,&output);
    int created=directory_exists(root,"undersized");
    printf("undersized status=%d created=%d bytes=%zu\n",status,created,output?strlen(output):0);
    int passed=status==AH_BUDGET&&!created&&output&&strlen(output)<capacity;
    free(output);
    output=NULL;

    status=create(&service,"zero",0,NULL,&output);
    created=directory_exists(root,"zero");
    printf("zero status=%d created=%d bytes=%zu\n",status,created,output?strlen(output):0);
    passed=passed&&status==AH_BUDGET&&!created&&(!output||!*output);
    free(output);
    output=NULL;

    assert(create(&service,"fitting",capacity,NULL,&output)==AH_DONE);
    assert(directory_exists(root,"fitting")&&output&&!strcmp(output,"Directory created in the bound workspace."));
    free(output);
    output=NULL;
    assert(create(&service,"fitting",capacity,NULL,&output)==AH_DONE);
    assert(output&&!strcmp(output,"Directory already exists in the bound workspace."));
    free(output);
    output=NULL;
    assert(create(&service,"absent/child",capacity,NULL,&output)==AH_TOOL_REPORTED_FAILURE);
    assert(!directory_exists(root,"absent")&&output&&!strcmp(output,
        "Use an existing project-relative parent. Symbolic links and other workspaces are excluded."));
    free(output);
    output=NULL;
    char alias[4096];
    assert(snprintf(alias,sizeof alias,"%s/alias",root)<(int)sizeof alias);
    assert(symlink("fitting",alias)==0);
    assert(create(&service,"alias/child",capacity,NULL,&output)==AH_TOOL_REPORTED_FAILURE);
    assert(!directory_exists(root,"fitting/child")&&output&&strlen(output)<=capacity);
    free(output);
    output=NULL;
    const ah_hooks stopped={.cancelled=cancelled};
    assert(create(&service,"cancelled",capacity,&stopped,&output)==AH_CANCELLED);
    assert(!directory_exists(root,"cancelled")&&output&&strlen(output)<=capacity);
    free(output);
    dc_project_tools_close(&service);
    if(passed)puts("native mkdir rejects inadequate receipt capacity before effect and retains exact fitting receipts PASS");
    return passed?0:1;
}
