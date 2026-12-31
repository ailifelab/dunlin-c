#include "dunlin/agent_presentation.h"
#include "dunlin/compact/agent.h"
#include <assert.h>
#include <stdint.h>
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

static void recovery_policy(void) {
 dc_agent_restart_facts f={0};
 f.resume_matches=true;
 f.active=true;
 assert(dc_agent_restart_matches(f));
 f.review=dc_agent_needs_review(true,false);
 assert(!dc_agent_restart_matches(f));
 dc_agent_limit_view limit=dc_agent_limit_for_model(true,true,false,f.review);
 assert(limit.current&&!limit.show_notice);
 assert(!dc_agent_limit_for_model(true,true,true,false).current);
 f.quota=f.current_limit=f.can_continue=f.retry_matches=true;
 f.review=false;
 assert(!dc_agent_restart_matches(f));
 f.active=false;
 assert(dc_agent_restart_matches(f));
 f.retry_matches=false;
 assert(!dc_agent_restart_matches(f));
 assert(dc_agent_unfinished_after_reply(false,true,3,1)==2);
 assert(!dc_agent_unfinished_after_reply(true,true,3,1));
 assert(!dc_agent_unfinished_after_reply(false,false,3,1));
 assert(!dc_agent_unfinished_after_reply(false,true,3,-1));
 assert(!dc_agent_unfinished_after_reply(false,true,3,4));
}

static void quota_recovery(void) {
 char text[68],large[64];
 memset(large,'9',sizeof large);
 assert(dc_agent_balance_amount(large,sizeof large,text,sizeof text)==1);
 assert(!memcmp(text,large,sizeof large)&&!strcmp(text+64,".00"));
 assert(dc_agent_balance_amount("0.001",5,text,sizeof text)==1&&!strcmp(text,"0.00"));
 assert(dc_agent_balance_amount("-0.001",6,text,sizeof text)==0&&!strcmp(text,"0.00"));
 assert(dc_agent_balance_amount("-9.995",6,text,sizeof text)==0&&!strcmp(text,"-10.00"));
 assert(dc_agent_balance_amount("1\0.5",4,NULL,0)<0);
 assert(dc_agent_balance_amount("1",1,text,sizeof text-1)<0);
 assert(!dc_agent_quota_window("7d\0",3,1,0,false).valid);
 assert(!dc_agent_quota_window("timed",5,1,525601,false).valid);
 assert(!dc_agent_quota_window("timed",5,1,10079,false).long_window);
 assert(dc_agent_quota_window("timed",5,1,10080,false).long_window);
 assert(dc_agent_quota_window("5h",2,1,0,true).empty);
 dc_agent_quota_sample s={.now=100,.complete=true};
 dc_agent_quota_decision d=dc_agent_quota_recheck(s);
 assert(!d.ready&&!d.unavailable&&d.attempts==1&&d.check_at==130);
 s.attempts=1;s.needs_plan=true;
 assert(dc_agent_quota_recheck(s).unavailable);
 s.long_window=true;s.retry_after=300;
 d=dc_agent_quota_recheck(s);
 assert(!d.ready&&d.check_at==300);
 s.now=300;
 assert(dc_agent_quota_recheck(s).ready);
 s.blocked=true;s.earliest_reset=310;
 d=dc_agent_quota_recheck(s);
 assert(!d.ready&&d.check_at==310);
 s.complete=false;s.retry_depth=PTRDIFF_MAX;s.attempts=PTRDIFF_MAX;s.now=400;
 d=dc_agent_quota_recheck(s);
 assert(!d.ready&&d.unavailable&&d.attempts==6&&d.check_at==1300);
}

static void rejected_proposal_summary(void){
 const char *invalid="model emitted an invalid tool call";
 dc_agent_run_observations receipts={.executed=3,.records_complete=1};
 char *s=dc_agent_run_summary(AH_FAILED,invalid,&receipts);
 assert(s&&strstr(s,"工具调用格式无效")&&strstr(s,"该次调用未执行")&&strstr(s,"已保存 3 次工具结果"));
 free(s);
 receipts.unknown=1;
 s=dc_agent_run_summary(AH_FAILED,"model emitted an incomplete tool call",&receipts);
 assert(s&&strstr(s,"工具调用不完整")&&strstr(s,"1 次结果待核对")&&strstr(s,"不要重新发送"));
 free(s);
 s=dc_agent_run_summary(AH_UNKNOWN,invalid,&receipts);
 assert(s&&strstr(s,"尚未确认")&&!strstr(s,"该次调用未执行"));
 free(s);
 s=dc_agent_run_summary(AH_FAILED,"model emitted an invalid tool call: private-marker",NULL);
 assert(s&&!strstr(s,"private-marker")&&!strstr(s,"该次调用未执行"));
 free(s);
}

int main(void){
 rejected_proposal_summary();
 quota_recovery();
 recovery_policy();
 const char quota[]="model HTTP 429 (quota exhausted)";
 const char rate[]="model HTTP 429 (rate limited)";
 const char suffix[]="model HTTP 429 (rate limited)\0other";
 assert(dc_agent_rate_limit(quota,sizeof quota-1)==DC_AGENT_QUOTA_EXHAUSTED);
 assert(dc_agent_rate_limit(rate,sizeof rate-1)==DC_AGENT_RATE_LIMITED);
 assert(dc_agent_rate_limit(rate,sizeof rate-2)==DC_AGENT_NO_RATE_LIMIT);
 assert(dc_agent_rate_limit(suffix,sizeof suffix-1)==DC_AGENT_NO_RATE_LIMIT);
 assert(dc_agent_rate_limit(NULL,0)==DC_AGENT_NO_RATE_LIMIT);
#if defined(__APPLE__) || defined(__linux__)
 char *summary=dc_agent_run_summary(AH_FAILED,quota,NULL);
 assert(summary&&strstr(summary,"额度已用尽")&&!strstr(summary,"暂时限制"));
 free(summary);
 summary=dc_agent_run_summary(AH_FAILED,rate,NULL);
 assert(summary&&strstr(summary,"暂时限制")&&!strstr(summary,"额度已用尽"));
 free(summary);
#endif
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
