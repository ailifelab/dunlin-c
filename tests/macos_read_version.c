/* 核对真实文件的完整版本与输出截断互相独立。只用当前测试目录。 */
#include "project_files.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/readonly_command.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
typedef struct json_object J;

static J *observe(ah_tool_service *t,const char *command,size_t cap){
    J *args=json_object_new_object();
    json_object_object_add(args,"command",json_object_new_string(command));
    int approval=-1,effect=-1;
    char error[256]={0},*raw=NULL;
    ah_hooks hooks={0};
    assert(t->check(t->ctx,"shell",args,&approval,&effect,error,sizeof error)==AH_DONE);
    assert(!approval&&!effect);
    ah_status rc=t->call(t->ctx,"shell",args,&hooks,cap,5000,&raw);
    if(rc!=AH_DONE)fprintf(stderr,"read failed %d\n",rc);
    assert(rc==AH_DONE&&raw&&strlen(raw)<=cap);
    J *result=json_tokener_parse(raw);
    free(raw);
    json_object_put(args);
    assert(result&&json_object_get_int(json_object_object_get(result,"exit_code"))==0);
    assert(!strcmp(json_object_get_string(json_object_object_get(result,"execution")),"bounded_read_observation"));
    return result;
}
int main(int argc,char **argv){
    assert(argc==2);
    const char *root=argv[1];
    ah_tool_service tools={0};
    assert(dc_project_tools_open(&tools,root,"ask"));
    assert(dc_project_tools_bound_reads(&tools,root));
    dc_project_tools_require_isolated_commands(&tools,0);
    dc_project_tools_converged_surface(&tools,1);
    char path[4096],line[9192],sum[65],*buf=calloc(1,1048580);
    assert(buf);
    snprintf(path,sizeof path,"%s/note.txt",root);
    snprintf(line,sizeof line,"cat %s",path);
    size_t sizes[]={0,5,31000,1048576,1048577};
    for(size_t i=0;i<sizeof sizes/sizeof sizes[0];i++){
        size_t size=sizes[i];
        memset(buf,'a',size);
        if(size>=31000){memcpy(buf+41,"潮",3);buf[size-1]='b';}
        FILE *f=fopen(path,"wb");assert(f&&fwrite(buf,1,size,f)==size&&!fclose(f));
        dc_sha256(buf,size,sum);
        J *r=observe(&tools,line,512);
        J *hash=json_object_object_get(r,"sha256"),*length=json_object_object_get(r,"fileBytes");
        if(size<=1048576){
            assert(hash&&length&&!strcmp(json_object_get_string(hash),sum));
            assert(json_object_get_int64(length)==(int64_t)size);
        }else assert(!hash&&!length);
        assert(json_object_get_boolean(json_object_object_get(r,"outputLimitReached"))==(size>=31000));
        if(size>=31000)assert(json_object_get_string_len(json_object_object_get(r,"output"))==41);
        json_object_put(r);
    }
    FILE *f=fopen(path,"wb");assert(f&&fputs("a\nb\n",f)>=0&&!fclose(f));
    snprintf(line,sizeof line,"cat %s | head -n 1",path);
    J *r=observe(&tools,line,4096);
    assert(!json_object_object_get(r,"sha256")&&!json_object_object_get(r,"fileBytes"));
    assert(!strcmp(json_object_get_string(json_object_object_get(r,"output")),"a\n"));
    json_object_put(r);
    snprintf(line,sizeof line,"cat %s %s",path,path);
    r=observe(&tools,line,4096);
    assert(!json_object_object_get(r,"sha256")&&!json_object_object_get(r,"fileBytes"));
    assert(!strcmp(json_object_get_string(json_object_object_get(r,"output")),"a\nb\na\nb\n"));
    json_object_put(r);
    snprintf(line,sizeof line,"sed -n '1p' %s",path);
    r=observe(&tools,line,4096);
    assert(!json_object_object_get(r,"sha256")&&!json_object_object_get(r,"fileBytes"));
    assert(!strcmp(json_object_get_string(json_object_object_get(r,"output")),"a\n"));
    json_object_put(r);
    snprintf(line,sizeof line,"cat %s && cat %s",path,path);
    J *args=json_object_new_object();
    json_object_object_add(args,"command",json_object_new_string(line));
    assert(!dc_macos_readonly_plan("shell",args,root,getenv("HOME")));
    json_object_put(args);
    snprintf(line,sizeof line,"cat -- %s",path);
    memset(buf,'\1',300);
    f=fopen(path,"wb");assert(f&&fwrite(buf,1,300,f)==300&&!fclose(f));
    dc_sha256(buf,300,sum);
    r=observe(&tools,line,512);
    assert(json_object_get_boolean(json_object_object_get(r,"outputLimitReached")));
    assert(!strcmp(json_object_get_string(json_object_object_get(r,"sha256")),sum));
    json_object_put(r);
    buf[299]='\0';
    f=fopen(path,"wb");assert(f&&fwrite(buf,1,300,f)==300&&!fclose(f));
    r=observe(&tools,line,512);
    assert(!json_object_object_get(r,"sha256")&&!json_object_object_get(r,"fileBytes"));
    json_object_put(r);
    free(buf);
    dc_project_tools_close(&tools);
    puts("PASS 5 sizes, UTF-8 and escaped bytes, no digest for binary, pipeline, multiple files, transforms or compound shell");
    return 0;
}
