/* 合成单文件核对 macOS 只读观察。反例只准入检查，不调用派发；正常例也拒绝执行器回退。 */
#include "project_files.h"
#include "dunlin/compact/readonly_command.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
typedef struct json_object J;
static const char *root,*label;
static char file[4096];
static ah_tool_service service;
static int failures,commands,snapshots,events;
#define EXPECT(expr) do{if(!(expr)){fprintf(stderr,"FAIL %s line=%d %s\n",label,__LINE__,#expr);failures++;}}while(0)
static J *get(J *o,const char *key){
    J *v=NULL;
    if(o)json_object_object_get_ex(o,key,&v);
    return v;
}
static const char *string(J *v){return v?json_object_get_string(v):"";}
static ah_status refuse(void *u,const char *name,J *args,const ah_hooks *h,size_t cap,unsigned ms,char **out){
    (void)u;(void)name;(void)args;(void)h;(void)cap;(void)ms;(void)out;
    commands++;
    return AH_DENIED;
}
static ah_status refuse_snapshot(void *u,int fd,const char *const av[],const char *input,
                                 const ah_hooks *h,size_t cap,unsigned ms,char **out){
    (void)u;(void)fd;(void)av;(void)input;(void)h;(void)cap;(void)ms;(void)out;
    snapshots++;
    return AH_DENIED;
}
static void event(void *u,const char *type,const char *text,size_t length){
    (void)u;(void)text;(void)length;
    if(!strcmp(type,"approval.readonly"))events++;
}
static J *args_for(const char *command){
    J *a=json_object_new_object();
    assert(a&&!json_object_object_add(a,"command",json_object_new_string(command)));
    return a;
}
static void fixture(const char *path){
    FILE *f=fopen(path,"wx");
    assert(f);
    for(int i=1;i<=600;i++)assert(fprintf(f,"row-%03d\n",i)>0);
    assert(!fclose(f));
}
static void good(const char *name,const char *script,const int *ranges,size_t cap){
    label=name;
    char command[8192],expected[16384]={0};
    int n=snprintf(command,sizeof command,"sed -n '%s' '%s'",script,file);
    assert(n>0&&(size_t)n<sizeof command);
    /* 按文件顺序独立计算预期行。交叠范围会为同一行各打印一次。 */
    size_t used=0;
    for(int line=1;line<=600;line++)for(int i=0;ranges[i];i+=2){
        if(line<ranges[i]||line>ranges[i+1])continue;
        int written=snprintf(expected+used,sizeof expected-used,"row-%03d\n",line);
        assert(written>0&&(size_t)written<sizeof expected-used);
        used+=(size_t)written;
    }
    J *args=args_for(command);
    J *plan=dc_macos_readonly_plan("shell",args,root,getenv("HOME"));
    int keep=dc_project_keeps_command(&service,"shell",args),approval=-1,effect=-1;
    char err[256]={0};
    ah_status rc=service.check(service.ctx,"shell",args,&approval,&effect,err,sizeof err);
    printf("READ %s keep=%d plan=%d check=%d approval=%d effect=%d",name,keep,!!plan,rc,approval,effect);
    J *argv=plan&&json_object_array_length(plan)==1?json_object_array_get_idx(plan,0):NULL;
    int pinned=argv&&json_object_array_length(argv)==4&&
        !strcmp(string(json_object_array_get_idx(argv,0)),"/usr/bin/sed")&&
        !strcmp(string(json_object_array_get_idx(argv,1)),"-n")&&
        !strcmp(string(json_object_array_get_idx(argv,2)),script)&&
        !strcmp(string(json_object_array_get_idx(argv,3)),file);
    EXPECT(pinned&&keep&&rc==AH_DONE&&!approval&&!effect);
    if(pinned&&keep&&rc==AH_DONE&&!approval&&!effect){
        char *raw=NULL;
        int was=events;
        ah_hooks hooks={.event=event};
        rc=service.call(service.ctx,"shell",args,&hooks,cap,5000,&raw);
        printf(" call=%d",rc);
        EXPECT(rc==AH_DONE&&raw&&strlen(raw)<=cap);
        J *answer=raw?json_tokener_parse(raw):NULL;
        EXPECT(!strcmp(string(get(answer,"execution")),"bounded_read_observation"));
        EXPECT(get(answer,"exit_code")&&!json_object_get_int(get(answer,"exit_code")));
        EXPECT(get(answer,"effectApplied")&&!json_object_get_boolean(get(answer,"effectApplied")));
        EXPECT(!json_object_get_boolean(get(answer,"inputSnapshot"))&&!get(answer,"sha256"));
        EXPECT(events==was+1&&commands==0&&snapshots==0);
        const char *output=string(get(answer,"output"));
        printf(" output_bytes=%zu",strlen(output));
        if(cap==512){
            EXPECT(json_object_get_boolean(get(answer,"outputLimitReached")));
            EXPECT(*output&&strlen(output)<used&&!strncmp(output,expected,strlen(output)));
        }else{
            EXPECT(get(answer,"outputLimitReached")&&!json_object_get_boolean(get(answer,"outputLimitReached")));
            EXPECT(!strcmp(output,expected));
        }
        json_object_put(answer);
        free(raw);
    }
    puts("");
    json_object_put(plan);
    json_object_put(args);
}
static void bad(const char *name,const char *format,const char *path,int expected_hash){
    label=name;
    char cmd[8192],err[256]={0};
    int len=snprintf(cmd,sizeof cmd,format,path);
    assert(len>0&&(size_t)len<sizeof cmd);
    J *args=args_for(cmd);
    if(expected_hash)assert(!json_object_object_add(args,"expected_sha256",json_tokener_parse("{\"pending.txt\":\"new\"}")));
    J *plan=dc_macos_readonly_plan("shell",args,root,getenv("HOME"));
    int approval=-1,effect=-1;
    ah_status rc=service.check(service.ctx,"shell",args,&approval,&effect,err,sizeof err);
    J *risk=dc_project_authorization_risk(&service,"shell",args);
    printf("GUARD %s plan=%d check=%d approval=%d effect=%d class=%s rule=%s hostMayApprove=%d\n",
        name,!!plan,rc,approval,effect,string(get(risk,"riskClass")),string(get(risk,"rule")),
        json_object_get_boolean(get(risk,"hostMayApprove")));
    EXPECT(!plan);
    EXPECT(rc!=AH_DONE||effect);
    if(expected_hash)EXPECT(rc==AH_DONE&&approval&&effect);
    json_object_put(risk);
    json_object_put(plan);
    json_object_put(args);
}
static void guards(void){
    /* 逐条比对原实现的准入、作用范围和审批分类。语法非法不表示允许实际运行。 */
    const char *matrix[][2]={
        {"write","sed -n '1,2p;3w touched' '%s'"},
        {"read-file","sed -n '1,2p;3r other.txt' '%s'"},
        {"execute","sed -n '1p;2e echo forbidden' '%s'"},
        {"substitution","sed -n '1p;2s/a/b/p' '%s'"},
        {"quit","sed -n '1p;2q' '%s'"},
        {"delete","sed -n '1p;2d' '%s'"},
        {"command-after-print","sed -n '1p;2p;w touched' '%s'"},
        {"in-place","sed -i '' -n '1p;2p' '%s'"},
        {"script-file","sed -n -f other.txt '%s'"},
        {"extra-expression","sed -n -e '1p;2p' -e '3w touched' '%s'"},
        {"extra-file","sed -n '1p;2p' '%s' other.txt"},
        {"missing-file","sed -n '1p;2p' '%s.missing'"},
        {"file-switch","sed -n '1p;2p' '%s'; printf x > touched"},
        {"redirect","sed -n '1p;2p' '%s' > touched"},
        {"suppress","sed -n '1p;2p' '%s' 2>/dev/null"},
        {"merge","sed -n '1p;2p' '%s' 2>&1"},
        {"first-blank","sed -n ';1p;2p' '%s'"},
        {"empty-item","sed -n '1p;;2p' '%s'"},
        {"empty-tail","sed -n '1p;2p;' '%s'"},
        {"zero","sed -n '1p;0,2p' '%s'"},
        {"leading-zero","sed -n '1p;02p' '%s'"},
        {"too-long","sed -n '1p;1000000p' '%s'"},
        {"extra-address","sed -n '1p;2,3,4p' '%s'"},
        {"missing-end","sed -n '1p;2,p' '%s'"},
        {"missing-print","sed -n '1p;2,3' '%s'"},
        {"regexp","sed -n '1p;/row/p' '%s'"},
        {"end-address","sed -n '1p;2,$p' '%s'"},
        {"end-no-start","sed -n '$p' '%s'"},
        {"end-blank","sed -n '2,$ p' '%s'"},
        {"end-extra","sed -n '2,$p;3p' '%s'"},
        {"end-write","sed -n '2,$p;w touched' '%s'"},
        {"end-subst","sed -n '2,$s/row/change/p' '%s'"},
        {"end-expansion","sed -n \"2,$p\" '%s'"},
        {"end-zero","sed -n '0,$p' '%s'"},
        {"end-code","sed -n '1,$p' '%s'; printf x > touched"},
        {"end-filter","cat '%s' | sed -n '2,$p'"},
        {"end-pipe","sed -n '2,$p' '%s' | head -n 1"},
        {"end-redirect","sed -n '2,$p' '%s' 2>/dev/null"},
        {"no-n","sed '1p;2p' '%s'"},
        {"shadow","./sed -n '1p;2p' '%s'"},
        {"nonliteral","sed -n \"1p;$RANGE\" '%s'"},
        {"pipeline-filter","cat '%s' | sed -n '1p;2p'"},
        {"pipeline-source","sed -n '1p;2p' '%s' | head -n 1"},
        {"unquoted","sed -n 1p;2p '%s'"},
    };
    for(size_t i=0;i<sizeof matrix/sizeof *matrix;i++)bad(matrix[i][0],matrix[i][1],file,0);
    bad("verified-hash","sed -n '1p;2p' '%s'",file,1);
    bad("protected","sed -n '1p;2p' '%s/.Env.local'",root,0);
    bad("link","sed -n '1p;2p' '%s/link.txt'",root,0);
    bad("directory","sed -n '1p;2p' '%s'",root,0);
    bad("dotdot","sed -n '1p;2p' '%s/../outside.txt'",root,0);
    bad("home","sed -n '1p;2p' '%s/other.txt'",getenv("HOME"),0);
    bad("end-expected","sed -n '2,$p' '%s'",file,1);
    bad("end-home","sed -n '2,$p' '%s/other.txt'",getenv("HOME"),0);
    bad("end-credential","sed -n '2,$p' '%s/.Env.local'",root,0);
    bad("end-link","sed -n '2,$p' '%s/link.txt'",root,0);
}
int main(int argc,char **argv){
    assert(argc==3&&argv[1][0]=='/'&&getenv("HOME"));
    root=argv[1];
    assert(!mkdir(root,0700)&&!chdir(root));
    assert(snprintf(file,sizeof file,"%s/sample file.txt",root)<(int)sizeof file);
    fixture(file);
    fixture("other.txt");
    fixture(".Env.local");
    fixture("../outside.txt");
    char home[4096];
    assert(snprintf(home,sizeof home,"%s/other.txt",getenv("HOME"))<(int)sizeof home);
    fixture(home);
    assert(!symlink("../outside.txt","link.txt"));
    assert(dc_project_tools_open(&service,root,"ask")&&dc_project_tools_bound_reads(&service,root));
    dc_project_tools_require_isolated_commands(&service,0);
    dc_project_tools_converged_surface(&service,1);
    dc_project_tools_command_runner(&service,NULL,refuse);
    dc_project_tools_probes(&service,NULL,refuse_snapshot,NULL);
    guards();
    if(!strcmp(argv[2],"check")){
        good("single","34p",(int[]){34,34,0},65536);
        good("single-range","34,54p",(int[]){34,54,0},65536);
        good("to-end","410,$p",(int[]){410,600,0},65536);
        good("last","600,$p",(int[]){600,600,0},65536);
        good("past-eof","701,$p",(int[]){701,701,0},65536);
        good("capped-eof","1,$p",(int[]){1,600,0},512);
        good("observed","34,54p;350,448p;551,566p",(int[]){34,54,350,448,551,566,0},65536);
        good("two","2,4p;8,11p",(int[]){2,4,8,11,0},65536);
        good("overlap","1p;3,6p;4p",(int[]){1,1,3,6,4,4,0},65536);
        good("four","2,3p;8,9p;11,12p;599,603p",(int[]){2,3,8,9,11,12,599,603,0},65536);
        good("budget","34,54p;350,448p;551,566p",(int[]){34,54,350,448,551,566,0},512);
    }
    label="finish";
    EXPECT(!commands&&!snapshots&&access("touched",F_OK)&&access("pending.txt",F_OK));
    printf("commands=%d snapshots=%d readonly_receipts=%d failures=%d\n",commands,snapshots,events,failures);
    dc_project_tools_close(&service);
    return failures?1:0;
}
