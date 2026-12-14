#include "dunlin/agent_presentation.h"
#include <assert.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

static void web_fetch_presentation(void) {
 const char *url="https://example.com/";
 const char *footer="\n\n(Content truncated. Fetch a more specific URL or section for the full text.)";
 char body[121],*output=NULL;
 for(size_t i=0;i<120;i+=3)memcpy(body+i,"中",3);
 body[120]='\0';
 int clipped=-1;
 assert(dc_agent_web_fetch_display(url,200,body,0,4096,&output,&clipped));
 assert(!clipped&&strstr(output,body));
 size_t full=strlen(output),header=full-strlen(body);
 free(output);
 assert(dc_agent_web_fetch_display(url,200,body,0,full,NULL,&clipped)&&!clipped);
 assert(dc_agent_web_fetch_display(url,200,body,0,full-1,NULL,&clipped)&&clipped);
 size_t cap=header+strlen(footer)+1;
 assert(dc_agent_web_fetch_display(url,200,body,0,cap,&output,&clipped));
 assert(clipped&&strlen(output)==cap-1&&!strcmp(output+header,footer));
 free(output);
 assert(dc_agent_web_fetch_display(url,200,"",0,5,&output,&clipped));
 assert(clipped&&!strcmp(output,"Fetch"));
 free(output);
 assert(dc_agent_web_fetch_display(url,400,body,1,4096,&output,&clipped));
 assert(clipped&&strstr(output,"HTTP 400")&&strstr(output,footer));
 free(output);
 puts("PASS Web Fetch bounds, full UTF-8 scalars, model-only truncation and stored truncation");
}

int main(void){
 char *s=dc_agent_action_summary("read_file","{\"path\":\"docs/说明.md\"}","{\"text\":\"hello\"}","completed");assert(s&&strstr(s,"读取文件")&&strstr(s,"5 字节")&&!strstr(s,"{\""));free(s);
 s=dc_agent_action_summary("list_files","{\"path\":\"docs\"}","[{},{}]","completed");assert(s&&strstr(s,"2 个项目"));free(s);
 s=dc_agent_action_summary("list_files","{\"path\":\"docs\"}",
                           "{\"entries\":[{},{}],\"truncated\":true,\"nextAfter\":\"example.txt\"}","completed");
 assert(s&&strstr(s,"2 个项目")&&strstr(s,"还有更多")&&!strstr(s,"example.txt"));free(s);
 s=dc_agent_action_summary("list_files","{\"path\":\"docs\"}",
                           "{\"entries\":[],\"truncated\":false}","completed");
 assert(s&&strstr(s,"0 个项目")&&!strstr(s,"还有更多"));free(s);
 s=dc_agent_action_summary("edit","{\"file_path\":\"docs/说明.md\"}","{}","completed");assert(s&&strstr(s,"更新文件")&&strstr(s,"docs/说明.md"));free(s);
 const char *states[]={"unknown","pending","cancelled","failed","denied","not_executed"};for(unsigned i=0;i<6;i++){s=dc_agent_action_summary("shell","{\"command\":\"echo hello\"}","{}",states[i]);assert(s&&!strstr(s,"执行成功"));free(s);}
#ifdef __APPLE__
 s=dc_agent_action_summary("shell","{\"command\":\"pip install --help\"}",
   "Tool not executed. Automatic package installation is unavailable.","not_executed");
 assert(s&&strstr(s,"未执行")&&!strstr(s,"前序操作"));free(s);
#endif
 s=dc_agent_action_summary("read_file","{}","{}","completed");assert(s);free(s);
 assert(!dc_agent_action_summary("\xff","{}","","completed"));
 assert(strstr(dc_agent_feedback_prompt(),"not a final answer")&&strstr(dc_agent_feedback_prompt(),"grants no permissions"));
 assert(strstr(dc_agent_feedback_prompt(),"key findings or values in prose")&&strstr(dc_agent_feedback_prompt(),"separate fenced json block"));
 web_fetch_presentation();
 puts("PASS independent presentation: readable actions/counts, non-success never success, UTF8 guard, no raw JSON and no permission grant");
}
