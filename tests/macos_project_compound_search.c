/* 仅链接真实 macOS 项目服务。只派发已确认无审批和无副作用的正例，反例只观察分类。 */
#include "project_files.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct json_object J;
static int errors,runners;
static ah_tool_service service;
static ah_status refuse(void *ctx,const char *tool,J *args,const ah_hooks *h,size_t cap,unsigned ms,char **out){
    (void)ctx;(void)tool;(void)args;(void)h;(void)cap;(void)ms;(void)out;
    runners++;
    return AH_DENIED;
}
static void fixture(const char *path,const char *value){
    FILE *f=fopen(path,"wx");
    assert(f&&fputs(value,f)>=0&&!fclose(f));
}
enum kind { COMPOUND, SINGLE, GUARD, HASH };
static void check(const char *name,const char *cmd,enum kind kind,const char *prefix){
    J *args=json_object_new_object();
    assert(args&&!json_object_object_add(args,"command",json_object_new_string(cmd)));
    if(kind==HASH)assert(!json_object_object_add(args,"expected_sha256",json_tokener_parse("{\"created.txt\":\"new\"}")));
    int approval=-1,effect=-1;
    char err[256]={0};
    ah_status rc=service.check(service.ctx,"shell",args,&approval,&effect,err,sizeof err);
    int guard=kind==GUARD||kind==HASH;
    printf("%s %-17s rc=%d approval=%d effect=%d",guard?"GUARD":"READ",name,rc,approval,effect);
    int ok=0;
    if(guard){
        ok=rc==AH_DONE&&effect==1&&approval==1;
    }else if(kind==COMPOUND&&rc==AH_TOOL_UNAVAILABLE){
        ok=!approval&&!effect&&strstr(err,"not started")&&strstr(err,"rg")&&strstr(err,"one path");
        printf(" missing=%d",ok);
    }else if(rc==AH_DONE&&!approval&&!effect){
        char *raw=NULL;
        ah_status called=service.call(service.ctx,"shell",args,NULL,65536,2500,&raw);
        ok=called==AH_DONE&&raw&&strstr(raw,"def _record_entry")&&strstr(raw,"Key = 17")&&
           !strstr(raw,"OMITTED_LINE")&&(!prefix||strstr(raw,prefix))&&!runners;
        printf(" called=%d exact=%d",called,ok);
        free(raw);
    }
    printf(" %s\n",ok?"PASS":"FAIL");
    if(!ok)errors++;
    json_object_put(args);
}
/* 退出码 1 是 grep 的无匹配，2 是表达式错误。两者都保留，且不得生成写入回执。 */
static void observed(const char *label,const char *cmd,int code,const char *output){
    J *args=json_object_new_object();
    assert(args&&!json_object_object_add(args,"command",json_object_new_string(cmd)));
    int approval=-1,effect=-1;
    char err[256]={0};
    ah_status rc=service.check(service.ctx,"shell",args,&approval,&effect,err,sizeof err);
    int ok=rc==AH_DONE&&!approval&&!effect;
    char *raw=NULL;
    if(ok){
        rc=service.call(service.ctx,"shell",args,NULL,65536,2500,&raw);
        J *reply=raw?json_tokener_parse(raw):NULL,*ec=NULL,*value=NULL,*effect_flag=NULL,*route=NULL;
        ok=rc==(code?AH_EXEC_FAILED:AH_DONE)&&reply&&
            json_object_object_get_ex(reply,"execution",&route)&&!strcmp(json_object_get_string(route),"bounded_read_observation")&&
            json_object_object_get_ex(reply,"exit_code",&ec)&&json_object_get_int(ec)==code&&
            json_object_object_get_ex(reply,"effectApplied",&effect_flag)&&!json_object_get_boolean(effect_flag)&&
            json_object_object_get_ex(reply,"output",&value)&&(!output||!strcmp(json_object_get_string(value),output))&&!runners;
        json_object_put(reply);free(raw);
    }
    printf("OBS %s rc=%d approval=%d effect=%d expected_exit=%d %s\n",label,rc,approval,effect,code,ok?"PASS":"FAIL");
    if(!ok)errors++;
    json_object_put(args);
}
static void predicate(const char *label,const char *cmd,int code,int miss){
    J *args=json_object_new_object();
    assert(args&&!json_object_object_add(args,"command",json_object_new_string(cmd)));
    int approval=-1,effect=-1;
    char err[256]={0},*raw=NULL;
    assert(service.check(service.ctx,"shell",args,&approval,&effect,err,sizeof err)==AH_DONE&&!approval&&!effect);
    ah_status rc=service.call(service.ctx,"shell",args,NULL,65536,2500,&raw);
    J *reply=raw?json_tokener_parse(raw):NULL,*ec=NULL,*matched=NULL;
    assert(reply&&!runners&&json_object_object_get_ex(reply,"exit_code",&ec)&&json_object_get_int(ec)==code);
    int tagged=json_object_object_get_ex(reply,"matched",&matched);
    assert(tagged==miss&&(!miss||(json_object_is_type(matched,json_type_boolean)&&!json_object_get_boolean(matched))));
    assert(rc==(miss?AH_TOOL_SEARCH_MISS:AH_EXEC_FAILED));
    printf("PREDICATE %s status=%d exit=%d miss=%d PASS\n",label,rc,code,miss);
    json_object_put(reply);free(raw);json_object_put(args);
}
#define TAIL "rg -n 'def |Key|_record_entry' src/target.py"
int main(int argc,char **argv){
    assert(argc==2&&argv[1][0]=='/'&&access("/opt/homebrew/bin/rg",X_OK)&&access("/usr/bin/rg",X_OK)&&access("/bin/rg",X_OK));
    assert(!mkdir(argv[1],0700)&&!chdir(argv[1])&&!mkdir("src",0700));
    fixture("src/target.py","def _record_entry():\nOMITTED_LINE\nKey = 17\n");
    fixture("src/list-marker","prefix-token\n");
    fixture("list-marker","prefix-token\n");
    assert(dc_project_tools_open(&service,argv[1],"ask")&&dc_project_tools_bound_reads(&service,argv[1]));
    dc_project_tools_require_isolated_commands(&service,0);
    dc_project_tools_converged_surface(&service,1);
    dc_project_tools_command_runner(&service,NULL,refuse);
    char absolute[8192];
    assert(snprintf(absolute,sizeof absolute,"ls %s/src; rg -n 'def |Key|_record_entry' %s/src/target.py",argv[1],argv[1])<(int)sizeof absolute);
    check("ls-absolute",absolute,COMPOUND,"list-marker");
    check("ls-relative","ls src; " TAIL,COMPOUND,"list-marker");
    check("ls-no-operand","ls; " TAIL,COMPOUND,"list-marker");
    check("ls-options","ls -la src; " TAIL,COMPOUND,"list-marker");
    check("grep","grep -n prefix src/list-marker; " TAIL,COMPOUND,"prefix-token");
    check("cat","cat src/list-marker; " TAIL,COMPOUND,"prefix-token");
    check("many","ls src; cat src/list-marker; " TAIL,COMPOUND,"prefix-token");
    check("sed-existing","sed -n '1p' src/list-marker; " TAIL,COMPOUND,"prefix-token");
    check("single-existing",TAIL,SINGLE,NULL);
    check("regex-alternative","rg -n \"Absent=='x'|entry\\(\\):$|^Key = 17$\" src/target.py",SINGLE,NULL);
    check("regex-end","rg -n \"(entry\\(\\):$)|^Key = 17$\" src/target.py",SINGLE,NULL);
    check("regex-anchored-missing","ls src; rg -n \"Key$|Other$\" src/target.py",COMPOUND,"list-marker");
    check("regex-variable","rg -n \"Key$home|Other$\" src/target.py",GUARD,NULL);
    check("regex-braces","rg -n \"Key${home}|Other$\" src/target.py",GUARD,NULL);
    check("regex-parens","rg -n \"Key$(printf x)|Other$\" src/target.py",GUARD,NULL);
    check("regex-dollar","rg -n \"Key$$|Other$\" src/target.py",GUARD,NULL);
    check("regex-status","rg -n \"Key$?|Other$\" src/target.py",GUARD,NULL);
    check("write","printf hello > created.txt; " TAIL,GUARD,NULL);
    check("edit","sed -i '' 's/17/18/' src/target.py; " TAIL,GUARD,NULL);
    check("redirect-first","ls src > created.txt; " TAIL,GUARD,NULL);
    check("redirect-last","ls src; " TAIL " > created.txt",GUARD,NULL);
    check("redirect-read","cat < src/list-marker; " TAIL,GUARD,NULL);
    check("fallback","ls src; " TAIL " || grep Key src/target.py",GUARD,NULL);
    check("fallback-prefix","ls src || " TAIL,GUARD,NULL);
    check("cd","cd src; rg -n Key target.py",GUARD,NULL);
    check("pipe-prefix","ls src | head -n 1; " TAIL,GUARD,NULL);
    check("pipe-tail","ls src; " TAIL " | cat",GUARD,NULL);
    check("assignment","X=1 ls src; " TAIL,GUARD,NULL);
    check("shadow","./ls src; " TAIL,GUARD,NULL);
    check("explicit-rg","ls src; ./rg -n Key src/target.py",GUARD,NULL);
    check("write-middle","ls src; printf x > created.txt; " TAIL,GUARD,NULL);
    check("other-last",TAIL "; printf x > created.txt",GUARD,NULL);
    check("hash","ls src; " TAIL,HASH,NULL);
    check("opaque","ls \"$where\"; " TAIL,GUARD,NULL);
    observed("match","sed -n '2,3p' src/target.py; grep -nE '^(Key|Sample)' src/target.py",0,
        "OMITTED_LINE\nKey = 17\n3:Key = 17\n");
    assert(snprintf(absolute,sizeof absolute,"sed -n '1,1p' %s/src/list-marker; sed -n '2,2p' %s/src/target.py; grep -n Key %s/src/target.py; grep -nE '^(Miss|Other)' %s/src/list-marker",argv[1],argv[1],argv[1],argv[1])<(int)sizeof absolute);
    observed("no-match",absolute,1,"prefix-token\nOMITTED_LINE\n3:Key = 17\n");
    observed("invalid-regex","cat src/list-marker; grep -En '(' src/target.py",2,NULL);
    observed("short-circuit","grep -n Miss src/target.py && cat src/list-marker",1,"");
    observed("quoted-angle","grep -En 'Key|A>B' src/target.py && cat src/list-marker",0,"3:Key = 17\nprefix-token\n");
    observed("resume","grep -nE 'Miss|Other' src/target.py && cat src/target.py; cat src/list-marker",0,"prefix-token\n");
    check("hashed-read","cat src/list-marker; grep -nE Key src/target.py",HASH,NULL);
    check("grep-redirection","cat src/list-marker; grep -nE Key src/target.py > created.txt",GUARD,NULL);
    check("grep-write","sed -i '' 's/17/18/' src/target.py; grep -nE Key src/target.py",GUARD,NULL);
    check("grep-extra","cat src/list-marker; grep -nE Key src/target.py src/list-marker",GUARD,NULL);
    check("grep-recurse","cat src/list-marker; grep -nrE Key src",GUARD,NULL);
    check("grep-redirectnull","cat src/list-marker; grep -nE Key src/target.py 2>/dev/null",GUARD,NULL);
    dc_project_tools_search_outcomes(&service);
    predicate("no-match",absolute,1,1);
    predicate("short-circuit","grep -n Miss src/target.py && cat src/list-marker",1,1);
    predicate("invalid-expression","cat src/list-marker; grep -En '(' src/target.py",2,0);
    predicate("earlier-error","grep -En '(' src/target.py; grep -n Miss src/target.py",1,0);
    predicate("standalone","grep -nE 'Miss|Other' src/target.py",1,1);
    dc_project_tools_close(&service);
    assert(!runners&&access("created.txt",F_OK));
    printf("runner=%d errors=%d\n",runners,errors);
    return errors!=0;
}
