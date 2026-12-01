#define _POSIX_C_SOURCE 200809L
#include "dunlin/environment_inventory.h"
#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#ifndef _WIN32
#include <sys/utsname.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#endif
typedef struct json_object J;
static const char *defaults[]={"python3","python","node","npm","pip","pip3","go","rustc","cargo","java","javac","gcc","g++","make","cmake","git","docker","kubectl","jq","curl","wget","ibus-daemon","fcitx5","fcitx"};
static int put(J *o,const char *k,J *v){if(!o||!v||json_object_object_add(o,k,v)){json_object_put(v);return 0;}return 1;}
int dl_environment_programs_valid(J *p){
 if(!p)return 1;if(!json_object_is_type(p,json_type_array)||json_object_array_length(p)>64)return 0;
 for(size_t i=0;i<json_object_array_length(p);i++){
  J *v=json_object_array_get_idx(p,i);if(!json_object_is_type(v,json_type_string))return 0;const char *s=json_object_get_string(v);size_t n=(size_t)json_object_get_string_len(v);
  if(!n||n>128||strlen(s)!=n||strspn(s,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_+.-")!=n||s[0]=='.'||s[0]=='-')return 0;
  for(size_t j=0;j<i;j++)if(!strcmp(s,json_object_get_string(json_object_array_get_idx(p,j))))return 0;
 }return 1;
}
J *dl_environment_inventory(int directory,const char *path,const char *release_file,J *programs,const ah_hooks *hooks,size_t limit){
#ifdef _WIN32
 (void)directory;(void)path;(void)release_file;(void)programs;(void)hooks;(void)limit;return NULL;
#else
 if(directory<0||!path||strlen(path)>16384||!ah_utf8_text(path,strlen(path))||!dl_environment_programs_valid(programs))return NULL;
 struct stat directory_state;if(fstat(directory,&directory_state)||!S_ISDIR(directory_state.st_mode))return NULL;
 if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))return NULL;
 struct utsname system;if(uname(&system))return NULL;
 J *out=json_object_new_object(),*os=json_object_new_object(),*items=json_object_new_array();if(!out||!os||!items)goto bad;
 if(!put(os,"system",json_object_new_string(system.sysname))||!put(os,"release",json_object_new_string(system.release))||!put(os,"architecture",json_object_new_string(system.machine)))goto bad;
 int metadata_read=0;
 if(release_file){
  int fd=open(release_file,O_RDONLY|O_NONBLOCK|O_CLOEXEC);struct stat st,after;
  if(fd>=0){
   if(!fstat(fd,&st)&&S_ISREG(st.st_mode)&&st.st_uid==0&&!(st.st_mode&022)&&st.st_size>=0&&st.st_size<=16384){
    char buf[16385];size_t used=0;ssize_t n=0;
    while(used<sizeof buf&&(n=read(fd,buf+used,sizeof buf-used))>0)used+=(size_t)n;
    if(n==0&&used==(size_t)st.st_size&&!fstat(fd,&after)&&after.st_size==st.st_size&&after.st_mtime==st.st_mtime&&after.st_ctime==st.st_ctime&&ah_utf8_text(buf,used)){
     if(!put(os,"releaseMetadata",json_object_new_string_len(buf,(int)used))){close(fd);goto bad;}metadata_read=1;
    }
   }close(fd);
  }
 }
 if(!put(os,"releaseMetadataStatus",json_object_new_string(metadata_read?"read":"unavailable")))goto bad;
 size_t count=programs?json_object_array_length(programs):sizeof defaults/sizeof *defaults;
 for(size_t i=0;i<count;i++){
  if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))goto bad;
  const char *name=programs?json_object_get_string(json_object_array_get_idx(programs,i)):defaults[i];char found[4096]="";
  for(const char *at=path;;){if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))goto bad;const char *colon=strchr(at,':');size_t len=colon?(size_t)(colon-at):strlen(at);
   if(len+strlen(name)+2<sizeof found){char candidate[4096];if(len)snprintf(candidate,sizeof candidate,"%.*s/%s",(int)len,at,name);else snprintf(candidate,sizeof candidate,"%s",name);struct stat st;if(!fstatat(directory,candidate,&st,0)&&S_ISREG(st.st_mode)&&!faccessat(directory,candidate,X_OK,0)){snprintf(found,sizeof found,"%s",candidate);break;}}
   if(!colon)break;at=colon+1;
  }
  J *row=json_object_new_object();if(!row)goto bad;
  if(!put(row,"name",json_object_new_string(name))||!put(row,"available",json_object_new_boolean(*found!=0))||!put(row,"path",json_object_new_string(found))||!put(row,"versionStatus",json_object_new_string("not_queried"))){json_object_put(row);goto bad;}
  if(json_object_array_add(items,row)){json_object_put(row);goto bad;}
 }
 int ok=put(out,"os",os);os=NULL;if(!ok)goto bad;ok=put(out,"programs",items);items=NULL;if(!ok)goto bad;
 if(!put(out,"searchPath",json_object_new_string(path))||!put(out,"scope",json_object_new_string("Executable availability in the actual command search path; not the complete package database. No executables were run; versions were not queried.")))goto bad;
 if(strlen(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN))>limit)goto bad;
 return out;
bad:json_object_put(out);json_object_put(os);json_object_put(items);return NULL;
#endif
}
