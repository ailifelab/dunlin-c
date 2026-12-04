#define _POSIX_C_SOURCE 200809L
#include "dunlin/compact/runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL %s:%d: %s\n",__FILE__,__LINE__,#x); return 1; } } while (0)
typedef struct { unsigned calls; int allow; const char *name, *args; } review;
static int request(void *raw,const char *name,const char *args) {
    review *r=raw;++r->calls;r->name=name;r->args=args;return r->allow;
}
int main(int argc,char **argv) {
    CHECK(argc==2);char root[4096];
    CHECK(snprintf(root,sizeof root,"%s/runtime-g1.XXXXXX",argv[1])<(int)sizeof root);
    CHECK(mkdtemp(root)&&!chdir(root));CHECK(!mkdir("work",0700)&&!mkdir("sessions",0700));
    printf("OWNED_RUN_ROOT=%s\n",root);fflush(stdout);
    FILE *f=fopen("config.json","w");CHECK(f);
    CHECK(fputs("{\"base_url\":\"http://127.0.0.1:9/v1\",\"model\":\"fixture\",\"workspace\":\"work\",\"session_dir\":\"sessions\",\"enabled_tools\":[\"echo\"]}",f)>=0);
    CHECK(!fclose(f));review r={0};ah_hooks hooks={.user=&r,.approve=request};char error[256];
    dunlin_runtime *runtime=dunlin_open("config.json",&hooks,error,sizeof error);
    if(!runtime)fprintf(stderr,"open: %s\n",error);CHECK(runtime);
    const dunlin_permission_v2 *policy=ak_get(dunlin_scope(runtime),"permission",2);CHECK(policy&&policy->adapter);
    CHECK(dunlin_set_permission_mode(runtime,DUNLIN_PERMISSION_AGENT));
    const char *allowed[]={"write_file","patch_file","mkdir_workspace"};
    const char *args[]={"{\"path\":\"note\",\"text\":\"x\"}","{\"path\":\"note\",\"old_text\":\"x\",\"new_text\":\"y\"}","{\"path\":\"out\"}"};
    for(unsigned i=0;i<3;i++) {
        if(policy->adapter->decide(policy->adapter->user,allowed[i],args[i])!=DUNLIN_PERMISSION_DECISION_ALLOW)fprintf(stderr,"expected auto-allow: %s\n",allowed[i]);
        CHECK(policy->adapter->decide(policy->adapter->user,allowed[i],args[i])==DUNLIN_PERMISSION_DECISION_ALLOW);
        CHECK(dunlin_permission_authorize(policy,allowed[i],args[i])&&r.calls==0);
    }
    const char *asked[]={"shell","exec","write","edit","write_file_extra","patch_file_extra","mkdir_workspace_extra","WRITE_FILE","read_file","unknown",""};
    for(unsigned i=0;i<sizeof asked/sizeof *asked;i++) {
        CHECK(policy->adapter->decide(policy->adapter->user,asked[i],"{}")==DUNLIN_PERMISSION_DECISION_ASK);
        unsigned before=r.calls;r.allow=0;
        CHECK(!dunlin_permission_authorize(policy,asked[i],"{}")&&r.calls==before+1&&!strcmp(r.name,asked[i])&&!strcmp(r.args,"{}"));
        r.allow=1;CHECK(dunlin_permission_authorize(policy,asked[i],"{}")&&r.calls==before+2);
    }
    CHECK(policy->adapter->decide(policy->adapter->user,NULL,"{}")==DUNLIN_PERMISSION_DECISION_ASK);
    CHECK(!dunlin_permission_authorize(policy,NULL,"{}")&&!dunlin_permission_authorize(policy,"write_file",NULL));
    dunlin_permission_v2 no_callback=*policy;no_callback.request=NULL;
    CHECK(!dunlin_permission_authorize(&no_callback,"shell","{\"command\":\"date\"}"));
    r.allow=0;CHECK(dunlin_set_permission_mode(runtime,DUNLIN_PERMISSION_REQUEST));
    unsigned before=r.calls;CHECK(!dunlin_permission_authorize(policy,"write_file",args[0])&&r.calls==before+1);
    CHECK(dunlin_set_permission_mode(runtime,DUNLIN_PERMISSION_FULL_ACCESS));before=r.calls;
    CHECK(dunlin_permission_authorize(policy,"shell","{}")&&r.calls==before);
    CHECK(!dunlin_set_permission_mode(runtime,(dunlin_permission_mode)99));
    dunlin_close(runtime);
    puts("PASS actual Runtime default adapter exact allow3; all other names ASK; fixture request allow/deny, NULL, request/full-access/no-callback unchanged. No tools, model or process effects invoked.");
    return 0;
}
