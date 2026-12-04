#include "dunlin/agent_presentation.h"
#include "dunlin/compact/agent.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
int main(void){
 const char *codes[]={"parent_missing","workspace_parent_missing","permission_denied","workspace_registry_unavailable","parent_unsafe"};
 const char *reasons[]={"父目录不存在","父目录不存在","没有访问目标位置所需的权限","工作区登记信息暂不可用","父目录越出工作区、包含符号链接或不是目录"};
 for(size_t i=0;i<sizeof codes/sizeof *codes;i++){
  char result[192];snprintf(result,sizeof result,"{\"error\":\"%s\",\"path\":\"out/卡片.html\",\"effectApplied\":false}",codes[i]);
  char *summary=dc_agent_action_summary("write_file","{}",result,"execution_failed");
  assert(summary&&strstr(summary,reasons[i])&&strstr(summary,"out/卡片.html")&&!strstr(summary,"执行成功"));free(summary);
  summary=dc_agent_action_summary("write_file","{}",result,"unknown");
  assert(summary&&strstr(summary,"结果尚未确认")&&!strstr(summary,reasons[i]));free(summary);
 }
 char *legacy=dc_agent_action_summary("write_file","{}","unsafe or inaccessible parent directory","execution_failed");
 assert(legacy&&strstr(legacy,"未提供具体失败原因")&&!strstr(legacy,"unsafe"));free(legacy);
 char *conflict=dc_agent_action_summary("write_file","{}","{\"error\":\"file_version_conflict\",\"reason\":\"target_exists\"}","execution_failed");
 assert(conflict&&strstr(conflict,"文件已存在，本次未覆盖"));free(conflict);
 char *invalid=dc_agent_action_summary("patch_file","{}","{\"error\":\"invalid_arguments\",\"message\":\"patch source fragment not found\"}","execution_failed");
 assert(invalid&&strstr(invalid,"参数不满足要求")&&strstr(invalid,"patch source fragment not found")&&!strstr(invalid,"invalid_arguments"));free(invalid);
 const char *enable="本机命令执行器不可用，当前程序探测未执行。可通过 设置 → 命令执行环境 启用本机执行器";
 /* An earlier syntax segment succeeded; only the current version probe did
  * not run. The summary must not label the entire combo as unexecuted. */
 char unavailable[768];snprintf(unavailable,sizeof unavailable,"{\"error\":\"executor_unavailable\",\"effectApplied\":false,\"message\":\"%s\",\"hostObservations\":[{\"status\":\"found\",\"exit_code\":0}],\"unexecutedSegment\":1}",enable);
 char *probe=dc_agent_action_summary("shell","{\"command\":\"node --version\"}",unavailable,"execution_failed");
 if(!probe||!strstr(probe,enable)||strstr(probe,"executor_unavailable")){
  fprintf(stderr,"FAIL unavailable probe guidance lost: %s\n",probe?probe:"NULL");free(probe);return 1;
 }
 assert(strstr(probe,"探测未完成")&&!strstr(probe,"本次探测未执行")&&!strstr(probe,"执行成功"));free(probe);
 probe=dc_agent_action_summary("exec","{}",unavailable,"unknown");
 assert(probe&&strstr(probe,"结果尚未确认")&&!strstr(probe,"未执行")&&!strstr(probe,"探测未完成")&&!strstr(probe,"启用本机执行器"));free(probe);
 const char *effects[]={"true","0","\"false\"","null","[]","{}"};
 for(size_t i=0;i<sizeof effects/sizeof *effects;i++){
  snprintf(unavailable,sizeof unavailable,"{\"error\":\"executor_unavailable\",\"effectApplied\":%s,\"message\":\"%s\"}",effects[i],enable);
  probe=dc_agent_action_summary("shell","{}",unavailable,"execution_failed");
  assert(probe&&!strstr(probe,"未执行")&&!strstr(probe,"启用本机执行器"));free(probe);
 }
 probe=dc_agent_action_summary("shell","{}","{\"error\":\"executor_unavailable\",\"message\":\"探测未执行\"}","execution_failed");
 assert(probe&&!strstr(probe,"未执行"));free(probe);
 probe=dc_agent_action_summary("shell","{}","{\"error\":\"executor_unavailable\\u0000suffix\",\"effectApplied\":false,\"message\":\"探测未执行\"}","execution_failed");
 assert(probe&&!strstr(probe,"未执行"));free(probe);
 probe=dc_agent_action_summary("shell","{}","{\"error\":\"executor_unavailable\",\"effectApplied\":false}","execution_failed");
 assert(probe&&strstr(probe,"探测未完成")&&!strstr(probe,"未执行")&&!strstr(probe,"executor_unavailable")&&!strstr(probe,"设置"));free(probe);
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
