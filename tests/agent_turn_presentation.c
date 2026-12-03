#include "dunlin/agent_presentation.h"
#include "dunlin/compact/agent.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
int main(void){
 char *s=dc_agent_action_summary("exec","{\"executable\":\"/usr/bin/python3\",\"argv\":[\"--version\"]}","Python 3.12.3","completed");assert(s&&strstr(s,"python3 --version")&&!strstr(s,"{\""));free(s);
 s=dc_agent_action_summary("exec","{\"executable\":\"/bin/sh\",\"argv\":[\"-c\",\"do-not-print-this-script\"]}","","failed");assert(s&&!strstr(s,"do-not-print-this-script"));free(s);
 s=dc_agent_action_summary("shell","{\"command\":\"node --check public/photo-viewer.js; npm test\"}","","running");
 assert(s&&strstr(s,"node --check public/photo-viewer.js; npm test")&&strstr(s,"执行中"));free(s);
 s=dc_agent_action_summary("exec","{\"executable\":\"/bin/sh\",\"argv\":[\"-lc\",\"node --check public/photo-viewer.js\",\"\"]}","","running");
 assert(s&&strstr(s,"/bin/sh -lc \"node --check public/photo-viewer.js\" \"\"")&&strstr(s,"执行中"));free(s);
 s=dc_agent_action_summary("shell","{\"command\":\"curl -H 'Authorization: Bearer owned-fixture-value' example.invalid\"}","","running");
 assert(s&&!strstr(s,"owned-fixture-value")&&strstr(s,"执行中"));free(s);
 s=dc_agent_action_summary("exec","{\"executable\":\"/usr/bin/env\",\"argv\":[\"API_KEY=owned-fixture-value\",\"tool\"]}","","running");
 assert(s&&!strstr(s,"owned-fixture-value")&&strstr(s,"执行中"));free(s);
 s=dc_agent_action_summary("shell","{\"command\":\"node --check public/tokenizer.js\"}","","running");
 assert(s&&strstr(s,"node --check public/tokenizer.js"));free(s);
 const char *signature="Local project command helper failed code signature validation";
 s=dc_agent_action_summary("shell","{\"command\":\"node --check public/tokenizer.js\"}",signature,"blocked");
 assert(s&&strstr(s,"本机命令组件签名校验失败，命令未运行"));free(s);
 s=dc_agent_run_summary(AH_DENIED,signature,NULL);
 assert(s&&strstr(s,"本机命令组件签名校验失败，命令未运行")&&!strstr(s,"虚拟机"));free(s);
 s=dc_agent_run_summary(AH_UNKNOWN,signature,NULL);
 assert(s&&strstr(s,"结果尚未确认")&&!strstr(s,"命令未运行"));free(s);
 const char *permission="exit_code=1\nmkdir: /tmp/owned-fixture: Operation not permitted\n";
 assert(dc_agent_command_permission_reported("shell",permission,"execution_failed"));
 assert(!dc_agent_command_permission_reported("shell",permission,"unknown"));
 assert(!dc_agent_command_permission_reported("read_file",permission,"failed"));
 assert(!dc_agent_command_permission_reported("exec","exit_code=0\nexample: Permission denied","failed"));
 assert(!dc_agent_command_permission_reported("exec","exit_code=1\nexample: Permission denied (publickey)","failed"));
 s=dc_agent_action_summary("shell","{\"command\":\"mkdir owned-fixture\"}",permission,"execution_failed");
 assert(s&&strstr(s,"系统权限阻止了这条命令的部分操作")&&!strstr(s,"exit_code="));free(s);
 dc_agent_run_observations receipts={.executed=8,.records_complete=1,.administrator_blocked=1,.last_action="apt-cache policy"};s=dc_agent_run_summary(AH_FAILED,"model connection or TLS transfer failed",&receipts);assert(s&&!strstr(s,"TLS transfer failed")&&strstr(s,"8")&&strstr(s,"apt-cache"));assert(!strstr(s,"already installed"));free(s);
 receipts.unknown=1;s=dc_agent_run_summary(AH_UNKNOWN,"unconfirmed",&receipts);assert(s);free(s);
 s=dc_agent_host_contract("zh-CN",1,0,0);assert(s&&strstr(s,"Simplified Chinese")&&strstr(s,"do not provide administrator")&&strstr(s,"does not establish"));free(s);assert(!dc_agent_host_contract("zh-CN",2,0,0));
 s=dc_agent_host_contract(NULL,0,1,1);assert(s&&!strstr(s,"do not provide administrator")&&!strstr(s,"can omit DISPLAY"));free(s);
 puts("PASS independent C host: readable exec/script preview, actual partial receipts, separate host failure report, explicit language/sandbox/admin/session facts without policy grant or fabricated task completion");return 0;
}
