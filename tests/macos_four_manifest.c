/* Directly exercise the private production projection on generated disk files and real content pages. */
#include "../dunlin-compact/plugins/agent/loop.c"
#include <assert.h>
#include "dunlin/content_window.h"
#include <sys/stat.h>
#include <unistd.h>

static void receipt(turn *t,const char *path,int offset){
    char text[8192];FILE *file=fopen(path,"rb");assert(file);
    size_t size=fread(text,1,sizeof text,file);assert(feof(file)&&!ferror(file));assert(!fclose(file));
    char *page=dc_content_text_page(path,text,size,offset,8192,16384,NULL);assert(page);
    J *a=message(t,"assistant",""),*calls=json_object_new_array(),*call=json_object_new_object();
    J *function=json_object_new_object();
    char id[32],args[128];snprintf(id,sizeof id,"r%zu",count(t->journal));
    snprintf(args,sizeof args,"{\"path\":\"%s\",\"offset\":%d}",path,offset);
    set_text(t,function,"arguments",args);
    set_text(t,call,"id",id);set_text(t,function,"name","read_file");
    assign(t,call,"function",function);push(t,calls,call);assign(t,a,"tool_calls",calls);push(t,t->journal,a);
    J *r=message(t,"tool",page);free(page);
    set_text(t,r,"tool_call_id",id);push(t,t->journal,r);
}
int main(void){
    char work[]="manifest-XXXXXX";assert(mkdtemp(work)&&!chdir(work)&&!mkdir("src",0700));
    int failed=0,manifest=0;
    ah_tool_pipeline_v1 pipeline={0};ah_parallel_tool_audit_v1 audit={0};
    ah_parallel_tools_v1 parallel={.audit=&audit};
    ah_agent agent={.limits={.max_message_bytes=10000,.max_output_bytes=10000,.max_context_bytes=100000,.max_messages=256}};
    turn t={.allocation_failed=&failed,.agent=&agent,.parallel=&parallel,.pipeline=&pipeline,
            .history=json_object_new_array(),.journal=json_object_new_array(),.schemas=json_object_new_array()};
    char listing[1024]="",path[32],expected[4096]="| Full path | Line count | Function definition count |\n| --- | ---: | ---: |\n";
    for(int i=0;i<52;i++){
        snprintf(listing+strlen(listing),sizeof listing-strlen(listing),"src/%02d.c\n",i);
        snprintf(path,sizeof path,"src/%02d.c",i);
        FILE *out=fopen(path,"wb");assert(out);
        fprintf(out,"/* file %02d */\n",i);
        for(int j=0;j<i;j++)fprintf(out,"int f%d(void) { return %d; }\n",j,j);
        assert(!fclose(out));
        snprintf(expected+strlen(expected),sizeof expected-strlen(expected),"| `src/%02d.c` | %d | %d |\n",i,i+1,i);
    }
    FILE *list=fopen("list.txt","wb");assert(list&&fputs(listing,list)>=0&&!fclose(list));
    J *user=message(&t,"user","Read all files in manifest list.txt completely");
    push(&t,t.journal,user);receipt(&t,"list.txt",0);
    for(int i=0;i<52;i++){
        snprintf(path,sizeof path,"src/%02d.c",i);
        receipt(&t,path,i==51?1:0);
    }
    J *paths=read_progress(t.journal,&manifest);
    assert(manifest&&paths&&json_object_object_length(paths)==52&&read_frontier(paths)>=0);
    json_object_put(paths);
    J *note=read_next_context(&t);
    assert(note&&strstr(str(note,"content"),"src/51.c")&&strstr(str(note,"content"),"\"offset\":0"));
    json_object_put(note);
    set_text(&t,user,"content","Read all files in manifest list.txt completely, read-only Markdown table full path line count function definition count");
    assert(!read_statistics_report(&t));
    receipt(&t,path,0);
    J *report=read_statistics_report(&t);
    assert(report&&!failed&&!strcmp(str(report,"content"),expected));
    json_object_put(report);json_object_put(t.history);json_object_put(t.journal);json_object_put(t.schemas);
    puts("PASS 52 generated C files, production content pages: suffix-only blocks report, offset 0 required, 52 paths and 104 exact statistics in manifest order");
}
