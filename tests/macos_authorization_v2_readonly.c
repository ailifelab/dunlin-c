#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "dunlin/compact/readonly_command.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct json_object J;
int main(int argc,char **argv){
 assert(argc==4);const char *root=argv[1],*home=argv[2],*outside=argv[3];
 const char *yes[]={"pwd","ls -latSGF@ %s","cat %s/note.txt %s/note.txt","grep -i x %s/note.txt","grep -rn x %s","git status","git log -n 2","git diff","git show HEAD","git branch","git remote -v","git stash list","git rev-parse HEAD","find %s -name '*.c' -type f","ps -ax","df -h","du -sh %s","which git","id","whoami","command -v git","command -p -v git","sleep 20","/bin/sleep 50","sleep 120","/usr/sbin/lsof -nP -iTCP:8787 -sTCP:LISTEN","git status -sb","git status -bs","git log -3 --oneline","git diff --check","git diff --summary","git diff --compact-summary"};
 const char *no[]={"git config user.name","git diff --output=out","git -c core.pager=evil log","git clean -fdx","git branch new","git branch -D main","git remote add x y","git stash pop","git rev-parse --resolve-git-dir /etc","find %s -exec echo x ';'","find %s -execdir echo x ';'","find %s -delete","find %s -ok echo x ';'","grep -f %s/note.txt %s/note.txt","grep --include=/etc/* x %s","ls %s","cat %s/note.txt","grep -r x %s","du -sh %s","find %s -name x","which -a git","id -P root","command git status","command -v 'git;touch x'","git diff --ext-diff","git log --output=out","sleep 121","sleep 2s","sleep -1","sleep 20 | wc -l","./sleep 20","lsof -nP -iTCP:0 -sTCP:LISTEN","lsof -nP -iTCP:65536 -sTCP:LISTEN","lsof -nP -iTCP:8787 -sTCP:LISTEN; echo done","lsof -nP -iTCP:8787 -sTCP:LISTEN -p 1"};
 for(size_t i=0;i<sizeof yes/sizeof *yes;i++){
  char command[8192];const char *target=i==2?home:root;snprintf(command,sizeof command,yes[i],target,target);
  J *a=json_object_new_object();json_object_object_add(a,"command",json_object_new_string(command));J *p=dc_macos_readonly_plan("shell",a,root,home);
  if(!p){fprintf(stderr,"MISSING READONLY: %s\n",command);return 1;}
  for(size_t n=0;n<json_object_array_length(p);n++)assert(json_object_get_string(json_object_array_get_idx(json_object_array_get_idx(p,n),0))[0]=='/');
  printf("ALLOW %s => %s\n",command,json_object_to_json_string_ext(p,JSON_C_TO_STRING_PLAIN));json_object_put(p);json_object_put(a);
 }
 for(size_t i=0;i<sizeof no/sizeof *no;i++){
  char command[8192];const char *target=i>=15&&i<=19?outside:root;snprintf(command,sizeof command,no[i],target,target);
  J *a=json_object_new_object();json_object_object_add(a,"command",json_object_new_string(command));J *p=dc_macos_readonly_plan("shell",a,root,home);
  if(p){fprintf(stderr,"UNSAFE READONLY: %s\n",command);return 2;}printf("ASK %s\n",command);json_object_put(a);
 }
 puts("PASS macOS authorization v2 normalized read-only grammar and reverse cases");return 0;
}
