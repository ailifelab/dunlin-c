#define _POSIX_C_SOURCE 200809L
#include "dunlin/compact/readonly_command.h"
#include "readonly_command_internal.h"
#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
typedef struct json_object J;
static J *get(J *o,const char *key){J *v=NULL;if(o)json_object_object_get_ex(o,key,&v);return v;}
static const char *text(J *o,const char *key){J *v=get(o,key);if(!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static const char *arg(J *a,size_t i){return json_object_get_string(json_object_array_get_idx(a,i));}
/* Parse literal argv only. Never interpret substitutions, control operators,
 * comments, redirections or pipelines as evidence of a read-only operation. */
static J *literal(const char *s) {
    if(!s || strlen(s)>16384) return NULL;
    char quote=0;
    for(size_t i=0;s[i];i++) {
        char ch=s[i];
        if(ch=='\n' || ch=='\r' || ((unsigned char)ch<32 && ch!='\t')) return NULL;
        if(quote=='\'') {if(ch=='\'') quote=0;continue;}
        if(ch=='\\') {if(!s[++i] || s[i]=='\n' || s[i]=='\r') return NULL;continue;}
        if(ch=='$' || ch=='`') return NULL;
        if(quote=='"') {if(ch=='"') quote=0;continue;}
        if(ch=='\'' || ch=='"') quote=ch;
        else if(strchr(";&|<>()#*?[]{}~",ch)) return NULL;
    }
    if(quote) return NULL;
    J *out=json_object_new_array();if(!out)return NULL;
    char *word=malloc(strlen(s)+1);if(!word){json_object_put(out);return NULL;}
    size_t used=0,count=0;int active=0;quote=0;
    for(size_t i=0;;i++){
        char ch=s[i];
        if(!ch || (!quote && (ch==' ' || ch=='\t'))){
            if(active){word[used]=0;if(++count>66)goto invalid;json_object_array_add(out,json_object_new_string(word));used=0;active=0;}
            if(!ch)break;continue;
        }
        active=1;
        if(ch=='\\' && quote!='\''){
            char next=s[i+1];if(!next)goto invalid;
            if(quote=='"' && next!='"' && next!='\\' && next!='$' && next!='`')word[used++]=ch;
            else {word[used++]=next;i++;}continue;
        }
        if(ch=='\'' || ch=='"'){
            if(!quote){quote=ch;continue;}
            if(quote==ch){quote=0;continue;}
        }
        word[used++]=ch;
    }
    free(word);if(count)return out;json_object_put(out);return NULL;
invalid:free(word);json_object_put(out);return NULL;
}

J *dc_literal_shell_segments(const char *command) {
    if(!command||!*command||strlen(command)>16384)return NULL;
    char *copy=strdup(command);
    J *segments=json_object_new_array();
    if(!copy||!segments)goto invalid_segments;
    char quote=0,*begin=copy;
    int requires_success=0;
    for(char *p=copy;;++p){
        char ch=*p;
        if(!ch||(!quote&&(ch==';'||ch=='&'))){
            int next_requires_success=ch=='&';
            if(next_requires_success&&p[1]!='&')goto invalid_segments;
            *p=0;
            if(!ch&&!requires_success&&begin!=copy&&!begin[strspn(begin," \t")])break;
            J *argv=literal(begin);
            J *item=json_object_new_object();
            J *condition=json_object_new_boolean(requires_success);
            if(!argv||!item||!condition){json_object_put(argv);json_object_put(item);json_object_put(condition);goto invalid_segments;}
            if(json_object_object_add(item,"argv",argv)){
                json_object_put(argv);json_object_put(item);json_object_put(condition);goto invalid_segments;
            }
            if(json_object_object_add(item,"requiresSuccess",condition)){
                json_object_put(item);json_object_put(condition);goto invalid_segments;
            }
            if(json_object_array_length(segments)>=16||json_object_array_add(segments,item)){
                json_object_put(item);goto invalid_segments;
            }
            if(!ch)break;
            if(next_requires_success)++p;
            requires_success=next_requires_success;
            begin=p+1;
        }else if(ch=='\\'&&quote!='\''){
            if(!p[1])goto invalid_segments;
            ++p;
        }else if(ch=='\''||ch=='"'){
            if(ch==quote)quote=0;
            else if(!quote)quote=ch;
        }
    }
    free(copy);
    return segments;
invalid_segments:
    free(copy);
    json_object_put(segments);
    return NULL;
}
static const char *system_program(const char *name,const char *program,char selected[256]) {
    const char *dirs[]={"/usr/bin","/bin"};
    for(size_t i=0;i<2;i++) {
        snprintf(selected,256,"%s/%s",dirs[i],program);
        if(strcmp(name,program) && strcmp(name,selected)) continue;
        struct stat st;
        if(!stat(selected,&st) && S_ISREG(st.st_mode) && st.st_uid==0 &&
           !(st.st_mode&(S_IWGRP|S_IWOTH)) && !access(selected,X_OK)) return selected;
    }
    return NULL;
}
/* Missing version aliases are observations too. Pin only a genuinely absent
 * entry below a trusted system directory; never run a PATH/workspace shadow or
 * accept a dangling link. Existing executables retain the ordinary root checks. */
static const char *system_version_program(const char *name,const char *program,char selected[256]){
    const char *dirs[]={"/usr/bin","/bin"};
    for(size_t i=0;i<2;i++){
        snprintf(selected,256,"%s/%s",dirs[i],program);
        if(strcmp(name,program)&&strcmp(name,selected))continue;
        struct stat parent,entry;
        if(stat(dirs[i],&parent)||!S_ISDIR(parent.st_mode)||parent.st_uid!=0||(parent.st_mode&(S_IWGRP|S_IWOTH)))continue;
        if(!stat(selected,&entry)){
            if(S_ISREG(entry.st_mode)&&entry.st_uid==0&&!(entry.st_mode&(S_IWGRP|S_IWOTH))&&!access(selected,X_OK))return selected;
        }else if(lstat(selected,&entry)<0&&errno==ENOENT)return selected;
    }
    return NULL;
}
/* Only canonical interpreter names, never config helpers, paths or arbitrary
 * prefix matches. Numeric suffixes support system names such as python3.12. */
static int python_program(const char *name){
    if(!name||strncmp(name,"python",6))return 0;
    const char *p=name+6;if(!*p)return 1;
    for(unsigned part=0;part<3;part++){
        unsigned digits=0;while(*p>='0'&&*p<='9'){p++;if(++digits>3)return 0;}
        if(!digits)return 0;if(!*p)return 1;if(*p++!='.')return 0;
    }
    return 0;
}
static int http_url(const char *s) {
    const char *host=NULL;
    if(!strncmp(s,"https://",8)) host=s+8;
    else if(!strncmp(s,"http://",7)) host=s+7;
    if(!host || !*host || *host=='/' || *host=='?' || *host=='#') return 0;
    size_t authority=strcspn(host,"/?#");
    if(memchr(host,'@',authority)) return 0;
    for(const unsigned char *p=(const unsigned char *)s;*p;p++)
        if(*p<=32 || *p>=127) return 0;
    return 1;
}
static int options(J *a,const char *program) {
    size_t n=json_object_array_length(a);
    if(python_program(program))return n==2&&(!strcmp(arg(a,1),"--version")||!strcmp(arg(a,1),"-V"));
    int urls=0;
    for(size_t i=1;i<n;i++) {
        const char *v=arg(a,i);
        if(!strcmp(program,"curl")) {
            if(!strcmp(v,"-s") || !strcmp(v,"-S") || !strcmp(v,"-sS") ||
               !strcmp(v,"-fsS") || !strcmp(v,"-f") || !strcmp(v,"--silent") ||
               !strcmp(v,"--show-error") || !strcmp(v,"--fail")) continue;
            if((!strcmp(v,"-X") || !strcmp(v,"--request")) && i+1<n && !strcmp(arg(a,i+1),"GET")) {i++;continue;}
            if(!http_url(v) || ++urls>1) return 0;
        } else if(!strcmp(program,"date")) {
            if(v[0]!='+' && strcmp(v,"-u") && strcmp(v,"-R")) return 0;
        } else if(!strcmp(program,"pwd")) {
            if(strcmp(v,"-L") && strcmp(v,"-P")) return 0;
        } else if(!strcmp(program,"ls")) {
            if(strcmp(v,".") && strcmp(v,"-l") && strcmp(v,"-a") && strcmp(v,"-la") &&
               strcmp(v,"-al") && strcmp(v,"-h") && strcmp(v,"-lh") &&
               strcmp(v,"-lah") && strcmp(v,"-1")) return 0;
        }
    }
    return strcmp(program,"curl") || urls==1;
}
/* The normalized command quotes every literal token and uses fixed system
 * executables. PATH shadows and user curl configuration cannot change its meaning. */
J *dc_literal_command_argv(const char *name,J *args) {
    if(!name||!args||!json_object_is_type(args,json_type_object)||strlen(json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN))>16384) return NULL;
    J *argv=NULL;
    if(!strcmp(name,"shell")) argv=literal(text(args,"command"));
    else if(!strcmp(name,"exec")) {
        const char *exe=text(args,"executable");J *values=get(args,"argv");
        if(!exe || !json_object_is_type(values,json_type_array) || json_object_array_length(values)>64) return NULL;
        argv=json_object_new_array();
        if(!argv) return NULL;
        json_object_array_add(argv,json_object_new_string(exe));
        for(size_t i=0;i<(size_t)json_object_array_length(values);i++) {
            J *v=json_object_array_get_idx(values,i);
            if(!json_object_is_type(v,json_type_string) ||
               strlen(json_object_get_string(v))!=(size_t)json_object_get_string_len(v)) {
                json_object_put(argv);return NULL;
            }
            json_object_array_add(argv,json_object_get(v));
        }
    }
    return argv;
}

J *dc_readonly_command(const char *name,J *args) {
    J *argv=dc_literal_command_argv(name,args);
    if(!argv) return NULL;
    /* A trusted env followed by exactly one Python version probe is still an
     * inventory observation. Discard PATH lookup and pin the same system target;
     * no assignments, env flags, code or extra arguments are accepted. */
    if(json_object_array_length(argv)==3){
        char env_path[256];const char *candidate=arg(argv,1),*flag=arg(argv,2);
        if(system_program(arg(argv,0),"env",env_path)&&python_program(candidate)&&(!strcmp(flag,"--version")||!strcmp(flag,"-V"))){
            J *direct=json_object_new_array();if(!direct){json_object_put(argv);return NULL;}
            J *name=json_object_get(json_object_array_get_idx(argv,1)),*version=json_object_get(json_object_array_get_idx(argv,2));
            if(json_object_array_add(direct,name)){json_object_put(name);json_object_put(version);json_object_put(direct);json_object_put(argv);return NULL;}
            if(json_object_array_add(direct,version)){json_object_put(version);json_object_put(direct);json_object_put(argv);return NULL;}
            json_object_put(argv);argv=direct;
        }
    }
    const char *programs[]={"date","pwd","uname","sw_vers","ls","echo","printf","curl","python","python3"};
    char selected_path[256];const char *selected=NULL,*program=NULL;
    for(size_t i=0;i<sizeof programs/sizeof *programs;i++) {
        selected=(!strcmp(programs[i],"python")||!strcmp(programs[i],"python3"))?system_version_program(arg(argv,0),programs[i],selected_path):system_program(arg(argv,0),programs[i],selected_path);
        if(selected) {program=programs[i];break;}
    }
    if(!selected){const char *base=strrchr(arg(argv,0),'/');base=base?base+1:arg(argv,0);if(python_program(base)){selected=system_version_program(arg(argv,0),base,selected_path);if(selected)program=base;}}
    if(!selected || !options(argv,program)) {json_object_put(argv);return NULL;}
    size_t n=json_object_array_length(argv),size=128+strlen(selected)*4;
    for(size_t i=1;i<n;i++) size+=strlen(arg(argv,i))*4+4;
    char *command=malloc(size);
    if(!command) {json_object_put(argv);return NULL;}
    char *p=command;
    const char *prefix=!strcmp(program,"curl")?
        " --disable --globoff --proto '=http,https' --proto-redir '=http,https'":"";
    for(size_t i=0;i<n;i++) {
        if(i) *p++=' ';
        *p++='\'';
        for(const char *v=i?arg(argv,i):selected;*v;v++) {
            if(*v=='\'') {memcpy(p,"'\\''",4);p+=4;}
            else *p++=*v;
        }
        *p++='\'';
        if(!i) {memcpy(p,prefix,strlen(prefix));p+=strlen(prefix);}
    }
    *p=0;
    J *out=json_object_new_object();
    json_object_object_add(out,"command",json_object_new_string(command));
    free(command);json_object_put(argv);return out;
}
