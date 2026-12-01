#include "dunlin/compact/readonly_command.h"
#include <sys/stat.h>
#include <json-c/json.h>
#include <errno.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
static int mode;
int fixture_stat(const char *path,struct stat *st){memset(st,0,sizeof *st);if(!strcmp(path,"/usr/bin")||!strcmp(path,"/bin")){st->st_mode=S_IFDIR|(mode==2||mode==6?0777:0755);st->st_uid=mode==3||mode==7?1000:0;return 0;}if(mode>=4){st->st_mode=S_IFREG|(mode==4?0777:0755);st->st_uid=mode==5?1000:0;return 0;}errno=ENOENT;return -1;}
int fixture_lstat(const char *path,struct stat *st){(void)path;memset(st,0,sizeof *st);if(mode==1){st->st_mode=S_IFLNK|0777;return 0;}if(mode==4||mode==5)return fixture_stat(path,st);errno=ENOENT;return -1;}
int fixture_access(const char *path,int mask){(void)path;(void)mask;return 0;}
int main(void){const char *names[]={"python","python3.12"};for(size_t i=0;i<2;i++)for(mode=0;mode<8;mode++){struct json_object *a=json_object_new_object();char command[80];snprintf(command,sizeof command,"%s --version",names[i]);json_object_object_add(a,"command",json_object_new_string(command));struct json_object *r=dc_readonly_command("shell",a);if(!mode){assert(r);struct json_object *s=NULL;json_object_object_get_ex(r,"command",&s);char expected[96];snprintf(expected,sizeof expected,"'/usr/bin/%s' '--version'",names[i]);assert(!strcmp(json_object_get_string(s),expected));}else assert(!r);json_object_put(r);json_object_put(a);}puts("PASS missing system aliases including versioned Python pinned; dangling symlink, user-writable/user-owned parent or executable cannot bypass approval, including existing root executable below untrusted parent (injected filesystem seam, no OS writes)");return 0;}
