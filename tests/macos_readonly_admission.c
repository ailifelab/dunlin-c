#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "project_files.h"
#include "dunlin/compact/readonly_command.h"
#include "dunlin/compact/tools.h"
#include "dunlin/compact/session.h"
#include "dunlin/content_hash.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;assert(json_object_object_get_ex(o,k,&v));return v;}
static J *args(const char *command){J *o=json_object_new_object();json_object_object_add(o,"command",json_object_new_string(command));return o;}
static const char *text(J *o,const char *k){return json_object_get_string(get(o,k));}
static int cancel(void *p){return *(int *)p;}
static uint64_t now(void *p){(void)p;return ah_linux_now_ms(NULL);}
int main(int argc,char **argv){
 assert(argc==4);const char *root=argv[1],*home=argv[2],*outside=argv[3];assert(!setenv("HOME",home,1));
 ah_tool_service tools={0};assert(dc_project_tools_open(&tools,root,"ask"));assert(dc_project_tools_bound_reads(&tools,root));dc_project_tools_require_isolated_commands(&tools,0);
 const char *patterns[]={"ls -la %s","cat %s/note.txt","2>&1 cat %s/note.txt 2>/dev/null","cat 2>&1 %s/note.txt","cat %s/note.txt | head -n 2 | tail -n 1","cat %s/note.txt | wc -l","cat %s/note.txt | sort -u | grep -F beta","cat %s/note.txt | grep -v alpha","echo 2>&1 BEFORE 2>/dev/null AFTER"};
 const char *roots[]={root,home,home,home,home,home,home,home,home};
 int stopped=0;ah_hooks h={.user=&stopped,.cancelled=cancel,.now_ms=now};
 for(size_t i=0;i<sizeof patterns/sizeof *patterns;i++){
  char command[8192];snprintf(command,sizeof command,patterns[i],roots[i]);J *a=args(command),*plan=dc_macos_readonly_plan("shell",a,root,home);assert(plan);json_object_put(plan);
  int approval=-1,effect=-1;char error[256];ah_status checked=tools.check(tools.ctx,"shell",a,&approval,&effect,error,sizeof error);
  if(checked!=AH_DONE||approval||effect)fprintf(stderr,"not readonly: %s: %s\n",command,error);
  assert(checked==AH_DONE&&!approval&&!effect);char *raw=NULL;ah_status ran=tools.call(tools.ctx,"shell",a,&h,32768,1000,&raw);if(ran!=AH_DONE)fprintf(stderr,"read failed: %s status=%d raw=%s\n",command,ran,raw?raw:"NULL");assert(ran==AH_DONE);
  J *r=json_tokener_parse(raw);assert(r&&!json_object_get_boolean(get(r,"effectApplied")));const char *output=text(r,"output");
  if(i==4)assert(!strcmp(output,"beta\n"));if(i==5)assert(!strcmp(output,"3\n"));if(i==6)assert(!strcmp(output,"beta\n"));if(i==7)assert(!strcmp(output,"beta\nbeta\n"));if(i==8)assert(!strcmp(output,"BEFORE AFTER\n"));
  printf("PASS %s => %s\n",command,raw);free(raw);json_object_put(r);json_object_put(a);
 }
 const char *bad[]={"ls -la %s/../","cat %s/link.txt","cat %s/missing","cat %s/.ssh/key","cat %s/note.txt | head -c 4","cat %s/note.txt | sort -o /tmp/escape","cat %s/note.txt | grep -f /tmp/pattern","cat %s/note.txt | sh","cat %s/note.txt | head -n 0","cat %s/note.txt > /tmp/out","ls $HOME","ls $(pwd)","ls / | head; echo x","export A=1","docker context ls","docker run -v /:/host image","git config user.name","git config --global user.name","npm install package","npx some-package","pip install package"};
 for(size_t i=0;i<sizeof bad/sizeof *bad;i++){
  char command[8192];snprintf(command,sizeof command,bad[i],home);J *a=args(command),*plan=dc_macos_readonly_plan("shell",a,root,home);if(plan)fprintf(stderr,"unsafe admitted: %s\n",command);assert(!plan);
  int approval=-1,effect=-1;char error[256];ah_status status=tools.check(tools.ctx,"shell",a,&approval,&effect,error,sizeof error);assert(status!=AH_DONE||approval);json_object_put(a);
 }
 /* 收敛默认面拒绝旧封装工具；legacy 配置（不设置收敛面）恢复准入。 */
 dc_project_tools_converged_surface(&tools,1);
 {
  const char *retired[]={"read","read_file","list_files","grep","glob","mkdir_workspace",
   "write","write_file","patch_file","edit","inspect_environment","web_fetch","exec"};
  for(size_t i=0;i<sizeof retired/sizeof *retired;i++){
   J *retired_args=json_tokener_parse("{\"path\":\"note.txt\",\"text\":\"x\"}");
   int approval=-1,effect=-1;char retired_error[256];
   ah_status retired_status=tools.check(tools.ctx,retired[i],retired_args,&approval,&effect,retired_error,sizeof retired_error);
   if(retired_status!=AH_TOOL_UNAVAILABLE)fprintf(stderr,"retired tool still admitted: %s status=%d\n",retired[i],retired_status);
   assert(retired_status==AH_TOOL_UNAVAILABLE);
   char *retired_raw=NULL;
   assert(tools.call(tools.ctx,retired[i],retired_args,&h,32768,1000,&retired_raw)==AH_TOOL_UNAVAILABLE);
   json_object_put(retired_args);
  }
  /* shell 在收敛面仍然可用。 */
  J *shell_args=args("pwd");int approval=-1,effect=-1;char shell_error[256];
  assert(tools.check(tools.ctx,"shell",shell_args,&approval,&effect,shell_error,sizeof shell_error)==AH_DONE&&!approval);
  json_object_put(shell_args);
 }
 dc_project_tools_converged_surface(&tools,0);
 {
  J *legacy_args=json_tokener_parse("{\"path\":\"legacy.txt\",\"text\":\"L\"}");
  int approval=-1,effect=-1;char legacy_error[256];
  assert(tools.check(tools.ctx,"write_file",legacy_args,&approval,&effect,legacy_error,sizeof legacy_error)==AH_DONE&&approval==1);
  json_object_put(legacy_args);
 }
 /* 帮我批准档：例程命令与环境赋值前缀按真实程序自动批准，不弹人工复核。 */
 const char *automatic[]={"A=1 ls","npm --version","cargo --version","git status","pip list","brew list","npm run build"};
 for(size_t i=0;i<sizeof automatic/sizeof *automatic;i++){
  J *auto_args=args(automatic[i]);
  int approval=-1,effect=-1;char error[256];
  ah_status checked=tools.check(tools.ctx,"shell",auto_args,&approval,&effect,error,sizeof error);
  if(checked!=AH_DONE||approval)fprintf(stderr,"not automatic: %s status=%d approval=%d %s\n",automatic[i],checked,approval,error);
  assert(checked==AH_DONE&&!approval);
  json_object_put(auto_args);
 }
 /* shell/exec 冲突保护：相对路径到当前哈希的前置检查；错误、new 存在或缺失哈希都不派发。 */
 const char *note_body="alpha\nbeta\nbeta\n";char note_hash[65];dc_sha256(note_body,strlen(note_body),note_hash);
 J *expect_map=json_object_new_object();
 json_object_object_add(expect_map,"note.txt",json_object_new_string(note_hash));
 J *expected_args=args("cat note.txt");json_object_object_add(expected_args,"expected_sha256",expect_map);
 int e_approval=-1,e_effect=-1;char e_error[512];char *e_out=NULL;
 ah_status e_status=tools.check(tools.ctx,"shell",expected_args,&e_approval,&e_effect,e_error,sizeof e_error);
 if(e_status!=AH_DONE)fprintf(stderr,"expected hash rejected: status=%d %s\n",e_status,e_error);
 assert(e_status==AH_DONE&&!e_approval&&!e_effect);
 assert(tools.call(tools.ctx,"shell",expected_args,&h,32768,1000,&e_out)==AH_DONE);
 assert(e_out&&strstr(e_out,"beta"));free(e_out);json_object_put(expected_args);
 J *wrong_map=json_object_new_object();
 json_object_object_add(wrong_map,"note.txt",json_object_new_string("0000000000000000000000000000000000000000000000000000000000000000"));
 J *wrong_args=args("printf x > note.txt");json_object_object_add(wrong_args,"expected_sha256",wrong_map);
 e_approval=-1;e_effect=-1;e_error[0]=0;e_out=NULL;
 assert(tools.check(tools.ctx,"shell",wrong_args,&e_approval,&e_effect,e_error,sizeof e_error)==AH_FAILED);
 assert(strstr(e_error,"file_version_conflict"));
 assert(tools.call(tools.ctx,"shell",wrong_args,&h,32768,1000,&e_out)==AH_FAILED);
 assert(e_out&&strstr(e_out,"file_version_conflict"));free(e_out);json_object_put(wrong_args);
 J *new_map=json_object_new_object();
 json_object_object_add(new_map,"note.txt",json_object_new_string("new"));
 J *new_args=args("cat note.txt");json_object_object_add(new_args,"expected_sha256",new_map);
 assert(tools.check(tools.ctx,"shell",new_args,&e_approval,&e_effect,e_error,sizeof e_error)==AH_FAILED);
 json_object_put(new_args);
 J *absent_map=json_object_new_object();
 json_object_object_add(absent_map,"absent.txt",json_object_new_string(note_hash));
 J *absent_args=args("touch absent.txt");json_object_object_add(absent_args,"expected_sha256",absent_map);
 assert(tools.check(tools.ctx,"shell",absent_args,&e_approval,&e_effect,e_error,sizeof e_error)==AH_FAILED);
 json_object_put(absent_args);
 J *absolute_args=json_tokener_parse("{\"command\":\"cat note.txt\",\"expected_sha256\":{\"/etc/hosts\":\"new\"}}");
 assert(tools.check(tools.ctx,"shell",absolute_args,&e_approval,&e_effect,e_error,sizeof e_error)==AH_INVALID_ARGUMENTS);
 json_object_put(absolute_args);
 J *a=args("echo bounded | head -n 1");char *raw=NULL;
 stopped=1;assert(tools.call(tools.ctx,"shell",a,&h,32768,1000,&raw)==AH_CANCELLED);free(raw);stopped=0;
 assert(tools.call(tools.ctx,"shell",a,&h,64,1000,&raw)==AH_BUDGET);free(raw);json_object_put(a);
 char regular[8192];snprintf(regular,sizeof regular,"ls -la %s/note.txt",root);a=args(regular);
 int approval,effect;char error[256];assert(tools.check(tools.ctx,"shell",a,&approval,&effect,error,sizeof error)==AH_DONE&&!approval&&!effect);
 assert(tools.call(tools.ctx,"shell",a,&h,32768,1000,&raw)==AH_DONE);assert(strstr(raw,"note.txt"));free(raw);json_object_put(a);
 const char *individual[]={"/bin/rm -rf note.txt","docker --context local run image","DOCKER run --help","RM -rf note.txt","pip install package","brew install package","command rm -rf note.txt","env sh -c 'rm -rf note.txt'"};
 for(size_t i=0;i<sizeof individual/sizeof *individual;i++){
  a=args(individual[i]);assert(dc_local_command_requires_review("shell",json_object_to_json_string_ext(a,JSON_C_TO_STRING_PLAIN)));
  assert(!dc_macos_command_class("shell",a,root,home));json_object_put(a);
 }
 /* A new directory at the old absolute spelling is not the pinned project. */
 char pin[8192],moved[8192],path[16384];
 snprintf(pin,sizeof pin,"%s/pinned-%ld",root,(long)getpid());snprintf(moved,sizeof moved,"%s-moved",pin);
 assert(!mkdir(pin,0700));snprintf(path,sizeof path,"%s/note.txt",pin);FILE *f=fopen(path,"w");assert(f);fputs("pinned-original\n",f);fclose(f);
 ah_tool_service pinned={0};assert(dc_project_tools_open(&pinned,pin,"ask"));assert(dc_project_tools_bound_reads(&pinned,pin));dc_project_tools_require_isolated_commands(&pinned,0);
 assert(!rename(pin,moved)&&!mkdir(pin,0700));f=fopen(path,"w");assert(f);fputs("replacement-must-not-be-read\n",f);fclose(f);
 char probe[32768];snprintf(probe,sizeof probe,"cat %s | head -n 1",path);a=args(probe);
 raw=NULL;assert(pinned.call(pinned.ctx,"shell",a,&h,32768,1000,&raw)==AH_DONE);
 assert(raw&&strstr(raw,"pinned-original")&&!strstr(raw,"replacement-must-not-be-read"));
 free(raw);json_object_put(a);dc_project_tools_close(&pinned);
 /* A path outside both injected roots is never a cat observation. */
 char command[8192];snprintf(command,sizeof command,"cat %s/note.txt",outside);a=args(command);assert(!dc_macos_readonly_plan("shell",a,root,home));json_object_put(a);
 J *exec=json_object_new_object(),*values=json_object_new_array();char file[8192];snprintf(file,sizeof file,"%s/note.txt",home);
 json_object_array_add(values,json_object_new_string(file));json_object_object_add(exec,"executable",json_object_new_string("/bin/cat"));json_object_object_add(exec,"argv",values);
 assert(tools.check(tools.ctx,"exec",exec,&approval,&effect,error,sizeof error)==AH_DONE&&!approval&&!effect);
 raw=NULL;assert(tools.call(tools.ctx,"exec",exec,&h,32768,1000,&raw)==AH_DONE);assert(raw&&strstr(raw,"alpha"));free(raw);json_object_put(exec);
 /* A short pipeline result must reflect complete input, not a cropped prefix. */
 snprintf(file,sizeof file,"%s/count.txt",home);f=fopen(file,"w");assert(f);for(int i=0;i<10000;i++)fputs("line\n",f);fclose(f);
 snprintf(probe,sizeof probe,"cat %s | wc -l",file);a=args(probe);raw=NULL;
 assert(tools.call(tools.ctx,"shell",a,&h,32768,1000,&raw)==AH_DONE);
 J *count=json_tokener_parse(raw);assert(count&&!strcmp(text(count,"output"),"10000\n"));free(raw);json_object_put(count);json_object_put(a);
 snprintf(file,sizeof file,"%s/unicode.txt",home);f=fopen(file,"w");assert(f);for(int i=0;i<100;i++)fputs("中",f);fclose(f);
 snprintf(probe,sizeof probe,"cat %s",file);a=args(probe);raw=NULL;
 assert(tools.call(tools.ctx,"shell",a,&h,518,1000,&raw)==AH_DONE);assert(strlen(raw)<=518);count=json_tokener_parse(raw);
 assert(count&&json_object_get_boolean(get(count,"outputLimitReached"))&&strlen(text(count,"output"))%3==0);free(raw);json_object_put(count);json_object_put(a);
 snprintf(file,sizeof file,"%s/oversize.txt",home);f=fopen(file,"w");assert(f);char block[8192];memset(block,'x',sizeof block);
 for(int i=0;i<513;i++)assert(fwrite(block,1,sizeof block,f)==sizeof block);fclose(f);
 snprintf(probe,sizeof probe,"cat %s | wc -l",file);a=args(probe);raw=NULL;
 assert(tools.call(tools.ctx,"shell",a,&h,32768,1000,&raw)==AH_BUDGET);assert(raw&&strstr(raw,"input"));free(raw);json_object_put(a);
 snprintf(file,sizeof file,"%s/numeric.txt",home);f=fopen(file,"w");assert(f);fputs("1e5\n2\n-1.20\n-.3\n+2\n000.10\n0.01\nnan\n0\n",f);fclose(f);
 snprintf(probe,sizeof probe,"cat %s | sort -n",file);a=args(probe);raw=NULL;
 assert(tools.call(tools.ctx,"shell",a,&h,32768,1000,&raw)==AH_DONE);count=json_tokener_parse(raw);
 assert(count&&!strcmp(text(count,"output"),"-1.20\n-.3\n+2\n0\nnan\n0.01\n000.10\n1e5\n2\n"));free(raw);json_object_put(count);json_object_put(a);
 /* HOME admission must not expose another in-app identity's managed state. */
 char managed[8192],identities[16384],person[16384],statefile[32768];
 snprintf(managed,sizeof managed,"%s/managed-%ld",home,(long)getpid());assert(!mkdir(managed,0700));
 snprintf(identities,sizeof identities,"%s/Identities",managed);assert(!mkdir(identities,0700));
 snprintf(person,sizeof person,"%s/B",identities);assert(!mkdir(person,0700));
 snprintf(statefile,sizeof statefile,"%s/settings.json",managed);f=fopen(statefile,"w");assert(f);fputs("{\"private\":\"synthetic-local-identity\"}",f);fclose(f);
 J *skills=json_object_new_array();dc_project_tools_skills(&tools,person,skills);json_object_put(skills);
 char protected_command[65536];snprintf(protected_command,sizeof protected_command,"cat %s | head -n 1",statefile);a=args(protected_command);
 ah_status admitted=tools.check(tools.ctx,"shell",a,&approval,&effect,error,sizeof error);
 assert(admitted!=AH_DONE||approval);json_object_put(a);
 snprintf(statefile,sizeof statefile,"%s/settings.json",person);f=fopen(statefile,"w");assert(f);fputs("current identity state",f);fclose(f);
 snprintf(protected_command,sizeof protected_command,"cat %s | head -n 1",statefile);a=args(protected_command);
 admitted=tools.check(tools.ctx,"shell",a,&approval,&effect,error,sizeof error);assert(admitted!=AH_DONE||approval);json_object_put(a);
 skills=json_object_new_array();dc_project_tools_skills(&tools,managed,skills);json_object_put(skills);
 a=args(protected_command);admitted=tools.check(tools.ctx,"shell",a,&approval,&effect,error,sizeof error);
 assert(admitted!=AH_DONE||approval);json_object_put(a);
 dc_project_tools_close(&tools);puts("PASS native macOS read admission, actual contents/filters, unsafe syntax/paths, cancellation and byte ceiling");return 0;
}
