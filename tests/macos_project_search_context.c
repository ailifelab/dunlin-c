/* macOS 独立 C11 回归。只派发确认由项目服务接管且没有系统程序计划的只读请求。 */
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
static int failures, launches;
static ah_tool_service tools;
static const char *root;
static const char *label;
#define EXPECT(c) do { if(!(c)){fprintf(stderr,"FAIL %s line=%d %s\n",label,__LINE__,#c);failures++;} } while(0)
static J *field(J *obj,const char *key){
    J *v=NULL;
    if(obj)json_object_object_get_ex(obj,key,&v);
    return v;
}
static ah_status reject(void *ctx,const char *name,J *args,const ah_hooks *h,size_t cap,unsigned ms,char **out){
    (void)ctx;(void)name;(void)args;(void)h;(void)cap;(void)ms;(void)out;
    launches++;
    return AH_DENIED;
}
/* 真实命中分别在第 2、4 行，后一个匹配把初始窗口延长两行。长样本另加两处命中。 */
static int hit(int n){return n==2||n==4||n==105||n==206;}
static void fixture(const char *path,int count){
    FILE *f=fopen(path,"wx");
    assert(f);
    for(int n=1;n<=count;n++)
        assert(fprintf(f,"%s-%d%s",hit(n)?"关键词":"正文",n,n==count?"":n%2?"\r\n":"\n")>0);
    assert(!fclose(f));
}
enum mode { VALID, UNSAFE, UNSUPPORTED };
static J *request(const char *name,const char *prefix,const char *file,size_t cap,enum mode mode){
    label=name;
    char command[4096],err[256]={0};
    int len=file?snprintf(command,sizeof command,"%s '%s/%s'",prefix,root,file):
                 snprintf(command,sizeof command,"%s",prefix);
    assert(len>0&&(size_t)len<sizeof command);
    J *args=json_object_new_object(),*reply=NULL;
    assert(args&&!json_object_object_add(args,"command",json_object_new_string(command)));
    int keep=dc_project_keeps_command(&tools,"shell",args);
    J *plan=dc_macos_readonly_plan("shell",args,root,getenv("HOME"));
    int approval=-1,effect=-1;
    ah_status st=tools.check(tools.ctx,"shell",args,&approval,&effect,err,sizeof err);
    printf("%s keep=%d system=%d check=%d approval=%d effect=%d",name,keep,!!plan,st,approval,effect);
    EXPECT(!plan);
    if(mode!=UNSUPPORTED)EXPECT(keep);
    if(mode==VALID)EXPECT(st==AH_DONE&&!approval&&!effect);
    if(st!=AH_DONE){
        if(mode!=VALID)EXPECT(st==AH_INVALID_ARGUMENTS||st==AH_TOOL_UNAVAILABLE||st==AH_READ_FAILED);
        printf(" %s",err);
    }else if(keep&&!plan&&!approval&&!effect){
        char *raw=NULL;
        ah_status called=tools.call(tools.ctx,"shell",args,NULL,cap,2000,&raw);
        printf(" call=%d bytes=%zu",called,raw?strlen(raw):0);
        if(mode==VALID){
            EXPECT(called==AH_DONE&&raw&&strlen(raw)<=cap);
            if(called==AH_DONE&&raw)reply=json_tokener_parse(raw);
            EXPECT(json_object_is_type(reply,json_type_object));
        }else EXPECT(called==AH_READ_FAILED||called==AH_INVALID_ARGUMENTS||called==AH_TOOL_UNAVAILABLE);
        free(raw);
    }else{
        /* 无 rg 的候选不能把不支持的搜索交给执行器，尤其不能默认扫描整个工作区。 */
        EXPECT(0);
    }
    printf("\n");
    json_object_put(plan);
    json_object_put(args);
    return reply;
}
static void rows(const char *name,const char *command,const char *file,size_t cap,
                 int expected_total,int expected_rows,int truncated){
    J *reply=request(name,command,file,cap,VALID);
    if(!reply)return;
    J *matches=field(reply,"matches"),*total=field(reply,"total");
    EXPECT(json_object_is_type(matches,json_type_array));
    EXPECT(json_object_is_type(total,json_type_int)&&json_object_get_int(total)==expected_total);
    EXPECT(json_object_is_type(field(reply,"truncated"),json_type_boolean)&&
           json_object_get_boolean(field(reply,"truncated"))==truncated);
    if(json_object_is_type(matches,json_type_array)){
        size_t count=json_object_array_length(matches);
        if(expected_rows>=0)EXPECT(count==(size_t)expected_rows);
        else EXPECT(count>0&&count<103);
        printf("  rows=%zu total=%d truncated=%d\n",count,json_object_get_int(total),
               json_object_get_boolean(field(reply,"truncated")));
        for(size_t i=0;i<count;i++){
            int n=(int)i+2;
            J *row=json_object_array_get_idx(matches,i);
            const char *path=json_object_get_string(field(row,"path"));
            const char *text=json_object_get_string(field(row,"line"));
            char expected[80];
            snprintf(expected,sizeof expected,"%s-%d",hit(n)?"关键词":"正文",n);
            EXPECT(path&&!strcmp(path,file));
            EXPECT(json_object_get_int(field(row,"lineNumber"))==n);
            EXPECT(text&&!strcmp(text,expected));
            J *context=field(row,"context");
            if(hit(n))EXPECT(!context||(json_object_is_type(context,json_type_boolean)&&!json_object_get_boolean(context)));
            else EXPECT(json_object_is_type(context,json_type_boolean)&&json_object_get_boolean(context));
        }
    }
    json_object_put(reply);
}
int main(int argc,char **argv){
    assert(argc==2&&argv[1][0]=='/');
    root=argv[1];
    assert(!mkdir(root,0700)&&!chdir(root));
    fixture("sample file.txt",104);
    fixture("short.txt",8);
    fixture("long.txt",310);
    fixture("unrelated.txt",6);
    fixture(".Env.local",6);
    fixture("../outside.txt",6);
    assert(!mkdir("dir",0700));
    fixture("dir/other.txt",6);
    assert(!symlink("../outside.txt","link.txt"));
    assert(!link("../outside.txt","hardlink.txt"));
    assert(dc_project_tools_open(&tools,root,"ask"));
    assert(dc_project_tools_bound_reads(&tools,root));
    dc_project_tools_require_isolated_commands(&tools,0);
    dc_project_tools_converged_surface(&tools,1);
    dc_project_tools_command_runner(&tools,NULL,reject);
    /* 原基线仍须可读，旧接口保持原有行结构。 */
    J *plain=request("plain","rg -n '关键词'","sample file.txt",65536,VALID);
    if(plain){
        J *array=field(plain,"matches");
        EXPECT(json_object_is_type(array,json_type_array)&&json_object_array_length(array)==2);
        if(json_object_is_type(array,json_type_array))for(size_t i=0;i<json_object_array_length(array);i++){
            J *r=json_object_array_get_idx(array,i);
            EXPECT(json_object_get_int(field(r,"lineNumber"))==(int)i*2+2&&!field(r,"context"));
        }
        json_object_put(plain);
    }
    rows("spaced","rg -n -A 100 '关键词'","sample file.txt",65536,2,103,0);
    rows("joined","rg -n -A100 '关键词'","sample file.txt",65536,2,103,0);
    rows("eof","rg -n -A100 '关键词'","short.txt",65536,2,7,0);
    rows("one-line-bound","rg -n -A 1 '关键词'","short.txt",65536,2,4,0);
    rows("double-quote-anchor","rg -n -A 12 \"if flag=='x'|关键词-2$|关键词-4\"","short.txt",65536,2,7,0);
    rows("no-match","rg -n -A 100 '未命中'","short.txt",65536,0,0,0);
    rows("byte-limit","rg -n -A100 '关键词'","sample file.txt",512,2,-1,1);
    rows("row-limit","rg -n -A 100 '关键词'","long.txt",65536,4,250,1);
    const char *unsafe[]={".Env.local","../outside.txt","link.txt","hardlink.txt","dir"};
    for(size_t i=0;i<sizeof unsafe/sizeof *unsafe;i++)
        json_object_put(request(unsafe[i],"rg -n -A 100 '关键词'",unsafe[i],65536,UNSAFE));
    json_object_put(request("no-path","rg -n -A100 '关键词'",NULL,65536,UNSUPPORTED));
    json_object_put(request("multiple","rg -n -A100 '关键词' short.txt unrelated.txt",NULL,65536,UNSUPPORTED));
    json_object_put(request("above-limit","rg -n -A 101 '关键词'","short.txt",65536,UNSUPPORTED));
    json_object_put(request("joined-limit","rg -n -A101 '关键词'","short.txt",65536,UNSUPPORTED));
    json_object_put(request("overflow","rg -n -A99999999999999999999999 '关键词'","short.txt",65536,UNSUPPORTED));
    label="no-runner";
    EXPECT(!launches);
    dc_project_tools_close(&tools);
    printf("runner=%d failures=%d\n",launches,failures);
    return failures?1:0;
}
