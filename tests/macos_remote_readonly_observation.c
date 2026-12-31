/* 登记主机 ssh_exec：通用只读观测命令访问非秘密系统路径在 agent 档走宿主自动放行；
 * 凭据/秘密文件、目录切换/写入、重定向、路径穿越、sh -c 包装和硬拒绝仍人工复核。 */
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "project_files.h"
#include "authorization_v2.h"
#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(o)json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);return v?json_object_get_string(v):NULL;}
static J *ssh(const char *command){
 J *a=json_object_new_object();
 json_object_object_add(a,"target",json_object_new_string("nano"));
 json_object_object_add(a,"command",json_object_new_string(command));
 json_object_object_add(a,"timeout_ms",json_object_new_int(20000));
 return a;
}
static void auto_ok(ah_tool_service *tools,const char *label,const char *command){
 J *args=ssh(command),*risk=dc_project_authorization_risk(tools,"ssh_exec",args);
 if(!risk||strcmp(str(risk,"riskClass"),"host-effect")||!json_object_get_boolean(get(risk,"hostMayApprove"))||
    !dc_authorization_assisted(risk)){
  fprintf(stderr,"expected auto %s => %s\n",label,risk?json_object_to_json_string(risk):"NULL");assert(0);
 }
 printf("AUTO %s\n",label);json_object_put(risk);json_object_put(args);
}
static void sensitive(ah_tool_service *tools,const char *label,const char *command){
 J *args=ssh(command),*risk=dc_project_authorization_risk(tools,"ssh_exec",args);
 if(!risk||strcmp(str(risk,"riskClass"),"host-effect")||strcmp(str(risk,"rule"),"sensitive-target")||
    json_object_get_boolean(get(risk,"hostMayApprove"))||dc_authorization_assisted(risk)){
  fprintf(stderr,"expected sensitive %s => %s\n",label,risk?json_object_to_json_string(risk):"NULL");assert(0);
 }
 printf("SENSITIVE %s\n",label);json_object_put(risk);json_object_put(args);
}
int main(int argc,char **argv){
 assert(argc==2);
 ah_tool_service tools={0};assert(dc_project_tools_open(&tools,argv[1],"ask"));
 assert(dc_project_tools_bound_reads(&tools,argv[1]));
 dc_project_tools_require_isolated_commands(&tools,0);

 auto_ok(&tools,"hostname id boot id","hostname; id; cat /proc/sys/kernel/random/boot_id");
 auto_ok(&tools,"nano memory system units and cgroup","uname -r; cat /etc/os-release | head -3; printf '%s\\n' '--- meminfo ---'; grep -E '^(MemTotal|MemAvailable|SwapTotal|SwapFree|CmaTotal|CmaFree):' /proc/meminfo; printf '%s\\n' '--- units ---'; systemctl is-active sampleapp-native-session.service 2>&1; printf '%s\\n' '--- camera ---'; ls /dev/video* 2>&1; test -e /sys/bus/usb/devices/1-2.4 && echo hub_present || echo hub_absent; printf '%s\\n' '--- cgroup self ---'; cat /proc/self/cgroup; printf '%s\\n' '--- lock ---'; ls -la /run/user/1000/sampleapp-native/ 2>&1 | head -20");
 auto_ok(&tools,"nano units loops and proc cgroup","printf '%s\\n' '--- units show ---'; for u in sampleapp-native-session.service sampleapp-native-desktop.service; do echo \"== $u\"; systemctl show \"$u\" -p ActiveState -p MainPID 2>&1; done; printf '%s\\n' '--- process ---'; ps -eo pid,ppid,lstart,comm | grep -E 'demoapp|godot' | grep -v grep | head -30; printf '%s\\n' '--- slice ---'; ls -la /sys/fs/cgroup/memory/sampleapp.slice 2>&1 | head -5; for p in $(pgrep -x demoapp); do echo \"pid=$p\"; cat /proc/$p/cgroup | grep memory; done");
 auto_ok(&tools,"generic etc metadata","ls -la /etc; stat /etc/hostname; du -sh /etc; df -h /etc");
 auto_ok(&tools,"generic etc read","cat /etc/hostname; head -3 /etc/issue; tail -2 /etc/debian_version; grep -F Debian /etc/os-release; wc -l /etc/hosts");
 auto_ok(&tools,"generic proc read","cat /proc/uptime /proc/loadavg /proc/version; sed -n '1,5p' /proc/cpuinfo; cut -d: -f1 /proc/meminfo | tr '\\n' ' '");
 auto_ok(&tools,"generic control flow","if [ -f /etc/os-release ]; then printf '%s' \"$(grep -F PRETTY_NAME /etc/os-release)\"; else echo missing; fi");
 auto_ok(&tools,"non-system remote read","cat /var/log/dpkg.log 2>/dev/null | head -2; ls /opt/local/bin");

 sensitive(&tools,"shadow secret","cat /etc/shadow");
 sensitive(&tools,"process environ secret","cat -- /proc/self/environ");
 sensitive(&tools,"process mem secret","cat /proc/1/mem");
 sensitive(&tools,"root home","cd /root && cat profile");
 sensitive(&tools,"etc write mkdir","mkdir -p /etc/fixture");
 sensitive(&tools,"etc redirect write","echo hello > /etc/profile");
 sensitive(&tools,"dotdot traversal","cat /tmp/../etc/profile");
 sensitive(&tools,"credential env","cd /srv/project && cat .env");
 sensitive(&tools,"credential ssh dir","cd /srv/.ssh && ls");
 sensitive(&tools,"shell wrapper","sh -c 'cat /etc/os-release'");
 sensitive(&tools,"copy is not observation","cp /etc/hosts /tmp/copied");
 sensitive(&tools,"write secret","echo hello > /tmp/.env");
 dc_project_tools_close(&tools);
 puts("PASS generalized remote read-only observation classification");
 return 0;
}
