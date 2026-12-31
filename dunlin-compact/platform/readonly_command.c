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
/* Only trailing output suppression/merge, never a general redirection parser.
 * The caller executes normalized argv, not these shell operators. */
static int suppression(const char *s) {
    int found=0;
    while(*s){
        s+=strspn(s," \t");if(!*s)break;
        const char *forms[]={"2>/dev/null","2>&1",">/dev/null"};
        size_t length=0;
        for(size_t i=0;i<3;i++){
            size_t n=strlen(forms[i]);
            if(!strncmp(s,forms[i],n)&&(!s[n]||s[n]==' '||s[n]=='\t')){length=n;break;}
        }
        if(!length)return 0;
        found=1;s+=length;
    }
    return found;
}
/* Literal words plus an explicit list of echo's unescaped $? byte positions.
 * No variable is ever evaluated by this parser. Single-quoted/escaped text
 * stays literal. Parsing alone is not read-only admission. */
static J *parse_words(const char *s,J **variables,int strict);
static J *literal(const char *s,J **variables){
    return parse_words(s,variables,0);
}
#ifdef __APPLE__
J *dc_literal_broker_words(const char *s){
    return parse_words(s,NULL,1);
}
#endif
static J *parse_words(const char *s,J **variables,int strict) {
    if(variables)*variables=NULL;
    if(!s || strlen(s)>16384) return NULL;
#ifdef __APPLE__
    const char *first=s+strspn(s," \t");
    int search=strict&&!strncmp(first,"rg",2)&&(first[2]==' '||first[2]=='\t');
#endif
    char quote=0;size_t length=strlen(s);int status_variable=0;
    for(size_t i=0;i<length;i++) {
        char ch=s[i];
        if(ch=='\n' || ch=='\r' || ((unsigned char)ch<32 && ch!='\t')) return NULL;
        if(quote=='\'') {if(ch=='\'') quote=0;continue;}
        if(ch=='\\') {if(!s[++i] || s[i]=='\n' || s[i]=='\r') return NULL;continue;}
        if(ch=='$'&&s[i+1]=='?'){if(strict)return NULL;status_variable=1;i++;continue;}
#ifdef __APPLE__
        /* 双引号内的行尾锚点在分支、分组结尾或闭引号前不会触发 shell 展开。
         * 限定为严格解析的 rg，不放行变量、特殊参数、运算或命令替换。 */
        if(search&&quote=='"'&&ch=='$'&&(s[i+1]=='|'||s[i+1]==')'||s[i+1]=='"'))continue;
#endif
        if(ch=='$' || ch=='`') return NULL;
        if(quote=='"') {if(ch=='"') quote=0;continue;}
        if((ch=='>'||(ch=='2'&&s[i+1]=='>'))&&
           (i==0||s[i-1]==' '||s[i-1]=='\t')){
            if(strict||!suppression(s+i))return NULL;
            length=i;break;
        }
        if(ch=='\'' || ch=='"') quote=ch;
        else if(strchr(";&|<>()#*?[]{}~",ch)) return NULL;
    }
    if(quote) return NULL;
    J *out=json_object_new_array(),*positions=variables?json_object_new_array():NULL;
    if(!out||(variables&&!positions)){json_object_put(out);json_object_put(positions);return NULL;}
    char *word=malloc(strlen(s)+1);if(!word){json_object_put(out);json_object_put(positions);return NULL;}
    size_t used=0,count=0;int active=0;quote=0;
    for(size_t i=0;;i++){
        char ch=i<length?s[i]:0;
        if(!ch || (!quote && (ch==' ' || ch=='\t'))){
            if(active){
                word[used]=0;if(++count>66)goto invalid;
                J *value=json_object_new_string(word);
                if(!value)goto invalid;
                if(json_object_array_add(out,value)){json_object_put(value);goto invalid;}
                used=0;active=0;
            }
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
        if(ch=='$'&&quote!='\''&&s[i+1]=='?'){
            if(positions){
                J *position=json_object_new_object();
                J *argument=json_object_new_int64((int64_t)count),*offset=json_object_new_int64((int64_t)used);
                if(!position||!argument||!offset){json_object_put(position);json_object_put(argument);json_object_put(offset);goto invalid;}
                if(json_object_object_add(position,"argument",argument)){
                    json_object_put(argument);json_object_put(offset);json_object_put(position);goto invalid;
                }
                if(json_object_object_add(position,"byteOffset",offset)){
                    json_object_put(offset);json_object_put(position);goto invalid;
                }
                if(json_object_array_add(positions,position)){json_object_put(position);goto invalid;}
            }
            word[used++]='$';word[used++]='?';i++;continue;
        }
        word[used++]=ch;
    }
    if(status_variable&&(!count||(strcmp(arg(out,0),"echo")&&strcmp(arg(out,0),"/bin/echo")&&strcmp(arg(out,0),"/usr/bin/echo"))))goto invalid;
    free(word);if(count){if(variables)*variables=positions;return out;}
    json_object_put(out);json_object_put(positions);return NULL;
invalid:free(word);json_object_put(out);json_object_put(positions);return NULL;
}

static J *literal_segments(const char *command,int strict) {
    if(!command||!*command||strlen(command)>16384)return NULL;
    char *copy=strdup(command);
    J *segments=json_object_new_array();
    if(!copy||!segments)goto invalid_segments;
    char quote=0,*begin=copy;
    int requires_success=0;
    for(char *p=copy;;++p){
        char ch=*p;
        if(ch=='&'&&!quote&&p>=copy+2&&p[-2]=='2'&&p[-1]=='>'&&p[1]=='1'&&
           (!p[2]||p[2]==' '||p[2]=='\t'||p[2]==';'||p[2]=='&')){++p;continue;}
        if(!ch||(!quote&&(ch==';'||ch=='&'))){
            int next_requires_success=ch=='&';
            if(next_requires_success&&p[1]!='&')goto invalid_segments;
            *p=0;
            if(!ch&&!requires_success&&begin!=copy&&!begin[strspn(begin," \t")])break;
            J *variables=NULL,*argv=parse_words(begin,&variables,strict);
            J *item=json_object_new_object();
            J *condition=json_object_new_boolean(requires_success);
            if(!argv||!item||!condition){json_object_put(argv);json_object_put(item);json_object_put(condition);json_object_put(variables);goto invalid_segments;}
            if(json_object_object_add(item,"statusVariables",variables)){json_object_put(variables);json_object_put(argv);json_object_put(item);json_object_put(condition);goto invalid_segments;}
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
J *dc_literal_shell_segments(const char *command){
    return literal_segments(command,0);
}
#ifdef __APPLE__
J *dc_literal_broker_segments(const char *command){
    return literal_segments(command,1);
}
#endif
static const char *system_program(const char *name,const char *program,char selected[256]) {
    const char *dirs[]={"/usr/bin","/bin"
#ifdef __APPLE__
        ,"/usr/sbin"
#endif
    };
    for(size_t i=0;i<sizeof dirs/sizeof *dirs;i++) {
#ifdef __APPLE__
        if(i==2&&strcmp(program,"lsof"))continue;
#endif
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
    if(!strcmp(program,"ls")&&n>=3&&(!strcmp(arg(a,1),"-d")||!strcmp(arg(a,1),"-ld"))){
        for(size_t i=2;i<n;i++)if(arg(a,i)[0]!='/'||strstr(arg(a,i),"/../")||strstr(arg(a,i),"/./"))return 0;
        return 1;
    }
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
    if(!strcmp(name,"shell")) argv=literal(text(args,"command"),NULL);
    else if(!strcmp(name,"exec")) {
        const char *exe=text(args,"executable");J *values=get(args,"argv");
        if(!exe || !json_object_is_type(values,json_type_array) || json_object_array_length(values)>64) return NULL;
        argv=json_object_new_array();
        if(!argv) return NULL;
        J *executable=json_object_new_string(exe);
        if(!executable){json_object_put(argv);return NULL;}
        if(json_object_array_add(argv,executable)){json_object_put(executable);json_object_put(argv);return NULL;}
        for(size_t i=0;i<(size_t)json_object_array_length(values);i++) {
            J *v=json_object_array_get_idx(values,i);
            if(!json_object_is_type(v,json_type_string) ||
               strlen(json_object_get_string(v))!=(size_t)json_object_get_string_len(v)) {
                json_object_put(argv);return NULL;
            }
            J *value=json_object_get(v);
            if(json_object_array_add(argv,value)){json_object_put(value);json_object_put(argv);return NULL;}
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
    J *variables=NULL;
    if(!strcmp(name,"shell")){
        J *parsed=literal(text(args,"command"),&variables);
        if(!parsed){free(command);json_object_put(argv);return NULL;}
        json_object_put(parsed);
    }
    char *p=command;
    const char *prefix=!strcmp(program,"curl")?
        " --disable --globoff --proto '=http,https' --proto-redir '=http,https'":"";
    for(size_t i=0;i<n;i++) {
        if(i) *p++=' ';
        *p++='\'';
        const char *start=i?arg(argv,i):selected;
        for(const char *v=start;*v;v++) {
            int status=0;
            for(size_t j=0;variables&&j<json_object_array_length(variables);j++){
                J *at=json_object_array_get_idx(variables,j);
                if(json_object_get_int64(get(at,"argument"))==(int64_t)i&&
                   json_object_get_int64(get(at,"byteOffset"))==(int64_t)(v-start)){status=1;break;}
            }
            if(status){memcpy(p,"'\"$?\"'",6);p+=6;v++;continue;}
            if(*v=='\'') {memcpy(p,"'\\''",4);p+=4;}
            else *p++=*v;
        }
        *p++='\'';
        if(!i) {memcpy(p,prefix,strlen(prefix));p+=strlen(prefix);}
    }
    *p=0;
    J *out=json_object_new_object();
    J *encoded=json_object_new_string(command);
    if(!out||!encoded||json_object_object_add(out,"command",encoded)){
        json_object_put(out);json_object_put(encoded);free(command);json_object_put(variables);json_object_put(argv);return NULL;
    }
    free(command);json_object_put(variables);json_object_put(argv);return out;
}

/* The inventory is supplied by the trusted host after a real tool result, never
 * taken from command arguments. This is classification only; execution needs a
 * private input snapshot and a host-constrained process runner. */
int dc_inventory_program_probe(J *argv,J *inventory) {
    if(!json_object_is_type(argv,json_type_array)||!json_object_is_type(inventory,json_type_array))return 0;
    size_t n=json_object_array_length(argv);
    if(n!=2&&n!=3)return 0;
    for(size_t i=0;i<n;i++){
        J *word=json_object_array_get_idx(argv,i);
        if(!json_object_is_type(word,json_type_string)||
           strlen(json_object_get_string(word))!=(size_t)json_object_get_string_len(word))return 0;
    }
    const char *path=arg(argv,0),*flag=arg(argv,1);
    if(!path||path[0]!='/')return 0;
    for(size_t i=0;i<json_object_array_length(inventory);i++){
        J *row=json_object_array_get_idx(inventory,i),*available=get(row,"available");
        const char *observed=text(row,"path"),*name=text(row,"name");
        if(!observed||!name||!json_object_is_type(available,json_type_boolean)||
           !json_object_get_boolean(available)||strcmp(path,observed))continue;
        if(n==2&&(!strcmp(flag,"--version")||!strcmp(flag,"-v")||!strcmp(flag,"-V")))return 1;
        if(n==3&&!strcmp(name,"node")&&!strcmp(flag,"--check"))return 2;
    }
    return 0;
}
#ifdef __APPLE__
#include "readonly_command_macos.inc"
#endif
